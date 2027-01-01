package fm.magiclantern.forum.data.repository

import android.content.ContentResolver
import android.content.Context
import android.database.Cursor
import android.net.Uri
import android.provider.OpenableColumns
import android.util.Log
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import dagger.hilt.android.qualifiers.ApplicationContext
import fm.magiclantern.forum.FocusPixelManager
import fm.magiclantern.forum.data.ClipMetaData
import fm.magiclantern.forum.domain.model.ClipPreview
import fm.magiclantern.forum.domain.model.RawCorrectionSettings
import fm.magiclantern.forum.features.settings.viewmodel.SettingsRepository
import fm.magiclantern.forum.nativeInterface.NativeLib
import fm.magiclantern.forum.utils.MlvFileRole
import fm.magiclantern.forum.utils.formatDuration
import fm.magiclantern.forum.utils.formatShutter
import fm.magiclantern.forum.utils.isImportableClipFile
import fm.magiclantern.forum.utils.mlvClipStem
import fm.magiclantern.forum.utils.mlvFileRole
import fm.magiclantern.forum.utils.sortedByMlvFileRole
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.util.Locale
import javax.inject.Inject
import javax.inject.Singleton

/**
 * Repository for managing clip data and native operations.
 *
 * This is a singleton managed by Hilt to ensure consistent state across the app.
 */
@Singleton
open class ClipRepository @Inject constructor(
    @ApplicationContext private val appContext: Context,
    private val settingsRepository: SettingsRepository
) {
    private val contentResolver: ContentResolver = appContext.contentResolver
    private val focusPixelManager: FocusPixelManager = FocusPixelManager

    open suspend fun prepareClipFile(
        uri: Uri,
        cacheSizeMiB: Long,
        cpuCores: Int
    ): PreparedClipFile? = withContext(Dispatchers.IO) {
        val fileName = resolveFileName(uri) ?: return@withContext null
        val role = mlvFileRole(fileName)
        if (!role.isImportableClipFile()) return@withContext null

        if (role is MlvFileRole.Chunk) {
            val guid = runCatching {
                contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                    NativeLib.probeMlvGuid(pfd.detachFd(), fileName)
                } ?: 0L
            }.getOrDefault(0L)
            Log.d(
                "ClipRepository",
                "Prepared chunk $fileName stem=${mlvClipStem(fileName)} guid=$guid"
            )
            return@withContext PreparedClipFile(
                uri = uri,
                fileName = fileName,
                guid = guid,
                role = role
            )
        }

        val preview = runCatching {
            contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                val fd = pfd.detachFd()
                NativeLib.openClipForPreview(
                    fd,
                    fileName,
                    cacheSizeMiB,
                    cpuCores,
                    settingsRepository.experimentalMcrawParallelDecoder.value
                )
            }
            }.getOrNull() ?: return@withContext null

        Log.d(
            "ClipRepository",
            "Prepared base ${fileName} stem=${mlvClipStem(fileName)} guid=${preview.guid}"
        )
        PreparedClipFile(
            uri = uri,
            fileName = fileName,
            guid = preview.guid,
            role = role,
            width = preview.width,
            height = preview.height,
            thumbnail = preview.thumbnail.asImageBitmap(),
            stretchFactorX = preview.stretchFactorX,
            stretchFactorY = preview.stretchFactorY,
            cameraModelId = preview.cameraModelId,
            focusPixelMapName = preview.focusPixelMapName,
            dualIsoValid = preview.dualIsoValid,
            dualIsoAutoEnabled = preview.dualIsoAutoEnabled,
            originalBlackLevel = preview.originalBlackLevel,
            originalWhiteLevel = preview.originalWhiteLevel
        )
    }

    /**
     * Load clip from a ClipPreview and return full ClipDetails with domain models.
     * This is the preferred method for new code - returns domain types directly.
     *
     * [onClipOpened] gets the native handle as soon as it exists, so the caller can
     * close it if this call fails or is cancelled and never returns it.
     */
    suspend fun loadClipAsDetails(
        preview: ClipPreview,
        cacheSizeMiB: Long,
        cpuCores: Int,
        onClipOpened: (Long) -> Unit
    ): ClipDetailsLoadResult = withContext(Dispatchers.IO) {
        val nativeMetadata = openNativeClip(preview, cacheSizeMiB, cpuCores)
            ?: return@withContext ClipDetailsLoadResult(null, null)
        onClipOpened(nativeMetadata.nativeHandle)
        describeClip(preview, nativeMetadata)
    }

    // Open for tests, like describeClip: both need the native library.
    protected open fun openNativeClip(
        preview: ClipPreview,
        cacheSizeMiB: Long,
        cpuCores: Int
    ): ClipMetaData? {
        val sortedUrisAndNames =
            preview.uris.zip(preview.fileNames).sortedByMlvFileRole { (_, fileName) -> fileName }

        val fileDescriptors = sortedUrisAndNames.mapNotNull { (uri, _) ->
            runCatching {
                contentResolver.openFileDescriptor(uri, "r")?.use { pfd -> pfd.detachFd() }
            }.getOrNull()
        }.toIntArray()

        if (fileDescriptors.isEmpty()) {
            return null
        }

        val primaryFileName = sortedUrisAndNames.firstOrNull()?.second ?: preview.displayName

        return NativeLib.openClip(
            fileDescriptors,
            primaryFileName,
            cacheSizeMiB,
            cpuCores,
            settingsRepository.experimentalMcrawParallelDecoder.value
        )
    }

    protected open fun describeClip(
        preview: ClipPreview,
        nativeMetadata: ClipMetaData
    ): ClipDetailsLoadResult {
        val nativeHandle = nativeMetadata.nativeHandle
        val requiredFocusPixelMap = buildFocusPixelRequirementForPreview(
            nativeHandle = nativeHandle,
            clipGuid = preview.guid,
            isMcraw = preview.isMcraw
        )

        val audioBytesPerSample = NativeLib.getAudioBytesPerSample(nativeHandle)
        val audioBufferSize = NativeLib.getAudioBufferSize(nativeHandle)
        val timestamps = NativeLib.getVideoFrameTimestamps(nativeHandle) ?: LongArray(0)

        val aperture = if (nativeMetadata.apertureHundredths > 0) {
            String.format(Locale.US, "ƒ/%.1f", nativeMetadata.apertureHundredths / 100.0)
        } else ""

        val focalLength = if (nativeMetadata.focalLengthMm > 0) {
            String.format(Locale.US, "%d mm", nativeMetadata.focalLengthMm)
        } else ""

        val hasAudio = nativeMetadata.hasAudio &&
                nativeMetadata.audioChannels > 0 &&
                nativeMetadata.audioSampleRate > 0 &&
                audioBytesPerSample > 0 &&
                audioBufferSize > 0L

        val focusPixelMapName = NativeLib.getFpmName(nativeHandle)
        val derivedCameraModelId = preview.cameraModelId.takeIf { it != 0 }
            ?: focusPixelMapName.substringBefore('_').toIntOrNull(16) ?: 0

        // Build domain ClipMetadata
        val metadata = fm.magiclantern.forum.domain.model.ClipMetadata(
            cameraName = nativeMetadata.cameraName,
            lens = nativeMetadata.lens,
            cameraModelId = derivedCameraModelId,
            frames = nativeMetadata.frames,
            fps = nativeMetadata.fps,
            duration = formatDuration(nativeMetadata.frames, nativeMetadata.fps),
            bitDepth = nativeMetadata.losslessBpp,
            iso = nativeMetadata.iso,
            dualISO = nativeMetadata.dualIsoValid,
            dualIsoAutoEnabled = nativeMetadata.dualIsoAutoEnabled,
            shutterUs = nativeMetadata.shutterUs,
            shutter = formatShutter(nativeMetadata.shutterUs, nativeMetadata.fps),
            aperture = aperture,
            focalLength = focalLength,
            createdDate = String.format(
                Locale.US, "%04d-%02d-%02d %02d:%02d:%02d",
                nativeMetadata.year, nativeMetadata.month, nativeMetadata.day,
                nativeMetadata.hour, nativeMetadata.min, nativeMetadata.sec
            ),
            frameTimestamps = timestamps,
            hasAudio = hasAudio,
            audioChannels = if (hasAudio) nativeMetadata.audioChannels else 0,
            audioSampleRate = if (hasAudio) nativeMetadata.audioSampleRate else 0,
            audioBytesPerSample = if (hasAudio) audioBytesPerSample else 0,
            audioBufferSize = if (hasAudio) audioBufferSize else 0L,
            originalBlackLevel = nativeMetadata.originalBlackLevel,
            originalWhiteLevel = nativeMetadata.originalWhiteLevel,
            whiteBalanceKelvin = nativeMetadata.whiteBalanceKelvin,
            whiteBalanceTint = nativeMetadata.whiteBalanceTint,
            isMcraw = nativeMetadata.isMcraw,
            focusPixelMapName = focusPixelMapName
        )

        // Update preview with loaded data
        val updatedPreview = preview.copy(
            cameraModelId = derivedCameraModelId,
            focusPixelMapName = focusPixelMapName,
            dualIsoValid = nativeMetadata.dualIsoValid,
            dualIsoAutoEnabled = nativeMetadata.dualIsoAutoEnabled,
            originalBlackLevel = nativeMetadata.originalBlackLevel,
            originalWhiteLevel = nativeMetadata.originalWhiteLevel
        )

        // Auto-detect focus pixel mode for eligible clips
        val detectedFocusMode = NativeLib.checkCameraModel(nativeHandle)
        val initialRawCorrection = RawCorrectionSettings(
            enabled = true,
            focusPixels = detectedFocusMode,
            // Desktop auto-enables only when valid DISO metadata resolves to
            // two distinct exposure ISOs.
            dualIso = if (nativeMetadata.dualIsoAutoEnabled) 1 else 0,
            dualIsoBlack = nativeMetadata.originalBlackLevel,
            dualIsoWhite = nativeMetadata.originalWhiteLevel
        )

        val clipDetails = fm.magiclantern.forum.domain.model.ClipDetails(
            preview = updatedPreview,
            metadata = metadata,
            nativeHandle = nativeHandle,
            processing = fm.magiclantern.forum.domain.model.ClipProcessingData(
                stretchFactorX = preview.stretchFactorX,
                stretchFactorY = preview.stretchFactorY
            ),
            grading = fm.magiclantern.forum.domain.model.ClipGradingData(
                rawCorrection = initialRawCorrection
            )
        )

        return ClipDetailsLoadResult(
            details = clipDetails,
            focusPixelRequirement = requiredFocusPixelMap
        )
    }

    private fun buildFocusPixelRequirementForPreview(
        nativeHandle: Long,
        clipGuid: Long,
        isMcraw: Boolean
    ): FocusPixelRequirement? {
        if (isMcraw || nativeHandle == 0L) return null
        val focusMode = NativeLib.checkCameraModel(nativeHandle)
        if (focusMode == 0) return null
        NativeLib.setFixRawMode(nativeHandle, true)
        NativeLib.setFocusPixelMode(nativeHandle, focusMode)
        val requiredMap = NativeLib.getFpmName(nativeHandle)
        if (requiredMap.isBlank()) return null
        val resolved = focusPixelManager.ensureFocusPixelMap(appContext, requiredMap)
        return if (resolved) null else FocusPixelRequirement(clipGuid, requiredMap)
    }

    fun ensureFocusPixelMap(fileName: String): Boolean =
        focusPixelManager.ensureFocusPixelMap(appContext, fileName)

    open suspend fun downloadFocusPixelMap(fileName: String): Boolean =
        focusPixelManager.downloadFocusPixelMap(appContext, fileName)

    suspend fun downloadFocusPixelMapsForCamera(
        cameraId: String
    ): FocusPixelManager.DownloadAllResult =
        focusPixelManager.downloadFocusPixelMapsForCamera(appContext, cameraId)

    fun focusPixelExists(mapName: String): Boolean {
        return focusPixelManager.ensureFocusPixelMap(appContext, mapName)
    }

    fun refreshFocusPixelMap(handle: Long) {
        NativeLib.refreshFocusPixelMap(handle)
    }

    fun refreshFocusPixel(handle: Long) {
        refreshFocusPixelMap(handle)
    }

    private fun buildFocusPixelRequirement(
        nativeHandle: Long,
        clipGuid: Long
    ): FocusPixelRequirement? {
        if (nativeHandle == 0L) return null
        val focusMode = NativeLib.checkCameraModel(nativeHandle)
        if (focusMode == 0) return null
        NativeLib.setFixRawMode(nativeHandle, true)
        NativeLib.setFocusPixelMode(nativeHandle, focusMode)
        val requiredMap = NativeLib.getFpmName(nativeHandle)
        if (requiredMap.isBlank()) {
            return null
        }
        val resolved = focusPixelManager.ensureFocusPixelMap(appContext, requiredMap)
        return if (resolved) {
            null
        } else {
            FocusPixelRequirement(
                clipGuid = clipGuid,
                requiredFile = requiredMap
            )
        }
    }

    private fun resolveFileName(uri: Uri): String? {
        var result: String? = uri.lastPathSegment
        query(uri) { cursor ->
            if (cursor.moveToFirst()) {
                val nameIndex = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                if (nameIndex != -1) {
                    result = cursor.getString(nameIndex)
                }
            }
        }
        return result
    }

    private inline fun query(uri: Uri, block: (Cursor) -> Unit) {
        contentResolver.query(uri, null, null, null, null)?.use { cursor ->
            block(cursor)
        }
    }
}

data class PreparedClipFile(
    val uri: Uri,
    val fileName: String,
    val guid: Long,
    val role: MlvFileRole,
    val clipStem: String = mlvClipStem(fileName),
    val width: Int = 0,
    val height: Int = 0,
    val thumbnail: ImageBitmap? = null,
    val stretchFactorX: Float = 1.0f,
    val stretchFactorY: Float = 1.0f,
    val cameraModelId: Int = 0,
    val focusPixelMapName: String = "",
    val dualIsoValid: Boolean = false,
    val dualIsoAutoEnabled: Boolean = false,
    val originalBlackLevel: Int = 4096,
    val originalWhiteLevel: Int = 65013
) {
    val isMcraw: Boolean
        get() = role == MlvFileRole.Mcraw
}

data class FocusPixelRequirement(
    val clipGuid: Long,
    val requiredFile: String
)

/**
 * Result of loading a clip as ClipDetails (domain model).
 */
data class ClipDetailsLoadResult(
    val details: fm.magiclantern.forum.domain.model.ClipDetails?,
    val focusPixelRequirement: FocusPixelRequirement?
)
