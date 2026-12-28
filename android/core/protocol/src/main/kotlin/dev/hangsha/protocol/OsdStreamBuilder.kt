package dev.hangsha.protocol

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.GZIPOutputStream

/**
 * Bit-exact port of tools/rf_osd_stream.py for unmodified Hanshow Nebular 350R-N stock tags.
 *
 * Plane format (200x200 BWR, stride 25 B, 5000 B per plane):
 * - BW plane:  1 = white, 0 = black
 * - Red plane: 1 = no red, 0 = red (stock driver 0x3d3b8 inverts before writing 0x26)
 * - Row order: stock SSD16xx uses 0x11=0x01 (X++, Y--), so callers must place visual row y
 *   at plane row py = 199 - y (flip_y = true) for upright un-mirrored display.
 */
object OsdStreamBuilder {
    const val EPD_WIDTH = 200
    const val EPD_HEIGHT = 200
    const val EPD_STRIDE = 25
    const val PLANE_BYTES = 5000

    fun gzipCompress(raw: ByteArray): ByteArray {
        val baos = ByteArrayOutputStream()
        GZIPOutputStream(baos).use { gz ->
            gz.write(raw)
        }
        return baos.toByteArray()
    }

    fun buildOp3Record(
        planeBytes: ByteArray,
        pageId: Int,
        planeIdx: Int,
        combinedCrc: Int,
        useGzip: Boolean = true
    ): ByteArray {
        require(planeBytes.size == PLANE_BYTES) { "plane must be $PLANE_BYTES bytes" }
        require(pageId in 0..7) { "pageId must be 0..7" }
        require(planeIdx in 0..1) { "planeIdx must be 0 or 1" }

        val planeCrc = Crc16.xmodem(planeBytes, 0x0000)
        val payload = if (useGzip) gzipCompress(planeBytes) else planeBytes
        val flags = (if (useGzip) 0x10 else 0x00) or (planeIdx and 0x0F)

        // Stock 0x180b2 returns LE32(hdr[1..4]) + 5 as stride; header is 19 bytes -> 14 + payload.size
        val fieldLen = 14 + payload.size
        val buf = ByteBuffer.allocate(19 + payload.size).order(ByteOrder.LITTLE_ENDIAN)
        buf.put(0x03.toByte())
        buf.putInt(fieldLen)
        buf.put(pageId.toByte())
        buf.put(0xFF.toByte()) // keep_mask: 0x17c84 erases pages with bit=0; 0xFF keeps all!
        buf.put(flags.toByte())
        buf.put(0x00.toByte())
        buf.put(0x00.toByte()) // xor-diff=0, hdr_flags=0
        buf.put(0x00.toByte())
        buf.putShort((if (planeIdx == 1) combinedCrc else planeCrc).toShort())
        buf.putInt(planeBytes.size) // uncompressed plane size (5000)
        buf.putShort(planeCrc.toShort()) // uncompressed plane CRC (verified by 0x18158)
        buf.put(payload)
        return buf.array()
    }

    /**
     * Build complete 0x181f0 OSD image stream:
     *   op3(BW) + op3(Red) + op5(commit, keep_mask=0xFF) + 0x76 + LE16 CRC-16/XMODEM(0..0x76 inclusive)
     */
    fun buildOsdImageStream(
        bwPlane: ByteArray,
        redPlane: ByteArray,
        pageId: Int = 0,
        useGzip: Boolean = true
    ): ByteArray {
        require(bwPlane.size == PLANE_BYTES && redPlane.size == PLANE_BYTES)
        val crcBw = Crc16.xmodem(bwPlane, 0x0000)
        val crcBoth = Crc16.xmodem(redPlane, crcBw)

        val recBw = buildOp3Record(bwPlane, pageId, planeIdx = 0, combinedCrc = crcBw, useGzip = useGzip)
        val recRed = buildOp3Record(redPlane, pageId, planeIdx = 1, combinedCrc = crcBoth, useGzip = useGzip)
        val recOp5 = byteArrayOf(0x05, 0x00, 0x00, pageId.toByte(), 0xFF.toByte())

        val bodyLen = recBw.size + recRed.size + recOp5.size + 1
        val out = ByteArray(bodyLen + 2)
        var off = 0
        System.arraycopy(recBw, 0, out, off, recBw.size); off += recBw.size
        System.arraycopy(recRed, 0, out, off, recRed.size); off += recRed.size
        System.arraycopy(recOp5, 0, out, off, recOp5.size); off += recOp5.size
        out[off] = 0x76.toByte(); off += 1

        val streamCrc = Crc16.xmodem(out, 0x0000, 0, off)
        out[off] = (streamCrc and 0xFF).toByte()
        out[off + 1] = ((streamCrc ushr 8) and 0xFF).toByte()
        return out
    }

    fun rfChunkCount(osdStreamSize: Int): Int = (osdStreamSize + 19) / 20
}
