package me.totb.multitap_client

import android.view.InputDevice
import android.view.KeyEvent
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

// AndroidMouseButtons without a device: Android's input reader turns a
// mouse's BUTTON_BACK and BUTTON_FORWARD into KEYCODE_BACK and KEYCODE_FORWARD
// whose source is the mouse (SOURCE_MOUSE, or SOURCE_MOUSE_RELATIVE while the
// pointer is captured). Key codes and sources are the android.jar constants.
class AndroidMouseButtonsTest {
    private val mouse = InputDevice.SOURCE_MOUSE
    private val relative = InputDevice.SOURCE_MOUSE_RELATIVE
    private val keyboard = InputDevice.SOURCE_KEYBOARD

    /** "x1↓": what the desktop gets; "-": taken, nothing sent; null: the key goes on. capture null: the app has the input. */
    private fun AndroidMouseButtons.show(code: Int, source: Int, down: Boolean, capture: Long? = 1, repeat: Int = 0) =
        map(code, source, down, repeat, capture)?.let { list ->
            if (list.isEmpty()) "-" else list.joinToString(" ") { it.name + if (it.down) "↓" else "↑" }
        }

    @Test fun sideButtonsAreTheDesktopsBackAndForward() {
        val buttons = AndroidMouseButtons()
        assertEquals("x1↓", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true))
        assertEquals("x1↑", buttons.show(KeyEvent.KEYCODE_BACK, mouse, false))
        assertEquals("x2↓", buttons.show(KeyEvent.KEYCODE_FORWARD, mouse, true))
        assertEquals("x2↑", buttons.show(KeyEvent.KEYCODE_FORWARD, mouse, false))
        // Both held: each is its own.
        assertEquals("x1↓", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true))
        assertEquals("x2↓", buttons.show(KeyEvent.KEYCODE_FORWARD, mouse, true))
        assertEquals("x1↑", buttons.show(KeyEvent.KEYCODE_BACK, mouse, false))
        assertEquals("x2↑", buttons.show(KeyEvent.KEYCODE_FORWARD, mouse, false))
    }

    @Test fun aHeldButtonsRepeatsStayHere() {
        val buttons = AndroidMouseButtons()
        assertEquals("x1↓", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true))
        assertEquals("-", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true, repeat = 1))
        assertEquals("-", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true, repeat = 2))
        assertEquals("x1↑", buttons.show(KeyEvent.KEYCODE_BACK, mouse, false))
    }

    @Test fun withoutTheInputBackStaysTheApps() {
        val buttons = AndroidMouseButtons()
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, mouse, true, capture = null))
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, mouse, true, capture = null, repeat = 1))
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, mouse, false, capture = null))
        assertNull(buttons.show(KeyEvent.KEYCODE_FORWARD, mouse, true, capture = null))
    }

    @Test fun otherDevicesAndKeysGoOn() {
        val buttons = AndroidMouseButtons()
        // A keyboard's or a remote's Back, a stylus's or a touch screen's synthesized one.
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, keyboard, true))
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, keyboard, false))
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, InputDevice.SOURCE_STYLUS, true))
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, InputDevice.SOURCE_TOUCHSCREEN, true))
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, InputDevice.SOURCE_DPAD, true))
        // A mouse's other keys are not its side buttons.
        assertNull(buttons.show(KeyEvent.KEYCODE_ESCAPE, mouse, true))
        assertNull(buttons.show(KeyEvent.KEYCODE_HOME, mouse, true))
    }

    @Test fun underMouseLockTheCapturedEventsCarryTheButtons() {
        val buttons = AndroidMouseButtons()
        // GameMouse.kt sends x1/x2 from the captured button state; the key only must not reach the app's Back.
        assertEquals("-", buttons.show(KeyEvent.KEYCODE_BACK, relative, true))
        assertEquals("-", buttons.show(KeyEvent.KEYCODE_BACK, relative, true, repeat = 1))
        assertEquals("-", buttons.show(KeyEvent.KEYCODE_BACK, relative, false))
        assertEquals("-", buttons.show(KeyEvent.KEYCODE_FORWARD, relative, true, capture = null))
        assertEquals("-", buttons.show(KeyEvent.KEYCODE_FORWARD, relative, false, capture = null))
    }

    @Test fun aReleaseGoesOnlyWithinItsPressesCapture() {
        val buttons = AndroidMouseButtons()
        assertEquals("x1↓", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true, capture = 1))
        // The input went back to the app meanwhile: the remote already let every button go.
        assertEquals("-", buttons.show(KeyEvent.KEYCODE_BACK, mouse, false, capture = null))
        assertEquals("x1↓", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true, capture = 1))
        // ...and the desktop took it back before the release (a click): that capture began with nothing held.
        assertEquals("-", buttons.show(KeyEvent.KEYCODE_BACK, mouse, false, capture = 2))
        // A release whose press went on is the app's.
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, mouse, false, capture = 2))
    }

    @Test fun aNewPressIsNeverTakenForARepeatOfAnOldOne() {
        val buttons = AndroidMouseButtons()
        assertEquals("x1↓", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true))
        // Its release never came (the window lost the key): the next press is a press.
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, mouse, true, capture = null))
        assertNull(buttons.show(KeyEvent.KEYCODE_BACK, mouse, false, capture = null))
        assertEquals("x1↓", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true, capture = 3))
        assertEquals("x1↓", buttons.show(KeyEvent.KEYCODE_BACK, mouse, true, capture = 3))
        assertEquals("x1↑", buttons.show(KeyEvent.KEYCODE_BACK, mouse, false, capture = 3))
    }
}
