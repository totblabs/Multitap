package me.totb.multitap_client

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Rect
import android.os.Build
import android.os.SystemClock
import android.provider.Settings
import android.view.InputDevice
import android.view.MotionEvent
import android.view.PointerIcon
import android.view.VelocityTracker
import android.view.View
import android.view.ViewGroup

/**
 * pointer-keep-v1's own pointer (KeptPointer.kt says why): turns the captured
 * mouse's events into those of an ordinary mouse, which go the activity's own two
 * ways ([touch], [generic]) as Android's would, and draws the arrow. Over the
 * desktop's picture Flutter asks for no pointer (the desktop's cursor is drawn in
 * it): the arrow follows what Flutter asks of [flutter]. AndroidGameMouse.kt owns
 * the capture. Main thread only.
 */
internal class AndroidKeptPointer(
    private val activity: MainActivity,
    private val touch: (MotionEvent) -> Unit,
    private val generic: (MotionEvent) -> Unit,
    /** A press of it is about to begin. */
    private val pressing: () -> Unit,
) {
    private var pointer: KeptPointer? = null
    private var speed = MouseSpeed(Build.VERSION.SDK_INT, 0)
    private val moved = Speedometer()
    private val padMoved = Speedometer()
    private val padTurned = Speedometer()
    private val padAxis = PadAxis()
    private var arrow: Arrow? = null
    private var flutter: View? = null
    private var downTime = 0L
    private var deviceId = 0
    /** Where it may go, in [flutter]: the screen without a camera cutout (android_remote.dart). */
    var inside = Rect()
    private val place = IntArray(2)
    private val none = PointerIcon.getSystemIcon(activity, PointerIcon.TYPE_NULL)

    val shown get() = pointer != null
    /** A press of it goes on. */
    val pressed get() = pointer?.buttons.let { it != null && it != 0 }
    /** Where it is, for the capture that follows it. */
    val x get() = pointer?.x
    val y get() = pointer?.y

    /** From here on the pointer is this one, at [x], [y] of the window, over [flutter]; [ignored]: buttons of a press that is over (KeptPointer). */
    fun start(flutter: View, x: Float, y: Float, ignored: Int) {
        this.flutter = flutter
        val box = box()
        pointer = KeptPointer(x, y, box.left, box.top, box.right, box.bottom, ignored)
        // Read anew each time: the person may have changed it meanwhile.
        speed = MouseSpeed(Build.VERSION.SDK_INT, setting())
        rest()
        val arrow = arrow ?: Arrow(activity).also {
            arrow = it
            activity.addContentView(it, ViewGroup.LayoutParams(it.side, it.side))
        }
        arrow.bringToFront()
        look()
    }

    /** Somebody else's from here on. A press that went on is cancelled. */
    fun stop() {
        val step = pointer?.cancel()
        if (step != null) give(step, SystemClock.uptimeMillis(), 0)
        pointer = null
        flutter = null
        arrow?.visibility = View.GONE
        rest()
    }

    private fun rest() { moved.reset(); padMoved.reset(); padTurned.reset(); padAxis.reset() }

    /** [inside] in the window as it is now; all of the window while it is being turned and they do not meet. */
    private fun box(): Rect {
        val window = activity.window.decorView
        flutter?.getLocationInWindow(place)
        val box = Rect(inside).apply { offset(place[0], place[1]) }
        return if (box.intersect(0, 0, window.width, window.height)) box else Rect(0, 0, window.width, window.height)
    }

    /** One event of the captured mouse; [buttons]: what the mice hold down now, together (MiceButtons); [pad]: it is a touchpad's, and [turn] how its axes lie. */
    fun input(event: MotionEvent, buttons: Int, pad: Boolean, turn: PadTurn = PadTurn.NONE) {
        val pointer = pointer ?: return
        val box = box()
        pointer.box(box.left, box.top, box.right, box.bottom)
        deviceId = event.deviceId
        when (event.actionMasked) {
            // The press, release and scroll events of one report carry its movement again: only the motion event's counts.
            MotionEvent.ACTION_MOVE, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP -> {
                var dx = 0f; var dy = 0f
                fun add(x: Float, y: Float, at: Long) {
                    if (x == 0f && y == 0f) return
                    val ratio = if (pad) PadSpeed.pointer(padMoved.at(x, y, at)) else speed.pointer(moved.at(x, y, at))
                    dx += turn.x(x, y) * ratio; dy += turn.y(x, y) * ratio
                }
                for (i in 0 until event.historySize) add(event.getHistoricalX(i), event.getHistoricalY(i), event.getHistoricalEventTime(i))
                add(event.x, event.y, event.eventTime)
                for (step in pointer.input(dx, dy, buttons)) give(step, event.eventTime, event.metaState)
            }
            // A second button beside one that is down: Android may put the movement event that says so together with the one before it,
            // which says the buttons as they were. The last one let go of is said by the event of the release, with its movement.
            MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.ACTION_BUTTON_RELEASE ->
                if (buttons and KeptPointer.MAIN != 0) for (step in pointer.input(0f, 0f, buttons)) give(step, event.eventTime, event.metaState)
            MotionEvent.ACTION_CANCEL -> pointer.interrupt()?.let { give(it, event.eventTime, event.metaState) }
            MotionEvent.ACTION_SCROLL -> {
                val saidV = event.getAxisValue(MotionEvent.AXIS_VSCROLL); val saidH = event.getAxisValue(MotionEvent.AXIS_HSCROLL)
                // Notch for notch, as on the PC: a game changes its weapon with each. Android would make up to four of one that is turned fast.
                if (!pad) { give(pointer.wheel(saidV, saidH), event.eventTime, event.metaState); return look() }
                // Two fingers on a touchpad: the page goes with them, as far as it does with Android's own pointer, and one way at a time.
                val v = turn.wheel(saidH, saidV); val h = turn.across(saidH, saidV)
                val ratio = PadSpeed.wheel(padTurned.at(h * PadSpeed.UNITS_PER_NOTCH, v * PadSpeed.UNITS_PER_NOTCH, event.eventTime), activity.resources.displayMetrics.density)
                val across = padAxis.across(v, h, event.eventTime)
                give(pointer.wheel(if (across) 0f else v * ratio, if (across) h * ratio else 0f), event.eventTime, event.metaState)
            }
        }
        look()
    }

    /** A mouse that held a button is gone: [buttons] are what the others hold down. */
    fun held(buttons: Int) {
        val pointer = pointer ?: return
        for (step in pointer.input(0f, 0f, buttons)) give(step, SystemClock.uptimeMillis(), 0)
    }

    /** The arrow where the pointer is, and only where Flutter shows one. */
    fun look() {
        val pointer = pointer ?: return
        val arrow = arrow ?: return
        if (flutter?.pointerIcon == none) { arrow.visibility = View.GONE; return }
        arrow.translationX = pointer.x - arrow.margin
        arrow.translationY = pointer.y - arrow.margin
        arrow.visibility = View.VISIBLE
    }

    fun dispose() {
        stop()
        (arrow?.parent as? ViewGroup)?.removeView(arrow)
        arrow = null
    }

    private fun give(step: KeptPointer.Step, time: Long, metaState: Int) {
        if (step.action == MotionEvent.ACTION_DOWN) { pressing(); downTime = time }
        val properties = MotionEvent.PointerProperties().apply { id = 0; toolType = MotionEvent.TOOL_TYPE_MOUSE }
        val coordinates = MotionEvent.PointerCoords().apply {
            x = step.x; y = step.y
            pressure = if (step.buttons != 0) 1f else 0f; size = 0f
            setAxisValue(MotionEvent.AXIS_VSCROLL, step.vertical)
            setAxisValue(MotionEvent.AXIS_HSCROLL, step.horizontal)
        }
        // Exactly the source MOUSE, as AndroidTouchpad.kt gives it out.
        val event = MotionEvent.obtain(if (step.pressed) downTime else time, time, step.action, 1, arrayOf(properties), arrayOf(coordinates),
            metaState, step.buttons, 1f, 1f, deviceId, 0, InputDevice.SOURCE_MOUSE, 0)
        try { if (step.pressed) touch(event) else generic(event) } finally { event.recycle() }
    }

    /** The person's own pointer speed; Android gives it to apps. */
    private fun setting() = try { Settings.System.getInt(activity.contentResolver, "pointer_speed", 0) } catch (_: Exception) { 0 }

    /**
     * How fast a mouse moves, measured with Android's own VelocityTracker as VelocityControl does it: over the sum of what
     * it said, begun anew after half a second without movement.
     */
    private class Speedometer {
        private var tracker: VelocityTracker? = null
        private var x = 0f; private var y = 0f
        private var last = 0L

        fun at(dx: Float, dy: Float, timeMs: Long): Float {
            if (tracker != null && timeMs - last >= STOP_MS) reset()
            val began = tracker == null
            val tracker = tracker ?: VelocityTracker.obtain().also { tracker = it }
            last = timeMs
            x += dx; y += dy
            val event = MotionEvent.obtain(timeMs, timeMs, if (began) MotionEvent.ACTION_DOWN else MotionEvent.ACTION_MOVE, x, y, 0)
            tracker.addMovement(event)
            event.recycle()
            tracker.computeCurrentVelocity(1000)
            return kotlin.math.hypot(tracker.xVelocity, tracker.yVelocity)
        }

        fun reset() {
            tracker?.recycle()
            tracker = null
            x = 0f; y = 0f
        }

        private companion object { const val STOP_MS = 500L }
    }

    /** An arrow like Android's own, black with a white edge, its tip at ([margin], [margin]). */
    private class Arrow(context: Context) : View(context) {
        private val unit = resources.displayMetrics.density
        val margin = 2 * unit
        val side = (24 * unit).toInt()
        private val shape = Path().apply {
            for ((i, p) in POINTS.withIndex()) if (i == 0) moveTo(p.first * unit, p.second * unit) else lineTo(p.first * unit, p.second * unit)
            close()
        }
        private val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE; style = Paint.Style.STROKE; strokeWidth = 2 * unit; strokeJoin = Paint.Join.ROUND }
        private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.BLACK }

        init {
            importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
            visibility = GONE
        }

        override fun onDraw(canvas: Canvas) {
            canvas.translate(margin, margin)
            canvas.drawPath(shape, edge)
            canvas.drawPath(shape, fill)
        }

        private companion object {
            val POINTS = listOf(0f to 0f, 0f to 15.5f, 3.6f to 12.2f, 6f to 17.8f, 8.3f to 16.8f, 5.9f to 11.4f, 10.9f to 11.1f)
        }
    }
}
