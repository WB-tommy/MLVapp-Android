package fm.magiclantern.forum

import java.io.File
import java.io.IOException
import java.io.InputStream
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class FocusPixelManagerTest {

    @get:Rule
    val folder = TemporaryFolder()

    @Test
    fun `only plain file names are accepted`() {
        assertTrue(FocusPixelManager.isSafeMapName("80000331_1808x1006.fpm"))
        listOf("", "../a.fpm", "a/b.fpm", "a\\b.fpm", "..", "/etc/a.fpm").forEach {
            assertFalse(it, FocusPixelManager.isSafeMapName(it))
        }
    }

    @Test
    fun `complete download replaces the destination and leaves no temp file`() {
        val destination = File(folder.root, "map.fpm").apply { writeText("old") }

        FocusPixelManager.writeViaTempFile("new".byteInputStream(), destination)

        assertEquals("new", destination.readText())
        assertArrayEquals(arrayOf("map.fpm"), folder.root.list())
    }

    @Test
    fun `failed download creates no destination and no temp file`() {
        val failing = object : InputStream() {
            private var sent = false
            override fun read(): Int {
                if (sent) throw IOException("connection lost")
                sent = true
                return 'x'.code
            }
        }

        assertThrows(IOException::class.java) {
            FocusPixelManager.writeViaTempFile(failing, File(folder.root, "map.fpm"))
        }
        assertArrayEquals(emptyArray<String>(), folder.root.list())
    }

    @Test
    fun `stale temp files are removed and finished maps kept`() {
        folder.newFile("map.fpm")
        folder.newFile("map.fpm.123.tmp")

        FocusPixelManager.deleteStaleDownloads(folder.root)

        assertArrayEquals(arrayOf("map.fpm"), folder.root.list())
    }
}
