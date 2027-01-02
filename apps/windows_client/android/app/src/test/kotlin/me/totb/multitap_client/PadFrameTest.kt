package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.cos
import kotlin.math.sin
import kotlin.random.Random

// PadFrame.kt without a device (pad-frame-v1): Android's own pointer, then the capture, as one finger's stroke.
class PadFrameTest {
    private var now = 1000L

    /** What a pad whose axes lie like this says for a finger that goes [x], [y]. */
    private fun PadTurn.says(x: Float, y: Float): Pair<Float, Float> {
        for ((padX, padY) in listOf(x to y, -y to x, -x to -y, y to -x)) if (x(padX, padY) == x && y(padX, padY) == y) return padX to padY
        throw AssertionError("$this is no turn")
    }

    /** A finger goes [way] degrees (0 right, 90 down) on the screen and [then] under the capture, which begins to speak after [gap] ms. */
    private fun PadFrame.stroke(pad: PadTurn, way: Int, then: Int = way, gap: Long = 230, far: Float = 80f): Boolean {
        now += 2000
        fun on(degrees: Int, far: Float) = Math.toRadians(degrees.toDouble()).let { (cos(it) * far).toFloat() to (sin(it) * far).toFloat() }
        for (i in 0..8) { val (x, y) = on(way, i * far / 8); ordinary(500 + x, 500 + y, now); now += 8 }
        now += gap
        var back = false
        for (i in 0..20) { val (x, y) = on(then, 12f); val (padX, padY) = pad.says(x, y); if (captured(padX, padY, now)) back = true; now += 8 }
        return back
    }

    private fun frame(rule: PadTurn = PadTurn.NONE, known: PadTurn? = null) = PadFrame(rule, known, 40f)

    /** The strokes that said the same, and those that did not, out of what the records get. */
    private val PadFrame.agree get() = code / 10 % 10
    private val PadFrame.differ get() = code / 100

    @Test fun aGalaxyTabInItsCoverGoesAsTheFingerDoes() {
        // Its screen stands on its side (Surface.ROTATION_90), the trackpad says down for right, left for down: as the owner saw it, and as
        // it is written down for a Tab S11 Ultra.
        fun goes(turn: PadTurn, x: Float, y: Float) = turn.x(x, y).toInt() to turn.y(x, y).toInt()
        assertEquals("right", 10 to 0, goes(PadTurn.of(1), 0f, 10f))
        assertEquals("down", 0 to 10, goes(PadTurn.of(1), -10f, 0f))
        assertEquals("left", -10 to 0, goes(PadTurn.of(1), 0f, -10f))
        assertEquals("up", 0 to -10, goes(PadTurn.of(1), 10f, 0f))
        // Upright it says what it is, and the other way round the other two.
        assertEquals(PadTurn.NONE, PadTurn.of(0))
        assertEquals(PadTurn.HALF, PadTurn.of(2))
        assertEquals("right", 10 to 0, goes(PadTurn.of(3), 0f, -10f))
    }

    @Test fun whichTouchpadsLieAsThePanelDoes() {
        assertTrue(PadFrame.lies("samsung", false, "sec_touchpad_pogo"))
        assertTrue(PadFrame.lies("Samsung", false, "Book Cover Keyboard"))
        assertTrue("where Android does not say what is external", PadFrame.lies("samsung", true, "sec_touchpad_pogo"))
        // One on Bluetooth or USB is an ordinary one there too, and Android's own rule holds on every other maker's device.
        assertFalse(PadFrame.lies("samsung", true, "Magic Trackpad"))
        assertFalse(PadFrame.lies("Google", false, "Touchpad"))
        assertFalse(PadFrame.lies("", false, ""))
    }

    @Test fun theRuleHoldsFromTheFirstMovementAndEveryStrokeIsCounted() {
        for (rule in PadTurn.entries) {
            val frame = frame(rule)
            assertEquals(rule, frame.turn); assertFalse(frame.sure); assertEquals(rule.ordinal + 1, frame.code)
            // A hand's strokes are never quite straight, and go on a little aslant of where they began.
            for (way in 0 until 360 step 15) assertFalse("$rule $way", frame.stroke(rule, way + 4, way - 20))
            assertEquals(rule, frame.turn); assertTrue(frame.sure); assertEquals(rule.ordinal + 1 + 90, frame.code)
        }
    }

    @Test fun threeStrokesOfTwoDirectionsAreBelievedMoreThanTheRule() {
        for (rule in PadTurn.entries) for (pad in PadTurn.entries) if (pad != rule) for (first in 0 until 360 step 15) {
            val frame = frame(rule)
            assertTrue("$rule $pad $first", frame.stroke(pad, first + 4, first - 9))
            assertTrue("$rule $pad $first", frame.stroke(pad, first + 180, first + 190))
            // There and back is one direction: a wiggle to find the pointer looks like that on a pad that is right.
            assertTrue("$rule $pad $first", frame.stroke(pad, first))
            assertEquals(rule, frame.turn)
            assertFalse("$rule $pad $first", frame.stroke(pad, first + 90, first + 80))
            assertEquals("$rule $pad $first", pad, frame.turn)
            assertTrue(frame.sure); assertEquals(pad.ordinal + 1 + 400, frame.code)
            frame.stroke(pad, first)
            assertEquals(pad.ordinal + 1 + 410, frame.code)
        }
    }

    @Test fun strokesThatBendJustThereChangeNothing() {
        val frame = frame(PadTurn.LEFT)
        assertFalse(frame.stroke(PadTurn.LEFT, 0))
        // Two that turn aside the same way, then one that does not; a wiggle; and one that fits no turn at all.
        repeat(20) {
            assertFalse(frame.stroke(PadTurn.LEFT, 0, 90)); assertFalse(frame.stroke(PadTurn.LEFT, 90, 180)); assertFalse(frame.stroke(PadTurn.LEFT, 200))
            frame.stroke(PadTurn.LEFT, 0, 180); frame.stroke(PadTurn.LEFT, 180, 0); frame.stroke(PadTurn.LEFT, 0, 180)
            frame.stroke(PadTurn.LEFT, 90, 90 + 45)
            assertEquals(PadTurn.LEFT, frame.turn)
            frame.stroke(PadTurn.LEFT, 90)
        }
        assertEquals(9, frame.agree); assertEquals(9, frame.differ)
        // Years of it: one stroke in ten bends by a quarter there, one in ten goes back.
        val random = Random(20270102)
        var wrong = 0
        repeat(20_000) {
            val way = random.nextInt(360)
            frame.stroke(PadTurn.LEFT, way, way + when (random.nextInt(20)) { 0 -> 90; 1 -> -90; 2, 3 -> 180; else -> random.nextInt(-25, 25) })
            if (frame.turn != PadTurn.LEFT) wrong++
        }
        assertTrue("the wrong way during $wrong of 20000 strokes", wrong <= 10)
        assertEquals(PadTurn.LEFT, frame.turn)
    }

    @Test fun thePointerGoesBackOnlyUntilAStrokeHasBorneTheRuleOut() {
        for (rule in PadTurn.entries) {
            val frame = frame(rule)
            assertTrue(frame.stroke(rule, 0, 90))
            assertFalse(frame.stroke(rule, 0))
            assertFalse(frame.stroke(rule, 0, 90))
            assertEquals(1, frame.agree); assertEquals(2, frame.differ)
        }
    }

    @Test fun whatOthersHaveBorneOutTakesFiveInARowToChange() {
        val frame = frame()
        for (way in listOf(0, 90, 180, 270)) frame.stroke(PadTurn.NONE, way)
        for (way in listOf(0, 90, 180, 270)) { frame.stroke(PadTurn.LEFT, way); assertEquals(PadTurn.NONE, frame.turn) }
        frame.stroke(PadTurn.LEFT, 0)
        assertEquals(PadTurn.LEFT, frame.turn)
        // And back with three: nothing has borne out the new one.
        frame.stroke(PadTurn.NONE, 0); frame.stroke(PadTurn.NONE, 90)
        assertEquals(PadTurn.LEFT, frame.turn)
        frame.stroke(PadTurn.NONE, 180)
        assertEquals(PadTurn.NONE, frame.turn)
    }

    @Test fun whatStrokesShowedEarlierCountsFromTheStartAndCanStillChange() {
        val frame = frame(PadTurn.NONE, known = PadTurn.RIGHT)
        assertEquals(PadTurn.RIGHT, frame.turn); assertTrue(frame.sure); assertEquals(4, frame.code)
        frame.stroke(PadTurn.NONE, 0); frame.stroke(PadTurn.NONE, 90)
        assertEquals(PadTurn.RIGHT, frame.turn)
        frame.stroke(PadTurn.NONE, 180)
        assertEquals(PadTurn.NONE, frame.turn)
    }

    @Test fun aMirroredPadIsNotTakenForATurnedOne() {
        for (rule in PadTurn.entries) {
            val frame = frame(rule)
            for (way in listOf(0, 90, 180, 270, 0, 90, 180, 270, 0, 90)) {
                now += 2000
                val x = cos(Math.toRadians(way.toDouble())).toFloat(); val y = sin(Math.toRadians(way.toDouble())).toFloat()
                for (i in 0..8) { frame.ordinary(500 + x * i * 10, 500 + y * i * 10, now); now += 8 }
                for (i in 0..20) { frame.captured(-x * 12, y * 12, now); now += 8 }
            }
            assertEquals(rule, frame.turn)
        }
    }

    @Test fun onlyTheSameStrokeCounts() {
        val frame = frame()
        // The finger was lifted meanwhile; Android's pointer went too little to show a way; nothing went before.
        assertFalse(frame.stroke(PadTurn.LEFT, 0, gap = 400))
        assertFalse(frame.stroke(PadTurn.LEFT, 0, far = 30f)); assertFalse(frame.plain)
        for (i in 0..20) { assertFalse(frame.captured(0f, 30f, now)); now += 8 }
        assertEquals(1, frame.code)
        // It rests under the capture, and then goes somewhere else.
        now += 2000
        for (i in 0..8) { frame.ordinary(500f + i * 10, 500f, now); now += 8 }
        assertTrue(frame.plain)
        now += 200
        for (i in 0..3) { frame.captured(12f, 0f, now); now += 8 }
        now += 150
        for (i in 0..20) { assertFalse(frame.captured(0f, 12f, now)); now += 8 }
        assertEquals(1, frame.code)
    }
}
