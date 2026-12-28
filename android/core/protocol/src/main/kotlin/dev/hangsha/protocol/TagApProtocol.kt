package dev.hangsha.protocol

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID

/**
 * TagAP BLE GATT Binary Protocol v1 codec.
 * Matches docs/tag_ap_design.md §4 and firmware/tag_ap/src/tag_ap_proto.h byte-for-byte.
 */
object TagApUuids {
    val SERVICE: UUID = UUID.fromString("48530001-3530-524e-4150-68616e677368")
    val CONTROL: UUID = UUID.fromString("48530002-3530-524e-4150-68616e677368")
    val BULK: UUID    = UUID.fromString("48530003-3530-524e-4150-68616e677368")
    val STATUS: UUID  = UUID.fromString("48530004-3530-524e-4150-68616e677368")
    val CCCD: UUID    = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    const val MFG_COMPANY_ID = 0xFFFF
}

enum class TagApState(val code: Int, val label: String) {
    IDLE(0, "Idle"),
    SNIFFING(1, "Sniffing ch 2"),
    RF_TX(2, "Transmitting RF"),
    DONE_OK(3, "Job OK"),
    DONE_ERR(4, "Job Error"),
    OTA_READY(5, "OTA Ready"),
    UNKNOWN(-1, "Unknown");

    companion object {
        fun fromCode(c: Int) = entries.firstOrNull { it.code == c } ?: UNKNOWN
    }
}

enum class TagApErr(val code: Int, val label: String) {
    OK(0, "OK"),
    BAD_CMD(1, "Bad Command"),
    BAD_STATE(2, "Bad State"),
    BAD_PARAM(3, "Bad Parameter"),
    CRC_MISMATCH(4, "CRC Mismatch"),
    FLASH_ERR(5, "Flash Error"),
    LOW_BATT(6, "Low Battery"),
    RF_NO_ACK(7, "No RF ACK"),
    RF_INCOMPLETE(8, "Incomplete ACK"),
    BAD_IMAGE_HDR(9, "Bad Image Header"),
    BUSY(10, "Busy"),
    AUTH_REQUIRED(11, "PIN Required"),
    AUTH_FAILED(12, "Wrong PIN"),
    AUTH_LOCKOUT(13, "PIN Cooldown"),
    UNKNOWN(-1, "Unknown Error");

    companion object {
        fun fromCode(c: Int) = entries.firstOrNull { it.code == c } ?: UNKNOWN
    }
}

enum class JobType(val code: Int) {
    OSD_IMAGE(1),
    LED_BLINK(2),
    PAGE_SWITCH(3),
    RF_OTA(4),
}

object CmdId {
    const val GET_INFO = 0x01
    const val START_SNIFF = 0x02
    const val GET_TAGS = 0x03
    const val JOB_BEGIN = 0x04
    const val JOB_START = 0x05
    const val GET_JOB_STATUS = 0x06
    const val EPD_REFRESH = 0x07
    const val ENTER_SLEEP = 0x08
    const val SET_CONFIG = 0x09
    const val UNLOCK = 0x0A
    const val SET_PIN = 0x0B
    const val REVEAL_PIN = 0x0C
    const val SELF_OTA_BEGIN = 0x10
    const val SELF_OTA_COMMIT = 0x11
}

object EvtId {
    const val ACK = 0x80
    const val INFO = 0x81
    const val READY = 0x82
    const val BULK_ACK = 0x83
    const val JOB_ACCEPTED = 0x84
    const val JOB_STATUS = 0x85
    const val TAG_PAGE = 0x86
}

data class AdvMfgStatus(
    val protoVer: Int,
    val state: TagApState,
    val jobSeq: Int,
    val lastErr: TagApErr,
    val lastAck0: Int,
    val lastAck1: Int,
    val lastRssi: Int,
    val battMv: Int,
    val tagCount: Int,
    val ownEslId: ByteArray,
) {
    val ownEslIdFormatted: String get() = formatEslId(ownEslId)
    val ackHex: String get() = "%02X %02X".format(lastAck0, lastAck1)
}

data class TagApInfo(
    val fwMajor: Int,
    val fwMinor: Int,
    val fwPatch: Int,
    val ownEslId: ByteArray,
    val battMv: Int,
    val stagingMaxBytes: Long,
    val tagCount: Int,
    val partialCount: Int,
    val capsMask: Int,
    val epdTempC: Int,
    val protoVer: Int,
    val autoSleepMin: Int = 0,
    val authFlags: Int = 0x02,
    val nfcWindowRemS: Int = 0,
    val authNonce: Long = 0L,
) {
    val fwVersion: String get() = "v$fwMajor.$fwMinor.$fwPatch"
    val ownEslIdFormatted: String get() = formatEslId(ownEslId)
    val pinEnabled: Boolean get() = (authFlags and 0x01) != 0
    val sessionUnlocked: Boolean get() = (authFlags and 0x02) != 0 || !pinEnabled
    val nfcPresent: Boolean get() = (authFlags and 0x04) != 0
}

data class DiscoveredTag(
    val eslId: String,      // "45-5E-92-2D"
    val wkupHex: String,    // "50450466"
    val setCh: Int,
    val grpCh: Int,
    val dataCh: Int,
    val netmask: Int,
    val rssi: Int,
    val flags: Int = 0,
    val ageS: Int = 0,
    val nickname: String = "",
)

data class JobStatus(
    val jobSeq: Int,
    val jobType: Int,
    val stageReached: Int,
    val err: TagApErr,
    val ack0: Int,
    val ack1: Int,
    val rssi: Int,
    val queryRoundsUsed: Int,
    val chunksTotal: Int,
    val chunksRetried: Int,
    val elapsedMs: Long,
) {
    val ackHex: String get() = "%02X %02X".format(ack0, ack1)
}

sealed class TagApEvent {
    data class Ack(val reqSeq: Int, val err: TagApErr) : TagApEvent()
    data class Info(val reqSeq: Int, val err: TagApErr, val info: TagApInfo?) : TagApEvent()
    data class Ready(val reqSeq: Int, val err: TagApErr, val chunkSize: Int, val windowSize: Int) : TagApEvent()
    data class BulkAck(val err: TagApErr, val nextBlock: Int, val bytesWritten: Long) : TagApEvent()
    data class JobAccepted(val reqSeq: Int, val err: TagApErr, val jobSeq: Int, val estSeconds: Int) : TagApEvent()
    data class Status(val reqSeq: Int, val err: TagApErr, val status: JobStatus?) : TagApEvent()
    data class TagPage(val reqSeq: Int, val err: TagApErr, val total: Int, val startIdx: Int, val tags: List<DiscoveredTag>) : TagApEvent()
    data class Unknown(val raw: ByteArray) : TagApEvent()
}

data class ValidatedAppImage(
    val bytes: ByteArray,
    val ramcodeCopySize: Int,
    val crc16Xmodem: Int,
)

fun formatEslId(bytes: ByteArray): String {
    require(bytes.size == 4)
    return "%02X-%02X-%02X-%02X".format(
        bytes[0].toInt() and 0xFF,
        bytes[1].toInt() and 0xFF,
        bytes[2].toInt() and 0xFF,
        bytes[3].toInt() and 0xFF
    )
}

fun parseHexId(hex: String, expectedBytes: Int = 4): ByteArray {
    val clean = hex.replace("-", "").replace(":", "").replace(" ", "").trim()
    require(clean.length == expectedBytes * 2) { "Expected $expectedBytes hex bytes, got '$hex'" }
    return ByteArray(expectedBytes) { i ->
        clean.substring(i * 2, i * 2 + 2).toInt(16).toByte()
    }
}

object TagApCodec {
    const val FLASH_APP_DST = 0x0000D000
    const val FLASH_APP_MAX_SIZE = 0x00030000

    fun parseAdvMfgData(data: ByteArray): AdvMfgStatus? {
        if (data.size < 14) return null
        val bb = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN)
        val ver = bb.get().toInt() and 0xFF
        val st = TagApState.fromCode(bb.get().toInt() and 0xFF)
        val seq = bb.get().toInt() and 0xFF
        val err = TagApErr.fromCode(bb.get().toInt() and 0xFF)
        val ack0 = bb.get().toInt() and 0xFF
        val ack1 = bb.get().toInt() and 0xFF
        val rssi = bb.get().toInt() // signed i8
        val batt = bb.short.toInt() and 0xFFFF
        val tags = bb.get().toInt() and 0xFF
        val id = ByteArray(4)
        bb.get(id)
        return AdvMfgStatus(ver, st, seq, err, ack0, ack1, rssi, batt, tags, id)
    }

    fun encodeGetInfo(reqSeq: Int): ByteArray =
        byteArrayOf(CmdId.GET_INFO.toByte(), reqSeq.toByte())

    fun encodeStartSniff(reqSeq: Int, durationS: Int = 30, ch: Int = 2, clearCache: Boolean = false): ByteArray {
        val bb = ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(CmdId.START_SNIFF.toByte())
        bb.put(reqSeq.toByte())
        bb.putShort(durationS.toShort())
        bb.put(ch.toByte())
        bb.put(if (clearCache) 1 else 0)
        return bb.array()
    }

    fun encodeGetTags(reqSeq: Int, startIdx: Int = 0, maxCount: Int = 64): ByteArray =
        byteArrayOf(CmdId.GET_TAGS.toByte(), reqSeq.toByte(), startIdx.toByte(), maxCount.toByte())

    fun encodeJobBegin(
        reqSeq: Int,
        jobType: JobType,
        tag: DiscoveredTag,
        sid: Int = 1,
        pageId: Int = 0,
        aux: Int = 0,
        payloadLen: Int = 0,
        payloadCrc16: Int = 0,
    ): ByteArray {
        val wkup = parseHexId(tag.wkupHex, 4)
        val eslid = parseHexId(tag.eslId, 4)
        val bb = ByteBuffer.allocate(2 + 23).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(CmdId.JOB_BEGIN.toByte())
        bb.put(reqSeq.toByte())
        bb.put(jobType.code.toByte())
        bb.put(wkup)
        bb.put(eslid)
        bb.put(tag.setCh.toByte())
        bb.put(tag.grpCh.toByte())
        bb.put(tag.dataCh.toByte())
        bb.put(tag.netmask.toByte())
        bb.put(sid.toByte())
        bb.put(pageId.toByte())
        bb.putShort(aux.toShort())
        bb.putInt(payloadLen)
        bb.putShort(payloadCrc16.toShort())
        return bb.array()
    }

    fun encodeJobStart(
        reqSeq: Int,
        jobSeq: Int,
        burstSlots: Int = 1800,
        dataRepeats: Int = 1,
        queryRounds: Int = 4,
    ): ByteArray {
        val bb = ByteBuffer.allocate(7).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(CmdId.JOB_START.toByte())
        bb.put(reqSeq.toByte())
        bb.put(jobSeq.toByte())
        bb.putShort(burstSlots.toShort())
        bb.put(dataRepeats.toByte())
        bb.put(queryRounds.toByte())
        return bb.array()
    }

    fun encodeGetJobStatus(reqSeq: Int): ByteArray =
        byteArrayOf(CmdId.GET_JOB_STATUS.toByte(), reqSeq.toByte())

    fun encodeEpdRefresh(reqSeq: Int, fullBwr: Boolean): ByteArray =
        byteArrayOf(CmdId.EPD_REFRESH.toByte(), reqSeq.toByte(), if (fullBwr) 1 else 0)

    fun encodeEnterSleep(reqSeq: Int, autoWakeS: Int = 0): ByteArray {
        val bb = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(CmdId.ENTER_SLEEP.toByte())
        bb.put(reqSeq.toByte())
        bb.putShort(autoWakeS.toShort())
        return bb.array()
    }

    fun encodeSetConfig(reqSeq: Int, autoSleepMin: Int): ByteArray {
        val bb = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(CmdId.SET_CONFIG.toByte())
        bb.put(reqSeq.toByte())
        bb.putShort(autoSleepMin.coerceIn(0, 1440).toShort())
        return bb.array()
    }

    fun computeUnlockToken(nonce: Long, pin: String): Long {
        val p6 = pin.trim().padStart(6, '0').take(6).toByteArray(Charsets.US_ASCII)
        val n4 = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(nonce.toInt()).array()
        val loBuf = ByteArray(12)
        System.arraycopy(n4, 0, loBuf, 0, 4)
        System.arraycopy(p6, 0, loBuf, 4, 6)
        loBuf[10] = 'T'.code.toByte()
        loBuf[11] = '1'.code.toByte()

        val hiBuf = ByteArray(12)
        System.arraycopy(p6, 0, hiBuf, 0, 6)
        System.arraycopy(n4, 0, hiBuf, 6, 4)
        hiBuf[10] = 'A'.code.toByte()
        hiBuf[11] = '2'.code.toByte()

        val lo = Crc16.xmodem(loBuf).toLong() and 0xFFFFL
        val hi = Crc16.xmodem(hiBuf).toLong() and 0xFFFFL
        return (hi shl 16) or lo
    }

    fun encodeUnlock(reqSeq: Int, nonce: Long, pin: String): ByteArray {
        val tok = computeUnlockToken(nonce, pin)
        val bb = ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(CmdId.UNLOCK.toByte())
        bb.put(reqSeq.toByte())
        bb.putInt(tok.toInt())
        return bb.array()
    }

    fun encodeSetPin(reqSeq: Int, enable: Boolean, pin: String = "000000"): ByteArray {
        if (!enable) {
            return byteArrayOf(CmdId.SET_PIN.toByte(), reqSeq.toByte(), 0)
        }
        val clean = pin.trim()
        require(clean.length == 6 && clean.all { it in '0'..'9' }) { "PIN must be 6 digits" }
        val out = ByteArray(9)
        out[0] = CmdId.SET_PIN.toByte()
        out[1] = reqSeq.toByte()
        out[2] = 1
        System.arraycopy(clean.toByteArray(Charsets.US_ASCII), 0, out, 3, 6)
        return out
    }

    fun encodeRevealPin(reqSeq: Int): ByteArray =
        byteArrayOf(CmdId.REVEAL_PIN.toByte(), reqSeq.toByte())

    fun encodeSelfOtaBegin(reqSeq: Int, size: Int, crc16: Int, dst: Int = FLASH_APP_DST): ByteArray {
        val bb = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(CmdId.SELF_OTA_BEGIN.toByte())
        bb.put(reqSeq.toByte())
        bb.putInt(size)
        bb.putShort(crc16.toShort())
        bb.putInt(dst)
        return bb.array()
    }

    fun encodeSelfOtaCommit(reqSeq: Int, crc16: Int): ByteArray {
        val bb = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(CmdId.SELF_OTA_COMMIT.toByte())
        bb.put(reqSeq.toByte())
        bb.putShort(crc16.toShort())
        return bb.array()
    }

    fun encodeBulkBlock(blockIdx: Int, payload: ByteArray, offset: Int, len: Int): ByteArray {
        val out = ByteArray(2 + len)
        out[0] = (blockIdx and 0xFF).toByte()
        out[1] = ((blockIdx ushr 8) and 0xFF).toByte()
        System.arraycopy(payload, offset, out, 2, len)
        return out
    }

    fun parseEvent(data: ByteArray): TagApEvent {
        if (data.size < 3) return TagApEvent.Unknown(data)
        val bb = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN)
        val evt = bb.get().toInt() and 0xFF
        val reqSeq = bb.get().toInt() and 0xFF
        val err = TagApErr.fromCode(bb.get().toInt() and 0xFF)

        return when (evt) {
            EvtId.ACK -> TagApEvent.Ack(reqSeq, err)
            EvtId.INFO -> {
                if (data.size < 22 || err != TagApErr.OK) {
                    TagApEvent.Info(reqSeq, err, null)
                } else {
                    val maj = bb.get().toInt() and 0xFF
                    val min = bb.get().toInt() and 0xFF
                    val pat = bb.get().toInt() and 0xFF
                    val id = ByteArray(4).also { bb.get(it) }
                    val batt = bb.short.toInt() and 0xFFFF
                    val smax = bb.int.toLong() and 0xFFFFFFFFL
                    val tcnt = bb.get().toInt() and 0xFF
                    val pcnt = bb.get().toInt() and 0xFF
                    val caps = bb.short.toInt() and 0xFFFF
                    val temp = bb.get().toInt()
                    val pver = bb.get().toInt() and 0xFF
                    val autoSleep = if (bb.remaining() >= 2) bb.short.toInt() and 0xFFFF else 0
                    val authFlags = if (bb.remaining() >= 6) bb.get().toInt() and 0xFF else 0x02
                    val nfcRem = if (bb.remaining() >= 5) bb.get().toInt() and 0xFF else 0
                    val nonce = if (bb.remaining() >= 4) bb.int.toLong() and 0xFFFFFFFFL else 0L
                    TagApEvent.Info(
                        reqSeq, err,
                        TagApInfo(maj, min, pat, id, batt, smax, tcnt, pcnt, caps, temp, pver, autoSleep, authFlags, nfcRem, nonce)
                    )
                }
            }
            EvtId.READY -> {
                val csz = if (data.size >= 6) bb.short.toInt() and 0xFFFF else 0
                val win = if (data.size >= 6) bb.get().toInt() and 0xFF else 0
                TagApEvent.Ready(reqSeq, err, csz, win)
            }
            EvtId.BULK_ACK -> {
                val nblk = if (data.size >= 9) bb.short.toInt() and 0xFFFF else 0
                val written = if (data.size >= 9) bb.int.toLong() and 0xFFFFFFFFL else 0L
                TagApEvent.BulkAck(err, nblk, written)
            }
            EvtId.JOB_ACCEPTED -> {
                val jseq = if (data.size >= 6) bb.get().toInt() and 0xFF else 0
                val est = if (data.size >= 6) bb.short.toInt() and 0xFFFF else 0
                TagApEvent.JobAccepted(reqSeq, err, jseq, est)
            }
            EvtId.JOB_STATUS -> {
                if (data.size < 19) {
                    TagApEvent.Status(reqSeq, err, null)
                } else {
                    val jseq = bb.get().toInt() and 0xFF
                    val jtype = bb.get().toInt() and 0xFF
                    val stage = bb.get().toInt() and 0xFF
                    val jerr = TagApErr.fromCode(bb.get().toInt() and 0xFF)
                    val ack0 = bb.get().toInt() and 0xFF
                    val ack1 = bb.get().toInt() and 0xFF
                    val rssi = bb.get().toInt()
                    val qrounds = bb.get().toInt() and 0xFF
                    val ctot = bb.short.toInt() and 0xFFFF
                    val cret = bb.short.toInt() and 0xFFFF
                    val elap = bb.int.toLong() and 0xFFFFFFFFL
                    TagApEvent.Status(reqSeq, err, JobStatus(jseq, jtype, stage, jerr, ack0, ack1, rssi, qrounds, ctot, cret, elap))
                }
            }
            EvtId.TAG_PAGE -> {
                if (data.size < 6) {
                    TagApEvent.TagPage(reqSeq, err, 0, 0, emptyList())
                } else {
                    val total = bb.get().toInt() and 0xFF
                    val startIdx = bb.get().toInt() and 0xFF
                    val cnt = bb.get().toInt() and 0xFF
                    val list = mutableListOf<DiscoveredTag>()
                    for (i in 0 until cnt) {
                        if (bb.remaining() < 16) break
                        val id = ByteArray(4).also { bb.get(it) }
                        val wk = ByteArray(4).also { bb.get(it) }
                        val sch = bb.get().toInt() and 0xFF
                        val gch = bb.get().toInt() and 0xFF
                        val dch = bb.get().toInt() and 0xFF
                        val nm = bb.get().toInt() and 0xFF
                        val rssi = bb.get().toInt()
                        val flags = bb.get().toInt() and 0xFF
                        val age = bb.short.toInt() and 0xFFFF
                        val wkHex = wk.joinToString("") { "%02x".format(it.toInt() and 0xFF) }
                        list.add(DiscoveredTag(formatEslId(id), wkHex, sch, gch, dch, nm, rssi, flags, age))
                    }
                    TagApEvent.TagPage(reqSeq, err, total, startIdx, list)
                }
            }
            else -> TagApEvent.Unknown(data)
        }
    }

    /**
     * Validate an app-region binary (tag_ap_app.bin or stock imgB.bin) before Self-OTA.
     */
    fun validateAppImage(bytes: ByteArray): Result<ValidatedAppImage> {
        if (bytes.size < 256 || bytes.size > FLASH_APP_MAX_SIZE) {
            return Result.failure(IllegalArgumentException("Invalid image size: ${bytes.size} B (expected 256..$FLASH_APP_MAX_SIZE)"))
        }
        if (bytes[8] != 'K'.code.toByte() || bytes[9] != 'N'.code.toByte() ||
            bytes[10] != 'L'.code.toByte() || bytes[11] != 'T'.code.toByte()) {
            return Result.failure(IllegalArgumentException("Missing KNLT magic at +0x08"))
        }
        val copySize = ByteBuffer.wrap(bytes, 0x1A, 4).order(ByteOrder.LITTLE_ENDIAN).int
        if (copySize <= 0 || copySize > 0x8000) {
            return Result.failure(IllegalArgumentException("Invalid +0x1A ramcode copy size: $copySize"))
        }
        val crc = Crc16.xmodem(bytes)
        return Result.success(ValidatedAppImage(bytes, copySize, crc))
    }
}
