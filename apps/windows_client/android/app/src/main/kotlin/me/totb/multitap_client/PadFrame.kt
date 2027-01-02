package me.totb.multitap_client

/**
 * Which way a touchpad's movement goes once the app has the pointer (pad-frame-v1): how far its axes are turned against the person's
 * way. [x] and [y] make that of what the pad says.
 *
 * Android 17 hands the pad's own axes on as they are (RelativeModeGestureConverter), two fingers' scrolling as well. On an ordinary
 * touchpad they are the person's, however the screen is turned. On Samsung's keyboard covers they are not: the driver of their trackpad
 * exchanges them on purpose (sec_touchpad_pogo, "xy_switch"), so that they lie as the tablet's panel does, and in the cover that stands
 * on its side. Samsung's own Android reckons with it, an app that has the pointer is told nothing: to the right came as down (the owner
 * with app 1.1.87, 2027-01-02; the same in other programs with the covers of the Tab S7+ to the S11 Ultra). So that pad is turned back
 * with the screen ([of]).
 *
 * The app does not find it out from the strokes: whenever the pointer changes hands Android's touchpad code begins anew and says nothing
 * for 0.2 s, so there is no stroke of which both sides are heard (none of 100 on five emulators of Android 17, 53274668670).
 */
internal enum class PadTurn(private val a: Int, private val b: Int, private val c: Int, private val d: Int) {
    NONE(1, 0, 0, 1), LEFT(0, 1, -1, 0), HALF(-1, 0, 0, -1), RIGHT(0, -1, 1, 0);

    fun x(x: Float, y: Float) = a * x + b * y
    fun y(x: Float, y: Float) = c * x + d * y

    /**
     * What two fingers on the pad turn the wheel by, of Android's AXIS_HSCROLL ([h]) and AXIS_VSCROLL ([v]). Of a captured touchpad it says
     * there how far the fingers went, to the right and down as more. A wheel's turn is more up the page and to its right. So the page goes
     * with the fingers up and down as Android says it, and across only the other way round: app 1.1.87 went against them there.
     */
    fun wheel(h: Float, v: Float) = y(h, v)
    fun across(h: Float, v: Float) = -x(h, v)

    companion object {
        /** For a pad that lies as the panel does: what the screen is turned by (Surface.ROTATION_*), turned back. */
        fun of(rotation: Int) = when (rotation) { 1 -> LEFT; 2 -> HALF; 3 -> RIGHT; else -> NONE }

        /**
         * The touchpad lies as the tablet's panel does: that of a keyboard cover of Samsung's. The name of its driver says so; some have
         * the cover's name instead, and those are no external device, as one on USB or Bluetooth is.
         */
        fun lies(maker: String, external: Boolean, name: String) = name.startsWith("sec_touchpad") || maker.equals("samsung", ignoreCase = true) && !external
    }
}
