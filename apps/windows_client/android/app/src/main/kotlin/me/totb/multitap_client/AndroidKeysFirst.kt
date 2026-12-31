package me.totb.multitap_client

import android.content.Context
import android.view.KeyEvent
import android.view.View
import android.widget.FrameLayout

/**
 * keys-first-v1: the window's content, asked for each key before Android gives it to the phone's keyboard app.
 *
 * Android gives a real keyboard's keys to the keyboard app first, also with no text field open. One that makes Hangul of letters may
 * keep them, and a game on the desktop never hears of W, A, S and D. While a desktop has the input they are the desktop's, whose own
 * keyboard app makes the Hangul; everywhere else in the app nothing changes ([taken] says no).
 */
class AndroidKeysFirst(context: Context, content: View, private val taken: (KeyEvent) -> Boolean) : FrameLayout(context) {
    init { addView(content, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT)) }

    override fun dispatchKeyEventPreIme(event: KeyEvent): Boolean = taken(event) || super.dispatchKeyEventPreIme(event)

    /** Android asks only the view that has the focus and those around it: with none focused the keys would go past. */
    fun focus() { if (!hasFocus()) getChildAt(0)?.requestFocus() }
}

/** The keys of a keyboard that is really there, counted for the diagnostics (how many, never which). */
class AndroidKeyCount {
    @Volatile var taken = 0
        private set
    @Volatile var left = 0
        private set

    /** A key went down (not one that is held and said again): the desktop got it, or Android and the app keep it. */
    fun down(taken: Boolean) { if (taken) this.taken++ else left++ }

    companion object {
        /** A key of a device that is there, not of a keyboard on the screen. (Android says 0 and less for those; a device that is gone is null.) */
        fun real(deviceId: Int, virtual: Boolean?): Boolean = deviceId > 0 && virtual != true
    }
}
