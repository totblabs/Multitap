package me.totb.multitap_client

import android.view.MotionEvent
import kotlin.math.hypot

/**
 * A touchpad's events as the mouse's they stand for (keyboard covers, Bluetooth). Android moves its
 * own pointer with a touchpad but calls the tool of its events a finger, under the source MOUSE.
 * Flutter reads the tool alone: a finger on the glass, which never hovers and has no buttons.
 *
 * What an event means is read from what it says (AOSP's TouchInputMapper up to Android 13, its
 * GestureConverter from 14); the version tells only whether a gesture says that it is one ([marks]):
 * - a contact with buttons is a press, and moving with it a drag;
 * - one without buttons is a tap when it ends where it began, and a scroll once it is called that
 *   (from 14) or moves (before). Where gestures are marked and this is none, it is a tap whose
 *   finger came back and moves on: a drag (12 and 13). Until it is known the contact is held back:
 *   a press that turns out to be a scroll cannot be taken back from the desktop;
 * - several pointers are the fingers of a pinch, which zooms the picture as on the glass;
 * - a swipe with three or more is the system's own (home, back) and goes nowhere.
 *
 * Only Android's constants here, so the JVM tests cover all of it; AndroidTouchpad.kt is the glue.
 */
internal class Touchpad(private val slop: Float, private val tapMillis: Long, private val marks: Boolean) {
    /**
     * What of a MotionEvent matters. [gesture]: Android says it cannot bring a window to the front,
     * as a tap or a press can: two fingers on the pad, resting or moving. Android 11 never says so,
     * and there a tap's drag cannot be told from a scroll.
     */
    data class Event(
        val action: Int, val time: Long, val x: Float = 0f, val y: Float = 0f, val buttons: Int = 0,
        val classification: Int = MotionEvent.CLASSIFICATION_NONE, val gesture: Boolean = false, val canceled: Boolean = false,
    )

    /** What goes on in the event's place; [Mouse.kept], [Finger.kept]: at the contact's kept Down. */
    sealed interface Step
    data class Mouse(val action: Int, val buttons: Int = 0, val kept: Boolean = false) : Step
    /** As it is, a finger's; [cancel]: every finger taken back. */
    data class Finger(val kept: Boolean = false, val cancel: Boolean = false) : Step

    private enum class Contact { NONE, HELD, PRESS, DRAG, SCROLL, FINGERS, PINCH, IGNORED }
    private var contact = Contact.NONE
    private var x = 0f
    private var y = 0f
    private var since = 0L
    private var tap = false

    /** The contact's Down is kept: what follows tells what it was. */
    val holding get() = contact == Contact.HELD

    fun next(event: Event): List<Step> = when (event.action) {
        MotionEvent.ACTION_DOWN -> down(event)
        MotionEvent.ACTION_MOVE -> move(event)
        MotionEvent.ACTION_POINTER_DOWN -> when (contact) {
            Contact.HELD -> {
                contact = if (event.classification == MotionEvent.CLASSIFICATION_PINCH) Contact.PINCH else Contact.FINGERS
                listOf(Finger(kept = true), Finger())
            }
            Contact.FINGERS, Contact.PINCH -> listOf(Finger())
            else -> emptyList()
        }
        MotionEvent.ACTION_POINTER_UP -> when (contact) {
            Contact.FINGERS -> listOf(Finger())
            // On the glass two fingers that lift without having moved much are a right click; a small pinch is none.
            Contact.PINCH -> { contact = Contact.IGNORED; listOf(Finger(cancel = true)) }
            else -> emptyList()
        }
        MotionEvent.ACTION_UP -> up(event)
        MotionEvent.ACTION_CANCEL -> cancel()
        MotionEvent.ACTION_BUTTON_PRESS -> if (holding && event.buttons != 0) press(event) else listOf(Mouse(event.action, event.buttons))
        else -> listOf(Mouse(event.action, event.buttons)) // hover, scroll, button release
    }

    private fun down(event: Event): List<Step> {
        // A contact whose end never came would leave its button down, or Flutter's scroll open for good.
        val lost = if (contact == Contact.PRESS || contact == Contact.DRAG || contact == Contact.SCROLL) cancel() else emptyList()
        x = event.x; y = event.y; since = event.time; tap = !event.gesture
        contact = when {
            event.classification == MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE -> Contact.SCROLL
            event.classification == MotionEvent.CLASSIFICATION_PINCH -> Contact.PINCH
            event.classification == MULTI_FINGER_SWIPE -> Contact.IGNORED
            event.buttons != 0 -> Contact.PRESS
            else -> Contact.HELD
        }
        return lost + when (contact) {
            Contact.SCROLL -> listOf(Mouse(event.action))
            Contact.PINCH -> listOf(Finger())
            Contact.PRESS -> listOf(Mouse(event.action, event.buttons))
            else -> emptyList()
        }
    }

    private fun move(event: Event): List<Step> = when (contact) {
        Contact.HELD -> when {
            event.buttons != 0 -> press(event)
            event.classification == MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE || far(event) && !(marks && tap) -> {
                contact = Contact.SCROLL
                listOf(Mouse(MotionEvent.ACTION_DOWN, kept = true), Mouse(event.action))
            }
            far(event) -> {
                contact = Contact.DRAG
                listOf(Mouse(MotionEvent.ACTION_DOWN, MotionEvent.BUTTON_PRIMARY, kept = true), Mouse(event.action, MotionEvent.BUTTON_PRIMARY))
            }
            else -> emptyList()
        }
        Contact.PRESS -> listOf(Mouse(event.action, event.buttons))
        Contact.DRAG -> listOf(Mouse(event.action, MotionEvent.BUTTON_PRIMARY))
        Contact.SCROLL -> listOf(Mouse(event.action))
        Contact.FINGERS, Contact.PINCH -> listOf(Finger())
        else -> emptyList()
    }

    /** The buttons came after the contact's Down. */
    private fun press(event: Event): List<Step> {
        contact = Contact.PRESS
        return listOf(Mouse(MotionEvent.ACTION_DOWN, event.buttons, kept = true), Mouse(event.action, event.buttons))
    }

    private fun up(event: Event): List<Step> = when (contact) {
        // With buttons: two resting fingers whose pad was pressed just now; the press comes as a contact of its own.
        Contact.HELD -> if (tap && event.buttons == 0 && !event.canceled && !far(event) && event.time - since < tapMillis)
            listOf(Mouse(MotionEvent.ACTION_DOWN, MotionEvent.BUTTON_PRIMARY, kept = true), Mouse(event.action, kept = true))
        else emptyList()
        Contact.PRESS, Contact.DRAG, Contact.SCROLL -> listOf(Mouse(event.action))
        Contact.FINGERS -> listOf(Finger())
        Contact.PINCH -> listOf(Finger(cancel = true))
        else -> emptyList()
    }.also { contact = Contact.NONE }

    private fun cancel(): List<Step> = when (contact) {
        Contact.PRESS, Contact.DRAG, Contact.SCROLL -> listOf(Mouse(MotionEvent.ACTION_CANCEL))
        Contact.FINGERS, Contact.PINCH -> listOf(Finger(cancel = true))
        else -> emptyList()
    }.also { contact = Contact.NONE }

    private fun far(event: Event) = hypot(event.x - x, event.y - y) > slop

    private companion object {
        /** MotionEvent.CLASSIFICATION_MULTI_FINGER_SWIPE: hidden from apps, but on the events they get. */
        const val MULTI_FINGER_SWIPE = 4
    }
}
