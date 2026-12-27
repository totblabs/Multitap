package me.totb.multitap_client

import android.view.MotionEvent
import me.totb.multitap_client.Touchpad.Event
import org.junit.Assert.assertEquals
import org.junit.Test

// Touchpad.kt without a device: the events AOSP sends for a touchpad, read from its TouchInputMapper
// (Android 11, 12 and 13) and GestureConverter (14, 15 and 16), and what Flutter makes of what goes on.
class TouchpadTest {
    private var pad = pad()
    /** [marks]: Android 12 and later. */
    private fun pad(marks: Boolean = true) = Touchpad(slop = 16f, tapMillis = 400, marks)
    private val flutter = Flutter()
    private var down: Event? = null

    /**
     * The rules of AndroidTouchProcessor (Flutter 3.47.9) that decide here: a mouse's contact without
     * buttons is a scroll until it ends, and while one is open the device's hover is dropped.
     */
    private class Flutter {
        val got = ArrayList<String>()
        private var scroll: Event? = null

        fun mouse(action: Int, buttons: Int, at: Event) {
            if (action == MotionEvent.ACTION_DOWN && buttons == 0) scroll = at
            val from = scroll
            if (from != null) when (action) {
                MotionEvent.ACTION_DOWN -> got += "scroll at ${at.x},${at.y}"
                MotionEvent.ACTION_MOVE -> got += "by ${at.x - from.x},${at.y - from.y}"
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { got += "scroll ends"; scroll = null }
            } else when (action) {
                MotionEvent.ACTION_DOWN -> got += "press $buttons at ${at.x},${at.y}"
                MotionEvent.ACTION_MOVE -> got += "drag $buttons to ${at.x},${at.y}"
                MotionEvent.ACTION_UP -> got += "release at ${at.x},${at.y}"
                MotionEvent.ACTION_CANCEL -> got += "cancel"
                MotionEvent.ACTION_HOVER_MOVE -> got += "hover ${at.x},${at.y}"
                MotionEvent.ACTION_SCROLL -> got += "wheel"
            }
        }

        fun finger(action: Int) {
            got += "finger " + when (action) {
                MotionEvent.ACTION_DOWN -> "down"
                MotionEvent.ACTION_POINTER_DOWN -> "second down"
                MotionEvent.ACTION_MOVE -> "move"
                MotionEvent.ACTION_POINTER_UP -> "second up"
                MotionEvent.ACTION_UP -> "up"
                else -> "cancel"
            }
        }
    }

    /** What Flutter gets for these events, AndroidTouchpad.kt between them. */
    private fun sent(vararg events: Event): List<String> {
        flutter.got.clear()
        for (event in events) {
            if (event.action == MotionEvent.ACTION_DOWN) down = event
            for (step in pad.next(event)) when (step) {
                is Touchpad.Mouse -> flutter.mouse(step.action, step.buttons, if (step.kept) down!! else event)
                is Touchpad.Finger -> flutter.finger(
                    if (step.cancel) MotionEvent.ACTION_CANCEL else if (step.kept) down!!.action else event.action)
            }
        }
        return flutter.got.toList()
    }

    private fun hover(x: Float, y: Float, time: Long = 0) = Event(MotionEvent.ACTION_HOVER_MOVE, time, x, y)
    private fun down(time: Long, x: Float, y: Float, buttons: Int = 0, kind: Int = 0, gesture: Boolean = false) =
        Event(MotionEvent.ACTION_DOWN, time, x, y, buttons, kind, gesture)
    private fun move(time: Long, x: Float, y: Float, buttons: Int = 0, kind: Int = 0, gesture: Boolean = false) =
        Event(MotionEvent.ACTION_MOVE, time, x, y, buttons, kind, gesture)
    private fun up(time: Long, x: Float, y: Float, buttons: Int = 0, kind: Int = 0, gesture: Boolean = false) =
        Event(MotionEvent.ACTION_UP, time, x, y, buttons, kind, gesture)

    private val primary = MotionEvent.BUTTON_PRIMARY
    private val secondary = MotionEvent.BUTTON_SECONDARY
    private val swipe = MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE
    private val pinch = MotionEvent.CLASSIFICATION_PINCH
    private val systemSwipe = 4

    @Test fun thePointerFollowsTheFinger() {
        assertEquals(listOf("hover 10.0,10.0", "hover 12.0,14.0"),
            sent(Event(MotionEvent.ACTION_HOVER_ENTER, 0, 10f, 10f), hover(10f, 10f), hover(12f, 14f, 8), Event(MotionEvent.ACTION_HOVER_EXIT, 9)))
        assertEquals(listOf("wheel"), sent(Event(MotionEvent.ACTION_SCROLL, 20, 12f, 14f)))
    }

    @Test fun aTapWithoutButtonsIsALeftClick() {
        // Up to Android 13: down when the finger has lifted, up 150 ms later.
        assertEquals(emptyList<String>(), sent(down(100, 50f, 60f)))
        assertEquals(listOf("press 1 at 50.0,60.0", "release at 50.0,60.0"), sent(up(250, 50f, 60f)))
        // The second tap of a double tap ends the first, and may have begun a little beside it.
        assertEquals(listOf("press 1 at 50.0,60.0", "release at 50.0,60.0", "press 1 at 52.0,61.0", "release at 52.0,61.0", "hover 52.0,61.0"),
            sent(down(1000, 50f, 60f), move(1040, 51f, 60f), up(1100, 51f, 60f), down(1100, 52f, 61f), up(1250, 52f, 61f), hover(52f, 61f, 1250)))
        // Held for as long as a long press it is no click.
        assertEquals(emptyList<String>(), sent(down(2000, 50f, 60f), up(2400, 50f, 60f)))
    }

    @Test fun aPressKeepsItsButtonAndDrags() {
        // Up to Android 13 the buttons are on the contact itself.
        assertEquals(listOf("press 1 at 50.0,60.0", "drag 1 to 90.0,60.0", "release at 90.0,60.0"),
            sent(down(0, 50f, 60f, primary), move(20, 90f, 60f, primary), up(40, 90f, 60f)))
        assertEquals(listOf("press 2 at 90.0,60.0", "release at 90.0,60.0"), sent(down(100, 90f, 60f, secondary), up(160, 90f, 60f)))
        // From 14 button events come with it, and a tap is all of them at one moment; two fingers are the right button.
        for (button in listOf(primary, secondary, MotionEvent.BUTTON_TERTIARY)) assertEquals(
            listOf("press $button at 50.0,60.0", "release at 50.0,60.0", "hover 50.0,60.0"),
            sent(Event(MotionEvent.ACTION_HOVER_EXIT, 300), down(300, 50f, 60f, button), Event(MotionEvent.ACTION_BUTTON_PRESS, 300, 50f, 60f, button),
                Event(MotionEvent.ACTION_BUTTON_RELEASE, 300, 50f, 60f), up(300, 50f, 60f), Event(MotionEvent.ACTION_HOVER_ENTER, 300), hover(50f, 60f, 300)))
        // A contact taken back lets the button go.
        assertEquals(listOf("press 1 at 50.0,60.0", "cancel"), sent(down(400, 50f, 60f, primary), Event(MotionEvent.ACTION_CANCEL, 420, 50f, 60f)))
    }

    @Test fun aFingerThatComesBackAfterATapDrags() {
        // Android 12 and 13: the tap's contact goes on with the finger that came back, without a button and without the mark of a gesture.
        assertEquals(listOf("press 1 at 50.0,60.0", "drag 1 to 70.0,60.0", "drag 1 to 52.0,60.0", "release at 52.0,60.0", "hover 52.0,60.0"),
            sent(down(0, 50f, 60f), move(60, 55f, 60f), move(70, 70f, 60f), move(90, 52f, 60f), up(900, 52f, 60f), hover(52f, 60f, 900)))
        // One taken back, or whose end never came, leaves no button down.
        assertEquals(listOf("press 1 at 50.0,60.0", "drag 1 to 90.0,60.0", "cancel"),
            sent(down(1000, 50f, 60f), move(1070, 90f, 60f), Event(MotionEvent.ACTION_CANCEL, 1100, 90f, 60f)))
        assertEquals(listOf("press 1 at 50.0,60.0", "drag 1 to 90.0,60.0", "cancel", "press 1 at 90.0,60.0", "release at 90.0,60.0"),
            sent(down(2000, 50f, 60f), move(2070, 90f, 60f), down(2200, 90f, 60f), up(2350, 90f, 60f)))
    }

    @Test fun buttonsMayComeAfterTheContact() {
        assertEquals(listOf("press 2 at 50.0,60.0", "release at 50.0,60.0"),
            sent(down(0, 50f, 60f), Event(MotionEvent.ACTION_BUTTON_PRESS, 1, 50f, 60f, secondary), Event(MotionEvent.ACTION_BUTTON_RELEASE, 90, 50f, 60f), up(90, 50f, 60f)))
        assertEquals(listOf("press 1 at 50.0,60.0", "drag 1 to 55.0,60.0", "release at 55.0,60.0"),
            sent(down(200, 50f, 60f), move(210, 55f, 60f, primary), up(300, 55f, 60f)))
    }

    @Test fun twoFingersScroll() {
        // From Android 14 it says so from the first event on.
        assertEquals(listOf("scroll at 50.0,60.0", "by 0.0,-3.0", "by 0.0,-40.0", "scroll ends", "hover 50.0,60.0"),
            sent(down(0, 50f, 60f, kind = swipe), move(0, 50f, 57f, kind = swipe), move(16, 50f, 20f, kind = swipe), up(30, 50f, 20f, kind = swipe), hover(50f, 60f, 30)))
        // Android 13 and 12 mark it as a gesture, 11 says nothing: a contact without buttons that moves. Nothing of the way is lost.
        for (marks in listOf(false, true)) {
            pad = pad(marks)
            assertEquals(listOf("scroll at 50.0,60.0", "by 17.0,0.0", "by 60.0,2.0", "scroll ends", "hover 50.0,60.0"),
                sent(down(100, 50f, 60f, gesture = marks), move(110, 58f, 60f, gesture = marks), move(120, 67f, 60f, gesture = marks),
                    move(130, 110f, 62f, gesture = marks), up(140, 110f, 62f, gesture = marks), hover(50f, 60f, 140)))
        }
        // Android 14 with its older reader tells it only once the fingers move.
        assertEquals(listOf("scroll at 50.0,60.0", "by 0.0,4.0", "scroll ends"),
            sent(down(200, 50f, 60f, gesture = true), move(210, 50f, 64f, kind = swipe, gesture = true), up(220, 50f, 64f, gesture = true)))
        // Android 15 stops a page that still rolls with a scroll that is taken back at once.
        assertEquals(listOf("scroll at 50.0,60.0", "scroll ends"), sent(down(300, 50f, 60f, kind = swipe), Event(MotionEvent.ACTION_CANCEL, 300, 50f, 60f, 0, swipe, canceled = true)))
    }

    @Test fun restingFingersPressNothing() {
        assertEquals(emptyList<String>(), sent(down(0, 50f, 60f, gesture = true), up(90, 50f, 60f, gesture = true)))
        assertEquals(emptyList<String>(), sent(down(100, 50f, 60f), Event(MotionEvent.ACTION_CANCEL, 120, 50f, 60f)))
        assertEquals(emptyList<String>(), sent(down(200, 50f, 60f), up(220, 50f, 60f).copy(canceled = true)))
        // Two fingers rest and the pad is pressed: one click, the press's own.
        assertEquals(listOf("press 1 at 50.0,60.0", "release at 50.0,60.0"),
            sent(down(300, 50f, 60f), up(340, 50f, 60f, primary), down(340, 50f, 60f, primary), up(400, 50f, 60f)))
    }

    @Test fun severalPointersAreFingers() {
        // From Android 14 a pinch says so; a small one must not end as the two-finger tap of the glass.
        fun of(action: Int, time: Long) = Event(action, time, 50f, 60f, 0, pinch)
        assertEquals(listOf("finger down", "finger second down", "finger move", "finger cancel"),
            sent(of(MotionEvent.ACTION_DOWN, 0), of(MotionEvent.ACTION_POINTER_DOWN, 0), of(MotionEvent.ACTION_MOVE, 10), of(MotionEvent.ACTION_POINTER_UP, 20), of(MotionEvent.ACTION_UP, 20)))
        assertEquals(listOf("finger down", "finger second down", "finger cancel", "press 1 at 50.0,60.0", "release at 50.0,60.0"),
            sent(of(MotionEvent.ACTION_DOWN, 30), of(MotionEvent.ACTION_POINTER_DOWN, 30), of(MotionEvent.ACTION_CANCEL, 40), down(50, 50f, 60f, primary), up(50, 50f, 60f)))
        // Before, fingers that move apart are only several pointers.
        assertEquals(listOf("finger down", "finger second down", "finger move", "finger second up", "finger up"),
            sent(down(100, 50f, 60f, gesture = true), Event(MotionEvent.ACTION_POINTER_DOWN, 100, 50f, 60f), move(120, 40f, 60f), Event(MotionEvent.ACTION_POINTER_UP, 140), up(140, 40f, 60f)))
    }

    @Test fun theSystemsSwipeGoesNowhere() {
        fun of(action: Int) = Event(action, 0, 50f, 60f, 0, systemSwipe)
        assertEquals(emptyList<String>(), sent(of(MotionEvent.ACTION_DOWN), of(MotionEvent.ACTION_POINTER_DOWN), of(MotionEvent.ACTION_POINTER_DOWN),
            of(MotionEvent.ACTION_MOVE), of(MotionEvent.ACTION_POINTER_UP), of(MotionEvent.ACTION_POINTER_UP), of(MotionEvent.ACTION_UP)))
        assertEquals(emptyList<String>(), sent(of(MotionEvent.ACTION_DOWN), of(MotionEvent.ACTION_POINTER_DOWN), of(MotionEvent.ACTION_CANCEL)))
        assertEquals(listOf("hover 10.0,10.0"), sent(hover(10f, 10f)))
    }

    @Test fun aContactWithoutItsEndLeavesNothingBehind() {
        assertEquals(listOf("press 1 at 50.0,60.0", "cancel", "press 2 at 70.0,60.0", "release at 70.0,60.0"),
            sent(down(0, 50f, 60f, primary), down(100, 70f, 60f, secondary), up(110, 70f, 60f)))
        assertEquals(listOf("scroll at 50.0,60.0", "scroll ends", "press 1 at 50.0,60.0", "release at 50.0,60.0"),
            sent(down(200, 50f, 60f, kind = swipe), down(300, 50f, 60f), up(350, 50f, 60f)))
    }
}
