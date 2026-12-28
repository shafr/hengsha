package dev.hangsha.protocol

/**
 * Exact CRC-16 implementations matching Hanshow Nebular 350R-N firmware & tools:
 * - CRC-16/XMODEM (poly 0x1021, init 0x0000): OSD stream, inner RF frame, OTA boot descriptor.
 * - CRC-16/AUG-CCITT (poly 0x1021, init 0x1D0F): outer RF wire frame trailer.
 */
object Crc16 {
    fun xmodem(data: ByteArray, init: Int = 0x0000, offset: Int = 0, length: Int = data.size - offset): Int {
        var crc = init and 0xFFFF
        val end = offset + length
        for (i in offset until end) {
            crc = crc xor ((data[i].toInt() and 0xFF) shl 8)
            for (b in 0 until 8) {
                crc = if ((crc and 0x8000) != 0) {
                    ((crc shl 1) xor 0x1021) and 0xFFFF
                } else {
                    (crc shl 1) and 0xFFFF
                }
            }
        }
        return crc
    }

    fun augCcitt(data: ByteArray, init: Int = 0x1D0F, offset: Int = 0, length: Int = data.size - offset): Int {
        return xmodem(data, init = init, offset = offset, length = length)
    }
}
