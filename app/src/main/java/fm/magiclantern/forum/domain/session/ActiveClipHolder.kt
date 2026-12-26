package fm.magiclantern.forum.domain.session

import fm.magiclantern.forum.domain.model.ClipDetails
import fm.magiclantern.forum.domain.model.DebayerAlgorithm
import fm.magiclantern.forum.domain.model.ClipPreview
import fm.magiclantern.forum.nativeInterface.NativeLib
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import javax.inject.Inject
import javax.inject.Singleton
import kotlin.concurrent.thread

data class CpuProcessingPreviewRequirement(
    val required: Boolean = false,
    val revision: Long = 0L
)

/**
 * Single source of truth for the currently active clip.
 * All ViewModels that need clip data should observe this.
 *
 * Also the only owner of native clip handles: every handle opened through
 * [loadClip] is closed exactly once, when it is replaced, cleared, rejected or
 * its load is cancelled. Others may keep a copy of the handle; native calls on
 * a closed handle do nothing.
 */
@Singleton
class ActiveClipHolder internal constructor(
    private val closeNativeClip: (Long) -> Unit
) {
    // Closing waits for the frame being decoded and for the cache threads.
    @Inject
    constructor() : this({ handle ->
        thread(name = "ClipCloser") { NativeLib.closeClip(handle) }
    })

    private val activationLock = Any()
    
    private val _activeClip = MutableStateFlow<ClipDetails?>(null)
    
    /**
     * The currently active/loaded clip with full metadata.
     * Null if no clip is selected or loading.
     */
    val activeClip: StateFlow<ClipDetails?> = _activeClip.asStateFlow()
    
    private val _selectedPreview = MutableStateFlow<ClipPreview?>(null)
    
    /**
     * The currently selected clip preview (may be loading).
     * Use this to show "selected" state in clip list even while loading.
     */
    val selectedPreview: StateFlow<ClipPreview?> = _selectedPreview.asStateFlow()
    
    private val _isLoading = MutableStateFlow(false)
    
    /**
     * Whether a clip is currently being loaded.
     */
    val isLoading: StateFlow<Boolean> = _isLoading.asStateFlow()
    
    private val _processingVersion = MutableStateFlow(0L)
    
    /**
     * Version counter that increments when processing parameters change.
     * Observers (like PlayerViewModel) should trigger a redraw when this changes.
     */
    val processingVersion: StateFlow<Long> = _processingVersion.asStateFlow()

    private val _cpuProcessingPreviewRequirement =
        MutableStateFlow(CpuProcessingPreviewRequirement())
    @Volatile
    private var processingReceiptReady = true

    /** True while active settings need processing stages absent from RAW GPU preview. */
    val cpuProcessingPreviewRequirement: StateFlow<CpuProcessingPreviewRequirement> =
        _cpuProcessingPreviewRequirement.asStateFlow()

    private val _previewDebayerMode = MutableStateFlow(DebayerAlgorithm.AMAZE)
    val previewDebayerMode: StateFlow<DebayerAlgorithm> =
        _previewDebayerMode.asStateFlow()

    private val _currentCutIn = MutableStateFlow(1)
    private val _currentCutOut = MutableStateFlow(0)
    
    /**
     * Cut In frame (1-based). Default 1 = first frame.
     * Updated by GradingViewModel when user sets cut marks.
     */
    val currentCutIn: StateFlow<Int> = _currentCutIn.asStateFlow()
    
    /**
     * Cut Out frame (1-based). 0 = not set (use last frame).
     * Updated by GradingViewModel when user sets cut marks.
     */
    val currentCutOut: StateFlow<Int> = _currentCutOut.asStateFlow()
    
    /**
     * Update cut marks. Called by GradingViewModel when cut values change.
     */
    fun setCutMarks(cutIn: Int, cutOut: Int) {
        _currentCutIn.value = cutIn
        _currentCutOut.value = cutOut
    }
    
    /**
     * Call this when grading/processing settings are changed to trigger a redraw.
     */
    fun notifyProcessingChanged() {
        _processingVersion.update { version -> version + 1L }
    }

    fun setRequiresCpuProcessingPreview(required: Boolean) {
        synchronized(activationLock) {
            val effectiveRequired = required ||
                (_activeClip.value != null && !processingReceiptReady)
            publishCpuProcessingRequirement(effectiveRequired)
        }
    }

    fun setPreviewDebayerMode(mode: DebayerAlgorithm) {
        _previewDebayerMode.value = mode
    }

    /** Release the activation safety gate only after native receipt commit. */
    fun completeProcessingReceiptRestore(
        expectedHandle: Long,
        expectedGuid: Long,
        required: Boolean
    ): Boolean = synchronized(activationLock) {
        val active = _activeClip.value
        if (active?.nativeHandle != expectedHandle || active.guid != expectedGuid) {
            return@synchronized false
        }
        processingReceiptReady = true
        publishCpuProcessingRequirement(required)
        true
    }

    private fun publishCpuProcessingRequirement(required: Boolean) {
        _cpuProcessingPreviewRequirement.update { current ->
            if (current.required == required) current
            else CpuProcessingPreviewRequirement(required, current.revision + 1L)
        }
    }

    
    /**
     * Mark a clip as selected and start loading.
     */
    fun selectClip(preview: ClipPreview) {
        _selectedPreview.value = preview
        _isLoading.value = true
    }
    
    /**
     * Run [load], which reports the native handle it opens. If the load fails or
     * is cancelled, its result is lost, so the handle is closed here. Otherwise
     * the caller must pass the clip to [activateClip] or [closeClip].
     */
    suspend fun <T> loadClip(load: suspend (onOpened: (Long) -> Unit) -> T): T {
        var openedHandle = 0L
        try {
            return load { openedHandle = it }
        } catch (t: Throwable) {
            closeClip(openedHandle)
            throw t
        }
    }

    /** Close a loaded clip that will not be activated. */
    fun closeClip(handle: Long) {
        if (handle != 0L) closeNativeClip(handle)
    }

    /**
     * Set the fully loaded clip as active and close the one it replaces.
     */
    fun activateClip(details: ClipDetails) {
        // Reset cut marks to defaults before activating, so PlayerViewModel
        // never reads stale marks from the previous clip in the race window
        // before GradingViewModel loads the new clip's grading data.
        val previousHandle = synchronized(activationLock) {
            val previous = _activeClip.value?.nativeHandle ?: 0L
            _currentCutIn.value = 1
            _currentCutOut.value = 0
            _previewDebayerMode.value = details.grading.debayerMode
            processingReceiptReady = false
            publishCpuProcessingRequirement(true)
            _activeClip.value = details
            previous
        }
        _selectedPreview.value = details.preview
        _isLoading.value = false
        // Close only after publishing, so observers are already leaving the old
        // handle. Native ignores any that arrive late.
        if (previousHandle != details.nativeHandle) closeClip(previousHandle)
    }
    
    /**
     * Clear the active clip (e.g., when clip is deleted or closed).
     */
    fun clearActiveClip() {
        val previousHandle = synchronized(activationLock) {
            val previous = _activeClip.value?.nativeHandle ?: 0L
            _activeClip.value = null
            _previewDebayerMode.value = DebayerAlgorithm.AMAZE
            processingReceiptReady = true
            publishCpuProcessingRequirement(false)
            previous
        }
        _selectedPreview.value = null
        _isLoading.value = false
        closeClip(previousHandle)
    }
    
    /**
     * Update loading state (e.g., on error).
     */
    fun setLoading(loading: Boolean) {
        _isLoading.value = loading
    }
}
