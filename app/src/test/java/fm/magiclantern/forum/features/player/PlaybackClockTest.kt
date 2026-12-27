package fm.magiclantern.forum.features.player

import org.junit.Assert.assertEquals
import org.junit.Test

class PlaybackClockTest {
    private val rates = floatArrayOf(23.976f, 25f, 29.97f, 50f, 59.94f)

    @Test
    fun frameFollowsElapsedTimeWithoutDrift() {
        for (fps in rates) {
            // One minute, then ten: the error stays under one frame
            for (seconds in intArrayOf(60, 600)) {
                val frame = frameAtElapsed(0, seconds * 1_000_000_000L, fps)
                assertEquals("$fps fps, $seconds s", seconds * fps.toDouble(), frame.toDouble(), 1.0)
            }
        }
    }

    @Test
    fun frameChangesExactlyWhenDue() {
        for (fps in rates) {
            for (frame in 101..4_000) {
                val dueNs = frameDueNs(100, frame, fps)
                assertEquals("$fps fps", frame, frameAtElapsed(100, dueNs, fps))
                assertEquals("$fps fps", frame - 1, frameAtElapsed(100, dueNs - 1_000, fps))
            }
        }
    }
}
