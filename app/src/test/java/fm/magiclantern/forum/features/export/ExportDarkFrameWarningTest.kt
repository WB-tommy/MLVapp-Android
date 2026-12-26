package fm.magiclantern.forum.features.export

import fm.magiclantern.forum.domain.model.ClipGradingData
import fm.magiclantern.forum.domain.model.RawCorrectionSettings
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ExportDarkFrameWarningTest {

    private fun grading(mode: Int) =
        ClipGradingData(rawCorrection = RawCorrectionSettings(darkFrameEnabled = mode))

    @Test
    fun `warns only when a queued clip uses an external dark frame`() {
        val snapshot = mapOf(1L to grading(0), 2L to grading(1), 3L to grading(2))

        assertTrue(ExportPayloadBuilder.usesExternalDarkFrame(listOf(1L, 2L), snapshot))
        // Off, internal, never-opened, and an external clip that is not queued.
        assertFalse(ExportPayloadBuilder.usesExternalDarkFrame(listOf(1L, 3L, 4L), snapshot))
    }
}
