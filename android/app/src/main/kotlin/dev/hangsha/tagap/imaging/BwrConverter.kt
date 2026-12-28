package dev.hangsha.tagap.imaging

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.Typeface
import com.google.zxing.BarcodeFormat
import com.google.zxing.EncodeHintType
import com.google.zxing.qrcode.QRCodeWriter
import com.google.zxing.qrcode.decoder.ErrorCorrectionLevel
import dev.hangsha.protocol.OsdStreamBuilder
import kotlin.math.min

/**
 * 200x200 Black/White/Red converter + Label/QR rasterizer for unmodified Hanshow 350R-N tags.
 *
 * Outputs BOTH:
 * - previewBitmap: upright 200x200 RGB preview
 * - bwPlane / redPlane: 5000 B each, with flip_y = true (py = 199 - y) for stock SSD16xx 0x11=0x01
 *   - BW:  1 = white, 0 = black
 *   - Red: 1 = no red, 0 = red (stock driver 0x3d3b8 inverts before writing 0x26)
 */
data class BwrImageResult(
    val previewBitmap: Bitmap,
    val bwPlane: ByteArray,
    val redPlane: ByteArray,
    val osdStream: ByteArray,
    val rfChunks: Int,
    val warning: String? = null,
)

enum class DitherMode { THRESHOLD, FLOYD_STEINBERG }

object BwrConverter {
    private const val W = OsdStreamBuilder.EPD_WIDTH
    private const val H = OsdStreamBuilder.EPD_HEIGHT

    // 3-color palette: 0=White, 1=Black, 2=Red
    private val PAL_R = floatArrayOf(255f, 0f, 210f)
    private val PAL_G = floatArrayOf(255f, 0f, 25f)
    private val PAL_B = floatArrayOf(255f, 0f, 25f)

    fun fromBitmap(
        src: Bitmap,
        ditherMode: DitherMode = DitherMode.FLOYD_STEINBERG,
        redBias: Float = 0.0f, // -0.5..+0.5
        pageId: Int = 0,
    ): BwrImageResult {
        // Center-crop to 1:1 and scale to 200x200
        val side = min(src.width, src.height)
        val left = (src.width - side) / 2
        val top = (src.height - side) / 2
        val scaled = Bitmap.createBitmap(W, H, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(scaled)
        canvas.drawColor(Color.WHITE)
        val paint = Paint(Paint.FILTER_BITMAP_FLAG)
        canvas.drawBitmap(src, Rect(left, top, left + side, top + side), Rect(0, 0, W, H), paint)

        val pixels = IntArray(W * H)
        scaled.getPixels(pixels, 0, W, 0, 0, W, H)

        val rBuf = FloatArray(W * H)
        val gBuf = FloatArray(W * H)
        val bBuf = FloatArray(W * H)
        for (i in pixels.indices) {
            val c = pixels[i]
            rBuf[i] = Color.red(c).toFloat()
            gBuf[i] = Color.green(c).toFloat()
            bBuf[i] = Color.blue(c).toFloat()
        }

        val bw = ByteArray(OsdStreamBuilder.PLANE_BYTES) { 0xFF.toByte() }
        val red = ByteArray(OsdStreamBuilder.PLANE_BYTES) { 0xFF.toByte() }
        val outPx = IntArray(W * H)

        val redFactor = 1.0f - redBias.coerceIn(-0.45f, 0.45f)

        for (y in 0 until H) {
            for (x in 0 until W) {
                val idx = y * W + x
                val r = rBuf[idx].coerceIn(0f, 255f)
                val g = gBuf[idx].coerceIn(0f, 255f)
                val b = bBuf[idx].coerceIn(0f, 255f)

                var best = 0
                var bestDist = Float.MAX_VALUE
                for (p in 0..2) {
                    val dr = r - PAL_R[p]
                    val dg = g - PAL_G[p]
                    val db = b - PAL_B[p]
                    var dist = dr * dr * 0.30f + dg * dg * 0.59f + db * db * 0.11f
                    if (p == 2) dist *= redFactor
                    if (dist < bestDist) {
                        bestDist = dist
                        best = p
                    }
                }

                outPx[idx] = when (best) {
                    1 -> Color.BLACK
                    2 -> Color.rgb(215, 25, 25)
                    else -> Color.WHITE
                }

                // Write to 5000 B planes with flip_y = true (py = 199 - y)
                val py = (H - 1) - y
                val byteIdx = py * OsdStreamBuilder.EPD_STRIDE + (x ushr 3)
                val mask = (0x80 ushr (x and 7)).inv()
                when (best) {
                    1 -> bw[byteIdx] = (bw[byteIdx].toInt() and mask).toByte()
                    2 -> red[byteIdx] = (red[byteIdx].toInt() and mask).toByte()
                }

                if (ditherMode == DitherMode.FLOYD_STEINBERG) {
                    val er = r - PAL_R[best]
                    val eg = g - PAL_G[best]
                    val eb = b - PAL_B[best]
                    fun addErr(nx: Int, ny: Int, w: Float) {
                        if (nx in 0 until W && ny in 0 until H) {
                            val ni = ny * W + nx
                            rBuf[ni] += er * w
                            gBuf[ni] += eg * w
                            bBuf[ni] += eb * w
                        }
                    }
                    addErr(x + 1, y, 7f / 16f)
                    addErr(x - 1, y + 1, 3f / 16f)
                    addErr(x, y + 1, 5f / 16f)
                    addErr(x + 1, y + 1, 1f / 16f)
                }
            }
        }

        val preview = Bitmap.createBitmap(W, H, Bitmap.Config.ARGB_8888)
        preview.setPixels(outPx, 0, W, 0, 0, W, H)

        val stream = OsdStreamBuilder.buildOsdImageStream(bw, red, pageId = pageId, useGzip = true)
        return BwrImageResult(preview, bw, red, stream, OsdStreamBuilder.rfChunkCount(stream.size))
    }

    fun renderLabel(
        title: String,
        subtitle: String,
        pageId: Int = 0,
    ): BwrImageResult {
        val bmp = Bitmap.createBitmap(W, H, Bitmap.Config.ARGB_8888)
        val c = Canvas(bmp)
        c.drawColor(Color.WHITE)

        // Red header banner
        val redPaint = Paint().apply { color = Color.rgb(215, 25, 25); style = Paint.Style.FILL }
        c.drawRect(0f, 0f, W.toFloat(), 74f, redPaint)

        // Title (white centered in red banner, auto-fit font size)
        val titleText = title.ifBlank { "HELLO" }.trim()
        val tPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.WHITE
            typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
            textAlign = Paint.Align.CENTER
            textSize = fitTextSize(titleText, W - 16f, 34f, 16f, this)
        }
        val tBounds = Rect()
        tPaint.getTextBounds(titleText, 0, titleText.length, tBounds)
        c.drawText(titleText, W / 2f, 37f - tBounds.exactCenterY(), tPaint)

        // Subtitle (black centered below, supports up to 2 lines via '\n' or auto-wrap)
        val subLines = subtitle.trim().split('\n').filter { it.isNotBlank() }.take(3)
        val sPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.BLACK
            typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
            textAlign = Paint.Align.CENTER
        }
        val baseY = if (subLines.size <= 1) 136f else 112f
        subLines.forEachIndexed { idx, line ->
            sPaint.textSize = fitTextSize(line, W - 16f, 26f, 14f, sPaint)
            c.drawText(line, W / 2f, baseY + idx * 30f, sPaint)
        }

        return fromBitmap(bmp, DitherMode.THRESHOLD, redBias = 0f, pageId = pageId)
    }

    fun renderQr(
        content: String,
        title: String = "",
        pageId: Int = 0,
    ): BwrImageResult {
        val text = content.ifBlank { "https://github.com" }
        val hasTitle = title.isNotBlank()
        val topMargin = if (hasTitle) 32 else 8
        val avail = H - topMargin - 8

        val hints = mapOf(
            EncodeHintType.ERROR_CORRECTION to ErrorCorrectionLevel.M,
            EncodeHintType.MARGIN to 1
        )
        val matrix = QRCodeWriter().encode(text, BarcodeFormat.QR_CODE, 0, 0, hints)
        val modCount = matrix.width
        val scale = (avail / modCount).coerceAtLeast(1)
        val warning = when {
            modCount > 53 -> "QR is very dense (${modCount}x${modCount}, ${scale}px/module) — may be hard to scan on 1.54\" EPD."
            scale < 3 -> "Small QR modules (${scale}px) — consider shortening the text."
            else -> null
        }

        val bmp = Bitmap.createBitmap(W, H, Bitmap.Config.ARGB_8888)
        val c = Canvas(bmp)
        c.drawColor(Color.WHITE)

        if (hasTitle) {
            val barPaint = Paint().apply { color = Color.rgb(215, 25, 25) }
            c.drawRect(0f, 0f, W.toFloat(), 28f, barPaint)
            val tPaint = Paint().apply {
                color = Color.WHITE
                typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
                textAlign = Paint.Align.CENTER
                textSize = fitTextSize(title.trim(), W - 12f, 18f, 12f, this)
            }
            val b = Rect()
            tPaint.getTextBounds(title.trim(), 0, title.trim().length, b)
            c.drawText(title.trim(), W / 2f, 14f - b.exactCenterY(), tPaint)
        }

        val qrPx = modCount * scale
        val ox = (W - qrPx) / 2
        val oy = topMargin + (avail - qrPx) / 2
        val black = Paint().apply { color = Color.BLACK }
        for (my in 0 until modCount) {
            for (mx in 0 until modCount) {
                if (matrix[mx, my]) {
                    c.drawRect(
                        (ox + mx * scale).toFloat(),
                        (oy + my * scale).toFloat(),
                        (ox + (mx + 1) * scale).toFloat(),
                        (oy + (my + 1) * scale).toFloat(),
                        black
                    )
                }
            }
        }

        return fromBitmap(bmp, DitherMode.THRESHOLD, redBias = 0f, pageId = pageId)
            .copy(warning = warning)
    }

    private fun fitTextSize(text: String, maxWidth: Float, startSp: Float, minSp: Float, paint: Paint): Float {
        var sz = startSp
        while (sz > minSp) {
            paint.textSize = sz
            if (paint.measureText(text) <= maxWidth) break
            sz -= 2f
        }
        return sz
    }
}
