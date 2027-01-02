package me.totb.multitap_client

import android.view.InputDevice
import android.view.MotionEvent
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

// HeldMouse.kt without a device: what a captured mouse and a captured touchpad
// send in a session with pointer-hold-v1, where the app takes Android's pointer
// by itself while the desktop's application takes movement.
class HeldMouseTest {
    private val PRIMARY = 1
    private val SECONDARY = 2
    private val BACK = 8

    private class Out {
        val events = ArrayList<String>()
        val inject: (Map<String, Any>) -> Unit = {
            events += when (it["event"]) {
                "moveRelative" -> "m${it["dx"]},${it["dy"]}"
                "wheel" -> "w${it["delta"]}"
                else -> "sent ${it["event"]}"
            }
        }
        val told: (Int) -> Unit = { events += "b$it" }
    }

    @Test fun aCapturedMouseIsStillAMouse() {
        // What Android says of the same mouse before and while its pointer is
        // captured, and of a touchpad (Android 14's own and the older one).
        assertEquals(true, pointsOrIsCaptured(InputDevice.SOURCE_MOUSE))
        assertEquals(true, pointsOrIsCaptured(InputDevice.SOURCE_MOUSE_RELATIVE))
        assertEquals(true, pointsOrIsCaptured(InputDevice.SOURCE_MOUSE or InputDevice.SOURCE_TOUCHPAD))
        assertEquals(true, pointsOrIsCaptured(InputDevice.SOURCE_TOUCHPAD))
        assertEquals(true, pointsOrIsCaptured(InputDevice.SOURCE_KEYBOARD or InputDevice.SOURCE_MOUSE_RELATIVE))
        // A keyboard, a touch screen, a pen, a game pad and a trackball are none.
        assertEquals(false, pointsOrIsCaptured(InputDevice.SOURCE_KEYBOARD))
        assertEquals(false, pointsOrIsCaptured(InputDevice.SOURCE_TOUCHSCREEN))
        assertEquals(false, pointsOrIsCaptured(InputDevice.SOURCE_STYLUS))
        assertEquals(false, pointsOrIsCaptured(InputDevice.SOURCE_GAMEPAD or InputDevice.SOURCE_JOYSTICK))
        assertEquals(false, pointsOrIsCaptured(InputDevice.SOURCE_TRACKBALL))
        assertEquals(false, pointsOrIsCaptured(InputDevice.SOURCE_CLASS_POINTER))
    }

    @Test fun oneMouseDoesNotLetGoOfAnothersButton() {
        val mice = MiceButtons()
        assertEquals(PRIMARY, mice.said(3, PRIMARY))
        // Another one is moved, and presses too.
        assertEquals(PRIMARY, mice.said(4, 0))
        assertEquals(PRIMARY or SECONDARY, mice.said(4, SECONDARY))
        assertEquals(SECONDARY, mice.said(3, 0))
        assertEquals(PRIMARY or SECONDARY or BACK, mice.said(3, PRIMARY or BACK or 0x20))
        // One that held nothing goes: nothing to say. One in a press goes: its buttons go with it.
        mice.said(5, 0)
        assertEquals(false, mice.only(setOf(3, 4)))
        assertEquals(true, mice.only(setOf(4)))
        assertEquals(SECONDARY, mice.all)
        mice.clear()
        assertEquals(0, mice.all)
    }

    @Test fun aKeyboardThatIsAControllerTooKeepsItsArrows() {
        val up = android.view.KeyEvent.KEYCODE_DPAD_UP
        // KEY_UP of a keyboard with letters: the keyboard's. BTN_DPAD_UP, or a controller without letters: the controller's.
        assertEquals(true, keyboardsOwn(up, 103, alphabetic = true))
        assertEquals(false, keyboardsOwn(up, 0x220, alphabetic = true))
        assertEquals(false, keyboardsOwn(up, 103, alphabetic = false))
        assertEquals(true, keyboardsOwn(android.view.KeyEvent.KEYCODE_BACK, 158, alphabetic = true))
        assertEquals(false, keyboardsOwn(android.view.KeyEvent.KEYCODE_BACK, 0x13a, alphabetic = true))
        assertEquals(false, keyboardsOwn(android.view.KeyEvent.KEYCODE_BUTTON_A, 0x130, alphabetic = true))
        // No scan code: Android's own word, as before.
        assertEquals(false, keyboardsOwn(up, 0, alphabetic = true))
    }

    @Test fun theFirstEventSaysTheButtonsWhateverTheyAre() {
        // A button let go of while Android handed the pointer over made no event of
        // its own: Dart, which still holds it down on the desktop, must hear.
        val still = Out()
        HeldMouseCapture(still.inject, still.told).input(0, 0f, 0f, 0f, 1000)
        assertEquals(listOf("b0"), still.events)
        // One that is still down: told once, after the movement that came with it.
        val held = Out()
        val capture = HeldMouseCapture(held.inject, held.told)
        capture.input(SECONDARY, 3f, 0f, 0f, 1000)
        assertEquals(listOf("m3,0", "b2"), held.events)
        capture.input(SECONDARY, 0f, 0f, 0f, 9000)
        assertEquals("the same buttons were told again", listOf("m3,0", "b2"), held.events)
    }

    @Test fun movementAndWheelGoButtonsAreOnlyTold() {
        val out = Out()
        val capture = HeldMouseCapture(out.inject, out.told)
        capture.input(0, 5f, 0f, 0f, 1000)
        assertEquals(listOf("m5,0", "b0"), out.events)
        // Within 4 ms: the movement waits for the timer.
        capture.input(0, 2f, 1f, 0f, 2000)
        assertEquals(2, out.events.size)
        assertEquals(5000L, capture.wake())
        capture.tick(4999)
        assertEquals(2, out.events.size)
        capture.tick(5000)
        assertEquals("m2,1", out.events.last())
        assertNull(capture.wake())
        // A press is told after the movement before it, whatever the pace.
        capture.input(PRIMARY, 1f, 0f, 0f, 5500)
        assertEquals(listOf("m1,0", "b1"), out.events.takeLast(2))
        // All five buttons are in the mask: a side button is told like any other.
        capture.input(PRIMARY or BACK, 0f, 0f, 0f, 5600)
        assertEquals("b9", out.events.last())
        // The wheel: one notch is 120, without a place.
        capture.input(PRIMARY or BACK, 0f, 0f, -1f, 9000)
        assertEquals("w-120", out.events.last())
        capture.input(0, 0f, 0f, 0f, 9500)
        assertEquals("b0", out.events.last())
        // No button message is ever sent from here.
        assertEquals(emptyList<String>(), out.events.filter { it.startsWith("sent") })
    }

    @Test fun theEndSendsWhatWaitsAndLeavesTheButtonsAlone() {
        val out = Out()
        val capture = HeldMouseCapture(out.inject, out.told)
        capture.input(SECONDARY, 7f, 0f, 0f, 1000)
        capture.input(SECONDARY, 2f, 0f, 0f, 1100)
        assertEquals(listOf("m7,0", "b2"), out.events)
        // The press may go on after the capture: Dart lets go of it, not the end.
        capture.end(1200)
        assertEquals(listOf("m7,0", "b2", "m2,0"), out.events)
    }

    // 20 units for a millimetre, as the touchpad of the device run says.
    private fun pad() = HeldTouchpad(20f, 20f)
    private fun at(id: Int, xMm: Float, yMm: Float) = HeldTouchpad.Finger(id, xMm * 20f, yMm * 20f)
    private val mm = HeldTouchpad.COUNTS_PER_MM

    private fun said(steps: List<HeldTouchpad.Step>) =
        steps.map { "%.1f,%.1f w%.2f b%d".format(java.util.Locale.ROOT, it.dx, it.dy, it.wheel, it.buttons) }
    private fun step(dx: Float = 0f, dy: Float = 0f, wheel: Float = 0f, buttons: Int = 0) =
        "%.1f,%.1f w%.2f b%d".format(java.util.Locale.ROOT, dx, dy, wheel, buttons)

    @Test fun oneFingerMovesTheMouse() {
        val pad = pad()
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_DOWN, 0, 0, 0, listOf(at(0, 10f, 10f)))))
        // Two millimetres to the right, then three down: as far as a mouse says for them.
        assertEquals(listOf(step(dx = 2 * mm)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 50, 0, listOf(at(0, 12f, 10f)))))
        assertEquals(listOf(step(dy = 3 * mm)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 100, 0, listOf(at(0, 12f, 13f)))))
        // A touch that moved is no tap.
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_UP, 0, 150, 0, listOf(at(0, 12f, 13f)))))
        // The next touch begins where it lands: the way between the two is no movement.
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_DOWN, 0, 1000, 0, listOf(at(3, 40f, 40f)))))
        assertEquals(listOf(step(dx = -1 * mm)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 1050, 0, listOf(at(3, 39f, 40f)))))
    }

    @Test fun aPadThatLiesAsThePanelDoesMovesAndScrollsAsTheFingerGoes() {
        // A Galaxy Tab in its cover (PadFrame): to the right it says down, downwards it says left.
        val pad = HeldTouchpad(20f, 20f, PadTurn.of(1))
        pad.next(MotionEvent.ACTION_DOWN, 0, 0, 0, listOf(at(0, 30f, 10f)))
        assertEquals(listOf(step(dx = 2 * mm)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 50, 0, listOf(at(0, 30f, 12f)))))
        assertEquals(listOf(step(dy = 3 * mm)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 100, 0, listOf(at(0, 27f, 12f)))))
        pad.next(MotionEvent.ACTION_UP, 0, 150, 0, listOf(at(0, 27f, 12f)))
        // Two fingers beside each other go down: the wheel turns as it does on any pad.
        fun turned(pad: HeldTouchpad, one: (Float) -> HeldTouchpad.Finger, two: (Float) -> HeldTouchpad.Finger): Float {
            pad.next(MotionEvent.ACTION_DOWN, 0, 1000, 0, listOf(one(0f)))
            pad.next(MotionEvent.ACTION_POINTER_DOWN, 1, 1010, 0, listOf(one(0f), two(0f)))
            return (1..10).flatMap { pad.next(MotionEvent.ACTION_MOVE, 0, 1010L + it * 10, 0, listOf(one(it.toFloat()), two(it.toFloat()))) }.map { it.wheel }.sum()
        }
        val wheel = turned(pad(), { at(1, 30f, 10f + it) }, { at(2, 45f, 10f + it) })
        assertTrue(wheel > 0f)
        assertEquals(wheel, turned(pad, { at(1, 40f - it, 30f) }, { at(2, 40f - it, 45f) }), 0.001f)
    }

    @Test fun aShortTouchIsAClick() {
        val pad = pad()
        pad.next(MotionEvent.ACTION_DOWN, 0, 0, 0, listOf(at(0, 10f, 10f)))
        assertEquals(listOf(step(buttons = PRIMARY), step()), said(pad.next(MotionEvent.ACTION_UP, 0, 120, 0, listOf(at(0, 10.5f, 10f)))))
        // Two fingers: the right button.
        pad.next(MotionEvent.ACTION_DOWN, 0, 1000, 0, listOf(at(0, 10f, 10f)))
        pad.next(MotionEvent.ACTION_POINTER_DOWN, 1, 1020, 0, listOf(at(0, 10f, 10f), at(1, 25f, 10f)))
        pad.next(MotionEvent.ACTION_POINTER_UP, 1, 1100, 0, listOf(at(0, 10f, 10f), at(1, 25f, 10f)))
        assertEquals(listOf(step(buttons = SECONDARY), step()), said(pad.next(MotionEvent.ACTION_UP, 0, 1120, 0, listOf(at(0, 10f, 10f)))))
        // A finger that rested longer, or pressed the pad, clicked nothing by lifting.
        pad.next(MotionEvent.ACTION_DOWN, 0, 2000, 0, listOf(at(0, 10f, 10f)))
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_UP, 0, 2000 + HeldTouchpad.TAP_MS + 1, 0, listOf(at(0, 10f, 10f)))))
        pad.next(MotionEvent.ACTION_DOWN, 0, 3000, 0, listOf(at(0, 10f, 10f)))
        assertEquals(listOf(step(buttons = PRIMARY)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 3040, PRIMARY, listOf(at(0, 10f, 10f)))))
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_UP, 0, 3080, 0, listOf(at(0, 10f, 10f)))))
    }

    @Test fun twoFingersTheSameWayTurnTheWheel() {
        val pad = pad()
        pad.next(MotionEvent.ACTION_DOWN, 0, 0, 0, listOf(at(0, 10f, 10f)))
        pad.next(MotionEvent.ACTION_POINTER_DOWN, 1, 20, 0, listOf(at(0, 10f, 10f), at(1, 25f, 10f)))
        // Not yet a millimetre: nothing is decided, nothing moves.
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_MOVE, 0, 40, 0, listOf(at(0, 10f, 10.5f), at(1, 25f, 10.5f)))))
        // Both go down: the page goes with them (a wheel turned away from the person), the mouse stays.
        val down = pad.next(MotionEvent.ACTION_MOVE, 0, 60, 0, listOf(at(0, 10f, 13.5f), at(1, 25f, 13.5f))).single()
        assertEquals(3f / HeldTouchpad.MM_PER_NOTCH, down.wheel, 0.001f)
        assertEquals(0f, down.dx, 0f); assertEquals(0f, down.dy, 0f)
        val up = pad.next(MotionEvent.ACTION_MOVE, 0, 80, 0, listOf(at(0, 10f, 1.5f), at(1, 25f, 1.5f))).single()
        assertEquals(-12f / HeldTouchpad.MM_PER_NOTCH, up.wheel, 0.001f)
        // A scroll is no tap, however short.
        pad.next(MotionEvent.ACTION_POINTER_UP, 1, 100, 0, listOf(at(0, 10f, 1.5f), at(1, 25f, 1.5f)))
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_UP, 0, 120, 0, listOf(at(0, 10f, 1.5f)))))
    }

    @Test fun aRestingThumbIsNoScroll() {
        // The thumb lies on the pad while the other finger aims: the mouse moves.
        val pad = pad()
        pad.next(MotionEvent.ACTION_DOWN, 0, 0, 0, listOf(at(0, 10f, 40f)))
        pad.next(MotionEvent.ACTION_POINTER_DOWN, 1, 500, 0, listOf(at(0, 10f, 40f), at(1, 30f, 10f)))
        assertEquals(listOf(step(dx = 3 * mm)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 520, 0, listOf(at(0, 10f, 40f), at(1, 33f, 10f)))))
        assertEquals(listOf(step(dy = 2 * mm)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 540, 0, listOf(at(0, 10f, 40f), at(1, 33f, 12f)))))
        // The thumb holds the pad pressed and both happen to go the same way: still the mouse, with its button.
        val pressed = pad()
        pressed.next(MotionEvent.ACTION_DOWN, 0, 0, 0, listOf(at(0, 10f, 40f)))
        pressed.next(MotionEvent.ACTION_POINTER_DOWN, 1, 500, PRIMARY, listOf(at(0, 10f, 40f), at(1, 30f, 10f)))
        assertEquals(listOf(step(dy = 2 * mm, buttons = PRIMARY)),
            said(pressed.next(MotionEvent.ACTION_MOVE, 0, 520, PRIMARY, listOf(at(0, 10f, 42f), at(1, 30f, 12f)))))
    }

    @Test fun aLiftedFingerLeavesNoJump() {
        val pad = pad()
        pad.next(MotionEvent.ACTION_DOWN, 0, 0, 0, listOf(at(0, 10f, 10f)))
        pad.next(MotionEvent.ACTION_POINTER_DOWN, 1, 500, 0, listOf(at(0, 10f, 10f), at(1, 40f, 10f)))
        pad.next(MotionEvent.ACTION_POINTER_UP, 0, 900, 0, listOf(at(0, 10f, 10f), at(1, 40f, 10f)))
        // The finger that stays moves the mouse by its own way, not by the way between the two.
        assertEquals(listOf(step(dx = 1 * mm)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 920, 0, listOf(at(1, 41f, 10f)))))
        // Android took the touch back: what comes next begins anew, and nothing clicks.
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_CANCEL, 0, 940, 0, listOf(at(1, 41f, 10f)))))
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_MOVE, 0, 960, 0, listOf(at(1, 60f, 10f)))))
    }

    @Test fun aTouchpadsSizeIsWaitedForAndNotForGood() {
        val wait = TouchpadWait()
        assertFalse(wait.over(5000))
        assertFalse(wait.over(5035))
        assertFalse(wait.over(5000 + TouchpadWait.MOST_MS - 1))
        assertTrue(wait.over(5000 + TouchpadWait.MOST_MS))
        // Another capture begins anew.
        wait.done()
        assertFalse(wait.over(9000))
        assertTrue(wait.over(9000 + TouchpadWait.MOST_MS))
    }

    @Test fun aFingerThatWasOnThePadBeforeItsSizeWasKnownMovesFromWhereItIs() {
        val pad = pad()
        // Its ACTION_DOWN was passed over.
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_MOVE, 0, 1000, 0, listOf(at(0, 10f, 10f)))))
        assertEquals(listOf(step(dx = 2 * mm)), said(pad.next(MotionEvent.ACTION_MOVE, 0, 1010, 0, listOf(at(0, 12f, 10f)))))
        // And no click comes of its end.
        assertEquals(listOf(step()), said(pad.next(MotionEvent.ACTION_UP, 0, 1020, 0, listOf(at(0, 12f, 10f)))))
    }
}
