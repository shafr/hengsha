package dev.hangsha.tagap.ui

import android.app.Application
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import dev.hangsha.protocol.*
import dev.hangsha.tagap.ble.BleLinkState
import dev.hangsha.tagap.ble.PinRequiredException
import dev.hangsha.tagap.ble.ScannedOrchestrator
import dev.hangsha.tagap.ble.TagApBleClient
import dev.hangsha.tagap.data.PinStore
import dev.hangsha.tagap.data.TagStore
import dev.hangsha.tagap.imaging.BwrConverter
import dev.hangsha.tagap.imaging.BwrImageResult
import dev.hangsha.tagap.imaging.DitherMode
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

enum class AppTab { DASHBOARD, TAGS, COMPOSER, MAINTENANCE }
enum class ComposeMode { IMAGE, LABEL, QR }

data class BusyOverlay(
    val title: String,
    val message: String,
    val progress: Float? = null, // null = indeterminate
)

class TagApViewModel(app: Application) : AndroidViewModel(app) {
    private val ble = TagApBleClient(app)
    private val store = TagStore(app)
    private val pinStore = PinStore(app)

    val linkState: StateFlow<BleLinkState> = ble.linkState
    val scanned: StateFlow<List<ScannedOrchestrator>> = ble.scanned
    val connectedDevice: StateFlow<ScannedOrchestrator?> = ble.connectedDevice
    val info: StateFlow<TagApInfo?> = ble.info
    val lastAdv: StateFlow<AdvMfgStatus?> = ble.lastAdv

    private val _showPinPrompt = MutableStateFlow(false)
    val showPinPrompt: StateFlow<Boolean> = _showPinPrompt.asStateFlow()

    private val _pinError = MutableStateFlow<String?>(null)
    val pinError: StateFlow<String?> = _pinError.asStateFlow()

    private val _tab = MutableStateFlow(AppTab.DASHBOARD)
    val tab: StateFlow<AppTab> = _tab.asStateFlow()

    private val _tags = MutableStateFlow(store.load())
    val tags: StateFlow<List<DiscoveredTag>> = _tags.asStateFlow()

    private val _selectedTag = MutableStateFlow<DiscoveredTag?>(_tags.value.firstOrNull())
    val selectedTag: StateFlow<DiscoveredTag?> = _selectedTag.asStateFlow()

    private val _lastJob = MutableStateFlow<JobStatus?>(null)
    val lastJob: StateFlow<JobStatus?> = _lastJob.asStateFlow()

    private val _busy = MutableStateFlow<BusyOverlay?>(null)
    val busy: StateFlow<BusyOverlay?> = _busy.asStateFlow()

    private val _toast = MutableStateFlow<String?>(null)
    val toast: StateFlow<String?> = _toast.asStateFlow()

    // Composer state
    private val _composeMode = MutableStateFlow(ComposeMode.LABEL)
    val composeMode: StateFlow<ComposeMode> = _composeMode.asStateFlow()

    private val _targetPage = MutableStateFlow(0)
    val targetPage: StateFlow<Int> = _targetPage.asStateFlow()

    private val _labelTitle = MutableStateFlow("TAGAP OK!")
    val labelTitle: StateFlow<String> = _labelTitle.asStateFlow()

    private val _labelSubtitle = MutableStateFlow("2.4G RF\nFROM PHONE")
    val labelSubtitle: StateFlow<String> = _labelSubtitle.asStateFlow()

    private val _qrTitle = MutableStateFlow("SCAN ME")
    val qrTitle: StateFlow<String> = _qrTitle.asStateFlow()

    private val _qrContent = MutableStateFlow("https://github.com")
    val qrContent: StateFlow<String> = _qrContent.asStateFlow()

    private val _sourceBitmap = MutableStateFlow<Bitmap?>(null)
    private val _ditherMode = MutableStateFlow(DitherMode.FLOYD_STEINBERG)
    val ditherMode: StateFlow<DitherMode> = _ditherMode.asStateFlow()

    private val _redBias = MutableStateFlow(0f)
    val redBias: StateFlow<Float> = _redBias.asStateFlow()

    private val _preview = MutableStateFlow<BwrImageResult?>(null)
    val preview: StateFlow<BwrImageResult?> = _preview.asStateFlow()

    // Maintenance / Self-OTA state
    private val _otaFileName = MutableStateFlow<String?>(null)
    val otaFileName: StateFlow<String?> = _otaFileName.asStateFlow()

    private val _otaImage = MutableStateFlow<ValidatedAppImage?>(null)
    val otaImage: StateFlow<ValidatedAppImage?> = _otaImage.asStateFlow()

    private val _otaError = MutableStateFlow<String?>(null)
    val otaError: StateFlow<String?> = _otaError.asStateFlow()

    // Experimental Phase 3: RF-OTA Stock Tag Flasher (separate warning page)
    private val _showRfOtaPage = MutableStateFlow(false)
    val showRfOtaPage: StateFlow<Boolean> = _showRfOtaPage.asStateFlow()

    private val _rfOtaFileName = MutableStateFlow<String?>(null)
    val rfOtaFileName: StateFlow<String?> = _rfOtaFileName.asStateFlow()

    private val _rfOtaManifest = MutableStateFlow<ByteArray?>(null)
    val rfOtaManifest: StateFlow<ByteArray?> = _rfOtaManifest.asStateFlow()

    private val _rfOtaError = MutableStateFlow<String?>(null)
    val rfOtaError: StateFlow<String?> = _rfOtaError.asStateFlow()

    init {
        ble.pinProvider = { eslId -> pinStore.get(eslId) }
        rebuildPreview()
    }

    fun selectTab(t: AppTab) { _tab.value = t }
    fun clearToast() { _toast.value = null }
    fun openPinPrompt() { _pinError.value = null; _showPinPrompt.value = true }
    fun dismissPinPrompt() { _showPinPrompt.value = false; _pinError.value = null }

    private fun handleCommandError(prefix: String, err: Throwable) {
        if (err is PinRequiredException || err.message?.contains("PIN Required", ignoreCase = true) == true) {
            _pinError.value = null
            _showPinPrompt.value = true
            _toast.value = "TagAP is PIN-locked — enter 6-digit PIN or tap NFC"
            viewModelScope.launch { runCatching { ble.refreshInfo() } }
        } else {
            _toast.value = "$prefix: ${err.message}"
        }
    }

    /**
     * Called by MainActivity NFC ReaderMode when the user taps a tag to the phone.
     * - If it matches the orchestrator while connected: refreshes EVT_INFO so the 60s NFC
     *   presence window (PIN reveal on EPD + PIN reset without old PIN) updates immediately.
     * - If it matches the orchestrator (or not connected yet): shows wake feedback & starts BLE scan.
     * - If it's another Hanshow tag (while orchestrator is connected): selects it directly in Compose!
     */
    fun onNfcTagTapped(eslId: String?, uidHex: String) {
        val ownId = info.value?.ownEslIdFormatted ?: lastAdv.value?.ownEslIdFormatted
        val isOrchestrator = (eslId != null && ownId != null && eslId.equals(ownId, ignoreCase = true))
        val linked = linkState.value == BleLinkState.CONNECTED

        when {
            isOrchestrator && linked -> {
                _toast.value = "NFC Tap: 60s Presence Active — PIN shown on tag screen & reset unlocked"
                viewModelScope.launch {
                    delay(400)
                    runCatching { ble.refreshInfo() }
                }
            }
            isOrchestrator || (!linked && eslId != null) -> {
                _toast.value = "NFC Tap: Waking ${eslId ?: uidHex} — scanning BLE..."
                startScan()
            }
            eslId != null -> {
                addManualTag(eslId)
                _toast.value = "NFC Tap: Selected target $eslId in Compose"
            }
            else -> {
                if (linked) {
                    _toast.value = "NFC Tap detected — checking TagAP NFC window..."
                    viewModelScope.launch {
                        delay(400)
                        runCatching { ble.refreshInfo() }
                    }
                } else {
                    _toast.value = "NFC Tap detected (UID $uidHex) — scanning BLE..."
                    startScan()
                }
            }
        }
    }

    fun startScan() = ble.startScan()
    fun stopScan() = ble.stopScan()

    fun connect(address: String) {
        viewModelScope.launch {
            _busy.value = BusyOverlay("Connecting", "Connecting to $address...")
            try {
                val ok = ble.connect(address)
                if (ok) {
                    val inf = ble.info.value
                    if (inf != null && inf.pinEnabled && !inf.sessionUnlocked) {
                        _pinError.value = null
                        _showPinPrompt.value = true
                        _toast.value = "TagAP is PIN-locked — enter 6-digit PIN or tap NFC"
                    } else {
                        var synced = 0
                        runCatching {
                            val remote = ble.fetchDiscoveredTags()
                            synced = remote.size
                            if (remote.isNotEmpty()) {
                                _tags.value = store.merge(_tags.value, remote)
                                if (_selectedTag.value == null) _selectedTag.value = _tags.value.firstOrNull()
                            }
                        }
                        runCatching {
                            ble.fetchLastJobStatus()?.let { if (it.jobType != 0) _lastJob.value = it }
                        }
                        _toast.value = if (synced > 0) {
                            "Connected • synced $synced tags from TagAP cache"
                        } else {
                            "Connected to TagAP"
                        }
                    }
                } else {
                    _toast.value = "Connection failed (retry?)"
                }
            } catch (e: Exception) {
                _toast.value = "Connect error: ${e.message}"
            } finally {
                _busy.value = null
            }
        }
    }

    fun submitUnlockPin(pin: String) {
        val clean = pin.trim()
        if (clean.length != 6 || !clean.all { it in '0'..'9' }) {
            _pinError.value = "Enter exactly 6 digits"
            return
        }
        viewModelScope.launch {
            val res = runCatching { ble.unlock(clean) }
            res.fold(
                onSuccess = { err ->
                    when (err) {
                        TagApErr.OK -> {
                            info.value?.ownEslIdFormatted?.let { pinStore.save(it, clean) }
                            _pinError.value = null
                            _showPinPrompt.value = false
                            var synced = 0
                            runCatching {
                                val remote = ble.fetchDiscoveredTags()
                                synced = remote.size
                                if (remote.isNotEmpty()) {
                                    _tags.value = store.merge(_tags.value, remote)
                                    if (_selectedTag.value == null) _selectedTag.value = _tags.value.firstOrNull()
                                }
                            }
                            _toast.value = if (synced > 0) "Unlocked & saved PIN • synced $synced tags" else "Unlocked & saved PIN"
                        }
                        TagApErr.AUTH_FAILED -> _pinError.value = "Wrong PIN (tap NFC to reveal or reset)"
                        TagApErr.AUTH_LOCKOUT -> _pinError.value = "Too many attempts — wait 30s or tap NFC"
                        else -> _pinError.value = "Unlock failed: ${err.label}"
                    }
                },
                onFailure = { _pinError.value = "Unlock error: ${it.message}" }
            )
        }
    }

    fun setOrDisablePin(enable: Boolean, newPin: String = "000000") {
        val clean = newPin.trim()
        if (enable && (clean.length != 6 || !clean.all { it in '0'..'9' })) {
            _toast.value = "PIN must be exactly 6 digits"
            return
        }
        viewModelScope.launch {
            val res = runCatching { ble.setPin(enable, clean) }
            res.fold(
                onSuccess = { err ->
                    if (err == TagApErr.OK) {
                        val id = info.value?.ownEslIdFormatted
                        if (id != null) {
                            if (enable) pinStore.save(id, clean) else pinStore.clear(id)
                        }
                        _pinError.value = null
                        _showPinPrompt.value = false
                        _toast.value = if (enable) "PIN updated & saved for $id" else "PIN lock disabled on TagAP"
                    } else if (err == TagApErr.AUTH_REQUIRED) {
                        _toast.value = "Unlock first or tap phone NFC to TagAP to reset PIN"
                    } else {
                        _toast.value = "PIN update failed: ${err.label}"
                    }
                },
                onFailure = { _toast.value = "PIN error: ${it.message}" }
            )
        }
    }

    fun revealPinOnTagScreen() {
        viewModelScope.launch {
            val res = runCatching { ble.revealPinOnEpd() }
            _toast.value = res.fold(
                onSuccess = {
                    if (it == TagApErr.OK) "Showing 6-digit PIN on TagAP screen for 60s"
                    else "Reveal PIN failed: ${it.label}"
                },
                onFailure = { "Error: ${it.message}" }
            )
        }
    }

    fun refreshOrchestratorInfo() {
        viewModelScope.launch {
            runCatching { ble.refreshInfo() }
        }
    }

    fun disconnect() = ble.disconnect()

    fun forceEpdRefresh(fullBwr: Boolean) {
        viewModelScope.launch {
            val res = runCatching { ble.forceEpdRefresh(fullBwr) }
            _toast.value = res.fold(
                onSuccess = { if (it == TagApErr.OK) "EPD refresh triggered" else "EPD err: ${it.label}" },
                onFailure = { "Error: ${it.message}" }
            )
        }
    }

    fun enterDeepSleep() {
        viewModelScope.launch {
            val res = runCatching { ble.enterDeepSleep(0) }
            _toast.value = res.fold(
                onSuccess = {
                    if (it == TagApErr.OK) "TagAP entering deep sleep — tap phone NFC to wake"
                    else "Sleep err: ${it.label}"
                },
                onFailure = { "Error: ${it.message}" }
            )
        }
    }

    fun setAutoSleepMinutes(minutes: Int) {
        viewModelScope.launch {
            val res = runCatching { ble.setAutoSleepMinutes(minutes) }
            _toast.value = res.fold(
                onSuccess = {
                    if (it == TagApErr.OK) {
                        if (minutes == 0) "Auto-sleep disabled (always-on BLE)"
                        else "Auto-sleep set to $minutes min (saved on TagAP)"
                    } else "Config err: ${it.label}"
                },
                onFailure = { "Error: ${it.message}" }
            )
        }
    }

    fun syncTagsFromOrchestrator() {
        viewModelScope.launch {
            runCatching {
                val remote = ble.fetchDiscoveredTags()
                if (remote.isNotEmpty()) {
                    _tags.value = store.merge(_tags.value, remote)
                    if (_selectedTag.value == null) _selectedTag.value = _tags.value.firstOrNull()
                }
                _toast.value = "Synced ${remote.size} cached tags from TagAP"
            }.onFailure {
                _toast.value = "Sync failed: ${it.message}"
            }
        }
    }

    fun startSniff(durationS: Int, clearCache: Boolean = false) {
        viewModelScope.launch {
            runCatching {
                val found = ble.runSniff(durationS, clearCache) { msg ->
                    _busy.value = BusyOverlay("Discovering Tags", msg)
                }
                _tags.value = store.merge(_tags.value, found)
                if (_selectedTag.value == null) _selectedTag.value = _tags.value.firstOrNull()
                _toast.value = "Discovery complete: ${found.size} tags reported"
            }.onFailure {
                handleCommandError("Sniff failed", it)
            }
            _busy.value = null
        }
    }

    fun selectTag(tag: DiscoveredTag) {
        _selectedTag.value = tag
    }

    fun selectTagForCompose(tag: DiscoveredTag) {
        _selectedTag.value = tag
        _tab.value = AppTab.COMPOSER
    }

    /**
     * Add or update a target tag manually by ESL-ID (no sniffing required!).
     * Leaving netmask blank uses 255 (Stage 2 wildcard bitmap -> matches any netmask
     * in the wakeUpId group; Stage 3 still filters strictly by exact ESL-ID).
     */
    fun addManualTag(
        rawEslId: String,
        nickname: String = "",
        netmaskText: String = "",
        wkupHex: String = "50450466",
        channel: Int = 158,
    ): String? {
        val idClean = rawEslId.trim().replace("-", "").replace(":", "").replace(" ", "").uppercase()
        if (idClean.length != 8 || !idClean.all { it in "0123456789ABCDEF" }) {
            return "ESL-ID must be 8 hex chars (e.g. 45-5E-92-2D)"
        }
        val wkClean = wkupHex.trim().replace("-", "").replace(" ", "").lowercase().ifBlank { "50450466" }
        if (wkClean.length != 8 || !wkClean.all { it in "0123456789abcdef" }) {
            return "WakeUp ID must be 8 hex chars (default 50450466)"
        }
        val nm = if (netmaskText.isBlank()) {
            255
        } else {
            val v = netmaskText.trim().toIntOrNull()
            if (v == null || (v !in 0..159 && v != 255)) return "Netmask must be blank (Auto) or 0..159"
            v
        }
        val ch = channel.coerceIn(0, 255)
        val formattedId = idClean.chunked(2).joinToString("-")
        val existing = _tags.value.firstOrNull { it.eslId.equals(formattedId, ignoreCase = true) }
        val rec = DiscoveredTag(
            eslId = formattedId,
            wkupHex = wkClean,
            setCh = ch,
            grpCh = ch,
            dataCh = ch,
            netmask = if (netmaskText.isBlank() && existing != null && existing.netmask in 0..159) existing.netmask else nm,
            rssi = existing?.rssi ?: 0,
            nickname = nickname.trim().ifBlank { existing?.nickname ?: "" },
        )
        _tags.value = store.merge(_tags.value, listOf(rec))
        _selectedTag.value = _tags.value.firstOrNull { it.eslId == formattedId } ?: rec
        _toast.value = "Target set: $formattedId"
        return null
    }

    fun blinkTagLed(tag: DiscoveredTag) {
        viewModelScope.launch {
            runCatching {
                val st = ble.runRfJob(JobType.LED_BLINK, tag, aux = 30) { msg, p ->
                    _busy.value = BusyOverlay("Blink LED (${tag.eslId})", msg, p)
                }
                _lastJob.value = st
                _toast.value = "LED ${tag.eslId}: ${st.err.label} (ACK ${st.ackHex}, ${st.rssi} dBm)"
            }.onFailure {
                handleCommandError("LED failed", it)
            }
            _busy.value = null
        }
    }

    fun switchTagPage(tag: DiscoveredTag, pageId: Int) {
        viewModelScope.launch {
            runCatching {
                val st = ble.runRfJob(JobType.PAGE_SWITCH, tag, pageId = pageId, aux = 30) { msg, p ->
                    _busy.value = BusyOverlay("Switch Page $pageId (${tag.eslId})", msg, p)
                }
                _lastJob.value = st
                _toast.value = "Page $pageId: ${st.err.label} (ACK ${st.ackHex})"
            }.onFailure {
                handleCommandError("Page switch failed", it)
            }
            _busy.value = null
        }
    }

    fun importTagsFromUri(uri: Uri) {
        viewModelScope.launch(Dispatchers.IO) {
            runCatching {
                val text = getApplication<Application>().contentResolver.openInputStream(uri)
                    ?.bufferedReader()?.use { it.readText() } ?: error("Cannot read file")
                val merged = store.importJson(_tags.value, text)
                _tags.value = merged
                if (_selectedTag.value == null) _selectedTag.value = merged.firstOrNull()
                _toast.value = "Imported ${merged.size} tags"
            }.onFailure {
                _toast.value = "Import failed: ${it.message}"
            }
        }
    }

    fun exportTagsToUri(uri: Uri) {
        viewModelScope.launch(Dispatchers.IO) {
            runCatching {
                val json = store.exportJson(_tags.value)
                getApplication<Application>().contentResolver.openOutputStream(uri)
                    ?.bufferedWriter()?.use { it.write(json) } ?: error("Cannot write file")
                _toast.value = "Exported ${_tags.value.size} tags"
            }.onFailure {
                _toast.value = "Export failed: ${it.message}"
            }
        }
    }

    // ---- Composer ----
    fun setComposeMode(m: ComposeMode) { _composeMode.value = m; rebuildPreview() }
    fun setTargetPage(p: Int) { _targetPage.value = p.coerceIn(0, 7); rebuildPreview() }
    fun setLabelTitle(s: String) { _labelTitle.value = s; rebuildPreview() }
    fun setLabelSubtitle(s: String) { _labelSubtitle.value = s; rebuildPreview() }
    fun setQrTitle(s: String) { _qrTitle.value = s; rebuildPreview() }
    fun setQrContent(s: String) { _qrContent.value = s; rebuildPreview() }
    fun setDitherMode(d: DitherMode) { _ditherMode.value = d; rebuildPreview() }
    fun setRedBias(b: Float) { _redBias.value = b; rebuildPreview() }

    fun loadImageFromUri(uri: Uri) {
        viewModelScope.launch(Dispatchers.IO) {
            runCatching {
                val bmp = getApplication<Application>().contentResolver.openInputStream(uri)
                    ?.use { BitmapFactory.decodeStream(it) } ?: error("Unsupported image")
                _sourceBitmap.value = bmp
                _composeMode.value = ComposeMode.IMAGE
                rebuildPreview()
            }.onFailure {
                _toast.value = "Image load failed: ${it.message}"
            }
        }
    }

    private fun rebuildPreview() {
        viewModelScope.launch {
            val res = withContext(Dispatchers.Default) {
                val pg = _targetPage.value
                when (_composeMode.value) {
                    ComposeMode.LABEL -> BwrConverter.renderLabel(_labelTitle.value, _labelSubtitle.value, pg)
                    ComposeMode.QR -> BwrConverter.renderQr(_qrContent.value, _qrTitle.value, pg)
                    ComposeMode.IMAGE -> {
                        val bmp = _sourceBitmap.value
                        if (bmp != null) {
                            BwrConverter.fromBitmap(bmp, _ditherMode.value, _redBias.value, pg)
                        } else {
                            BwrConverter.renderLabel("PICK PHOTO", "200x200 BWR", pg)
                        }
                    }
                }
            }
            _preview.value = res
        }
    }

    fun sendComposedToSelectedTag() {
        val tag = _selectedTag.value ?: run {
            _toast.value = "Select a target tag first"
            return
        }
        val img = _preview.value ?: return
        viewModelScope.launch {
            runCatching {
                val st = ble.runRfJob(
                    jobType = JobType.OSD_IMAGE,
                    tag = tag,
                    osdPayload = img.osdStream,
                    pageId = _targetPage.value,
                ) { msg, p ->
                    _busy.value = BusyOverlay("Sending to ${tag.eslId}", msg, p)
                }
                _lastJob.value = st
                _toast.value = "${tag.eslId}: ${st.err.label} (ACK ${st.ackHex}, ${st.rssi} dBm)"
            }.onFailure {
                handleCommandError("Send failed", it)
            }
            _busy.value = null
        }
    }

    // ---- Maintenance / Self-OTA ----
    fun loadOtaBinaryFromUri(uri: Uri) {
        viewModelScope.launch(Dispatchers.IO) {
            runCatching {
                val bytes = getApplication<Application>().contentResolver.openInputStream(uri)
                    ?.use { it.readBytes() } ?: error("Cannot read file")
                val validated = TagApCodec.validateAppImage(bytes).getOrThrow()
                _otaFileName.value = uri.lastPathSegment ?: "firmware.bin"
                _otaImage.value = validated
                _otaError.value = null
            }.onFailure {
                _otaImage.value = null
                _otaError.value = it.message ?: "Invalid firmware image"
            }
        }
    }

    fun openRfOtaPage() { _showRfOtaPage.value = true }
    fun closeRfOtaPage() { _showRfOtaPage.value = false }

    fun loadRfOtaBinaryFromUri(uri: Uri) {
        viewModelScope.launch(Dispatchers.IO) {
            runCatching {
                val bytes = getApplication<Application>().contentResolver.openInputStream(uri)
                    ?.use { it.readBytes() } ?: error("Cannot read file")
                val isRawKnlt = bytes.size >= 12 &&
                    bytes[8] == 'K'.code.toByte() &&
                    bytes[9] == 'N'.code.toByte() &&
                    bytes[10] == 'L'.code.toByte() &&
                    bytes[11] == 'T'.code.toByte()
                val manifest = if (isRawKnlt) {
                    OtaManifestBuilder.wrap(bytes)
                } else {
                    bytes
                }
                require(manifest.size in 40..OtaManifestBuilder.MAX_MANIFEST_BYTES) {
                    "Unexpected manifest size: ${manifest.size} B"
                }
                _rfOtaFileName.value = uri.lastPathSegment ?: "tag_ap_app.bin"
                _rfOtaManifest.value = manifest
                _rfOtaError.value = null
            }.onFailure {
                _rfOtaManifest.value = null
                _rfOtaError.value = it.message ?: "Invalid RF-OTA image"
            }
        }
    }

    fun startRfOtaToTargetTag() {
        val tag = _selectedTag.value ?: run {
            _toast.value = "Select a target stock tag first"
            return
        }
        val manifest = _rfOtaManifest.value ?: run {
            _toast.value = "Select a firmware .bin file first"
            return
        }
        viewModelScope.launch {
            runCatching {
                val st = ble.runRfJob(
                    jobType = JobType.RF_OTA,
                    tag = tag,
                    osdPayload = manifest,
                    pageId = 0,
                    aux = 0,
                ) { msg, p ->
                    _busy.value = BusyOverlay("Experimental RF-OTA (${tag.eslId})", msg, p)
                }
                _lastJob.value = st
                _toast.value = "RF-OTA ${tag.eslId}: ${st.err.label} (ACK ${st.ackHex})"
            }.onFailure {
                handleCommandError("RF-OTA failed", it)
            }
            _busy.value = null
        }
    }

    fun startSelfOta() {
        val img = _otaImage.value ?: return
        viewModelScope.launch {
            runCatching {
                val newInfo = ble.runSelfOta(img) { msg, p ->
                    _busy.value = BusyOverlay("Orchestrator Self-OTA", msg, p)
                }
                _toast.value = "Self-OTA OK! Running ${newInfo?.fwVersion ?: "new firmware"}"
            }.onFailure {
                handleCommandError("Self-OTA failed", it)
            }
            _busy.value = null
        }
    }
}
