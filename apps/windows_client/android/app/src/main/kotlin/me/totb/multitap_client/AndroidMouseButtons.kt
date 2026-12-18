package me.totb.multitap_client

import android.view.InputDevice
import android.view.KeyEvent

/**
 * A mouse's side buttons in a session. Android's input reader turns a mouse's
 * BUTTON_BACK and BUTTON_FORWARD into KEYCODE_BACK and KEYCODE_FORWARD from
 * the mouse itself, so Back would ask to disconnect and Forward would do
 * nothing. While the desktop has the input they are its X buttons, x1 back
 * and x2 forward, as the Windows app sends them; Dart adds where the pointer
 * is. Under 마우스 잠금 the captured mouse (a relative source) reports them in
 * its button state already (GameMouse.kt): its keys are only kept from the
 * app. A press taken here keeps its repeats and its release here too; the
 * release goes to the desktop only within the capture its press went in
 * (any later one began with every button let go, and Windows takes a lone
 * release of a side button as a whole Back or Forward).
 */
class AndroidMouseButtons {
    data class Button(val name: String, val down: Boolean)

    private val held = HashMap<Int, Long>() // keyCode -> the capture its press went in, or NOT_SENT

    /**
     * [capture]: the capture that has the input now (AndroidMedia.inputCapture), null when the
     * desktop does not have it. null: the key goes on; else taken, and the desktop gets these.
     */
    fun map(keyCode: Int, source: Int, down: Boolean, repeat: Int, capture: Long?): List<Button>? {
        val name = when (keyCode) {
            KeyEvent.KEYCODE_BACK -> "x1"
            KeyEvent.KEYCODE_FORWARD -> "x2"
            else -> return null
        }
        if (!down) {
            val pressed = held.remove(keyCode) ?: return null
            return if (pressed != NOT_SENT && pressed == capture) listOf(Button(name, false)) else emptyList()
        }
        if (repeat > 0) return if (held.containsKey(keyCode)) emptyList() else null
        held.remove(keyCode)
        if (source and InputDevice.SOURCE_MOUSE_RELATIVE == InputDevice.SOURCE_MOUSE_RELATIVE) {
            held[keyCode] = NOT_SENT
            return emptyList()
        }
        if (source and InputDevice.SOURCE_MOUSE != InputDevice.SOURCE_MOUSE || capture == null) return null
        held[keyCode] = capture
        return listOf(Button(name, true))
    }

    private companion object {
        const val NOT_SENT = -1L
    }
}
