package fm.magiclantern.forum.features.player.viewmodel

import android.util.Log
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import dagger.hilt.android.lifecycle.HiltViewModel
import fm.magiclantern.forum.domain.model.ClipDetails
import fm.magiclantern.forum.domain.model.DebayerAlgorithm
import fm.magiclantern.forum.domain.session.ActiveClipHolder
import fm.magiclantern.forum.domain.session.CpuProcessingPreviewRequirement
import fm.magiclantern.forum.nativeInterface.NativeLib
import fm.magiclantern.forum.features.settings.viewmodel.SettingsRepository
import fm.magiclantern.forum.features.player.PlaybackContext
import fm.magiclantern.forum.features.player.PlaybackEngine
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharingStarted
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.stateIn
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import javax.inject.Inject

/**
 * ViewModel for video playback controls.
 * 
 * Observes ActiveClipHolder for clip data instead of receiving setMetadata() calls.
 * Only manages playback state (play/pause/seek), not clip metadata storage.
 */
@HiltViewModel
@OptIn(ExperimentalCoroutinesApi::class)
class PlayerViewModel @Inject constructor(
    private val settingsRepository: SettingsRepository,
    private val activeClipHolder: ActiveClipHolder
) : ViewModel() {
    private val nativeDispatcher = Dispatchers.Default.limitedParallelism(1)

    private val tag = "PlayerViewModel"

    private data class RawGpuFailureKey(val guid: Long, val handle: Long)
    private data class RawGpuNativeCpuFallbackKey(
        val guid: Long,
        val handle: Long,
        val processingVersion: Long
    )
    private data class RawGpuCachePolicy(
        val details: ClipDetails?,
        val gpuEnabled: Boolean,
        val failure: RawGpuFailureKey?,
        val requirement: CpuProcessingPreviewRequirement,
        val nativeCpuFallback: RawGpuNativeCpuFallbackKey?
    )

    private data class RawGpuReadyKey(val handle: Long, val requirementRevision: Long)
    private data class PresentedFrame(val handle: Long, val frameIndex: Int)

    private val rawGpuFailure = MutableStateFlow<RawGpuFailureKey?>(null)
    private val rawGpuNativeCpuFallback =
        MutableStateFlow<RawGpuNativeCpuFallbackKey?>(null)
    private val rawGpuReady = MutableStateFlow<RawGpuReadyKey?>(null)
    private val lastPresentedFrame = MutableStateFlow<PresentedFrame?>(null)

    // Playback state
    private val _isPlaying = MutableStateFlow(false)
    val isPlaying: StateFlow<Boolean> = _isPlaying

    private val _settledStillPreview = MutableStateFlow(false)
    val settledStillPreview: StateFlow<Boolean> = _settledStillPreview
    private var stillPreviewJob: Job? = null
    private var stillPreviewGeneration = 0L

    private val _isLoading = MutableStateFlow(false)
    val isLoading: StateFlow<Boolean> = _isLoading

    private val _isDrawing = MutableStateFlow(false)
    val isDrawing: StateFlow<Boolean> = _isDrawing

    private val _currentFrame = MutableStateFlow(0)
    val currentFrame: StateFlow<Int> = _currentFrame

    // Drop frame mode
    private val _isDropFrameMode = MutableStateFlow(true)
    val isDropFrameMode: StateFlow<Boolean> = _isDropFrameMode

    /** Opt-in RAW GPU preview experiment for MCRAW and classic MLV. */
    val experimentalRawGpuPreview: StateFlow<Boolean> =
        settingsRepository.experimentalRawGpuPreview

    /** Shared MCRAW type-7 decoder policy for CPU and GPU paths. */
    val experimentalMcrawParallelDecoder: StateFlow<Boolean> =
        settingsRepository.experimentalMcrawParallelDecoder

    val cpuProcessingPreviewRequirement: StateFlow<CpuProcessingPreviewRequirement> =
        activeClipHolder.cpuProcessingPreviewRequirement

    // Performance timing
    private val _averageDecodeUs = MutableStateFlow(0L)
    val averageDecodeUs: StateFlow<Long> = _averageDecodeUs

    private val _averageRenderUs = MutableStateFlow(0L)
    val averageRenderUs: StateFlow<Long> = _averageRenderUs

    private val _averageProcessingUs = MutableStateFlow(0L)
    val averageProcessingUs: StateFlow<Long> = _averageProcessingUs

    private var decodeEmaUs = 0.0
    private var renderEmaUs = 0.0
    private val smoothing = 0.1
    
    // Shared frame buffer for all renderers - prevents OOM during rapid view transitions
    @Volatile
    private var sharedFrameBuffer: java.nio.ByteBuffer? = null
    private val bufferLock = Any()
    
    /**
     * Gets or allocates a shared frame buffer for rendering.
     * All MlvRenderers share this buffer to prevent OOM during rapid fullscreen toggles.
     */
    fun getOrAllocateFrameBuffer(width: Int, height: Int): java.nio.ByteBuffer? {
        if (width <= 0 || height <= 0) return null
        // 2 bytes per channel: uint16_t (GL_RG8 split-byte path).
        // JNI writes width * height * 3 * sizeof(uint16_t) bytes.
        val needed = width * height * 3 * 2
        synchronized(bufferLock) {
            val current = sharedFrameBuffer
            if (current == null || current.capacity() != needed) {
                sharedFrameBuffer = java.nio.ByteBuffer.allocateDirect(needed)
                    .order(java.nio.ByteOrder.nativeOrder())
            }
            return sharedFrameBuffer
        }
    }
    
    /**
     * Releases the shared frame buffer to free memory.
     */
    fun releaseStandardPreviewBuffer() {
        synchronized(bufferLock) {
            sharedFrameBuffer = null
        }
    }

    // Derived from active clip
    val activeClip: StateFlow<ClipDetails?> = activeClipHolder.activeClip
        .stateIn(viewModelScope, SharingStarted.Eagerly, null)

    val clipHandle: StateFlow<Long> = activeClipHolder.activeClip
        .map { it?.nativeHandle ?: 0L }
        .stateIn(viewModelScope, SharingStarted.Eagerly, 0L)

    val clipGUID: StateFlow<Long> = activeClipHolder.activeClip
        .map { it?.guid ?: 0L }
        .stateIn(viewModelScope, SharingStarted.Eagerly, 0L)

    val totalFrames: StateFlow<Int> = activeClipHolder.activeClip
        .map { it?.frames ?: 0 }
        .stateIn(viewModelScope, SharingStarted.Eagerly, 0)

    val fps: StateFlow<Float> = activeClipHolder.activeClip
        .map { it?.fps ?: 0f }
        .stateIn(viewModelScope, SharingStarted.Eagerly, 0f)

    val width: StateFlow<Int> = activeClipHolder.activeClip
        .map { it?.width ?: 0 }
        .stateIn(viewModelScope, SharingStarted.Eagerly, 0)

    val height: StateFlow<Int> = activeClipHolder.activeClip
        .map { it?.height ?: 0 }
        .stateIn(viewModelScope, SharingStarted.Eagerly, 0)

    val hasAudio: StateFlow<Boolean> = activeClipHolder.activeClip
        .map { it?.hasAudio ?: false }
        .stateIn(viewModelScope, SharingStarted.Eagerly, false)

    val isMcraw: StateFlow<Boolean> = activeClipHolder.activeClip
        .map { details -> details?.metadata?.isMcraw ?: details?.isMcraw ?: false }
        .stateIn(viewModelScope, SharingStarted.Eagerly, false)

    val processingData: StateFlow<fm.magiclantern.forum.domain.model.ClipProcessingData> = activeClipHolder.activeClip
        .map { it?.processing ?: fm.magiclantern.forum.domain.model.ClipProcessingData() }
        .stateIn(viewModelScope, SharingStarted.Eagerly, fm.magiclantern.forum.domain.model.ClipProcessingData())

    /**
     * Increments when processing parameters change. Observe to trigger redraws.
     */
    val processingVersion: StateFlow<Long> = activeClipHolder.processingVersion


    private val playbackEngine = PlaybackEngine(
        scope = viewModelScope,
        frameUpdater = { frame -> onEngineFrame(frame) },
        onPlaybackStopped = { onEnginePlaybackStopped() },
        currentFrameProvider = { _currentFrame.value },
        averageProcessingUsProvider = { _averageProcessingUs.value }
    )

    init {
        // Observe settings
        viewModelScope.launch {
            settingsRepository.dropFrameMode.collectLatest { enabled ->
                _isDropFrameMode.value = enabled
                playbackEngine.setDropFrameMode(enabled)
            }
        }
        viewModelScope.launch {
            processingVersion.collectLatest {
                if (!_isPlaying.value) {
                    scheduleSettledStillPreview()
                }
            }
        }
        val nativeCpuFallbackForCurrentVersion = combine(
            activeClipHolder.processingVersion,
            rawGpuNativeCpuFallback
        ) { version, fallback ->
            fallback?.takeIf { it.processingVersion == version }
        }.distinctUntilChanged()
        viewModelScope.launch(nativeDispatcher) {
            combine(
                activeClip,
                experimentalRawGpuPreview,
                rawGpuFailure,
                cpuProcessingPreviewRequirement,
                nativeCpuFallbackForCurrentVersion
            ) { details, gpuEnabled, failure, requirement, nativeCpuFallback ->
                RawGpuCachePolicy(
                    details,
                    gpuEnabled,
                    failure,
                    requirement,
                    nativeCpuFallback
                )
            }.collectLatest { policy ->
                val details = policy.details
                val gpuEnabled = policy.gpuEnabled
                val failure = policy.failure
                val nativeCpuFallback = policy.nativeCpuFallback
                val nativeCpuFallbackMatches = gpuEnabled && details != null &&
                    nativeCpuFallback != null &&
                    nativeCpuFallback.guid == details.guid &&
                    nativeCpuFallback.handle == details.nativeHandle
                if (details != null && details.nativeHandle != 0L) {
                    val failureMatches = gpuEnabled && failure != null &&
                        failure.guid == details.guid &&
                        failure.handle == details.nativeHandle
                    val requiresCpu = gpuEnabled &&
                        (policy.requirement.required || nativeCpuFallbackMatches)
                    rawGpuReady.value = null
                    // Background RGB caching also runs llrawproc while sharing
                    // per-frame RAW metadata and correction state. Disable it for
                    // corrected-Bayer playback, then restore it for a disabled,
                    // hard-failed, or full-CPU processing path.
                    val configured = NativeLib.setRawGpuPreviewCaching(
                        details.nativeHandle,
                        !gpuEnabled || failureMatches || requiresCpu
                    )
                    if (!configured) {
                        Log.w(tag, "Could not configure RAW GPU preview cache mode")
                    } else {
                        rawGpuReady.value = if (
                            gpuEnabled && !failureMatches && !requiresCpu
                        ) {
                            RawGpuReadyKey(
                                details.nativeHandle,
                                policy.requirement.revision
                            )
                        } else {
                            null
                        }
                        // A native-only fallback is reported by the renderer
                        // after its same-frame CPU draw. Do not bump its version
                        // while active; the completed exit transition still gets
                        // the normal post-cache redraw below.
                        if (!nativeCpuFallbackMatches) {
                            activeClipHolder.notifyProcessingChanged()
                        }
                    }
                } else {
                    rawGpuReady.value = null
                }
                if (!gpuEnabled || details == null ||
                    (failure != null &&
                        (failure.guid != details.guid ||
                            failure.handle != details.nativeHandle))
                ) {
                    rawGpuFailure.compareAndSet(failure, null)
                }
            }
        }
        viewModelScope.launch(nativeDispatcher) {
            combine(
                activeClip,
                experimentalMcrawParallelDecoder
            ) { details, parallelEnabled -> details to parallelEnabled }
                .collectLatest { (details, parallelEnabled) ->
                    if (details != null && details.nativeHandle != 0L &&
                        !NativeLib.setMcrawParallelDecoder(
                            details.nativeHandle,
                            parallelEnabled
                        )
                    ) {
                        Log.w(tag, "Could not configure shared MCRAW decoder policy")
                    }
                }
        }
        
        // Observe active clip changes
        viewModelScope.launch {
            activeClipHolder.activeClip.collectLatest { details ->
                if (details != null) {
                    onClipActivated(details)
                } else {
                    onClipDeactivated()
                }
            }
        }
        
        // Observe cut mark changes and hot-swap playback bounds
        viewModelScope.launch {
            combine(
                activeClipHolder.currentCutIn,
                activeClipHolder.currentCutOut
            ) { cutIn, cutOut -> cutIn to cutOut }
            .collectLatest { (cutIn, cutOut) ->
                val total = totalFrames.value
                if (total <= 0) return@collectLatest
                val effectiveStart = if (cutIn > 1) cutIn - 1 else 0
                val effectiveEnd = if (cutOut > 0 && cutOut <= total) cutOut - 1 else -1
                playbackEngine.updateCutBounds(effectiveStart, effectiveEnd)
            }
        }
    }

    private fun onClipActivated(details: ClipDetails) {
        playbackEngine.stop()
        lastPresentedFrame.value = null
        
        val metadata = details.metadata
        
        // Reset timing
        decodeEmaUs = 0.0
        renderEmaUs = 0.0
        _averageDecodeUs.value = 0L
        _averageRenderUs.value = 0L
        _averageProcessingUs.value = 0L
        
        // Reset playback state
        _currentFrame.value = 0
        _isPlaying.value = false
        
        // Start in the fast interactive mode; the settled preview restores the receipt mode.
        applyDebayerMode(DebayerAlgorithm.BILINEAR)
        
        // Resolve cut bounds (1-based → 0-based)
        val cutIn = activeClipHolder.currentCutIn.value
        val cutOut = activeClipHolder.currentCutOut.value
        val effectiveStart = if (cutIn > 1) cutIn - 1 else 0
        val effectiveEnd = if (cutOut > 0 && cutOut <= metadata.frames) cutOut - 1 else -1
        
        // Update playback engine context
        playbackEngine.updateContext(
            PlaybackContext(
                clipHandle = details.nativeHandle,
                frameCount = metadata.frames,
                fps = metadata.fps,
                frameTimestamps = metadata.frameTimestamps,
                hasAudio = metadata.hasAudio,
                audioSampleRate = metadata.audioSampleRate,
                audioChannels = metadata.audioChannels,
                audioBytesPerSample = metadata.audioBytesPerSample,
                audioBufferSize = metadata.audioBufferSize,
                effectiveStartFrame = effectiveStart,
                effectiveEndFrame = effectiveEnd
            )
        )
        scheduleSettledStillPreview()
    }

    private fun onClipDeactivated() {
        playbackEngine.stop()
        // Drops the closed clip's handle and releases its audio track.
        playbackEngine.updateContext(null)
        lastPresentedFrame.value = null
        _currentFrame.value = 0
        _isPlaying.value = false
        cancelSettledStillPreview()
        decodeEmaUs = 0.0
        renderEmaUs = 0.0
        _averageDecodeUs.value = 0L
        _averageRenderUs.value = 0L  
        _averageProcessingUs.value = 0L
    }

    fun setCurrentFrame(currentFrame: Int) {
        val total = totalFrames.value
        if (total <= 0) return
        if (!_isPlaying.value) {
            scheduleSettledStillPreview()
        }
        val clamped = currentFrame.coerceIn(0, total - 1)
        _currentFrame.value = clamped
        if (!_isDropFrameMode.value) {
            _isDrawing.value = true
        }
        playbackEngine.onSeek(clamped)
    }

    fun togglePlayback() {
        val shouldPlay = !_isPlaying.value
        _isPlaying.value = shouldPlay
        if (shouldPlay) {
            cancelSettledStillPreview()
            // Interactive preview stays bilinear for predictable playback speed.
            applyDebayerMode(DebayerAlgorithm.BILINEAR)
            playbackEngine.play()
        } else {
            playbackEngine.pause()
            scheduleSettledStillPreview()
        }
    }

    fun stopPlayback() {
        playbackEngine.stop()
        _isPlaying.value = false
        scheduleSettledStillPreview()
    }

    fun changeDrawingStatus(status: Boolean) {
        _isDrawing.value = status
        if (!status && _isPlaying.value && !_isDropFrameMode.value) {
            playbackEngine.advanceFrameSequential()
        }
    }

    fun changeLoadingStatus(status: Boolean) {
        _isLoading.value = status
    }

    fun reportPresentedFrame(handle: Long, frameIndex: Int) {
        if (handle != 0L && activeClip.value?.nativeHandle == handle) {
            lastPresentedFrame.value = PresentedFrame(handle, frameIndex)
        }
    }

    fun presentedFrameFor(handle: Long): Int? =
        lastPresentedFrame.value?.takeIf { it.handle == handle }?.frameIndex

    /** Report a hard renderer/decode failure for the currently active RAW clip. */
    fun reportRawGpuHardFailure(handle: Long) {
        val details = activeClip.value ?: return
        if (handle == 0L || details.nativeHandle != handle) return
        rawGpuFailure.value = RawGpuFailureKey(details.guid, handle)
    }

    /** A new EGL context may retry a failure latched by the previous renderer. */
    fun prepareRawGpuRetry(handle: Long) {
        if (!experimentalRawGpuPreview.value || handle == 0L) return
        val failure = rawGpuFailure.value ?: return
        val details = activeClip.value ?: return
        if (handle == details.nativeHandle && failure.handle == handle &&
            failure.guid == details.guid
        ) {
            rawGpuFailure.compareAndSet(failure, null)
        }
    }

    fun isRawGpuReady(handle: Long): Boolean {
        val requirement = cpuProcessingPreviewRequirement.value
        val ready = rawGpuReady.value
        return !requirement.required && ready?.handle == handle &&
            ready.requirementRevision == requirement.revision
    }

    fun requiresCpuProcessingPreview(): Boolean =
        cpuProcessingPreviewRequirement.value.required

    /** Native found an active stage absent from GPU for this processing snapshot. */
    fun reportRawGpuRequiresCpuProcessing(handle: Long, processingVersion: Long) {
        val details = activeClip.value ?: return
        if (handle == 0L || details.nativeHandle != handle ||
            activeClipHolder.processingVersion.value != processingVersion
        ) return
        rawGpuNativeCpuFallback.value = RawGpuNativeCpuFallbackKey(
            details.guid,
            handle,
            processingVersion
        )
    }

    fun requiresRawGpuNativeCpuFallback(handle: Long, processingVersion: Long): Boolean {
        val details = activeClip.value ?: return false
        val fallback = rawGpuNativeCpuFallback.value ?: return false
        return handle != 0L && details.nativeHandle == handle &&
            fallback.guid == details.guid && fallback.handle == handle &&
            fallback.processingVersion == processingVersion
    }

    /** Clear an older context's hard failure once this clip produces a fresh GPU frame. */
    fun reportRawGpuSuccess(handle: Long) {
        val failure = rawGpuFailure.value ?: return
        val details = activeClip.value ?: return
        if (handle == details.nativeHandle && failure.handle == handle &&
            failure.guid == details.guid
        ) {
            rawGpuFailure.compareAndSet(failure, null)
        }
    }

    fun nextFrame() {
        if (currentFrame.value < totalFrames.value - 1) {
            playbackEngine.pause()
            _isPlaying.value = false
            setCurrentFrame(currentFrame.value + 1)
        }
    }

    fun previousFrame() {
        if (currentFrame.value > 0) {
            playbackEngine.pause()
            _isPlaying.value = false
            setCurrentFrame(currentFrame.value - 1)
        }
    }

    fun goToFirstFrame() {
        playbackEngine.pause()
        _isPlaying.value = false
        // Jump to Cut In (1-based → 0-based) if set, otherwise frame 0
        val cutIn = activeClipHolder.currentCutIn.value
        setCurrentFrame(if (cutIn > 1) cutIn - 1 else 0)
    }

    fun goToLastFrame() {
        playbackEngine.pause()
        _isPlaying.value = false
        // Jump to Cut Out (1-based → 0-based) if set, otherwise last frame
        val cutOut = activeClipHolder.currentCutOut.value
        val total = totalFrames.value
        val lastFrame = if (cutOut > 0 && cutOut <= total) cutOut - 1 else (total - 1).coerceAtLeast(0)
        setCurrentFrame(lastFrame)
    }

    fun setDropFrameMode(enabled: Boolean) {
        viewModelScope.launch {
            settingsRepository.setDropFrameMode(enabled)
        }
    }

    fun reportFrameTiming(decodeNs: Long, renderNs: Long) {
        val decodeUs = decodeNs / 1000.0
        val renderUs = renderNs / 1000.0

        if (!decodeUs.isNaN() && decodeUs.isFinite()) {
            decodeEmaUs = if (decodeEmaUs == 0.0) {
                decodeUs
            } else {
                decodeEmaUs * (1 - smoothing) + decodeUs * smoothing
            }
            _averageDecodeUs.value = decodeEmaUs.toLong()
        }

        if (!renderUs.isNaN() && renderUs.isFinite()) {
            renderEmaUs = if (renderEmaUs == 0.0) {
                renderUs
            } else {
                renderEmaUs * (1 - smoothing) + renderUs * smoothing
            }
            _averageRenderUs.value = renderEmaUs.toLong()
        }
        _averageProcessingUs.value = (decodeEmaUs + renderEmaUs).toLong()
    }

    override fun onCleared() {
        playbackEngine.stop()
        cancelSettledStillPreview()
        // Note: Native clip handle is managed by ActiveClipHolder, not here
        super.onCleared()
    }

    private fun onEngineFrame(frame: Int) {
        val total = totalFrames.value
        if (total <= 0) return
        val clamped = frame.coerceIn(0, total - 1)
        _currentFrame.value = clamped
        if (!_isDropFrameMode.value) {
            _isDrawing.value = true
        }
    }

    private fun onEnginePlaybackStopped() {
        _isPlaying.value = false
        scheduleSettledStillPreview()
    }

    private fun cancelSettledStillPreview() {
        stillPreviewGeneration++
        stillPreviewJob?.cancel()
        stillPreviewJob = null
        _settledStillPreview.value = false
    }

    private fun scheduleSettledStillPreview() {
        if (_isPlaying.value) return
        val handle = activeClip.value?.nativeHandle ?: return
        if (handle == 0L) return

        val generation = ++stillPreviewGeneration
        stillPreviewJob?.cancel()
        stillPreviewJob = null
        _settledStillPreview.value = false
        stillPreviewJob = viewModelScope.launch {
            delay(SETTLED_STILL_DELAY_MS)
            if (_isPlaying.value || generation != stillPreviewGeneration ||
                activeClip.value?.nativeHandle != handle
            ) {
                return@launch
            }

            val receiptDebayerMode = activeClipHolder.previewDebayerMode.value
            val configured = withContext(nativeDispatcher) {
                runCatching {
                    NativeLib.setDebayerMode(handle, receiptDebayerMode.nativeId)
                }.onFailure { error ->
                    Log.e(tag, "Could not enable settled still preview", error)
                }.isSuccess
            }
            if (configured && !_isPlaying.value &&
                generation == stillPreviewGeneration &&
                activeClip.value?.nativeHandle == handle
            ) {
                _settledStillPreview.value = true
                stillPreviewJob = null
            }
        }
    }

    private fun applyDebayerMode(mode: DebayerAlgorithm) {
        val handle = clipHandle.value
        if (handle == 0L) return
        scheduleDebayerMode(handle, mode.nativeId)
    }
    
    private fun scheduleDebayerMode(handle: Long, nativeId: Int) {
        viewModelScope.launch(nativeDispatcher) {
            runCatching {
                NativeLib.setDebayerMode(handle, nativeId)
            }
        }
    }

    private companion object {
        const val SETTLED_STILL_DELAY_MS = 250L
    }
}
