package me.totb.multitap_client

import android.view.InputDevice
import android.view.MotionEvent
import kotlin.math.abs
import kotlin.math.max

/*
 * pointer-hold-v1 on Android, the pure part (docs/remote-session-protocol.md,
 * "Held pointer"). There the mouse is always sent the way games take it: while
 * the desktop's application takes movement and no place, the app takes
 * Android's pointer by itself and sends what the mouse says (AndroidGameMouse.kt
 * is the glue, lib/android/android_held_mouse.dart decides when). Only Android's
 * constants here, so the JVM tests cover all of it.
 */

/**
 * Whether a device with these sources moves Android's pointer. While the pointer
 * is captured Android itself changes what the device says it is: a mouse is a
 * relative mouse and no mouse, a touchpad a touchpad and no mouse (InputReader,
 * "Reconfiguring input devices, changes=POINTER_CAPTURE"). It is still plugged
 * in: read as gone, the capture was given back the moment Android gave it.
 */
internal fun pointsOrIsCaptured(sources: Int) =
    sources and InputDevice.SOURCE_MOUSE == InputDevice.SOURCE_MOUSE ||
        sources and InputDevice.SOURCE_MOUSE_RELATIVE == InputDevice.SOURCE_MOUSE_RELATIVE ||
        sources and InputDevice.SOURCE_TOUCHPAD == InputDevice.SOURCE_TOUCHPAD

/**
 * Whether Android goes on reading a touchpad while an app has the pointer: from 17 on it says movement, clicks, taps and
 * scrolling as a mouse's then (View.POINTER_CAPTURE_MODE_RELATIVE, what requestPointerCapture() asks for there), before
 * that only where the fingers are.
 */
internal fun padIsRead(sdk: Int) = sdk >= 37

/**
 * What all the mice hold down together. Each says only its own buttons: one that
 * is moved while a button of another is down (a mouse beside a trackball, or one
 * of the two mice that some receivers make of a single one) must not let go of it.
 */
internal class MiceButtons {
    private val down = HashMap<Int, Int>()

    val all get() = down.values.fold(0) { sum, buttons -> sum or buttons }

    /** [device] says its [buttonState]. What is down now. */
    fun said(device: Int, buttonState: Int): Int {
        val buttons = buttonState and 0x1F
        if (buttons == 0) down.remove(device) else down[device] = buttons
        return all
    }

    /** Only [devices] are plugged in. True: one that went away held a button down. */
    fun only(devices: Set<Int>) = down.keys.retainAll(devices)

    fun clear() = down.clear()
}

/**
 * One capture's input. Movement goes as moveRelative at most every 4 ms and the
 * vertical wheel as a wheel without a place ([inject], relative-mouse-v1), each
 * after the movement before it. The five buttons are not sent from here: [told]
 * hears them as they are, first with the first event whatever they are and then
 * at every change, after the movement before the change. Dart answers for them,
 * because a press may begin before the capture and end after it, and one owner
 * must know what the desktop still holds.
 */
internal class HeldMouseCapture(
    private val inject: (Map<String, Any>) -> Unit,
    private val told: (Int) -> Unit,
) {
    private val state = GameMouseState()
    private val deltas = GameMouseDeltas()
    private var said = NOTHING

    fun input(buttonState: Int, dx: Float, dy: Float, wheel: Float, nowUs: Long) {
        // Captured input never passes the Activity's dispatch: it counts here as a
        // person's input for the idle sign-out, and goes no further once the
        // sign-in ended (as GameMouseCapture).
        ClientAuthActivity.human(ClientAuthActivity.owner)
        if (!ClientAuthActivity.check()) return
        for (report in state.input(buttonState, dx, dy, wheel, 0f)) {
            deltas.add(GameMouseReports.x(report).toLong(), GameMouseReports.y(report).toLong())
            val pressed = GameMouseReports.buttons(report)
            var steps = GameMouseReports.wheel(report)
            if (pressed != said || steps != 0) flush(nowUs, force = true)
            tell(pressed)
            while (steps != 0) {
                // The relay takes at most 100 notches (12000) in one wheel input.
                val part = steps.coerceIn(-100, 100)
                inject(mapOf("type" to "input", "event" to "wheel", "delta" to part * 120))
                steps -= part
            }
        }
        // An event that changed nothing makes no report, and the first one must
        // still say the buttons: one let go of while Android handed the pointer
        // over made no event of its own.
        if (said != state.held) flush(nowUs, force = true)
        tell(state.held)
        flush(nowUs)
    }

    /** The timer: paced movement goes. */
    fun tick(nowUs: Long) = flush(nowUs)

    fun wake(): Long? = deltas.wake()

    /** The capture ended: what is pending goes. The buttons stay Dart's to let go of. */
    fun end(nowUs: Long) = flush(nowUs, force = true)

    private fun tell(buttons: Int) {
        if (buttons == said) return
        said = buttons
        told(buttons)
    }

    private fun flush(nowUs: Long, force: Boolean = false) {
        while (true) {
            val (dx, dy) = deltas.take(nowUs, force) ?: return
            inject(mapOf("type" to "input", "event" to "moveRelative", "dx" to dx, "dy" to dy))
            if (!force) return
        }
    }

    private companion object {
        const val NOTHING = -1
    }
}

/**
 * How long a touchpad may be without a size. Android makes it another device as it gives the pointer
 * (its fingers instead of a pointer), and the app hears of that a moment after the first finger: seen
 * 20 to 35 ms later on Android 16 QPR2. What the fingers do until then is passed over.
 */
internal class TouchpadWait {
    private var since: Long? = null

    /** Another capture, or the size is known. */
    fun done() { since = null }

    /** The size is not known at [timeMs]: true once that has lasted too long to wait for it. */
    fun over(timeMs: Long): Boolean = timeMs - (since ?: timeMs.also { since = it }) >= MOST_MS

    companion object { const val MOST_MS = 1000L }
}

/**
 * A touchpad under Android's pointer capture as the mouse a game takes. Captured,
 * a touchpad moves nothing: it says where each finger is on the pad, in the pad's
 * own units. From that:
 * - one finger moves the mouse, a millimetre on the pad as far as a mouse of 1000
 *   counts an inch says for a millimetre;
 * - the pad's own buttons are the mouse's;
 * - with a second finger on the pad: both going the same way turn the wheel (the
 *   page goes with the fingers, as Android scrolls), otherwise the one that moves
 *   goes on moving the mouse. A thumb that rests on the pad, or holds it pressed
 *   while the other finger aims, is no scroll;
 * - a touch that is over within [TAP_MS], whose fingers stayed within [TAP_MM] and
 *   pressed nothing, is a click: left with one finger, right with two.
 *
 * [unitsPerMmX], [unitsPerMmY]: how many of its units are a millimetre, as the
 * pad itself says (InputDevice.MotionRange.resolution). A pad that does not say
 * cannot be read this way; the glue gives the pointer back then (TouchpadWait).
 * [turn]: how its axes lie (PadFrame.kt).
 */
internal class HeldTouchpad(private val unitsPerMmX: Float, private val unitsPerMmY: Float, private val turn: PadTurn = PadTurn.NONE) {
    class Finger(val id: Int, val x: Float, val y: Float)

    /** What the mouse says in the event's place: counts, wheel notches, its buttons now. */
    class Step(val dx: Float, val dy: Float, val wheel: Float, val buttons: Int)

    /**
     * Where a finger is (mm), where it first touched, and where it was when the
     * fingers on the pad last changed.
     */
    private class Seen(var x: Float, var y: Float) {
        val firstX = x
        val firstY = y
        var fromX = x
        var fromY = y
    }

    private enum class Two { UNDECIDED, MOVE, WHEEL }

    private val seen = HashMap<Int, Seen>()
    private var two = Two.UNDECIDED
    private var downAt = 0L
    private var most = 0
    private var tap = false

    /**
     * [action], [index]: MotionEvent's actionMasked and actionIndex; [fingers]:
     * every pointer of the event, the one that lifts among them.
     */
    fun next(action: Int, index: Int, timeMs: Long, buttonState: Int, fingers: List<Finger>): List<Step> {
        val buttons = buttonState and BUTTONS
        if (action == MotionEvent.ACTION_CANCEL) {
            seen.clear()
            tap = false
            return listOf(Step(0f, 0f, 0f, buttons))
        }
        if (action == MotionEvent.ACTION_DOWN) {
            seen.clear()
            downAt = timeMs
            most = 0
            tap = true
        }
        if (buttons != 0) tap = false
        // The finger that went furthest in this event moves the mouse.
        var dx = 0f; var dy = 0f; var furthest = -1f
        var sumY = 0f; var known = 0
        val before = seen.size
        for (finger in fingers) {
            val padX = finger.x / unitsPerMmX; val padY = finger.y / unitsPerMmY
            val x = turn.x(padX, padY); val y = turn.y(padX, padY)
            val was = seen[finger.id]
            if (was == null) {
                seen[finger.id] = Seen(x, y)
                continue
            }
            val stepX = x - was.x; val stepY = y - was.y
            was.x = x; was.y = y
            known++
            sumY += stepY
            val far = abs(stepX) + abs(stepY)
            if (far > furthest) { furthest = far; dx = stepX; dy = stepY }
            if (abs(x - was.firstX) > TAP_MM || abs(y - was.firstY) > TAP_MM) tap = false
        }
        most = max(most, seen.size)
        if (seen.size != before && seen.size > 1) begin(buttons)
        var wheel = 0f
        if (seen.size > 1) {
            if (buttons != 0) two = Two.MOVE
            if (two == Two.UNDECIDED) two = decide()
            when (two) {
                Two.UNDECIDED -> { dx = 0f; dy = 0f }
                Two.WHEEL -> { wheel = if (known == 0) 0f else sumY / known / MM_PER_NOTCH; dx = 0f; dy = 0f }
                Two.MOVE -> {}
            }
        }
        when (action) {
            MotionEvent.ACTION_UP -> {
                seen.clear()
                if (tap && timeMs - downAt <= TAP_MS) {
                    val click = when (most) { 1 -> PRIMARY; 2 -> SECONDARY; else -> 0 }
                    if (click != 0) return listOf(Step(0f, 0f, 0f, buttons or click), Step(0f, 0f, 0f, buttons))
                }
            }
            MotionEvent.ACTION_POINTER_UP -> {
                fingers.getOrNull(index)?.let { seen.remove(it.id) }
                // The fingers left go on from where they are.
                begin(buttons)
            }
        }
        return listOf(Step(dx * COUNTS_PER_MM, dy * COUNTS_PER_MM, wheel, buttons))
    }

    /** The fingers on the pad changed: what two of them mean is open again, from here. */
    private fun begin(buttons: Int) {
        two = if (buttons != 0) Two.MOVE else Two.UNDECIDED
        for (finger in seen.values) { finger.fromX = finger.x; finger.fromY = finger.y }
    }

    /** Two fingers or more: a scroll once they go the same way, a move once only one goes. */
    private fun decide(): Two {
        val ways = seen.values.map { (it.x - it.fromX) to (it.y - it.fromY) }.sortedByDescending { abs(it.first) + abs(it.second) }
        val (ax, ay) = ways[0]
        val far = abs(ax) + abs(ay)
        if (far < DECIDE_MM) return Two.UNDECIDED
        val (bx, by) = ways[1]
        return if (ax * bx + ay * by > 0f && abs(bx) + abs(by) >= far / 2) Two.WHEEL else Two.MOVE
    }

    companion object {
        /** MotionEvent's primary and secondary button, and the three a touchpad can have. */
        const val PRIMARY = 1
        const val SECONDARY = 2
        const val BUTTONS = 7
        /** A mouse of 1000 counts an inch says this many for a millimetre. */
        const val COUNTS_PER_MM = 39.37f
        /** Two fingers turn the wheel one notch for every so many millimetres. */
        const val MM_PER_NOTCH = 6f
        /** How far the faster of two fingers goes before what they mean is decided. */
        const val DECIDE_MM = 1f
        const val TAP_MS = 200L
        const val TAP_MM = 2f
    }
}
