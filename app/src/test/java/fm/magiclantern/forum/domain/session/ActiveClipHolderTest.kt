package fm.magiclantern.forum.domain.session

import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.ImageBitmapConfig
import androidx.compose.ui.graphics.colorspace.ColorSpace
import androidx.compose.ui.graphics.colorspace.ColorSpaces
import fm.magiclantern.forum.domain.model.ClipDetails
import fm.magiclantern.forum.domain.model.ClipGradingData
import fm.magiclantern.forum.domain.model.ClipMetadata
import fm.magiclantern.forum.domain.model.ClipPreview
import fm.magiclantern.forum.domain.model.DebayerAlgorithm
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withContext
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.CountDownLatch

class ActiveClipHolderTest {
    private val closed = mutableListOf<Long>()

    @Test
    fun staleReceiptCompletionCannotReleaseNewClipGate() {
        val holder = ActiveClipHolder(closed::add)
        val first = clip(guid = 11L, handle = 101L)
        val second = clip(guid = 22L, handle = 202L)

        holder.activateClip(first)
        holder.setRequiresCpuProcessingPreview(false)
        assertTrue(holder.cpuProcessingPreviewRequirement.value.required)

        holder.activateClip(second)
        assertFalse(
            holder.completeProcessingReceiptRestore(
                expectedHandle = first.nativeHandle,
                expectedGuid = first.guid,
                required = false
            )
        )
        assertTrue(holder.cpuProcessingPreviewRequirement.value.required)

        assertTrue(
            holder.completeProcessingReceiptRestore(
                expectedHandle = second.nativeHandle,
                expectedGuid = second.guid,
                required = false
            )
        )
        assertFalse(holder.cpuProcessingPreviewRequirement.value.required)
    }

    @Test
    fun sameGuidReplacementPublishesNewHandleAndKeepsGateScoped() {
        val holder = ActiveClipHolder(closed::add)
        val firstHandle = clip(guid = 33L, handle = 303L)
        val replacement = clip(guid = 33L, handle = 404L)

        holder.activateClip(firstHandle)
        assertTrue(
            holder.completeProcessingReceiptRestore(
                expectedHandle = firstHandle.nativeHandle,
                expectedGuid = firstHandle.guid,
                required = false
            )
        )

        holder.activateClip(replacement)
        assertTrue(holder.activeClip.value?.nativeHandle == replacement.nativeHandle)
        assertTrue(holder.cpuProcessingPreviewRequirement.value.required)
        assertFalse(
            holder.completeProcessingReceiptRestore(
                expectedHandle = firstHandle.nativeHandle,
                expectedGuid = firstHandle.guid,
                required = false
            )
        )
        assertTrue(
            holder.completeProcessingReceiptRestore(
                expectedHandle = replacement.nativeHandle,
                expectedGuid = replacement.guid,
                required = false
            )
        )
    }

    @Test
    fun previewDebayerModeFollowsActiveReceiptAndUpdates() {
        val holder = ActiveClipHolder(closed::add)
        val active = clip(
            guid = 44L,
            handle = 505L,
            grading = ClipGradingData(debayerMode = DebayerAlgorithm.RCD)
        )

        holder.activateClip(active)
        assertEquals(DebayerAlgorithm.RCD, holder.previewDebayerMode.value)

        holder.setPreviewDebayerMode(DebayerAlgorithm.LMMSE)
        assertEquals(DebayerAlgorithm.LMMSE, holder.previewDebayerMode.value)

        holder.clearActiveClip()
        assertEquals(DebayerAlgorithm.AMAZE, holder.previewDebayerMode.value)
    }

    @Test
    fun switchingAndClearingCloseEachHandleOnce() {
        val holder = ActiveClipHolder(closed::add)

        holder.activateClip(clip(guid = 1L, handle = 10L))
        assertEquals(emptyList<Long>(), closed)

        // Same clip reloaded after new chunks were attached: new handle, same guid.
        holder.activateClip(clip(guid = 1L, handle = 11L))
        holder.activateClip(clip(guid = 2L, handle = 20L))
        assertEquals(listOf(10L, 11L), closed)

        holder.activateClip(clip(guid = 2L, handle = 20L))
        assertEquals("the active handle must stay open", listOf(10L, 11L), closed)

        holder.clearActiveClip()
        holder.clearActiveClip()
        assertEquals(listOf(10L, 11L, 20L), closed)
    }

    @Test
    fun oldClipIsUnpublishedBeforeItIsClosed() {
        var activeAtClose: Long? = -1L
        lateinit var holder: ActiveClipHolder
        holder = ActiveClipHolder { activeAtClose = holder.activeClip.value?.nativeHandle }

        holder.activateClip(clip(guid = 1L, handle = 10L))
        holder.activateClip(clip(guid = 2L, handle = 20L))
        assertEquals(20L, activeAtClose)

        holder.clearActiveClip()
        assertEquals(null, activeAtClose)
    }

    @Test
    fun loadCancelledAfterOpenClosesItsHandle() = runBlocking {
        val holder = ActiveClipHolder(closed::add)
        holder.activateClip(clip(guid = 1L, handle = 10L))

        // Like the repository: a blocking open on IO whose result is dropped
        // because the user tapped another clip while it ran.
        val opened = CountDownLatch(1)
        val finishOpen = CountDownLatch(1)
        val job = launch(Dispatchers.Default) {
            val details = holder.loadClip { onOpened ->
                withContext(Dispatchers.IO) {
                    opened.countDown()
                    finishOpen.await()
                    onOpened(20L)
                    clip(guid = 2L, handle = 20L)
                }
            }
            holder.activateClip(details)
        }
        opened.await()
        job.cancel()
        finishOpen.countDown()
        job.join()

        assertEquals(listOf(20L), closed)
        assertEquals(10L, holder.activeClip.value?.nativeHandle)
    }

    @Test
    fun failedLoadClosesOnlyAnOpenedHandle() = runBlocking {
        val holder = ActiveClipHolder(closed::add)

        runCatching { holder.loadClip<Unit> { error("open failed") } }
        assertEquals(emptyList<Long>(), closed)

        runCatching {
            holder.loadClip<Unit> { onOpened ->
                onOpened(30L)
                error("metadata failed")
            }
        }
        assertEquals(listOf(30L), closed)
    }

    @Test
    fun successfulLoadLeavesHandleOpenUntilRejected() = runBlocking {
        val holder = ActiveClipHolder(closed::add)

        val details = holder.loadClip { onOpened ->
            onOpened(40L)
            clip(guid = 4L, handle = 40L)
        }
        assertEquals(emptyList<Long>(), closed)

        // Focus-pixel prompt: the clip is loaded but not activated.
        holder.closeClip(details.nativeHandle)
        assertEquals(listOf(40L), closed)
    }

    private fun clip(
        guid: Long,
        handle: Long,
        grading: ClipGradingData = ClipGradingData()
    ): ClipDetails = ClipDetails(
        preview = ClipPreview(
            guid = guid,
            displayName = "clip-$guid",
            uris = emptyList(),
            fileNames = emptyList(),
            thumbnail = testBitmap,
            width = 4,
            height = 4
        ),
        metadata = ClipMetadata(frames = 1, originalWhiteLevel = 16383),
        nativeHandle = handle,
        grading = grading
    )

    private val testBitmap = object : ImageBitmap {
        override val width: Int = 1
        override val height: Int = 1
        override val colorSpace: ColorSpace = ColorSpaces.Srgb
        override val hasAlpha: Boolean = false
        override val config: ImageBitmapConfig = ImageBitmapConfig.Argb8888

        override fun readPixels(
            buffer: IntArray,
            startX: Int,
            startY: Int,
            width: Int,
            height: Int,
            bufferOffset: Int,
            stride: Int
        ) = Unit

        override fun prepareToDraw() = Unit
    }
}
