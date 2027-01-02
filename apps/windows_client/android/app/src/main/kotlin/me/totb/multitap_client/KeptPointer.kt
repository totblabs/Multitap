package me.totb.multitap_client

import android.view.MotionEvent
import kotlin.math.abs
import kotlin.math.exp
import kotlin.math.pow

/*
 * pointer-keep-v1, the pure part. A mouse that rests half a second at the very
 * edge of the screen makes Android bring its bars (SystemUI's status bar at the
 * top, the navigation bar or taskbar at the bottom, makers' panels at the sides),
 * and an app cannot refuse that (AOSP SystemGesturesPointerEventListener and
 * DisplayPolicy.requestTransientBars). So while a desktop is shown the app keeps
 * Android's pointer captured and moves one of its own: the captured mouse's
 * movement becomes the events of an ordinary mouse at that pointer's place, and
 * everything after it (Flutter, the picture, the app's buttons and menus) works
 * as with Android's. Android itself sees no pointer at any edge.
 *
 * AndroidKeptPointer.kt draws the pointer and gives the events out,
 * AndroidGameMouse.kt takes and gives back the capture. Only Android's constants
 * here, so the JVM tests cover all of it.
 */

/**
 * The app's own pointer: where it is (in the window, in pixels; it does not leave
 * the box it is given: the screen without a camera cutout, where the desktop's
 * picture is) and which of the mouse's main buttons are down there. The steps are
 * the events that Android's input reader makes of an ordinary mouse: a press
 * begins with the first button that goes down and ends with the last that is let
 * go of. The side buttons are not among them, as they are keys there
 * (AndroidMouseButtons.kt).
 *
 * [ignored]: buttons that are down already and belong to a press that has ended
 * for the app: they count again once they were let go of.
 */
internal class KeptPointer(x: Float, y: Float, private var left: Int, private var top: Int, private var right: Int, private var bottom: Int,
    private var ignored: Int = 0) {
    /** One MotionEvent of a mouse: [action] at [x], [y] with [buttons] down after it. */
    class Step(val action: Int, val x: Float, val y: Float, val buttons: Int, val vertical: Float = 0f, val horizontal: Float = 0f) {
        /** Whether it goes the way of a touch (a press and what belongs to it) or of a hover. */
        val pressed get() = action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_MOVE ||
            action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL
    }

    var x = within(x, left, right)
        private set
    var y = within(y, top, bottom)
        private set

    /** The main buttons of the press that goes on, 0 without one. */
    var buttons = 0
        private set

    // Nothing was said yet: the first word is where the pointer is and that nothing is down, moved or not.
    private var fresh = true

    /** Another box (the phone was turned): the pointer stays inside. A press goes on where it is. */
    fun box(left: Int, top: Int, right: Int, bottom: Int) {
        this.left = left
        this.top = top
        this.right = right
        this.bottom = bottom
        x = within(x, left, right)
        y = within(y, top, bottom)
    }

    /** The mouse moved so many pixels and says these buttons are down. Nothing changed: nothing to say. */
    fun input(dx: Float, dy: Float, buttonState: Int): List<Step> {
        val fromX = x; val fromY = y; val was = buttons
        x = within(x + finite(dx), left, right)
        y = within(y + finite(dy), top, bottom)
        val down = buttonState and MAIN
        ignored = ignored and down
        buttons = down and ignored.inv()
        val moved = x != fromX || y != fromY
        if (was == 0) {
            val first = fresh
            fresh = false
            // A press begins where the pointer is by now, as Android's does: a hover before it would say that no button is down.
            if (buttons != 0) return listOf(step(MotionEvent.ACTION_DOWN))
            if (moved) return listOf(step(MotionEvent.ACTION_HOVER_MOVE))
            // Flutter's engine passes a hover on only from another place than the last: a hair beside it.
            return if (first) listOf(Step(MotionEvent.ACTION_HOVER_MOVE, if (x - HAIR >= left) x - HAIR else x + HAIR, y, 0)) else emptyList()
        }
        if (buttons != 0) return if (moved || buttons != was) listOf(step(MotionEvent.ACTION_MOVE)) else emptyList()
        val up = step(MotionEvent.ACTION_UP)
        // Android lets the pointer hover again at the place of the release.
        val after = step(MotionEvent.ACTION_HOVER_MOVE)
        return if (moved) listOf(Step(MotionEvent.ACTION_MOVE, x, y, was), up, after) else listOf(up, after)
    }

    /** The wheel, in notches, at the pointer's place. */
    fun wheel(vertical: Float, horizontal: Float) =
        Step(MotionEvent.ACTION_SCROLL, x, y, buttons, finite(vertical), finite(horizontal))

    /** The pointer is somebody else's from here: a press that goes on is cancelled, as Android does it. */
    fun cancel(): Step? {
        if (buttons == 0) return null
        buttons = 0
        return step(MotionEvent.ACTION_CANCEL)
    }

    /** Android ended what the mouse does (it went away): a press that goes on is cancelled, its buttons count again once let go of. */
    fun interrupt(): Step? {
        ignored = ignored or buttons
        return cancel()
    }

    private fun step(action: Int) = Step(action, x, y, buttons)

    companion object {
        /** MotionEvent's primary, secondary and tertiary button. */
        const val MAIN = 7
        /** Less than any screen shows. */
        private const val HAIR = 1 / 64f
        private fun finite(value: Float) = if (value.isNaN() || value.isInfinite()) 0f else value
        /** Up to the far side of the last pixel: over a picture that ends there, that is the desktop's own last pixel. */
        private fun within(at: Float, from: Int, to: Int) = finite(at).coerceIn(from.toFloat(), (to - HAIR).coerceAtLeast(from.toFloat()))
    }
}

/**
 * One gesture at a time. The window gives every event of a touch to the view its
 * first one went to, whoever it is from: with a press of the app's own pointer and
 * a finger together, the end of the one would be taken for the end of the other,
 * and a button would stay down on the desktop. As with Android itself a press of
 * the mouse ends what a finger or a pen does (a thumb that rests on the screen
 * must not make the mouse's buttons dead). The other way round the press goes on,
 * where Android would end it: a hand that comes to rest on the screen must not
 * end a drag of the mouse.
 */
internal class OneGesture {
    private enum class Other { NONE, GOING, DROPPED }
    private var other = Other.NONE

    /** The mouse presses. True: a finger's or a pen's gesture goes on, which the window is told is cancelled; it hears no more of it. */
    fun pressed(): Boolean {
        if (other != Other.GOING) return false
        other = Other.DROPPED
        return true
    }

    /** An event of a finger or a pen on the screen; [pressing]: the app's own pointer has a press. True: the window does not get it. */
    fun touch(action: Int, pressing: Boolean): Boolean {
        if (action == MotionEvent.ACTION_DOWN) other = if (pressing) Other.DROPPED else Other.GOING
        val dropped = other == Other.DROPPED
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) other = Other.NONE
        return dropped
    }
}

/**
 * How far Android's pointer goes for the mouse's movement: a captured mouse says
 * its own counts from Android 13 on (CursorInputMapper switches the acceleration
 * off with the capture; before, they have it already), so the app's pointer does
 * what Android's would have done:
 *
 * - up to Android 14, VelocityControl with InputReaderConfiguration's numbers:
 *   2^(speed / 4) up to 500 counts a second, three times that from 3000 on;
 * - from Android 15 on, AccelerationCurve.cpp ([curve]), taking the mouse for one
 *   of 800 counts an inch.
 *
 * The wheel has none of it: a notch is a notch on the desktop, as with a mouse there.
 *
 * [speed]: the person's setting, -7 to 7 (Settings.System "pointer_speed").
 * [velocity]: counts a second as android.view.VelocityTracker says it,
 * which is the code Android measures them with; 0 where it cannot say yet.
 */
internal class MouseSpeed(private val sdk: Int, speed: Int) {
    private val speed = speed.coerceIn(-7, 7)

    fun pointer(velocity: Float): Float = when {
        sdk < ANDROID_13 -> 1f
        sdk < ANDROID_15 -> ramp(velocity, 2f.pow(this.speed / 4f), 500f, 3000f, 3f)
        else -> curve(velocity / 800f * 25.4f, speed)
    }

    private fun ramp(velocity: Float, scale: Float, low: Float, high: Float, most: Float): Float {
        val speed = velocity * scale
        return when {
            speed >= high -> scale * most
            speed > low -> scale * (1 + (speed - low) / (high - low) * (most - 1))
            else -> scale
        }
    }

    companion object {
        private const val ANDROID_13 = 33
        private const val ANDROID_15 = 35

        /** AccelerationCurve.cpp at [mm] millimetres a second of the hand, for the person's [speed] of -7 to 7. */
        fun curve(mm: Float, speed: Int): Float {
            val segment = CURVE.first { mm <= it[0] }
            val gain = 0.64f * FACTORS[speed + 7] / 10f
            return gain * (segment[1] + if (segment[2] == 0f) 0f else segment[2] / mm)
        }

        /** Up to so many mm/s: the gain, and what is added to it over the speed. */
        private val CURVE = listOf(
            floatArrayOf(32.002f, 3.19f, 0f),
            floatArrayOf(52.83f, 4.79f, -51.254f),
            floatArrayOf(119.124f, 7.28f, -182.737f),
            floatArrayOf(Float.POSITIVE_INFINITY, 15.04f, -1107.556f))
        private val FACTORS = intArrayOf(1, 2, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 16, 18, 20)
    }
}

/**
 * The same for a touchpad that Android reads for the app ([padIsRead]). Android's own pointer and the page under two fingers
 * go by [MouseSpeed.curve] over the speed of the fingers, on a screen it takes for one of 133 pixels an inch; for an app that
 * has the pointer it leaves the curve out and says 50 for each millimetre of one finger and 0.15 of a notch for each of two,
 * whatever the pad's own units are (TouchpadInputMapper's properties "Pointer Accel Curve" and "Scroll Accel Curve", read on
 * Android 17 and 17 QPR2 both ways, and how far its pointer went). The person's own speed for touchpads
 * ("touchpad_pointer_speed") is not told to apps: Android's middle one stands for it.
 */
internal object PadSpeed {
    /** What one finger says for a millimetre, and two fingers in the same measure for a notch: [pointer] and [wheel] take both as one speed. */
    const val UNITS_PER_MM = 50f
    const val UNITS_PER_NOTCH = UNITS_PER_MM / .15f
    private const val PIXELS_PER_MM = 133f / 25.4f
    /** lib/ui/trackpad_scroll.dart: the wheel's units on the desktop (120 are a notch) for each of Flutter's pixels that the page moves. */
    private const val WHEEL_PER_PIXEL = 2.5f

    /** The pixels of the pointer for each unit that one finger says, at [velocity] units a second. */
    fun pointer(velocity: Float) = PIXELS_PER_MM * MouseSpeed.curve(velocity / UNITS_PER_MM, 0) / UNITS_PER_MM

    /**
     * What to make of the notches two fingers say at [velocity], so that the desktop's page goes as far as with Android's own
     * pointer, where the app hears the page's way and not a wheel; [density]: the screen's pixels for one of Flutter's.
     */
    fun wheel(velocity: Float, density: Float) = pointer(velocity) * UNITS_PER_NOTCH / density * WHEEL_PER_PIXEL / 120f
}

/**
 * Which way two fingers on a touchpad turn the page. Android's own pointer gives the app the whole stroke, and its first way counts
 * to its end (TrackpadScroll); an app that has the pointer hears single turns, with no word about the stroke's end. Here the way most
 * went in the last moment counts: fingers that waver, or come to rest sideways, do not move the page across, and a new
 * stroke the other way does at once.
 */
internal class PadAxis {
    private var vertical = 0f
    private var horizontal = 0f
    private var last = 0L

    fun reset() { vertical = 0f; horizontal = 0f; last = 0 }

    /** Whether this turn, at [time] in milliseconds, goes across. */
    fun across(v: Float, h: Float, time: Long): Boolean {
        val stays = exp(-(time - last).coerceIn(0, 10_000) / MOMENT)
        last = time
        vertical = vertical * stays + abs(v)
        horizontal = horizontal * stays + abs(h)
        return horizontal > vertical
    }

    private companion object { const val MOMENT = 60f }
}
