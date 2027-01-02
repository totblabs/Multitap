package me.totb.multitap_client

import kotlin.math.abs
import kotlin.math.atan2
import kotlin.math.hypot
import kotlin.math.min
import kotlin.math.roundToInt

/** How far the axes of a touchpad are turned against the person's way: [x] and [y] make that of what the pad says. */
internal enum class PadTurn(private val a: Int, private val b: Int, private val c: Int, private val d: Int) {
    NONE(1, 0, 0, 1), LEFT(0, 1, -1, 0), HALF(-1, 0, 0, -1), RIGHT(0, -1, 1, 0);

    fun x(x: Float, y: Float) = a * x + b * y
    fun y(x: Float, y: Float) = c * x + d * y

    companion object {
        /** For a pad that lies as the panel does: what the screen is turned by (Surface.ROTATION_*), turned back. */
        fun of(rotation: Int) = when (rotation) { 1 -> LEFT; 2 -> HALF; 3 -> RIGHT; else -> NONE }
    }
}

/**
 * Which way a touchpad's movement goes once the app has the pointer (pad-frame-v1). Android 17 hands the pad's own axes on as they
 * are (RelativeModeGestureConverter). On an ordinary touchpad they are the person's, however the screen is turned. On Samsung's keyboard
 * covers they are not: the driver of their trackpad exchanges them on purpose (sec_touchpad_pogo, "xy_switch"), so that they lie as the
 * tablet's panel does, and in the cover that stands on its side. Samsung's own Android reckons with it, an app that has the pointer is
 * told nothing: to the right came as down (the owner with app 1.1.87, 2027-01-02; the same in other programs with the covers of the
 * Tab S7+ to the S11 Ultra). So that pad is turned back with the screen: [lies] and [PadTurn.of] are the [turn] it starts with.
 *
 * Whether that is right is seen beside it, without being in the way. As the app gets the pointer in the middle of a stroke, Android's own
 * pointer has just gone the person's way, and what the capture says next is the rest of the same stroke. Three strokes in a row, of two
 * directions, that agree on another turn are believed more than the rule, and five once others have borne it out: a finger may bend or
 * turn back just there. (The pointer is not kept back until strokes have spoken:
 * Android's touchpad code says nothing for 0.2 s after the pointer changed hands, so a short stroke would only be cut off.) Only turns
 * are looked for, as Android itself does nothing else with what a pad says.
 *
 * [known]: what strokes showed at an earlier time. [enough]: how far Android's pointer has to go to show a way, in pixels.
 */
internal class PadFrame(rule: PadTurn, known: PadTurn? = null, private val enough: Float = 0f) {
    /** How its axes lie, as far as is known. */
    var turn = known ?: rule
        private set

    /** A stroke has borne [turn] out, now or at an earlier time. */
    var sure = known != null
        private set

    private var agreed = 0
    private var differed = 0

    /**
     * For the app's records: 1 for axes that are the person's, 2, 3 and 4 for the turns; and how many strokes said the same (tens) and
     * how many another way (hundreds), up to nine each.
     */
    val code get() = turn.ordinal + 1 + 10 * min(agreed, 9) + 100 * min(differed, 9)

    /** For the log: the last stroke that was compared, in degrees (0 right, 90 down), and what is known after it. */
    var said = ""
        private set

    private class Place(val x: Float, val y: Float, val time: Long)

    /** One finger's way on the screen and in the capture, each one long. */
    private class Stroke(val x: Float, val y: Float, val padX: Float, val padY: Float) {
        fun fits(turn: PadTurn) = x * turn.x(padX, padY) + y * turn.y(padX, padY) >= FITS
        /** Not along the same line, there or back. */
        fun crosses(other: Stroke) = abs(x * other.y - y * other.x) >= CROSSES
    }

    private val way = ArrayDeque<Place>()
    private val others = ArrayDeque<Stroke>()
    private var dx = 0f
    private var dy = 0f
    private var last = 0L

    /** Android's own pointer is at [x], [y] of the screen. */
    fun ordinary(x: Float, y: Float, time: Long) {
        if (way.isNotEmpty() && time - way.last().time !in 0..GAP_MS) way.clear()
        way.addLast(Place(x, y, time))
        while (way.size > 2 && time - way.first().time > WAY_MS) way.removeFirst()
        dx = 0f
        dy = 0f
        last = 0
    }

    /** Android's own pointer has gone far enough to show which way its finger goes. */
    val plain get() = way.isNotEmpty() && hypot(way.last().x - way.first().x, way.last().y - way.first().y) >= enough

    /**
     * The capture says that the finger went on by [x], [y]. True: that was another way than [turn] makes of it, which no stroke has borne
     * out yet: the next one should begin as Android's, where every way is right.
     */
    fun captured(x: Float, y: Float, time: Long): Boolean {
        if (way.isEmpty()) return false
        // The finger was lifted meanwhile, or rests: what it does next is no longer the same stroke.
        if (if (last == 0L) time - way.last().time > GAP_MS else time - last > REST_MS) { way.clear(); return false }
        last = time
        dx += x
        dy += y
        val far = hypot(dx, dy)
        if (far < FAR) return false
        val from = way.first()
        val to = way.last()
        val long = hypot(to.x - from.x, to.y - from.y)
        val shown = plain && long > 0f
        way.clear()
        return shown && compare(Stroke((to.x - from.x) / long, (to.y - from.y) / long, dx / far, dy / far))
    }

    private fun compare(stroke: Stroke): Boolean {
        if (stroke.fits(turn)) {
            agreed++
            sure = true
            others.clear()
        } else if (PadTurn.entries.any(stroke::fits)) {
            differed++
            others.addLast(stroke)
            if (others.size > STROKES + 2) others.removeFirst()
            val row = others.takeLast(STROKES + min(agreed, 2))
            val enough = row.size == STROKES + min(agreed, 2) && row.any { a -> row.any(a::crosses) }
            val other = if (enough) PadTurn.entries.find { turn -> row.all { it.fits(turn) } } else null
            if (other != null) { turn = other; agreed = 0; sure = true; others.clear() }
        }
        fun degrees(x: Float, y: Float) = Math.toDegrees(atan2(y, x).toDouble()).roundToInt()
        said = "${degrees(stroke.x, stroke.y)} on the screen, ${degrees(stroke.padX, stroke.padY)} from the pad: $turn, $agreed agree, $differed do not"
        return !sure && others.isNotEmpty()
    }

    companion object {
        /** The touchpad lies as the tablet's panel does: that of a keyboard cover of Samsung's, which is no external device as one on USB or Bluetooth is. */
        fun lies(maker: String, external: Boolean, name: String) = maker.equals("samsung", ignoreCase = true) && (!external || name.startsWith("sec_touchpad"))

        /** The cosine of 35 degrees, and the sine of 30. */
        private const val FITS = .819f
        private const val CROSSES = .5f
        /** Two millimetres of a finger, in the units a captured touchpad says ([PadSpeed.UNITS_PER_MM]). */
        private const val FAR = 100f
        /** The last moment of Android's pointer that shows its way; how long after it the capture may begin to speak (0.2 s it says nothing); and a finger's rest. */
        private const val WAY_MS = 250L
        private const val GAP_MS = 350L
        private const val REST_MS = 100L
        /** So many strokes in a row are believed, and two more against what others have borne out. */
        private const val STROKES = 3
    }
}
