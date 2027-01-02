package me.totb.multitap_client

import android.view.MotionEvent
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

// KeptPointer.kt without a device: the app's own pointer while a desktop is shown
// (pointer-keep-v1), as the events of an ordinary mouse, and how far it goes.
class KeptPointerTest {
    private fun names(steps: List<KeptPointer.Step>) = steps.map {
        val name = when (it.action) {
            MotionEvent.ACTION_HOVER_MOVE -> "hover"
            MotionEvent.ACTION_DOWN -> "down"
            MotionEvent.ACTION_MOVE -> "move"
            MotionEvent.ACTION_UP -> "up"
            MotionEvent.ACTION_CANCEL -> "cancel"
            MotionEvent.ACTION_SCROLL -> "scroll"
            else -> "?${it.action}"
        }
        "$name ${it.x.toInt()},${it.y.toInt()} b${it.buttons}"
    }

    /** One that has said where it is, as after a hand's first movement. */
    private fun rested(x: Float, y: Float) = KeptPointer(x, y, 0, 0, 1000, 1000).also { it.input(0f, 0f, 0) }

    @Test fun itStaysInsideItsBox() {
        val pointer = KeptPointer(100f, 100f, 0, 0, 1080, 2400)
        assertEquals(listOf("hover 0,0 b0"), names(pointer.input(-5000f, -5000f, 0)))
        // Pushed on against the edge: nothing moves, nothing is said, and the way back begins at once.
        assertEquals(emptyList<String>(), names(pointer.input(-50f, -50f, 0)))
        assertEquals(listOf("hover 3,2 b0"), names(pointer.input(3f, 2f, 0)))
        assertEquals(listOf("hover 1079,2399 b0"), names(pointer.input(9e9f, 9e9f, 0)))
        assertEquals(emptyList<String>(), names(pointer.input(Float.NaN, Float.POSITIVE_INFINITY, 0)))
        // The phone was turned: it is still on the screen.
        pointer.box(0, 0, 2400, 1080)
        assertEquals(listOf("hover 1080,1079 b0"), names(pointer.input(1f, 0f, 0)))
        // A camera at the left: the pointer ends where the desktop's picture does, and comes back at once.
        pointer.box(120, 0, 2400, 1080)
        assertEquals(listOf("hover 120,1079 b0"), names(pointer.input(-4000f, 0f, 0)))
        assertEquals(listOf("hover 121,1079 b0"), names(pointer.input(1f, 0f, 0)))
        // At the far side it is behind the last pixel, which the desktop reads as its own last one.
        pointer.input(9e9f, 9e9f, 0)
        for ((share, size) in listOf((pointer.x - 120) / 2280 to 2280, pointer.y / 1080 to 1080, (pointer.x - 120) / 2280 to 3840)) assertEquals(size - 1, Math.round(share * (size - 1)))
    }

    @Test fun aPressIsAnOrdinaryMousesPress() {
        val pointer = KeptPointer(10f, 10f, 0, 0, 1000, 1000)
        assertEquals(listOf("down 10,10 b1"), names(pointer.input(0f, 0f, 1)))
        assertEquals(listOf("move 15,10 b1"), names(pointer.input(5f, 0f, 1)))
        // The right button joins, the left one goes: one press goes on until the last is let go of.
        assertEquals(listOf("move 15,10 b3"), names(pointer.input(0f, 0f, 3)))
        assertEquals(listOf("move 15,10 b2"), names(pointer.input(0f, 0f, 2)))
        assertEquals(emptyList<String>(), names(pointer.input(0f, 0f, 2)))
        assertEquals(listOf("up 15,10 b0", "hover 15,10 b0"), names(pointer.input(0f, 0f, 0)))
        // Movement in the event of the press: it begins there. In that of the release: it goes there first.
        assertEquals(listOf("down 20,20 b4"), names(pointer.input(5f, 10f, 4)))
        assertEquals(listOf("move 30,20 b4", "up 30,20 b0", "hover 30,20 b0"), names(pointer.input(10f, 0f, 0)))
        assertEquals(listOf(true, true, true, true, false, false), listOf(MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE, MotionEvent.ACTION_UP,
            MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_SCROLL).map { KeptPointer.Step(it, 0f, 0f, 0).pressed })
    }

    @Test fun itsFirstWordSaysThatNothingIsDown() {
        // The mouse did not move: a button let go of while the pointer changed hands is heard all the same. Flutter knows the place
        // already and says nothing of a hover there, so it is one beside it, on the screen, and the pointer itself stays.
        for (at in listOf(0f, 10f, 1000f - 1 / 64f)) {
            val pointer = KeptPointer(at, 10f, 0, 0, 1000, 1000)
            val hover = pointer.input(0f, 0f, 0).single()
            assertEquals(MotionEvent.ACTION_HOVER_MOVE, hover.action)
            assertEquals(0, hover.buttons)
            assertTrue("${hover.x} for $at", hover.x != at && hover.x >= 0 && hover.x < 1000 && Math.abs(hover.x - at) < .05f)
            assertEquals(at, pointer.x, 0f)
            assertEquals(emptyList<String>(), names(pointer.input(0f, 0f, 0)))
        }
        // One that is held on is the first word itself, with nothing before it that says it is up.
        assertEquals(listOf("down 12,10 b2"), names(KeptPointer(10f, 10f, 0, 0, 1000, 1000).input(2f, 0f, 2)))
    }

    @Test fun aButtonOfAPressThatIsOverCountsOnceItWasLetGoOf() {
        val pointer = KeptPointer(10f, 10f, 0, 0, 1000, 1000, ignored = 1)
        assertEquals(listOf(0), pointer.input(0f, 0f, 1).map { it.buttons })
        assertEquals(listOf("hover 15,10 b0"), names(pointer.input(5f, 0f, 1)))
        // Another button is a press of its own.
        assertEquals(listOf("down 15,10 b2"), names(pointer.input(0f, 0f, 3)))
        assertEquals(listOf("up 15,10 b0", "hover 15,10 b0"), names(pointer.input(0f, 0f, 1)))
        assertEquals(emptyList<String>(), names(pointer.input(0f, 0f, 0)))
        assertEquals(listOf("down 15,10 b1"), names(pointer.input(0f, 0f, 1)))
    }

    @Test fun aMouseThatWentAwayMidPressLetsGo() {
        val pointer = rested(10f, 10f)
        assertNull(pointer.interrupt())
        pointer.input(0f, 0f, 1)
        assertEquals(listOf("cancel 10,10 b0"), names(listOfNotNull(pointer.interrupt())))
        assertEquals(listOf("hover 12,10 b0"), names(pointer.input(2f, 0f, 1)))
        assertEquals(emptyList<String>(), names(pointer.input(0f, 0f, 0)))
        assertEquals(listOf("down 12,10 b1"), names(pointer.input(0f, 0f, 1)))
    }

    @Test fun thePressOfTheMouseGoesFirst() {
        val down = MotionEvent.ACTION_DOWN; val move = MotionEvent.ACTION_MOVE; val up = MotionEvent.ACTION_UP
        val gesture = OneGesture()
        // A finger alone.
        assertEquals(listOf(false, false, false), listOf(down, move, up).map { gesture.touch(it, false) })
        // Nothing to cancel for a press when no finger is on the screen.
        assertEquals(false, gesture.pressed())
        // A thumb rests on the screen and a button goes down: its gesture is cancelled, once, and the window hears no more of it.
        assertEquals(false, gesture.touch(down, false))
        assertEquals(false, gesture.touch(MotionEvent.ACTION_POINTER_DOWN, false))
        assertTrue(gesture.pressed())
        assertEquals(false, gesture.pressed())
        assertEquals(listOf(true, true), listOf(move, up).map { gesture.touch(it, true) })
        // It comes while a button is down: the window hears nothing of it, to its end, though the button went up before.
        assertTrue(gesture.touch(down, true))
        assertEquals(false, gesture.pressed())
        assertTrue(gesture.touch(MotionEvent.ACTION_POINTER_DOWN, true))
        assertTrue(gesture.touch(move, false))
        assertTrue(gesture.touch(up, false))
        // The next one is a gesture like any, and so is one after a gesture that Android cancelled.
        assertEquals(listOf(false, false), listOf(down, MotionEvent.ACTION_CANCEL).map { gesture.touch(it, false) })
        assertEquals(false, gesture.pressed())
    }

    @Test fun sideButtonsAreKeysAndMakeNoPress() {
        val pointer = rested(10f, 10f)
        assertEquals(emptyList<String>(), names(pointer.input(0f, 0f, 8)))
        assertEquals(listOf("hover 11,10 b0"), names(pointer.input(1f, 0f, 16)))
        assertEquals(listOf("down 11,10 b1"), names(pointer.input(0f, 0f, 8 or 1)))
    }

    @Test fun aPressThatIsTakenAwayIsCancelledOnce() {
        val pointer = KeptPointer(10f, 10f, 0, 0, 1000, 1000)
        assertNull(pointer.cancel())
        pointer.input(0f, 0f, 1)
        assertEquals(listOf("cancel 10,10 b0"), names(listOfNotNull(pointer.cancel())))
        assertNull(pointer.cancel())
        // The button is still down as the pointer comes back: a press goes on, whose first word the desktop knows.
        assertEquals(listOf("down 10,10 b1"), names(pointer.input(0f, 0f, 1)))
    }

    @Test fun theWheelTurnsWhereThePointerIs() {
        val pointer = KeptPointer(10f, 20f, 0, 0, 1000, 1000)
        val step = pointer.wheel(-1f, .5f)
        assertEquals(listOf("scroll 10,20 b0"), names(listOf(step)))
        assertEquals(-1f, step.vertical, 0f)
        assertEquals(.5f, step.horizontal, 0f)
        assertEquals(0f, pointer.wheel(Float.NaN, 0f).vertical, 0f)
        pointer.input(0f, 0f, 1)
        assertEquals(listOf("scroll 10,20 b1"), names(listOf(pointer.wheel(1f, 0f))))
    }

    @Test fun beforeAndroid13TheMovementHasItsSpeedAlready() {
        for (sdk in listOf(26, 30, 32)) for (velocity in listOf(0f, 400f, 9000f)) {
            assertEquals(1f, MouseSpeed(sdk, 7).pointer(velocity), 0f)
        }
    }

    @Test fun android13And14GoFasterFrom500To3000() {
        val speed = MouseSpeed(34, 0)
        assertEquals(1f, speed.pointer(0f), 0f)
        assertEquals(1f, speed.pointer(500f), 0f)
        assertEquals(2f, speed.pointer(1750f), 1e-4f)
        assertEquals(3f, speed.pointer(3000f), 1e-4f)
        assertEquals(3f, speed.pointer(90000f), 0f)
        // The setting: twice as far at 4, half as far at -4; the speed that counts is the pointer's.
        assertEquals(2f, MouseSpeed(33, 4).pointer(100f), 1e-4f)
        assertEquals(.5f, MouseSpeed(33, -4).pointer(100f), 1e-4f)
        assertEquals(4f, MouseSpeed(33, 4).pointer(875f), 1e-4f)
        // No setting beyond Android's own.
        assertEquals(MouseSpeed(34, 7).pointer(100f), MouseSpeed(34, 99).pointer(100f), 0f)
    }

    @Test fun android15GoesByItsCurve() {
        val speed = MouseSpeed(35, 0)
        // 800 counts an inch: 1000 counts a second are 31.75 mm/s, still the first segment.
        assertEquals(.64f * 3.19f, speed.pointer(0f), 1e-4f)
        assertEquals(.64f * 3.19f, speed.pointer(1000f), 1e-4f)
        val mm = 10000f / 800f * 25.4f
        assertEquals(.64f * (15.04f - 1107.556f / mm), speed.pointer(10000f), 1e-3f)
        assertEquals(2 * speed.pointer(10000f), MouseSpeed(36, 7).pointer(10000f), 1e-3f)
        assertEquals(speed.pointer(200f) / 10, MouseSpeed(36, -7).pointer(200f), 1e-4f)
        // One segment ends where the next begins, and faster never goes less far.
        var last = 0f
        for (velocity in 0..20000 step 10) {
            val now = speed.pointer(velocity.toFloat())
            assertTrue("$velocity: $now after $last", now >= last - 1e-4f && (velocity == 0 || now - last < .05f))
            last = now
        }
    }

    // What Android 17's own pointer did with fingers of this speed on a touchpad, per millimetre: its steps while the finger went evenly
    // (tools/android-device-qa, step `edges`, goes the same way with the app).
    @Test fun aTouchpadsPointerGoesAsFarAsAndroids() {
        for ((mmPerSecond, pixels) in listOf(25f to 10.69f, 40f to 11.68f, 80f to 16.54f, 110f to 18.70f, 160f to 26.64f, 240f to 34.71f)) {
            val made = PadSpeed.pointer(mmPerSecond * PadSpeed.UNITS_PER_MM) * PadSpeed.UNITS_PER_MM
            assertEquals("$mmPerSecond mm/s", pixels, made, pixels * .025f)
        }
        // No speed is known at the first word of a stroke: the slowest.
        assertEquals(PadSpeed.pointer(1f), PadSpeed.pointer(0f), 0f)
    }

    // 20 mm of two fingers in half a second moved the page 222 pixels with Android's own pointer, on a screen of 2.625 pixels for one of
    // Flutter's: 211 units of the desktop's wheel. Captured the same fingers said 2.82 notches, which would have been 338.
    @Test fun aTouchpadsPageGoesAsFarAsBefore() {
        assertEquals(211f, 2.82f * PadSpeed.wheel(40f * PadSpeed.UNITS_PER_MM, 2.625f) * 120f, 11f)
        // Faster fingers go further for each millimetre, and a screen with finer pixels shows the same way in fewer of Flutter's.
        assertTrue(PadSpeed.wheel(170f * PadSpeed.UNITS_PER_MM, 2f) > 2 * PadSpeed.wheel(40f * PadSpeed.UNITS_PER_MM, 2f))
        assertEquals(PadSpeed.wheel(5000f, 2f) / 2, PadSpeed.wheel(5000f, 4f), 1e-5f)
    }

    @Test fun aTouchpadsPageGoesOneWayAtATime() {
        val axis = PadAxis()
        // Down the page, 10 ms apart, and the fingers waver and come to rest sideways: nothing goes across.
        val down = listOf(.02f to 0f, .05f to .01f, .06f to .02f, .05f to .01f, .01f to .02f, .02f to .01f, 0f to .01f, .004f to .008f)
        assertEquals(List(down.size) { false }, down.mapIndexed { i, (v, h) -> axis.across(v, h, 1000L + i * 10) })
        // The next stroke goes across: from its first turn on after a pause, within three of them right behind the other.
        assertTrue(axis.across(.01f, .05f, 1400))
        assertEquals(listOf(true, true), (0..3).map { axis.across(.005f, .05f, 1410L + it * 10) }.takeLast(2))
        val at = (0..9).first { !axis.across(.06f, 0f, 1450L + it * 10) }
        assertTrue("turned after $at", at <= 3)
        axis.reset()
        assertTrue(axis.across(0f, .01f, 1460))
    }

    @Test fun androidReadsACapturedTouchpadFrom17On() {
        assertEquals(listOf(false, false, true, true), listOf(31, 36, 37, 38).map(::padIsRead))
    }
}
