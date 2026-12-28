package dev.hangsha.protocol

import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.GZIPInputStream

class ProtocolTest {

    @Test
    fun crc16GoldenVectorsMatchPythonTools() {
        val vec = "123456789".toByteArray(Charsets.US_ASCII)
        assertEquals(0x31C3, Crc16.xmodem(vec))
        assertEquals(0xE5CC, Crc16.augCcitt(vec))
    }

    @Test
    fun osdStreamGzipRoundTripMatchesStock0x181f0Parser() {
        val bw = ByteArray(OsdStreamBuilder.PLANE_BYTES) { 0xFF.toByte() }
        val red = ByteArray(OsdStreamBuilder.PLANE_BYTES) { 0xFF.toByte() }
        // Draw black horizontal stripe in BW and red stripe in Red
        for (i in 0 until 250) bw[i] = 0x00
        for (i in 500 until 750) red[i] = 0x00

        val stream = OsdStreamBuilder.buildOsdImageStream(bw, red, pageId = 0, useGzip = true)
        assertTrue("GZIP OSD stream should compress well", stream.size < 400)

        var off = 0
        val bb = ByteBuffer.wrap(stream).order(ByteOrder.LITTLE_ENDIAN)
        for (planeIdx in 0..1) {
            assertEquals(0x03, stream[off].toInt() and 0xFF)
            val flen = bb.getInt(off + 1)
            assertEquals(0, stream[off + 5].toInt() and 0xFF) // pageId
            assertEquals(0xFF, stream[off + 6].toInt() and 0xFF) // keep_mask MUST be 0xFF!
            val flags = stream[off + 7].toInt() and 0xFF
            assertEquals(0x10 or planeIdx, flags)
            assertEquals(5000, bb.getInt(off + 13))
            val wantPlaneCrc = bb.getShort(off + 17).toInt() and 0xFFFF

            val comp = stream.copyOfRange(off + 19, off + 5 + flen)
            assertEquals(0x1F, comp[0].toInt() and 0xFF)
            assertEquals(0x8B, comp[1].toInt() and 0xFF)
            val decomp = GZIPInputStream(ByteArrayInputStream(comp)).readBytes()
            assertEquals(5000, decomp.size)
            assertEquals(wantPlaneCrc, Crc16.xmodem(decomp))
            off += flen + 5
        }
        // op 5 commit with keep_mask = 0xFF
        assertArrayEquals(byteArrayOf(0x05, 0x00, 0x00, 0x00, 0xFF.toByte()), stream.copyOfRange(off, off + 5))
        off += 5
        assertEquals(0x76, stream[off].toInt() and 0xFF)
        val wantStreamCrc = Crc16.xmodem(stream, 0x0000, 0, off + 1)
        val gotStreamCrc = bb.getShort(off + 1).toInt() and 0xFFFF
        assertEquals(wantStreamCrc, gotStreamCrc)
        assertEquals(stream.size, off + 3)
    }

    @Test
    fun advMfgAndControlCodecRoundTrip() {
        val mfg = ByteBuffer.allocate(14).order(ByteOrder.LITTLE_ENDIAN)
            .put(1) // proto_ver
            .put(3) // DONE_OK
            .put(7) // job_seq
            .put(0) // ERR_OK
            .put(0x40).put(0x04)
            .put((-39).toByte())
            .putShort(3120)
            .put(38)
            .put(byteArrayOf(0x45, 0x55, 0x9C.toByte(), 0x2D))
            .array()

        val parsed = TagApCodec.parseAdvMfgData(mfg)!!
        assertEquals(TagApState.DONE_OK, parsed.state)
        assertEquals(7, parsed.jobSeq)
        assertEquals("40 04", parsed.ackHex)
        assertEquals(-39, parsed.lastRssi)
        assertEquals(3120, parsed.battMv)
        assertEquals(38, parsed.tagCount)
        assertEquals("45-55-9C-2D", parsed.ownEslIdFormatted)

        val tag = DiscoveredTag("45-5E-92-2D", "50450466", 158, 158, 158, 28, -37)
        val jobBegin = TagApCodec.encodeJobBegin(1, JobType.OSD_IMAGE, tag, sid = 3, pageId = 0, payloadLen = 359, payloadCrc16 = 0x1234)
        assertEquals(25, jobBegin.size) // 2 + sizeof(tagap_job_params_t = 23)
        assertEquals(CmdId.JOB_BEGIN, jobBegin[0].toInt() and 0xFF)
    }

    @Test
    fun tagRegistryJsonRoundTripCompatibleWithRfTagsJson() {
        val sample = """
            {
              "45-5E-92-2D": {
                "wkup": "50450466",
                "set_ch": 158,
                "grp_ch": 158,
                "data_ch": 158,
                "netmask": 28,
                "rssi": -37
              }
            }
        """.trimIndent()
        val list = TagRegistryJson.parse(sample)
        assertEquals(1, list.size)
        assertEquals("45-5E-92-2D", list[0].eslId)
        assertEquals(28, list[0].netmask)
        val reencoded = TagRegistryJson.format(list)
        assertEquals(list, TagRegistryJson.parse(reencoded))
    }

    @Test
    fun validateBuiltTagApBinaryIfPresent() {
        val bin = File("../../../firmware/tag_ap/build/tag_ap_app.bin")
        if (bin.exists()) {
            val res = TagApCodec.validateAppImage(bin.readBytes())
            assertTrue("tag_ap_app.bin should pass Self-OTA validation: ${res.exceptionOrNull()}", res.isSuccess)
            val v = res.getOrThrow()
            assertTrue("ramcodeCopySize should be 256-B aligned <= 32 KiB",
                v.ramcodeCopySize in 0x1000..0x8000 && v.ramcodeCopySize % 256 == 0)
        }
        val stock = File("../../../firmware/tag_ap/build/stock_350rn_d000.bin")
        if (stock.exists()) {
            val res = TagApCodec.validateAppImage(stock.readBytes())
            assertTrue("stock_350rn_d000.bin should pass Self-OTA validation: ${res.exceptionOrNull()}", res.isSuccess)
        }
    }

    @Test
    fun pinUnlockTokenAndExtendedInfoParse() {
        val tok = TagApCodec.computeUnlockToken(0x12345678L, "482913")
        val pkt = TagApCodec.encodeUnlock(7, 0x12345678L, "482913")
        assertEquals(6, pkt.size)
        assertEquals(CmdId.UNLOCK, pkt[0].toInt() and 0xFF)
        assertEquals(7, pkt[1].toInt() and 0xFF)
        val bb = ByteBuffer.wrap(pkt, 2, 4).order(ByteOrder.LITTLE_ENDIAN)
        assertEquals(tok, bb.int.toLong() and 0xFFFFFFFFL)

        val setPkt = TagApCodec.encodeSetPin(8, true, "654321")
        assertEquals(9, setPkt.size)
        assertEquals("654321", String(setPkt, 3, 6, Charsets.US_ASCII))
        assertEquals(3, TagApCodec.encodeSetPin(9, false).size)

        val infoRaw = ByteBuffer.allocate(30).order(ByteOrder.LITTLE_ENDIAN)
            .put(EvtId.INFO.toByte()).put(1).put(0)
            .put(0).put(1).put(11)
            .put(byteArrayOf(0x45, 0x55, 0x9C.toByte(), 0x2D))
            .putShort(3300).putInt(0x3A000)
            .put(3).put(1).putShort(0x001F).put(24).put(1)
            .putShort(15)
            .put(0x05) // pinEnabled + nfcPresent, locked
            .put(42)
            .putInt(0x12345678)
            .array()
        val parsed = TagApCodec.parseEvent(infoRaw) as TagApEvent.Info
        val inf = parsed.info!!
        assertEquals("v0.1.11", inf.fwVersion)
        assertEquals(15, inf.autoSleepMin)
        assertTrue(inf.pinEnabled)
        assertFalse(inf.sessionUnlocked)
        assertTrue(inf.nfcPresent)
        assertEquals(42, inf.nfcWindowRemS)
        assertEquals(0x12345678L, inf.authNonce)
    }

    @Test
    fun otaManifestBuilderWrapsTagApBinaryCorrectly() {
        val bin = File("../../../firmware/tag_ap/build/tag_ap_app.bin")
        if (!bin.exists()) return
        val raw = bin.readBytes()
        val manifest = OtaManifestBuilder.wrap(raw)
        assertEquals(raw.size + 39, manifest.size)
        // header[19] gate MUST NOT be 0x24; N = 1 compat tag 0x56A24000
        assertNotEquals(0x24, manifest[19].toInt() and 0xFF)
        assertEquals(1, manifest[20].toInt() and 0xFF)
        val bb = ByteBuffer.wrap(manifest).order(ByteOrder.LITTLE_ENDIAN)
        assertEquals(0x56A24000, bb.getInt(21))
        assertEquals(0x0000D000, bb.getInt(25))
        assertEquals(raw.size, bb.getInt(33))
        assertEquals(Crc16.xmodem(raw), bb.getShort(37).toInt() and 0xFFFF)
        // MD5 digest over [16..end]
        val expectedMd5 = java.security.MessageDigest.getInstance("MD5")
            .digest(manifest.copyOfRange(16, manifest.size))
        assertArrayEquals(expectedMd5, manifest.copyOfRange(0, 16))
    }
}
