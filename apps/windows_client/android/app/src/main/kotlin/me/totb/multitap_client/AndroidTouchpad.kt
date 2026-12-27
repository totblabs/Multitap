package me.totb.multitap_client

import android.content.Context
import android.os.Build
import android.view.InputDevice
import android.view.MotionEvent
import android.view.ViewConfiguration

/**
 * MainActivity's pointer events, a touchpad's turned into a mouse's (Touchpad.kt). It stands before
 * everything else that reads them: all of a contact passes here, or Flutter is left with half of
 * one. Main thread only.
 *
 * [onTouchpad]: a touchpad (true) or a mouse moves Android's pointer from now on.
 */
internal class AndroidTouchpad(context: Context, private val onTouchpad: (Boolean) -> Unit) {
    private val pad = Touchpad(
        ViewConfiguration.get(context).scaledTouchSlop.toFloat(), ViewConfiguration.getLongPressTimeout().toLong(),
        marks = Build.VERSION.SDK_INT >= 31)
    private var touchpad = false
    private var down: MotionEvent? = null

    /** null: not a touchpad's event, it goes its own way. [touch], [generic]: the activity's two ways. */
    fun dispatch(event: MotionEvent, touch: (MotionEvent) -> Boolean, generic: (MotionEvent) -> Boolean): Boolean? {
        if (!event.isFromSource(InputDevice.SOURCE_MOUSE)) return null
        val finger = event.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER
        if (finger != touchpad) { touchpad = finger; onTouchpad(finger) }
        if (!finger) return null
        if (event.actionMasked == MotionEvent.ACTION_DOWN) forget()
        var handled = true
        for (step in pad.next(read(event))) {
            val copy = when (step) {
                is Touchpad.Mouse -> mouse((if (step.kept) down else event) ?: continue, event.eventTime, step)
                is Touchpad.Finger -> MotionEvent.obtain((if (step.kept) down else event) ?: continue)
                    .apply { if (step.cancel) action = MotionEvent.ACTION_CANCEL }
            }
            try {
                handled = when (copy.actionMasked) {
                    MotionEvent.ACTION_HOVER_ENTER, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_HOVER_EXIT,
                    MotionEvent.ACTION_SCROLL, MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.ACTION_BUTTON_RELEASE -> generic(copy)
                    else -> touch(copy)
                }
            } finally { copy.recycle() }
        }
        if (!pad.holding) forget() else if (down == null) down = MotionEvent.obtain(event)
        return handled
    }

    private fun forget() { down?.recycle(); down = null }

    private fun read(event: MotionEvent) = Touchpad.Event(
        event.actionMasked, event.eventTime, event.x, event.y, event.buttonState,
        classification = if (Build.VERSION.SDK_INT >= 29) event.classification else 0,
        gesture = event.flags and NO_FOCUS_CHANGE != 0,
        canceled = Build.VERSION.SDK_INT >= 33 && event.flags and MotionEvent.FLAG_CANCELED != 0)

    /**
     * Android has one pointer, whichever device moves it: always the first one's number, as a mouse's. Exactly the
     * source MOUSE, which is how Flutter knows a contact without buttons for a scroll (AndroidTouchProcessor.ongoingPans;
     * recheck it with the source PenInputPolicy.kt names whenever Flutter is upgraded).
     */
    private fun mouse(at: MotionEvent, time: Long, step: Touchpad.Mouse): MotionEvent {
        val properties = MotionEvent.PointerProperties().apply { id = 0; toolType = MotionEvent.TOOL_TYPE_MOUSE }
        val coordinates = MotionEvent.PointerCoords().also { at.getPointerCoords(0, it) }
        return MotionEvent.obtain(at.downTime, time, step.action, 1, arrayOf(properties), arrayOf(coordinates), at.metaState,
            step.buttons, at.xPrecision, at.yPrecision, at.deviceId, at.edgeFlags, InputDevice.SOURCE_MOUSE, at.flags)
    }

    private companion object {
        /** MotionEvent.FLAG_NO_FOCUS_CHANGE: hidden from apps, but on the events they get. */
        const val NO_FOCUS_CHANGE = 0x40
    }
}
