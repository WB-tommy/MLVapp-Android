package fm.magiclantern.forum.features.player

import android.content.Context
import android.content.ContextWrapper
import android.net.Uri
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLSurface
import android.opengl.GLES30
import androidx.compose.ui.graphics.ImageBitmap
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import fm.magiclantern.forum.data.repository.ClipRepository
import fm.magiclantern.forum.domain.model.ClipPreview
import fm.magiclantern.forum.domain.model.ColorGradingSettings
import fm.magiclantern.forum.domain.model.DebayerAlgorithm
import fm.magiclantern.forum.domain.session.ActiveClipHolder
import fm.magiclantern.forum.features.player.viewmodel.PlayerViewModel
import fm.magiclantern.forum.features.settings.viewmodel.SettingsRepository
import fm.magiclantern.forum.nativeInterface.NativeLib
import fm.magiclantern.forum.nativeInterface.RawCorrectionNative
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.CountDownLatch
import kotlin.concurrent.thread
import kotlin.math.abs

/**
 * Plays and pauses generated clips through the real [MlvRenderer] and compares
 * the pixels: playing frames come from the GPU path, paused ones from the CPU.
 */
@RunWith(AndroidJUnit4::class)
class PausedFrameMatchesPlayingFrameTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    // Own preferences file, so that the installed app keeps its settings.
    private val settings = SettingsRepository(object : ContextWrapper(context) {
        override fun getSharedPreferences(name: String, mode: Int) =
            super.getSharedPreferences("test_$name", mode)
    })
    private val clipFile = File(context.cacheDir, "paused_frame_test.mlv")

    private lateinit var display: EGLDisplay
    private lateinit var config: EGLConfig
    private lateinit var eglContext: EGLContext
    private var surface: EGLSurface = EGL14.EGL_NO_SURFACE

    @Before
    fun createGlContext() {
        display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        val version = IntArray(2)
        check(EGL14.eglInitialize(display, version, 0, version, 1))
        val configs = arrayOfNulls<EGLConfig>(1)
        val attributes = intArrayOf(
            EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
            EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
            EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
            EGL14.EGL_NONE
        )
        check(EGL14.eglChooseConfig(display, attributes, 0, configs, 0, 1, IntArray(1), 0))
        config = configs[0]!!
        eglContext = EGL14.eglCreateContext(
            display, config, EGL14.EGL_NO_CONTEXT,
            intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 3, EGL14.EGL_NONE), 0
        )
        makeSurface(16, 16)
    }

    @After
    fun cleanUp() {
        clipFile.delete()
        EGL14.eglMakeCurrent(
            display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT
        )
        EGL14.eglDestroySurface(display, surface)
        EGL14.eglDestroyContext(display, eglContext)
    }

    @Test
    fun levelsAndHighlightsDoNotShiftOnPause() {
        // From black to above the white level, with extra steps near clipping.
        val patches = intArrayOf(
            1900, 2047, 2300, 3000, 5000, 8000, 11000, 13000,
            14000, 15000, 15900, 16050, 16100, 16150, 16200, 16383
        )
        writeClip(patches, patches.size * PATCH, 128)
        for (exposure in listOf(0f, -1.3f, -2f, -3.1f)) {
            val grading = ColorGradingSettings(highlightReconstruction = 1, exposure = exposure)
            val (playing, paused) = playThenPause(patches.size * PATCH, 128, grading)
            patches.forEachIndexed { index, raw ->
                val x = index * PATCH + PATCH / 2
                assertSamePixel("RAW $raw at ${grading.exposure} EV", x, playing, paused)
            }
        }
    }

    @Test
    fun clipWiderThanAThirdOfTheTextureLimitStaysVisible() {
        val limit = IntArray(1)
        GLES30.glGetIntegerv(GLES30.GL_MAX_TEXTURE_SIZE, limit, 0)
        val width = (limit[0] / 3 / 8 + 1) * 8
        writeClip(intArrayOf(8000), width, 128)
        for (gpu in listOf(true, false)) {
            val (playing, paused) = playThenPause(512, 128, ColorGradingSettings(), gpu)
            assertTrue("GPU=$gpu: paused frame is black", paused.pixel(256, 64).min() > 100)
            assertSamePixel("GPU=$gpu", 256, playing, paused)
        }
    }

    @Test
    fun pausingWhileTheClipIsBusyKeepsThePictureAndRedrawsOnce() {
        // Narrow stripes, so that the still differs from the playing frame.
        writeClip(IntArray(200) { if (it % 2 == 0) 3000 else 12000 }, 1024, 512)
        val (playing, paused) = playThenPause(1024, 512, ColorGradingSettings(), busy = true)
        val changed = countChangedPixels(playing, paused, 1024)
        assertTrue("only $changed of 1024 pixels changed", changed > 200)
    }

    @Test
    fun pausedFrameUsesTheDebayerOfTheClip() {
        // Narrow stripes, which every debayer interpolates differently.
        writeClip(IntArray(100) { if (it % 2 == 0) 3000 else 12000 }, 512, 128)
        val (_, bilinear) = playThenPause(
            512, 128, ColorGradingSettings(), gpu = false, debayer = DebayerAlgorithm.BILINEAR
        )
        val (_, amaze) = playThenPause(
            512, 128, ColorGradingSettings(), gpu = false, debayer = DebayerAlgorithm.AMAZE
        )
        val changed = countChangedPixels(bilinear, amaze, 512)
        assertTrue("only $changed of 512 pixels changed", changed > 100)
    }

    private class Pixels(private val rgba: ByteBuffer, private val width: Int) {
        fun pixel(x: Int, y: Int) =
            IntArray(3) { rgba.get((y * width + x) * 4 + it).toInt() and 0xff }
    }

    private fun countChangedPixels(first: Pixels, second: Pixels, width: Int) =
        (0 until width).count { x -> !first.pixel(x, 64).contentEquals(second.pixel(x, 64)) }

    private fun assertSamePixel(label: String, x: Int, playing: Pixels, paused: Pixels) {
        val live = playing.pixel(x, 64)
        val still = paused.pixel(x, 64)
        assertTrue(
            "$label: playing ${live.toList()}, paused ${still.toList()}",
            live.indices.all { abs(live[it] - still[it]) <= 1 }
        )
    }

    /** Returns the same clip frame as drawn while playing and after pausing. */
    private fun playThenPause(
        viewWidth: Int,
        viewHeight: Int,
        grading: ColorGradingSettings,
        gpu: Boolean = true,
        busy: Boolean = false,
        debayer: DebayerAlgorithm = DebayerAlgorithm.AMAZE
    ): Pair<Pixels, Pixels> {
        runBlocking { settings.setExperimentalRawGpuPreview(gpu) }
        val preview = ClipPreview(
            guid = 1L,
            displayName = clipFile.name,
            uris = listOf(Uri.fromFile(clipFile)),
            fileNames = listOf(clipFile.name),
            thumbnail = ImageBitmap(1, 1),
            width = clipWidth,
            height = clipHeight
        )
        val details = runBlocking {
            ClipRepository(context, settings).loadClipAsDetails(preview, 256L, 4) {}.details!!
        }
        val handle = details.nativeHandle
        applyGrading(handle, grading)
        val holder = ActiveClipHolder()
        lateinit var player: PlayerViewModel
        instrumentation.runOnMainSync {
            player = PlayerViewModel(settings, holder)
            holder.activateClip(details)
            holder.setPreviewDebayerMode(debayer)
            holder.completeProcessingReceiptRestore(handle, details.guid, false)
        }
        try {
            waitUntil { player.activeClip.value != null && player.isRawGpuReady(handle) == gpu }
            makeSurface(viewWidth, viewHeight)
            val renderer = MlvRenderer(4, player)
            renderer.onSurfaceCreated(null, null)
            renderer.onSurfaceChanged(null, viewWidth, viewHeight)

            instrumentation.runOnMainSync { player.togglePlayback() }
            val playing = draw(renderer, viewWidth, viewHeight)
            val frame = player.presentedFrameFor(handle)
            instrumentation.runOnMainSync {
                player.stopPlayback()
                player.setCurrentFrame(frame ?: 0)
            }
            waitUntil { player.settledStillPreview.value }
            if (busy) {
                val otherCalls = keepBusy(handle)
                val blocked = draw(renderer, viewWidth, viewHeight)
                otherCalls.forEach { it.interrupt() }
                otherCalls.forEach { it.join() }
                assertEquals("busy", 0, countChangedPixels(playing, blocked, viewWidth))
                waitUntil { player.stillRedrawRequests.value == 1 }
            }
            val paused = draw(renderer, viewWidth, viewHeight)
            Thread.sleep(200)
            assertEquals("redraws", if (busy) 1 else 0, player.stillRedrawRequests.value)
            return playing to paused
        } finally {
            instrumentation.runOnMainSync {
                player.stopPlayback()
                holder.clearActiveClip()
            }
        }
    }

    /**
     * Decodes on other threads, so that the renderer finds the clip locked. Several
     * threads, because one alone leaves the clip free between two decodes.
     */
    private fun keepBusy(handle: Long): List<Thread> {
        val started = CountDownLatch(1)
        return List(3) {
            val buffer = ByteBuffer.allocateDirect(clipWidth * clipHeight * 6)
            thread {
                var frame = 0
                while (!Thread.currentThread().isInterrupted) {
                    // Another frame each time: the last one is kept and needs no decode.
                    if (NativeLib.fillFrame16(handle, frame, 1, buffer, clipWidth, clipHeight)) {
                        frame = 1 - frame
                        started.countDown()
                    }
                }
            }
        }.also { started.await() }
    }

    private fun draw(renderer: MlvRenderer, width: Int, height: Int): Pixels {
        renderer.onDrawFrame(null)
        val pixels = ByteBuffer.allocateDirect(width * height * 4)
        GLES30.glReadPixels(
            0, 0, width, height, GLES30.GL_RGBA, GLES30.GL_UNSIGNED_BYTE, pixels
        )
        return Pixels(pixels, width)
    }

    private fun waitUntil(condition: () -> Boolean) {
        val deadline = System.nanoTime() + 5_000_000_000L
        while (!condition()) {
            check(System.nanoTime() < deadline) { "Timed out" }
            Thread.sleep(10)
        }
    }

    private fun makeSurface(width: Int, height: Int) {
        val previous = surface
        surface = EGL14.eglCreatePbufferSurface(
            display, config,
            intArrayOf(EGL14.EGL_WIDTH, width, EGL14.EGL_HEIGHT, height, EGL14.EGL_NONE), 0
        )
        check(EGL14.eglMakeCurrent(display, surface, surface, eglContext))
        if (previous != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, previous)
    }

    private fun applyGrading(handle: Long, settings: ColorGradingSettings) {
        RawCorrectionNative.applyProcessingSettings(
            mlvObjectPtr = handle,
            exposure = settings.exposure,
            contrast = settings.contrast,
            pivot = settings.pivot,
            temperature = settings.temperature,
            tint = settings.tint,
            clarity = settings.clarity,
            vibrance = settings.vibrance,
            saturation = settings.saturation,
            darkStrength = settings.ds,
            darkRange = settings.dr,
            lightStrength = settings.ls,
            lightRange = settings.lr,
            lightening = settings.lightening,
            shadows = settings.shadows,
            highlights = settings.highlights,
            highlightReconstruction = settings.highlightReconstruction != 0,
            allowCreativeAdjustments = settings.allowCreativeAdjustments != 0,
            profileIndex = settings.profileIndex,
            tonemap = settings.tonemap,
            transferFunction = settings.transferFunction,
            gamut = settings.gamut,
            camMatrixUsed = settings.camMatrixUsed,
            exrMode = settings.exrMode != 0,
            agx = settings.agx != 0
        )
    }

    private var clipWidth = 0
    private var clipHeight = 0

    /** Writes a two-frame, 14-bit uncompressed MLV of flat vertical patches. */
    private fun writeClip(patches: IntArray, width: Int, height: Int) {
        clipWidth = width
        clipHeight = height
        val row = ByteBuffer.allocate(width * 14 / 8).order(ByteOrder.LITTLE_ENDIAN)
        var bits = 0L
        var bitCount = 0
        for (x in 0 until width) {
            bits = (bits shl 14) or patches[x * patches.size / width].toLong()
            bitCount += 14
            if (bitCount >= 16) {
                bitCount -= 16
                row.putShort((bits shr bitCount).toShort())
            }
        }
        val frameBytes = row.capacity() * height
        clipFile.outputStream().buffered().use { out ->
            fun block(type: String, size: Int, payload: Int = 0, fill: ByteBuffer.() -> Unit) {
                val bytes = ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN)
                bytes.put(type.toByteArray()).putInt(size + payload)
                bytes.fill()
                out.write(bytes.array())
            }
            block("MLVI", 52) {
                put("v2.0".toByteArray()).position(16)
                putLong(1L).putShort(0).putShort(1).putInt(0)
                putShort(1).putShort(0).putInt(2).putInt(0).putInt(24_000).putInt(1_000)
            }
            block("RAWI", 180) {
                position(16)
                putShort(width.toShort()).putShort(height.toShort())
                putInt(1).putInt(0).putInt(height).putInt(width).putInt(row.capacity())
                putInt(frameBytes).putInt(14).putInt(BLACK).putInt(WHITE)
                position(20 + 76)
                putInt(0x02010100)
            }
            block("IDNT", 84) {
                position(16 + 32)
                putInt(CANON_5D3) // Selects the camera matrix.
            }
            repeat(2) { frame ->
                block("VIDF", 32, frameBytes) {
                    putLong(frame * 41_667L).putInt(frame)
                }
                repeat(height) { out.write(row.array()) }
            }
        }
    }

    private companion object {
        const val PATCH = 64
        const val BLACK = 2047
        const val WHITE = 16200
        const val CANON_5D3 = 0x80000285.toInt()
    }
}
