package fm.magiclantern.forum.features.export

import android.content.ContentResolver
import android.content.Context
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.util.Log
import androidx.documentfile.provider.DocumentFile
import fm.magiclantern.forum.features.export.model.ExportClipPayload
import fm.magiclantern.forum.features.export.model.ExportCodec
import fm.magiclantern.forum.features.export.model.ExportOptions
import fm.magiclantern.forum.features.export.model.ExportSettings
import fm.magiclantern.forum.features.export.model.ProgressListener
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.mockito.ArgumentMatchers.any
import org.mockito.ArgumentMatchers.anyString
import org.mockito.MockedStatic
import org.mockito.Mockito.mock
import org.mockito.Mockito.mockStatic
import org.mockito.Mockito.`when`
import java.io.ByteArrayOutputStream
import java.io.File

class ExportExecutorCleanupTest {
    @get:Rule
    val temp = TemporaryFolder()

    /** In-memory SAF tree. */
    private class Node(val name: String, val isDir: Boolean, val parent: Node?) {
        val children = mutableListOf<Node>()
        val document: DocumentFile = mock(DocumentFile::class.java)
        val uri: Uri = mock(Uri::class.java)

        init {
            `when`(document.name).thenReturn(name)
            `when`(document.uri).thenReturn(uri)
            `when`(document.exists()).thenReturn(true)
            `when`(document.isDirectory).thenReturn(isDir)
            `when`(document.findFile(anyString())).thenAnswer { call ->
                children.firstOrNull { it.name == call.arguments[0] }?.document
            }
            `when`(document.createFile(anyString(), anyString())).thenAnswer { call ->
                add(call.arguments[1] as String).document
            }
            `when`(document.createDirectory(anyString())).thenAnswer { call ->
                add(call.arguments[0] as String, isDir = true).document
            }
            `when`(document.delete()).thenAnswer { parent!!.children.remove(this) }
        }

        fun add(name: String, isDir: Boolean = false) =
            Node(name, isDir, this).also { children += it }

        fun paths(prefix: String = ""): Set<String> = children.flatMap {
            if (it.isDir) listOf("$prefix${it.name}/") + it.paths("$prefix${it.name}/")
            else listOf("$prefix${it.name}")
        }.toSet()
    }

    private val output = Node("out", isDir = true, parent = null)
    private lateinit var filesDir: File
    private lateinit var cacheDir: File
    private lateinit var log: MockedStatic<Log>
    private lateinit var documents: MockedStatic<DocumentFile>

    @Before
    fun setUp() {
        filesDir = temp.newFolder("files")
        cacheDir = temp.newFolder("cache")
        log = mockStatic(Log::class.java)
        documents = mockStatic(DocumentFile::class.java)
        documents.`when`<DocumentFile> { DocumentFile.fromTreeUri(any(), any()) }
            .thenReturn(output.document)
    }

    @After
    fun tearDown() {
        documents.close()
        log.close()
    }

    /** Runs one export; [native] plays the part of the JNI exporter. */
    private fun export(
        codec: ExportCodec,
        fileName: String = "clip1.MLV",
        native: (ExportOptions, ExportFdProvider?) -> Unit
    ): Throwable? {
        val resolver = mock(ContentResolver::class.java)
        val descriptor = mock(ParcelFileDescriptor::class.java)
        `when`(resolver.openFileDescriptor(any(), anyString())).thenReturn(descriptor)
        `when`(resolver.openOutputStream(any(), anyString())).thenAnswer { ByteArrayOutputStream() }
        val engine = object : NativeExportEngine {
            override fun export(
                memSize: Long,
                cpuCores: Int,
                clipFds: IntArray,
                options: ExportOptions,
                progressListener: ProgressListener,
                fileProvider: ExportFdProvider?
            ) = native(options, fileProvider)

            override fun cancel() = Unit
        }
        val executor = ExportExecutor(
            context = mock(Context::class.java),
            contentResolver = resolver,
            filesDir = filesDir,
            cacheDir = cacheDir,
            cacheSizeMiB = 1,
            cpuCores = 1,
            exportSettings = ExportSettings(codec = codec),
            nativeExportEngine = engine,
            callbacks = mock(ExportExecutor.Callbacks::class.java)
        )
        val clip = ExportClipPayload(fileName, fileName, listOf(mock(Uri::class.java)))
        return runCatching { runBlocking { executor.run(listOf(clip), mock(Uri::class.java)) } }
            .exceptionOrNull()
    }

    private fun wav(name: String, dir: File = filesDir) = File(dir, name).apply { writeText("pcm") }

    private fun names(dir: File) = dir.list()!!.toSet()

    /** Temp audio belonging to other clips whose names start with "clip1". */
    private fun otherClipsAudio(): Set<String> {
        val others = setOf("clip10.wav", "clip1_b.wav", "clip10_1_24-01-02_0001_C0000.wav")
        others.forEach { wav(it) }
        wav("clip10.wav", cacheDir)
        return others
    }

    private fun assertOtherAudioKept(others: Set<String>) {
        assertEquals(others, names(filesDir))
        assertEquals(setOf("clip10.wav"), names(cacheDir))
    }

    @Test
    fun `failed container export deletes only what it created`() {
        output.add("clip1.mov.bak")
        output.add("clip10.mov")
        val others = otherClipsAudio()

        val failure = export(ExportCodec.PRORES) { _, provider ->
            wav("clip1.wav")
            provider!!.openContainerFd("clip1.mov")
            error("disk full")
        }

        assertTrue(failure is IllegalStateException)
        assertEquals(setOf("clip1.mov.bak", "clip10.mov"), output.paths())
        assertOtherAudioKept(others)
    }

    @Test
    fun `successful export removes only its own temp audio`() {
        val others = otherClipsAudio()

        val failure = export(ExportCodec.PRORES) { _, provider ->
            wav("clip1.wav")
            provider!!.openContainerFd("clip1.mov")
        }

        assertEquals(null, failure)
        assertEquals(setOf("clip1.mov"), output.paths())
        assertOtherAudioKept(others)
    }

    @Test
    fun `cancelled sequence export removes the folder it created`() {
        output.add("clip10", isDir = true).add("clip10_000000.dng")
        val others = otherClipsAudio()

        val failure = export(ExportCodec.CINEMA_DNG) { _, provider ->
            wav("clip1.wav")
            provider!!.openFrameFd(0, "clip1_000000.dng")
            throw CancellationException("user")
        }

        assertTrue(failure is CancellationException)
        assertEquals(setOf("clip10/", "clip10/clip10_000000.dng"), output.paths())
        assertOtherAudioKept(others)
    }

    @Test
    fun `failed sequence export keeps a folder and frames that already existed`() {
        output.add("clip1", isDir = true).add("holiday.dng")

        export(ExportCodec.CINEMA_DNG) { _, provider ->
            provider!!.openFrameFd(0, "clip1_000000.dng")
            error("boom")
        }

        assertEquals(setOf("clip1/", "clip1/holiday.dng"), output.paths())
    }

    @Test
    fun `sequence export moves its own audio and not a longer-named clip's`() {
        val others = otherClipsAudio()

        val failure = export(ExportCodec.CINEMA_DNG) { _, provider ->
            wav("clip1_1_24-01-02_0001_C0000.wav")
            provider!!.openFrameFd(0, "clip1_000000.dng")
        }

        assertEquals(null, failure)
        assertEquals(
            setOf("clip1/", "clip1/clip1_000000.dng", "clip1/clip1_1_24-01-02_0001_C0000.wav"),
            output.paths()
        )
        assertOtherAudioKept(others)
    }

    @Test
    fun `audio only export takes its own wav`() {
        val others = otherClipsAudio()

        val failure = export(ExportCodec.AUDIO_ONLY, "shot.v2.MLV") { _, _ -> wav("shot.v2.wav") }

        assertEquals(null, failure)
        assertEquals(setOf("shot.v2.wav"), output.paths())
        assertOtherAudioKept(others)
    }

    @Test
    fun `audio only export of a clip without audio does not borrow another clip's`() {
        val others = otherClipsAudio()

        val failure = export(ExportCodec.AUDIO_ONLY) { _, _ -> }

        assertTrue(failure is IllegalStateException)
        assertEquals(emptySet<String>(), output.paths())
        assertOtherAudioKept(others)
    }

    @Test
    fun `cancelled audio only export deletes its temp audio and nothing else`() {
        output.add("clip10.wav")
        val others = otherClipsAudio()

        val failure = export(ExportCodec.AUDIO_ONLY) { _, _ ->
            wav("clip1.wav")
            throw CancellationException("user")
        }

        assertTrue(failure is CancellationException)
        assertEquals(setOf("clip10.wav"), output.paths())
        assertOtherAudioKept(others)
    }
}
