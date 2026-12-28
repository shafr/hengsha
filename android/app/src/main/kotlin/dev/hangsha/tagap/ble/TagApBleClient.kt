package dev.hangsha.tagap.ble

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.ParcelUuid
import dev.hangsha.protocol.*
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withTimeout
import java.util.concurrent.atomic.AtomicInteger

data class ScannedOrchestrator(
    val address: String,
    val name: String,
    val rssi: Int,
    val mfg: AdvMfgStatus?,
    val lastSeenMs: Long,
)

enum class BleLinkState { DISCONNECTED, SCANNING, CONNECTING, CONNECTED, WAITING_RF_JOB }

class PinRequiredException(message: String = "PIN Required") : IllegalStateException(message)

/**
 * Android BLE GATT client for TagAP Orchestrator.
 * Implements serialized GATT ops, MTU 247, windowed Bulk Data streaming,
 * and half-duplex RF job lifecycle (upload -> disconnect -> watch adv -> reconnect).
 */
@SuppressLint("MissingPermission")
class TagApBleClient(private val context: Context) {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val btManager = context.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
    private val adapter: BluetoothAdapter? get() = btManager.adapter

    private val _linkState = MutableStateFlow(BleLinkState.DISCONNECTED)
    val linkState: StateFlow<BleLinkState> = _linkState.asStateFlow()

    private val _scanned = MutableStateFlow<List<ScannedOrchestrator>>(emptyList())
    val scanned: StateFlow<List<ScannedOrchestrator>> = _scanned.asStateFlow()

    private val _connectedDevice = MutableStateFlow<ScannedOrchestrator?>(null)
    val connectedDevice: StateFlow<ScannedOrchestrator?> = _connectedDevice.asStateFlow()

    private val _info = MutableStateFlow<TagApInfo?>(null)
    val info: StateFlow<TagApInfo?> = _info.asStateFlow()

    private val _lastAdv = MutableStateFlow<AdvMfgStatus?>(null)
    val lastAdv: StateFlow<AdvMfgStatus?> = _lastAdv.asStateFlow()

    /** Optional saved-PIN lookup used to auto-unlock transparently on connect / reconnect. */
    var pinProvider: ((eslId: String) -> String?)? = null

    private val events = MutableSharedFlow<TagApEvent>(extraBufferCapacity = 64)

    private val gattOpMutex = Mutex()
    private val reqSeqGen = AtomicInteger(1)
    private val jobSeqGen = AtomicInteger(1)

    private var gatt: BluetoothGatt? = null
    private var ctrlChar: BluetoothGattCharacteristic? = null
    private var bulkChar: BluetoothGattCharacteristic? = null
    private var statChar: BluetoothGattCharacteristic? = null

    private var pendingConnect: CompletableDeferred<Boolean>? = null
    private var pendingWrite: CompletableDeferred<Boolean>? = null
    private var activeScanCallback: ScanCallback? = null

    private fun nextReqSeq(): Int = reqSeqGen.getAndIncrement() and 0xFF
    private fun nextJobSeq(): Int = (jobSeqGen.getAndIncrement() and 0x7F).coerceAtLeast(1)

    fun startScan(targetAddress: String? = null) {
        val scanner = adapter?.bluetoothLeScanner ?: return
        stopScan()
        if (_linkState.value == BleLinkState.DISCONNECTED) {
            _linkState.value = BleLinkState.SCANNING
        }
        val filter = ScanFilter.Builder()
            .setServiceUuid(ParcelUuid(TagApUuids.SERVICE))
            .build()
        val settings = ScanSettings.Builder()
            .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY)
            .build()

        val cb = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                val dev = result.device
                val addr = dev.address
                val name = result.scanRecord?.deviceName ?: dev.name ?: "TagAP"
                val mfgRaw = result.scanRecord?.getManufacturerSpecificData(TagApUuids.MFG_COMPANY_ID)
                val mfg = mfgRaw?.let { TagApCodec.parseAdvMfgData(it) }
                val item = ScannedOrchestrator(addr, name, result.rssi, mfg, System.currentTimeMillis())

                val cur = _scanned.value.toMutableList()
                val idx = cur.indexOfFirst { it.address == addr }
                if (idx >= 0) cur[idx] = item else cur.add(item)
                val sorted = cur.sortedBy { it.address }
                _scanned.value = sorted

                val focusAddr = targetAddress ?: _connectedDevice.value?.address ?: sorted.firstOrNull()?.address
                if (mfg != null && addr == focusAddr) {
                    _lastAdv.value = mfg
                }
            }
        }
        activeScanCallback = cb
        scanner.startScan(listOf(filter), settings, cb)
    }

    fun stopScan() {
        val cb = activeScanCallback ?: return
        activeScanCallback = null
        runCatching { adapter?.bluetoothLeScanner?.stopScan(cb) }
        if (_linkState.value == BleLinkState.SCANNING) {
            _linkState.value = BleLinkState.DISCONNECTED
        }
    }

    suspend fun connect(address: String): Boolean {
        stopScan()
        disconnect()
        delay(200) // let Android BLE stack settle after stopScan/close
        val dev = adapter?.getRemoteDevice(address) ?: return false
        _linkState.value = BleLinkState.CONNECTING

        val ready = CompletableDeferred<Boolean>()
        pendingConnect = ready

        val callback = object : BluetoothGattCallback() {
            override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
                if (status == BluetoothGatt.GATT_SUCCESS && newState == BluetoothProfile.STATE_CONNECTED) {
                    // Android 14+ auto-negotiates MTU (up to 517 / peer max 247); calling requestMtu()
                    // first can silently fail to fire onMtuChanged on Android 14-17.
                    // Always discover services directly!
                    if (!g.discoverServices()) {
                        ready.complete(false)
                    }
                } else {
                    ctrlChar = null; bulkChar = null; statChar = null
                    if (_linkState.value != BleLinkState.WAITING_RF_JOB) {
                        _linkState.value = BleLinkState.DISCONNECTED
                    }
                    ready.complete(false)
                    pendingWrite?.complete(false)
                    runCatching { g.close() }
                }
            }

            override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    ready.complete(false)
                    return
                }
                val svc = g.getService(TagApUuids.SERVICE)
                ctrlChar = svc?.getCharacteristic(TagApUuids.CONTROL)
                bulkChar = svc?.getCharacteristic(TagApUuids.BULK)
                statChar = svc?.getCharacteristic(TagApUuids.STATUS)
                val sc = statChar
                if (ctrlChar == null || bulkChar == null || sc == null) {
                    ready.complete(false)
                    return
                }
                g.setCharacteristicNotification(sc, true)
                val cccd = sc.getDescriptor(TagApUuids.CCCD)
                if (cccd != null) {
                    val okWrite = if (Build.VERSION.SDK_INT >= 33) {
                        g.writeDescriptor(cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE) == BluetoothGatt.GATT_SUCCESS
                    } else {
                        @Suppress("DEPRECATION")
                        cccd.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                        @Suppress("DEPRECATION")
                        g.writeDescriptor(cccd)
                    }
                    if (!okWrite) ready.complete(true)
                } else {
                    ready.complete(true)
                }
            }

            override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) {
                if (d.uuid == TagApUuids.CCCD) {
                    ready.complete(status == BluetoothGatt.GATT_SUCCESS)
                }
            }

            override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) {
                pendingWrite?.complete(status == BluetoothGatt.GATT_SUCCESS)
            }

            override fun onCharacteristicChanged(
                g: BluetoothGatt,
                c: BluetoothGattCharacteristic,
                value: ByteArray,
            ) {
                if (c.uuid == TagApUuids.STATUS) {
                    events.tryEmit(TagApCodec.parseEvent(value))
                }
            }

            @Suppress("DEPRECATION")
            @Deprecated("API < 33 callback")
            override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
                if (Build.VERSION.SDK_INT < 33 && c.uuid == TagApUuids.STATUS) {
                    c.value?.let { events.tryEmit(TagApCodec.parseEvent(it)) }
                }
            }
        }

        gatt = dev.connectGatt(context, false, callback, BluetoothDevice.TRANSPORT_LE)
        val ok = runCatching { withTimeout(15_000) { ready.await() } }.getOrDefault(false)
        if (ok) {
            _linkState.value = BleLinkState.CONNECTED
            val match = _scanned.value.firstOrNull { it.address == address }
                ?: ScannedOrchestrator(address, dev.name ?: "TagAP", -50, null, System.currentTimeMillis())
            _connectedDevice.value = match
            var inf = runCatching { refreshInfo() }.getOrNull()
            if (inf == null) {
                delay(300)
                inf = runCatching { refreshInfo() }.getOrNull()
            }
            if (inf != null && inf.pinEnabled && !inf.sessionUnlocked) {
                val savedPin = pinProvider?.invoke(inf.ownEslIdFormatted)
                if (!savedPin.isNullOrBlank()) {
                    runCatching { unlock(savedPin) }
                }
            }
        } else {
            disconnect()
        }
        return ok
    }

    fun disconnect() {
        runCatching { gatt?.disconnect() }
        runCatching { gatt?.close() }
        gatt = null; ctrlChar = null; bulkChar = null; statChar = null
        _info.value = null
        if (_linkState.value != BleLinkState.WAITING_RF_JOB) {
            _linkState.value = BleLinkState.DISCONNECTED
        }
    }

    private suspend fun writeChar(char: BluetoothGattCharacteristic, payload: ByteArray, withResponse: Boolean): Boolean {
        val g = gatt ?: return false
        return gattOpMutex.withLock {
            val done = CompletableDeferred<Boolean>()
            pendingWrite = done
            val writeType = if (withResponse) {
                BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
            } else {
                BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
            }
            val started = if (Build.VERSION.SDK_INT >= 33) {
                g.writeCharacteristic(char, payload, writeType) == BluetoothGatt.GATT_SUCCESS
            } else {
                @Suppress("DEPRECATION")
                char.writeType = writeType
                @Suppress("DEPRECATION")
                char.value = payload
                @Suppress("DEPRECATION")
                g.writeCharacteristic(char)
            }
            if (!started) return@withLock false
            runCatching { withTimeout(5_000) { done.await() } }.getOrDefault(false)
        }
    }

    private suspend inline fun <reified T : TagApEvent> sendControlAwait(
        payload: ByteArray,
        reqSeq: Int,
        timeoutMs: Long = 6_000,
    ): T {
        val c = ctrlChar ?: error("Not connected")
        val wait = CompletableDeferred<T>()
        val collector = scope.launch {
            val evt = events.first { it is T && eventSeq(it) == reqSeq } as T
            wait.complete(evt)
        }
        try {
            check(writeChar(c, payload, withResponse = true)) { "GATT Control write failed" }
            return withTimeout(timeoutMs) { wait.await() }
        } finally {
            collector.cancel()
        }
    }

    private fun eventSeq(e: TagApEvent): Int = when (e) {
        is TagApEvent.Ack -> e.reqSeq
        is TagApEvent.Info -> e.reqSeq
        is TagApEvent.Ready -> e.reqSeq
        is TagApEvent.JobAccepted -> e.reqSeq
        is TagApEvent.Status -> e.reqSeq
        is TagApEvent.TagPage -> e.reqSeq
        else -> -1
    }

    suspend fun refreshInfo(): TagApInfo? {
        val seq = nextReqSeq()
        val rsp = sendControlAwait<TagApEvent.Info>(TagApCodec.encodeGetInfo(seq), seq)
        if (rsp.err == TagApErr.OK && rsp.info != null) {
            _info.value = rsp.info
        }
        return rsp.info
    }

    suspend fun forceEpdRefresh(fullBwr: Boolean): TagApErr {
        val seq = nextReqSeq()
        val rsp = sendControlAwait<TagApEvent.Ack>(TagApCodec.encodeEpdRefresh(seq, fullBwr), seq)
        return rsp.err
    }

    suspend fun enterDeepSleep(autoWakeS: Int = 0): TagApErr {
        val seq = nextReqSeq()
        val rsp = sendControlAwait<TagApEvent.Ack>(TagApCodec.encodeEnterSleep(seq, autoWakeS), seq)
        if (rsp.err == TagApErr.OK) {
            disconnect()
        }
        return rsp.err
    }

    suspend fun setAutoSleepMinutes(minutes: Int): TagApErr {
        val seq = nextReqSeq()
        val rsp = sendControlAwait<TagApEvent.Ack>(TagApCodec.encodeSetConfig(seq, minutes), seq)
        if (rsp.err == TagApErr.OK) {
            runCatching { refreshInfo() }
        }
        return rsp.err
    }

    suspend fun unlock(pin: String): TagApErr {
        val cur = _info.value ?: refreshInfo() ?: return TagApErr.BAD_STATE
        if (!cur.pinEnabled || cur.sessionUnlocked) return TagApErr.OK
        val seq = nextReqSeq()
        val rsp = sendControlAwait<TagApEvent.Ack>(
            TagApCodec.encodeUnlock(seq, cur.authNonce, pin), seq
        )
        if (rsp.err == TagApErr.OK) {
            runCatching { refreshInfo() }
        }
        return rsp.err
    }

    suspend fun setPin(enable: Boolean, pin: String = "000000"): TagApErr {
        val seq = nextReqSeq()
        val rsp = sendControlAwait<TagApEvent.Ack>(
            TagApCodec.encodeSetPin(seq, enable, pin), seq
        )
        if (rsp.err == TagApErr.OK) {
            runCatching { refreshInfo() }
        }
        return rsp.err
    }

    suspend fun revealPinOnEpd(): TagApErr {
        val seq = nextReqSeq()
        val rsp = sendControlAwait<TagApEvent.Ack>(TagApCodec.encodeRevealPin(seq), seq)
        if (rsp.err == TagApErr.OK) {
            runCatching { refreshInfo() }
        }
        return rsp.err
    }

    suspend fun fetchLastJobStatus(): JobStatus? {
        val seq = nextReqSeq()
        val rsp = sendControlAwait<TagApEvent.Status>(TagApCodec.encodeGetJobStatus(seq), seq)
        return rsp.status
    }

    suspend fun fetchDiscoveredTags(): List<DiscoveredTag> {
        val out = mutableListOf<DiscoveredTag>()
        val seq = nextReqSeq()
        val c = ctrlChar ?: return out
        val done = CompletableDeferred<Boolean>()
        val collector = scope.launch {
            events.collect { e ->
                if (e is TagApEvent.TagPage && e.reqSeq == seq) {
                    out.addAll(e.tags)
                    if (out.size >= e.total || e.tags.isEmpty()) {
                        done.complete(true)
                    }
                }
            }
        }
        try {
            if (writeChar(c, TagApCodec.encodeGetTags(seq, 0, 64), true)) {
                withTimeout(8_000) { done.await() }
            }
        } finally {
            collector.cancel()
        }
        return out
    }

    private suspend fun streamBulkData(
        data: ByteArray,
        chunkSize: Int,
        windowSize: Int,
        onProgress: (Float) -> Unit,
    ) {
        val bc = bulkChar ?: error("Not connected")
        val totalBlocks = (data.size + chunkSize - 1) / chunkSize
        var block = 0
        while (block < totalBlocks) {
            val winEnd = (block + windowSize).coerceAtMost(totalBlocks)
            val ackWait = CompletableDeferred<TagApEvent.BulkAck>()
            val collector = scope.launch {
                val ack = events.first { it is TagApEvent.BulkAck } as TagApEvent.BulkAck
                ackWait.complete(ack)
            }
            try {
                for (b in block until winEnd) {
                    val off = b * chunkSize
                    val len = (data.size - off).coerceAtMost(chunkSize)
                    val pkt = TagApCodec.encodeBulkBlock(b, data, off, len)
                    check(writeChar(bc, pkt, withResponse = false)) { "Bulk write failed at block $b" }
                    delay(15) // give TLSR825x SPI flash page program time to finish cleanly
                }
                val ack = runCatching { withTimeout(3_000) { ackWait.await() } }.getOrNull()
                if (ack == null) {
                    continue // resend window; tag replies with resync nextBlock
                }
                block = ack.nextBlock
                onProgress((block.toFloat() / totalBlocks.toFloat()).coerceIn(0f, 1f))
            } finally {
                collector.cancel()
            }
        }
    }

    /**
     * Trigger ch 2 heartbeat discovery on the orchestrator, wait for re-adv, reconnect & pull tags.
     */
    suspend fun runSniff(
        durationS: Int,
        clearCache: Boolean,
        onPhase: (String) -> Unit,
    ): List<DiscoveredTag> {
        val addr = _connectedDevice.value?.address ?: error("No orchestrator connected")
        val seq = nextReqSeq()
        onPhase("Starting ch 2 sniff (${durationS}s)...")
        val ack = sendControlAwait<TagApEvent.Ack>(
            TagApCodec.encodeStartSniff(seq, durationS, ch = 2, clearCache = clearCache), seq
        )
        check(ack.err == TagApErr.OK) { "START_SNIFF rejected: ${ack.err.label}" }

        _linkState.value = BleLinkState.WAITING_RF_JOB
        disconnect()
        onPhase("Orchestrator sniffing ch 2 (${durationS}s)...")
        delay((durationS.toLong() + 2L) * 1000L)

        // Wait for orchestrator to finish post-sniff EPD refresh (~3-4s) and re-advertise
        onPhase("Waiting for orchestrator to re-advertise...")
        val tScan0 = System.currentTimeMillis()
        startScan(addr)
        while (System.currentTimeMillis() - tScan0 < 15_000L) {
            val seen = _scanned.value.firstOrNull { it.address == addr }
            if (seen != null && seen.lastSeenMs > tScan0) break
            delay(300)
        }
        stopScan()

        onPhase("Reconnecting to orchestrator...")
        var connected = connect(addr)
        if (!connected) {
            delay(1500)
            connected = connect(addr)
        }
        check(connected) { "Failed to reconnect after sniff" }
        onPhase("Reading discovered tags...")
        val found = fetchDiscoveredTags()
        runCatching { refreshInfo() }
        return found
    }

    /**
     * Full half-duplex RF job:
     *   JOB_BEGIN -> Bulk Data -> JOB_START -> disconnect -> watch adv for jobSeq -> reconnect -> GET_JOB_STATUS
     */
    suspend fun runRfJob(
        jobType: JobType,
        tag: DiscoveredTag,
        osdPayload: ByteArray = ByteArray(0),
        pageId: Int = 0,
        aux: Int = 30,
        onPhase: (String, Float) -> Unit,
    ): JobStatus {
        val addr = _connectedDevice.value?.address ?: error("No orchestrator connected")
        val crc = if (osdPayload.isNotEmpty()) Crc16.xmodem(osdPayload) else 0
        val jobSeq = nextJobSeq()

        onPhase("Preparing orchestrator staging...", 0.05f)
        val beginSeq = nextReqSeq()
        val ready = sendControlAwait<TagApEvent.Ready>(
            TagApCodec.encodeJobBegin(
                reqSeq = beginSeq,
                jobType = jobType,
                tag = tag,
                sid = (jobSeq % 31) + 1,
                pageId = pageId,
                aux = aux,
                payloadLen = osdPayload.size,
                payloadCrc16 = crc,
            ),
            reqSeq = beginSeq,
            timeoutMs = 10_000,
        )
        if (ready.err == TagApErr.AUTH_REQUIRED) {
            throw PinRequiredException("JOB_BEGIN failed: ${ready.err.label}")
        }
        check(ready.err == TagApErr.OK) { "JOB_BEGIN failed: ${ready.err.label}" }

        if (osdPayload.isNotEmpty()) {
            onPhase("Uploading ${osdPayload.size} B over BLE...", 0.1f)
            streamBulkData(osdPayload, ready.chunkSize, ready.windowSize) { frac ->
                onPhase("Uploading over BLE (${(frac * 100).toInt()}%)...", 0.1f + frac * 0.25f)
            }
        }

        val startSeq = nextReqSeq()
        val accepted = sendControlAwait<TagApEvent.JobAccepted>(
            TagApCodec.encodeJobStart(startSeq, jobSeq, burstSlots = 1800, dataRepeats = 1, queryRounds = 4),
            reqSeq = startSeq,
        )
        if (accepted.err == TagApErr.AUTH_REQUIRED) {
            throw PinRequiredException("JOB_START failed: ${accepted.err.label}")
        }
        check(accepted.err == TagApErr.OK) { "JOB_START failed: ${accepted.err.label}" }

        // Orchestrator disconnects BLE and runs PRIVATE_500K (~18-24s)
        _linkState.value = BleLinkState.WAITING_RF_JOB
        disconnect()
        startScan(addr)

        val estMs = accepted.estSeconds.coerceAtLeast(18) * 1000L
        val t0 = System.currentTimeMillis()
        var doneAdv: AdvMfgStatus? = null
        while (System.currentTimeMillis() - t0 < estMs + 25_000L) {
            val elapsed = System.currentTimeMillis() - t0
            val p = (0.35f + (elapsed.toFloat() / estMs.toFloat()) * 0.50f).coerceAtMost(0.85f)
            onPhase("2.4 GHz RF wakeup & transfer (${elapsed / 1000}s)...", p)
            val adv = _lastAdv.value
            if (adv != null && adv.jobSeq == jobSeq &&
                (adv.state == TagApState.DONE_OK || adv.state == TagApState.DONE_ERR)) {
                doneAdv = adv
                break
            }
            delay(400)
        }
        stopScan()

        onPhase("Reconnecting for RF ACK telemetry...", 0.90f)
        check(connect(addr)) {
            val suffix = doneAdv?.let { " (adv: ${it.state.label}, ACK ${it.ackHex})" } ?: ""
            "Could not reconnect to orchestrator$suffix"
        }
        val stSeq = nextReqSeq()
        val stRsp = sendControlAwait<TagApEvent.Status>(TagApCodec.encodeGetJobStatus(stSeq), stSeq)
        val status = stRsp.status ?: error("Empty job status response")
        onPhase("Done: ${status.err.label} (ACK ${status.ackHex}, ${status.rssi} dBm)", 1.0f)
        return status
    }

    /**
     * Built-in BLE Self-OTA: validate -> SELF_OTA_BEGIN -> Bulk Data -> SELF_OTA_COMMIT -> reboot -> reconnect.
     */
    suspend fun runSelfOta(
        image: ValidatedAppImage,
        onPhase: (String, Float) -> Unit,
    ): TagApInfo? {
        val addr = _connectedDevice.value?.address ?: error("No orchestrator connected")
        onPhase("Erasing staging flash (${image.bytes.size} B)...", 0.05f)
        val bSeq = nextReqSeq()
        val ready = sendControlAwait<TagApEvent.Ready>(
            TagApCodec.encodeSelfOtaBegin(bSeq, image.bytes.size, image.crc16Xmodem),
            reqSeq = bSeq,
            timeoutMs = 15_000,
        )
        if (ready.err == TagApErr.AUTH_REQUIRED) {
            throw PinRequiredException("SELF_OTA_BEGIN failed: ${ready.err.label}")
        }
        check(ready.err == TagApErr.OK) { "SELF_OTA_BEGIN failed: ${ready.err.label}" }

        streamBulkData(image.bytes, ready.chunkSize, ready.windowSize) { frac ->
            onPhase("Flashing over BLE (${(frac * 100).toInt()}%)...", 0.05f + frac * 0.75f)
        }

        onPhase("Verifying CRC & writing 0x7C000 descriptor...", 0.85f)
        val cSeq = nextReqSeq()
        val ack = sendControlAwait<TagApEvent.Ack>(
            TagApCodec.encodeSelfOtaCommit(cSeq, image.crc16Xmodem),
            reqSeq = cSeq,
            timeoutMs = 10_000,
        )
        check(ack.err == TagApErr.OK) { "SELF_OTA_COMMIT failed: ${ack.err.label}" }

        _linkState.value = BleLinkState.WAITING_RF_JOB
        disconnect()
        onPhase("Bootloader copying image & rebooting...", 0.92f)
        delay(6_000)

        val tBoot0 = System.currentTimeMillis()
        startScan(addr)
        while (System.currentTimeMillis() - tBoot0 < 20_000L) {
            val seen = _scanned.value.firstOrNull { it.address == addr }
            if (seen != null && seen.lastSeenMs > tBoot0) break
            delay(300)
        }
        stopScan()

        onPhase("Reconnecting to verify new firmware...", 0.96f)
        if (!connect(addr)) {
            delay(2_000)
            connect(addr)
        }
        // Always refresh the Orchestrator EPD badge after Self-OTA so OTA REBOOT is cleared
        runCatching { forceEpdRefresh(fullBwr = true) }
        onPhase("Self-OTA complete!", 1.0f)
        return _info.value
    }
}
