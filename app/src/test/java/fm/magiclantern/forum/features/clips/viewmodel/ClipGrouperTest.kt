package fm.magiclantern.forum.features.clips.viewmodel

import android.net.Uri
import androidx.compose.ui.graphics.ImageBitmap
import fm.magiclantern.forum.data.repository.PreparedClipFile
import fm.magiclantern.forum.utils.mlvFileRole
import kotlinx.coroutines.flow.MutableStateFlow
import org.junit.Assert.assertEquals
import org.junit.Test
import org.mockito.Mockito.mock

class ClipGrouperTest {
    private val state = MutableStateFlow(ClipListUiState())
    private val grouper = ClipGrouper(state)
    private val uris = mutableMapOf<String, Uri>()

    /** [path] is "folder/name"; only the name reaches the app, the folder just tells Uris apart. */
    private fun add(path: String, guid: Long): PreparedFileMergeOutcome {
        val name = path.substringAfterLast('/')
        return grouper.mergePreparedFile(
            PreparedClipFile(
                uri = uris.getOrPut(path) { mock(Uri::class.java) },
                fileName = name,
                guid = guid,
                role = mlvFileRole(name),
                thumbnail = mock(ImageBitmap::class.java)
            )
        )
    }

    /** Each clip as the list of imported paths it holds, in order. */
    private fun clips(): List<List<String>> = state.value.clips.map { clip ->
        clip.uris.map { uri -> uris.entries.first { it.value === uri }.key }
    }

    @Test
    fun `single file makes one clip`() {
        add("a/x.MLV", 1)
        assertEquals(listOf(listOf("a/x.MLV")), clips())
    }

    @Test
    fun `chunks attach in order`() {
        add("a/x.MLV", 1)
        add("a/x.M00", 1)
        val outcome = add("a/x.M01", 1)
        assertEquals(1, outcome.attachedChunks)
        assertEquals(listOf(listOf("a/x.MLV", "a/x.M00", "a/x.M01")), clips())
    }

    @Test
    fun `chunks picked before the base and out of order are sorted`() {
        assertEquals(1, add("a/x.M01", 1).pendingChunks)
        add("a/x.M00", 1)
        assertEquals(emptyList<List<String>>(), clips())
        assertEquals(2, add("a/x.MLV", 1).attachedChunks)
        assertEquals(listOf(listOf("a/x.MLV", "a/x.M00", "a/x.M01")), clips())
    }

    @Test
    fun `picking a chunk twice does not duplicate it`() {
        add("a/x.M00", 1)
        assertEquals(0, add("a/x.M00", 1).pendingChunks)
        add("a/x.MLV", 1)
        assertEquals(0, add("a/x.M00", 1).attachedChunks)
        assertEquals(listOf(listOf("a/x.MLV", "a/x.M00")), clips())
    }

    @Test
    fun `same base name in two folders keeps each chunk with its own guid`() {
        add("a/x.MLV", 1)
        add("b/x.MLV", 2)
        add("b/x.M00", 2)
        add("a/x.M00", 1)
        assertEquals(listOf(listOf("a/x.MLV", "a/x.M00"), listOf("b/x.MLV", "b/x.M00")), clips())
    }

    @Test
    fun `same base name in two folders with chunks picked first`() {
        add("a/x.M00", 1)
        add("b/x.M00", 2)
        add("b/x.M01", 2)
        add("a/x.MLV", 1)
        assertEquals(listOf(listOf("a/x.MLV", "a/x.M00")), clips())
        add("b/x.MLV", 2)
        assertEquals(
            listOf(listOf("a/x.MLV", "a/x.M00"), listOf("b/x.MLV", "b/x.M00", "b/x.M01")),
            clips()
        )
    }

    @Test
    fun `chunk of another recording stays pending despite a matching name`() {
        add("a/x.MLV", 1)
        assertEquals(1, add("b/x.M00", 2).pendingChunks)
        assertEquals(listOf(listOf("a/x.MLV")), clips())
    }

    @Test
    fun `chunk with an unreadable guid falls back to the name`() {
        add("a/x.M00", 0)
        add("a/x.MLV", 1)
        add("a/x.M01", 0)
        assertEquals(listOf(listOf("a/x.MLV", "a/x.M00", "a/x.M01")), clips())
    }

    @Test
    fun `same guid with different names is one clip`() {
        add("a/x.MLV", 1)
        add("a/renamed.M00", 1)
        add("b/copy.MLV", 1)
        assertEquals(listOf(listOf("a/x.MLV", "a/renamed.M00")), clips())
    }

    @Test
    fun `missing middle chunk still attaches the others`() {
        add("a/x.MLV", 1)
        add("a/x.M02", 1)
        add("a/x.M00", 1)
        assertEquals(listOf(listOf("a/x.MLV", "a/x.M00", "a/x.M02")), clips())
    }

    @Test
    fun `extension case is ignored`() {
        add("a/x.m01", 1)
        add("a/x.Mlv", 1)
        add("a/x.M00", 1)
        assertEquals(listOf(listOf("a/x.Mlv", "a/x.M00", "a/x.m01")), clips())
    }

    @Test
    fun `orphan chunk makes no clip and does not join another recording`() {
        add("a/x.M00", 7)
        add("a/y.MLV", 1)
        add("b/x.MLV", 2)
        assertEquals(listOf(listOf("a/y.MLV"), listOf("b/x.MLV")), clips())
    }

    @Test
    fun `mcraw next to mlv takes no chunks`() {
        add("a/x.mcraw", 5)
        add("a/x.M00", 1)
        add("a/x.M01", 0)
        assertEquals(listOf(listOf("a/x.mcraw")), clips())
        add("a/x.MLV", 1)
        assertEquals(listOf(listOf("a/x.mcraw"), listOf("a/x.MLV", "a/x.M00", "a/x.M01")), clips())
    }
}
