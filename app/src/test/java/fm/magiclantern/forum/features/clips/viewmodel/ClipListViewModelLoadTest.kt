package fm.magiclantern.forum.features.clips.viewmodel

import android.content.Context
import android.net.Uri
import androidx.compose.ui.graphics.ImageBitmap
import androidx.lifecycle.ViewModelStore
import fm.magiclantern.forum.data.ClipMetaData
import fm.magiclantern.forum.data.repository.ClipDetailsLoadResult
import fm.magiclantern.forum.data.repository.ClipRepository
import fm.magiclantern.forum.data.repository.FocusPixelRequirement
import fm.magiclantern.forum.data.repository.PreparedClipFile
import fm.magiclantern.forum.domain.model.ClipDetails
import fm.magiclantern.forum.domain.model.ClipMetadata
import fm.magiclantern.forum.domain.model.ClipPreview
import fm.magiclantern.forum.domain.session.ActiveClipHolder
import fm.magiclantern.forum.features.settings.viewmodel.SettingsRepository
import fm.magiclantern.forum.utils.mlvFileRole
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.test.resetMain
import kotlinx.coroutines.test.setMain
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.yield
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.mockito.Answers
import org.mockito.Mockito.mock
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicLong

/** Runs the real load path of ClipListViewModel and ClipRepository with only the native calls faked. */
@OptIn(ExperimentalCoroutinesApi::class)
class ClipListViewModelLoadTest {
    private val main = Executors.newSingleThreadExecutor().asCoroutineDispatcher()
    private val closed = CopyOnWriteArrayList<Long>()
    private val events = CopyOnWriteArrayList<ClipListEvent>()
    private val holder = ActiveClipHolder { closed += it }
    private val repository = FakeRepository()

    @Before
    fun setUp() = Dispatchers.setMain(main)

    @After
    fun tearDown() {
        repository.gates.values.forEach { it.complete(Unit) }
        Dispatchers.resetMain()
        main.close()
    }

    @Test
    fun clipHeldBackByTheFocusPixelPromptIsClosedAndReloaded() = onMain {
        val viewModel = viewModelWithClips()
        repository.needsFocusPixelMap += A

        viewModel.onClipSelected(A)
        waitUntil { viewModel.uiState.value.focusPixelPrompt != null }
        assertEquals(listOf(handle(A, 1)), closed)
        assertNull(holder.activeClip.value)

        viewModel.dismissFocusPixelPrompt()
        waitUntil { activeHandle() == handle(A, 2) }
        assertEquals("the reloaded clip must stay open", listOf(handle(A, 1)), closed)
        assertNull(viewModel.uiState.value.focusPixelPrompt)
    }

    @Test
    fun tappingAnotherClipClosesTheOldLoadAndLeavesTheNewOneLoading() = onMain {
        val viewModel = viewModelWithClips()
        val finishA = repository.block(handle(A, 1))
        val finishB = repository.block(handle(B, 1))

        viewModel.onClipSelected(A)
        waitUntil { handle(A, 1) in repository.opening }
        viewModel.onClipSelected(B)
        waitUntil { handle(B, 1) in repository.opening }

        finishA.complete(Unit)
        waitUntil { closed.isNotEmpty() }
        yield()
        assertEquals(listOf(handle(A, 1)), closed)
        assertTrue(viewModel.uiState.value.isActivatingClip)
        assertTrue(holder.isLoading.value)
        assertEquals("a cancelled load is not a failure", emptyList<ClipListEvent>(), events)

        finishB.complete(Unit)
        waitUntil { activeHandle() == handle(B, 1) }
        assertFalse(viewModel.uiState.value.isActivatingClip)
        assertEquals(listOf(handle(A, 1)), closed)
    }

    @Test
    fun realLoadFailureIsStillReported() = onMain {
        val viewModel = viewModelWithClips()
        repository.failing += handle(A, 1)

        viewModel.onClipSelected(A)
        waitUntil { events.isNotEmpty() }
        assertEquals(A, (events.single() as ClipListEvent.LoadFailed).clipGuid)
        assertFalse(viewModel.uiState.value.isActivatingClip)
        assertFalse(holder.isLoading.value)
    }

    @Test
    fun reloadAfterThePromptCannotReplaceAClipTappedLater() = onMain {
        val viewModel = viewModelWithClips()
        repository.needsFocusPixelMap += A
        val finishReload = repository.block(handle(A, 2))

        viewModel.onClipSelected(A)
        waitUntil { viewModel.uiState.value.focusPixelPrompt != null }
        viewModel.dismissFocusPixelPrompt()
        waitUntil { handle(A, 2) in repository.opening }

        viewModel.onClipSelected(B)
        waitUntil { activeHandle() == handle(B, 1) }
        finishReload.complete(Unit)
        waitUntil { handle(A, 2) in closed }
        assertEquals(handle(B, 1), activeHandle())
        assertEquals(listOf(handle(A, 1), handle(A, 2)), closed)
    }

    @Test
    fun mapDownloadFinishingLateDoesNotReloadADeselectedClip() = onMain {
        val viewModel = viewModelWithClips()
        repository.needsFocusPixelMap += A

        viewModel.onClipSelected(A)
        waitUntil { viewModel.uiState.value.focusPixelPrompt != null }
        viewModel.downloadFocusPixelMap()
        waitUntil { viewModel.uiState.value.isFocusPixelDownloadInProgress }

        viewModel.onClipSelected(B)
        waitUntil { activeHandle() == handle(B, 1) }
        repository.download.complete(true)
        waitUntil { events.isNotEmpty() }
        yield()
        assertEquals(B, viewModel.uiState.value.selectedClipGuid)
        assertFalse(viewModel.uiState.value.isActivatingClip)
        assertFalse(viewModel.uiState.value.isFocusPixelDownloadInProgress)
        assertEquals(handle(B, 1), activeHandle())
    }

    @Test
    fun removingAClipWhileItLoadsCancelsTheLoad() = onMain {
        val viewModel = viewModelWithClips()
        viewModel.onClipSelected(B)
        waitUntil { activeHandle() == handle(B, 1) }

        val finishA = repository.block(handle(A, 1))
        viewModel.onClipSelected(A)
        waitUntil { handle(A, 1) in repository.opening }
        viewModel.toggleClipSelectionForRemoval(viewModel.uiState.value.clips.first { it.guid == A })
        viewModel.confirmClipRemoval()
        assertFalse(viewModel.uiState.value.isActivatingClip)
        assertFalse(holder.isLoading.value)
        assertEquals(B, viewModel.uiState.value.selectedClipGuid)

        finishA.complete(Unit)
        waitUntil { closed.isNotEmpty() }
        yield()
        assertEquals(listOf(handle(A, 1)), closed)
        assertEquals(handle(B, 1), activeHandle())
        assertEquals(emptyList<ClipListEvent>(), events)
    }

    @Test
    fun removingAnotherClipLeavesTheLoadRunning() = onMain {
        val viewModel = viewModelWithClips()
        viewModel.onClipSelected(B)
        waitUntil { activeHandle() == handle(B, 1) }

        val finishA = repository.block(handle(A, 1))
        viewModel.onClipSelected(A)
        waitUntil { handle(A, 1) in repository.opening }
        viewModel.toggleClipSelectionForRemoval(viewModel.uiState.value.clips.first { it.guid == B })
        viewModel.confirmClipRemoval()
        assertEquals(listOf(handle(B, 1)), closed)
        assertTrue(viewModel.uiState.value.isActivatingClip)

        finishA.complete(Unit)
        waitUntil { activeHandle() == handle(A, 1) }
        assertEquals(listOf(handle(B, 1)), closed)
    }

    @Test
    fun finishingTheActivityClosesItsClip() = onMain {
        val store = ViewModelStore()
        val viewModel = viewModelWithClips(store)
        viewModel.onClipSelected(A)
        waitUntil { activeHandle() == handle(A, 1) }

        store.clear()
        assertEquals(listOf(handle(A, 1)), closed)
        assertNull(holder.activeClip.value)
    }

    @Test
    fun finishingTheActivityLeavesANewerActivitysClipOpen() = onMain {
        // The old Activity can be destroyed after its replacement is already in use.
        val oldStore = ViewModelStore()
        val oldViewModel = viewModelWithClips(oldStore)
        oldViewModel.onClipSelected(A)
        waitUntil { activeHandle() == handle(A, 1) }
        val newViewModel = viewModelWithClips()
        newViewModel.onClipSelected(B)
        waitUntil { activeHandle() == handle(B, 1) }

        oldStore.clear()
        assertEquals(listOf(handle(A, 1)), closed)
        assertEquals(handle(B, 1), activeHandle())
    }

    private fun onMain(block: suspend CoroutineScope.() -> Unit) = runBlocking {
        withContext(main) { block() }
    }

    private suspend fun waitUntil(condition: () -> Boolean) = withTimeout(20_000) {
        while (!condition()) delay(1)
    }

    private fun activeHandle() = holder.activeClip.value?.nativeHandle

    private suspend fun viewModelWithClips(store: ViewModelStore = ViewModelStore()): ClipListViewModel {
        val viewModel = ClipListViewModel(repository, holder)
        store.put("clips", viewModel)
        CoroutineScope(main).launch { viewModel.events.collect { events += it } }
        repository.filesToPrepare += listOf(A, B)
        viewModel.onFilesPicked(listOf(mock(Uri::class.java), mock(Uri::class.java)))
        waitUntil { viewModel.uiState.value.clips.size == 2 && !viewModel.uiState.value.isPreparingClips }
        return viewModel
    }

    private class FakeRepository(
        context: Context = mock(Context::class.java, Answers.RETURNS_DEEP_STUBS)
    ) : ClipRepository(context, SettingsRepository(context)) {
        val filesToPrepare = ArrayDeque<Long>()
        val needsFocusPixelMap = mutableSetOf<Long>()
        val failing = mutableSetOf<Long>()
        val gates = ConcurrentHashMap<Long, CompletableDeferred<Unit>>()
        val opening = CopyOnWriteArrayList<Long>()
        val download = CompletableDeferred<Boolean>()
        private val openCounts = ConcurrentHashMap<Long, AtomicLong>()

        fun block(handle: Long) = CompletableDeferred<Unit>().also { gates[handle] = it }

        override suspend fun prepareClipFile(uri: Uri, cacheSizeMiB: Long, cpuCores: Int): PreparedClipFile {
            val guid = filesToPrepare.removeFirst()
            val name = "clip$guid.MLV"
            return PreparedClipFile(
                uri = uri,
                fileName = name,
                guid = guid,
                role = mlvFileRole(name),
                thumbnail = mock(ImageBitmap::class.java)
            )
        }

        override suspend fun downloadFocusPixelMap(fileName: String) = download.await()

        override fun openNativeClip(preview: ClipPreview, cacheSizeMiB: Long, cpuCores: Int): ClipMetaData? {
            val opened = handle(
                preview.guid,
                openCounts.computeIfAbsent(preview.guid) { AtomicLong() }.incrementAndGet()
            )
            opening += opened
            // Blocks its thread: like the native open, it cannot be cancelled.
            gates[opened]?.let { gate -> runBlocking { gate.await() } }
            return if (opened in failing) null else metaData(opened)
        }

        override fun describeClip(preview: ClipPreview, nativeMetadata: ClipMetaData) = ClipDetailsLoadResult(
            details = ClipDetails(preview, ClipMetadata(frames = 1), nativeMetadata.nativeHandle),
            focusPixelRequirement = FocusPixelRequirement(preview.guid, "map.fpm")
                .takeIf { preview.guid in needsFocusPixelMap }
        )

        private fun metaData(nativeHandle: Long) = ClipMetaData(
            nativeHandle, "", "", 1, 24f, 0, 0, 0, 0, 0, false, false, 14, "",
            2025, 1, 1, 0, 0, 0, false, 0, 0, 0, 0, 0, 0, false
        )
    }

    private companion object {
        const val A = 1L
        const val B = 2L

        /** Handle of the n-th native open of a clip, for example 102 for the second open of A. */
        fun handle(guid: Long, open: Long) = guid * 100 + open
    }
}
