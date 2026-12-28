package dev.hangsha.protocol

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest

/**
 * Wraps a validated XIP app-region binary (KNLT header, dst=0x0000D000) into the
 * exact Hanshow Nebular 350R-N stock 0x40000 OTA manifest format consumed by
 * class 0x20 RF-OTA (docs/ota_app_path.md §2, matches tools/ota_manifest.py).
 */
object OtaManifestBuilder {
    const val STOCK_CONFIG_C = 0x56A24BA0
    const val DEFAULT_DST = 0x0000D000
    const val MAX_MANIFEST_BYTES = 10800 * 20 // 216,000 B

    fun wrap(
        payload: ByteArray,
        dst: Int = DEFAULT_DST,
        configC: Int = STOCK_CONFIG_C,
        gateByte: Int = 0x01,
        reservedB18: Int = 0x00,
    ): ByteArray {
        require(gateByte != 0x24) { "header[19] gate byte MUST NOT be 0x24" }
        val validated = TagApCodec.validateAppImage(payload).getOrThrow()
        val compatTag = configC and 0xFFFFF000.toInt() // 0x56A24000

        val hdr16to20 = byteArrayOf(
            0x00, 0x00,
            (reservedB18 and 0xFF).toByte(),
            (gateByte and 0xFF).toByte(),
            1, // N = 1 compat tag
        )
        val tagAndMeta = ByteBuffer.allocate(4 + 14).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(compatTag)
            .putInt(dst)
            .putInt(0)
            .putInt(validated.bytes.size)
            .putShort(validated.crc16Xmodem.toShort())
            .array()

        val body = ByteArray(hdr16to20.size + tagAndMeta.size + validated.bytes.size)
        System.arraycopy(hdr16to20, 0, body, 0, hdr16to20.size)
        System.arraycopy(tagAndMeta, 0, body, hdr16to20.size, tagAndMeta.size)
        System.arraycopy(validated.bytes, 0, body, hdr16to20.size + tagAndMeta.size, validated.bytes.size)

        val md5 = MessageDigest.getInstance("MD5").digest(body)
        val manifest = ByteArray(md5.size + body.size)
        System.arraycopy(md5, 0, manifest, 0, md5.size)
        System.arraycopy(body, 0, manifest, md5.size, body.size)
        require(manifest.size <= MAX_MANIFEST_BYTES) { "Manifest ${manifest.size} B exceeds $MAX_MANIFEST_BYTES B" }
        return manifest
    }
}
