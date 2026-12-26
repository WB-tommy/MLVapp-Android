package fm.magiclantern.forum.features.clips.viewmodel

import android.net.Uri
import fm.magiclantern.forum.data.repository.PreparedClipFile
import fm.magiclantern.forum.domain.model.ClipPreview
import fm.magiclantern.forum.utils.MlvFileRole
import fm.magiclantern.forum.utils.dedupeAndSortByMlvFileRole
import fm.magiclantern.forum.utils.mlvClipStem
import fm.magiclantern.forum.utils.mlvFileRole
import fm.magiclantern.forum.utils.semanticDedupeKey
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.update

/** Groups imported .MLV/.M00… files into clips. Split from ClipListViewModel so it runs on the JVM. */
internal class ClipGrouper(private val _uiState: MutableStateFlow<ClipListUiState>) {

    private val pendingChunksByGuid = mutableMapOf<Long, List<PreparedClipFile>>()
    private val pendingChunksByStem = mutableMapOf<String, List<PreparedClipFile>>()

    fun mergePreparedFile(file: PreparedClipFile): PreparedFileMergeOutcome {
        return when (file.role) {
            MlvFileRole.BaseMlv, MlvFileRole.Mcraw -> {
                val pendingChunks = if (file.role == MlvFileRole.BaseMlv) {
                    dedupeAndSortPreparedFiles(
                        pendingChunksByGuid.remove(file.guid).orEmpty() +
                                pendingChunksByStem.remove(file.clipStem).orEmpty()
                    )
                } else {
                    emptyList()
                }
                var attachedChunks = 0
                _uiState.update { state ->
                    val result = mergePrimaryFileToPreview(state.clips, file, pendingChunks)
                    attachedChunks = result.attachedChunkCount
                    state.copy(clips = result.clips)
                }
                PreparedFileMergeOutcome(
                    attachedChunks = attachedChunks,
                    changedClipGuid = file.guid
                )
            }
            is MlvFileRole.Chunk -> {
                val existing = _uiState.value.clips
                val index = findExistingMlvClipIndexForChunk(existing, file)
                if (index >= 0) {
                    val changedClipGuid = existing[index].guid
                    var attachedChunks = 0
                    _uiState.update { state ->
                        val result = mergeChunksToExistingPreview(state.clips, file, listOf(file))
                        attachedChunks = result.attachedChunkCount
                        state.copy(clips = result.clips)
                    }
                    PreparedFileMergeOutcome(
                        attachedChunks = attachedChunks,
                        changedClipGuid = changedClipGuid
                    )
                } else {
                    val wasPending = isChunkPending(file)
                    storePendingChunk(file)
                    PreparedFileMergeOutcome(
                        pendingChunks = if (wasPending) 0 else 1
                    )
                }
            }
            MlvFileRole.Unsupported -> PreparedFileMergeOutcome()
        }
    }

    private fun mergePrimaryFileToPreview(
        existing: List<ClipPreview>,
        primary: PreparedClipFile,
        pendingChunks: List<PreparedClipFile>
    ): PreviewMergeResult {
        val index = existing.indexOfFirst { it.guid == primary.guid }
        if (index >= 0) {
            val current = existing[index]
            val attachedCount = countNewFileRoles(
                existingPairs = current.uris.zip(current.fileNames),
                newFiles = pendingChunks
            )
            val (uris, fileNames) = mergeFilePairs(
                existingPairs = current.uris.zip(current.fileNames),
                newFiles = listOf(primary) + pendingChunks
            )
            val updated = current.copy(
                displayName = if (primary.role == MlvFileRole.BaseMlv) primary.fileName else current.displayName,
                uris = uris,
                fileNames = fileNames,
                cameraModelId = current.cameraModelId.takeIf { it != 0 } ?: primary.cameraModelId,
                focusPixelMapName = current.focusPixelMapName.ifBlank { primary.focusPixelMapName },
                isMcraw = current.isMcraw || primary.isMcraw,
                dualIsoValid = primary.dualIsoValid,
                dualIsoAutoEnabled = primary.dualIsoAutoEnabled,
                originalBlackLevel = primary.originalBlackLevel,
                originalWhiteLevel = primary.originalWhiteLevel
            )
            return PreviewMergeResult(
                clips = existing.toMutableList().apply { set(index, updated) },
                attachedChunkCount = attachedCount
            )
        }
        val thumbnail = primary.thumbnail ?: return PreviewMergeResult(existing)
        val (uris, fileNames) = mergeFilePairs(
            existingPairs = emptyList(),
            newFiles = listOf(primary) + pendingChunks
        )
        val newPreview = ClipPreview(
            guid = primary.guid,
            displayName = primary.fileName,
            uris = uris,
            fileNames = fileNames,
            thumbnail = thumbnail,
            width = primary.width,
            height = primary.height,
            stretchFactorX = primary.stretchFactorX.takeIf { it > 0f } ?: 1.0f,
            stretchFactorY = primary.stretchFactorY.takeIf { it > 0f } ?: 1.0f,
            cameraModelId = primary.cameraModelId,
            focusPixelMapName = primary.focusPixelMapName,
            isMcraw = primary.isMcraw,
            dualIsoValid = primary.dualIsoValid,
            dualIsoAutoEnabled = primary.dualIsoAutoEnabled,
            originalBlackLevel = primary.originalBlackLevel,
            originalWhiteLevel = primary.originalWhiteLevel
        )
        return PreviewMergeResult(
            clips = existing + newPreview,
            attachedChunkCount = pendingChunks.size
        )
    }

    private fun mergeChunksToExistingPreview(
        existing: List<ClipPreview>,
        chunk: PreparedClipFile,
        chunks: List<PreparedClipFile>
    ): PreviewMergeResult {
        val index = findExistingMlvClipIndexForChunk(existing, chunk)
        if (index < 0) return PreviewMergeResult(existing)
        val current = existing[index]
        val attachedCount = countNewFileRoles(
            existingPairs = current.uris.zip(current.fileNames),
            newFiles = chunks
        )
        val (uris, fileNames) = mergeFilePairs(
            existingPairs = current.uris.zip(current.fileNames),
            newFiles = chunks
        )
        val updated = current.copy(uris = uris, fileNames = fileNames)
        return PreviewMergeResult(
            clips = existing.toMutableList().apply { set(index, updated) },
            attachedChunkCount = attachedCount
        )
    }

    private fun mergeFilePairs(
        existingPairs: List<Pair<Uri, String>>,
        newFiles: List<PreparedClipFile>
    ): Pair<List<Uri>, List<String>> {
        val mergedPairs = existingPairs + newFiles.map { it.uri to it.fileName }
        return mergedPairs
            .dedupeAndSortByMlvFileRole { (_, fileName) -> fileName }
            .unzip()
    }

    private fun countNewFileRoles(
        existingPairs: List<Pair<Uri, String>>,
        newFiles: List<PreparedClipFile>
    ): Int {
        val existingKeys = existingPairs
            .map { (_, fileName) -> mlvFileRole(fileName).semanticDedupeKey(fileName) }
            .toSet()
        return newFiles
            .distinctBy { it.role.semanticDedupeKey(it.fileName) }
            .count { it.role is MlvFileRole.Chunk && it.role.semanticDedupeKey(it.fileName) !in existingKeys }
    }

    private fun dedupeAndSortPreparedFiles(files: List<PreparedClipFile>): List<PreparedClipFile> {
        return files.dedupeAndSortByMlvFileRole { it.fileName }
    }

    private fun findExistingMlvClipIndexForChunk(
        existing: List<ClipPreview>,
        chunk: PreparedClipFile
    ): Int {
        return existing.indexOfFirst { preview ->
            !preview.isMcraw && if (chunk.guid != 0L) {
                preview.guid == chunk.guid
            } else {
                // Unreadable GUID: the name is all we have.
                preview.fileNames.any { fileName ->
                    mlvFileRole(fileName) == MlvFileRole.BaseMlv &&
                            mlvClipStem(fileName) == chunk.clipStem
                }
            }
        }
    }

    private fun isChunkPending(chunk: PreparedClipFile): Boolean {
        val key = chunk.role.semanticDedupeKey(chunk.fileName)
        return pendingChunksByStem[chunk.clipStem].orEmpty()
            .any { it.role.semanticDedupeKey(it.fileName) == key } ||
                (chunk.guid != 0L && pendingChunksByGuid[chunk.guid].orEmpty()
                    .any { it.role.semanticDedupeKey(it.fileName) == key })
    }

    private fun storePendingChunk(chunk: PreparedClipFile) {
        // By name only when the GUID is unreadable, so a known GUID never matches another recording.
        if (chunk.guid != 0L) {
            pendingChunksByGuid[chunk.guid] = dedupeAndSortPreparedFiles(
                pendingChunksByGuid[chunk.guid].orEmpty() + chunk
            )
        } else {
            pendingChunksByStem[chunk.clipStem] = dedupeAndSortPreparedFiles(
                pendingChunksByStem[chunk.clipStem].orEmpty() + chunk
            )
        }
    }
}

internal data class PreparedFileMergeOutcome(
    val attachedChunks: Int = 0,
    val pendingChunks: Int = 0,
    val changedClipGuid: Long? = null
)

private data class PreviewMergeResult(
    val clips: List<ClipPreview>,
    val attachedChunkCount: Int = 0
)
