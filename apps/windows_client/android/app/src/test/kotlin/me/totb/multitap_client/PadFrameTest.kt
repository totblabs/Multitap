package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

// PadFrame.kt without a device (pad-frame-v1).
class PadFrameTest {
    private fun goes(rotation: Int, x: Float, y: Float) = PadTurn.of(rotation).let { it.x(x, y).toInt() to it.y(x, y).toInt() }

    @Test fun aGalaxyTabInItsCoverGoesAsTheFingerDoes() {
        // Its screen stands on its side (Surface.ROTATION_90), the trackpad says down for right, left for down: as the owner saw it, and as
        // it is written down for a Tab S11 Ultra.
        assertEquals("right", 10 to 0, goes(1, 0f, 10f))
        assertEquals("down", 0 to 10, goes(1, -10f, 0f))
        assertEquals("left", -10 to 0, goes(1, 0f, -10f))
        assertEquals("up", 0 to -10, goes(1, 10f, 0f))
    }

    @Test fun thePadIsTurnedBackHoweverTheScreenStands() {
        // Upright the panel's way is the person's.
        assertEquals("upright", 10 to 3, goes(0, 10f, 3f))
        // Upside down everything comes the other way round.
        assertEquals("upside down", 10 to 3, goes(2, -10f, -3f))
        // On its other side it says up for right, right for down.
        assertEquals("right", 10 to 0, goes(3, 0f, -10f))
        assertEquals("down", 0 to 10, goes(3, 10f, 0f))
        // Nothing else than a turn: no way is longer for it, and none is mirrored.
        for (turn in PadTurn.entries) {
            val (rightX, rightY) = turn.x(1f, 0f) to turn.y(1f, 0f)
            val (downX, downY) = turn.x(0f, 1f) to turn.y(0f, 1f)
            assertEquals("$turn", 1f, rightX * downY - rightY * downX, 0f)
        }
    }

    @Test fun thePageGoesWithTheFingersUpAndDownAndAcross() {
        // Android hands on how far the fingers went, as the pad lies: what it says for right and for down, with the screen turned by each.
        val says = mapOf(0 to ((1f to 0f) to (0f to 1f)), 1 to ((0f to 1f) to (-1f to 0f)), 2 to ((-1f to 0f) to (0f to -1f)), 3 to ((0f to -1f) to (1f to 0f)))
        for ((rotation, ways) in says) {
            val turn = PadTurn.of(rotation); val (right, down) = ways
            // A wheel turned to the right shows more of the page's right side, so the page goes to the left; one turned down shows what is below.
            assertEquals("the page to the right, $rotation", -1f, turn.across(right.first, right.second), 0f)
            assertEquals("the page to the right only, $rotation", 0f, turn.wheel(right.first, right.second), 0f)
            assertEquals("the page down, $rotation", 1f, turn.wheel(down.first, down.second), 0f)
            assertEquals("the page down only, $rotation", 0f, turn.across(down.first, down.second), 0f)
        }
    }

    @Test fun whichTouchpadsLieAsThePanelDoes() {
        assertTrue(PadTurn.lies("samsung", false, "sec_touchpad_pogo"))
        assertTrue("the cover's own name", PadTurn.lies("Samsung", false, "Samsung Book Cover Touchpad"))
        assertTrue("where Android does not say what is external", PadTurn.lies("samsung", true, "sec_touchpad_pogo"))
        // One on Bluetooth or USB is an ordinary one there too, and so is every other maker's.
        assertFalse(PadTurn.lies("samsung", true, "Magic Trackpad"))
        assertFalse(PadTurn.lies("Google", false, "Touchpad"))
        assertFalse(PadTurn.lies("", false, ""))
    }
}
