package me.totb.multitap_client

/**
 * screen-rate-v1: how many pictures a second this screen shows when it is asked to.
 *
 * A panel with an adaptive rate (Galaxy Tab, Fold) stands at 60 Hz or less while nothing moves on it, and a connection read the rate in
 * just such a moment: of 146 connections to desktops that send more than 60 pictures a second, 46 were made for 60, 42 of them on a screen
 * that showed 120 Hz in the same run (records of 2026-12-25 to 2027-01-02). So the screen is asked for its fastest rate the way a running
 * stream asks for it, and what it shows then is the answer. A screen that the user or the battery saver holds at 60 Hz stays there, and is
 * told as 60. Nothing is asked of a screen that shows its fastest rate already or has only one.
 *
 * Main thread only. No Android types: ScreenRateTest runs this code.
 */
internal class ScreenRate(private val screen: Port) {
    interface Port {
        fun now(): Long
        /** Pictures a second the screen shows at this moment (0: none to ask). */
        fun shows(): Int
        /** The most it has a mode for at the resolution it is in. */
        fun fastest(): Int
        /** Asks for [rate] as a stream of that rate does. */
        fun ask(rate: Int)
        /** The look is over. What was asked may go back. */
        fun done()
        fun later(millis: Long, then: () -> Unit)
    }

    /** [hz]: the answer. [before]: what the screen showed when it was asked; [millis]: how long the look took. */
    class Said(val hz: Int, val before: Int, val fastest: Int, val millis: Long)

    private val waiting = ArrayList<(Said) -> Unit>()
    private var last: Said? = null
    private var lastAt = 0L

    fun look(answer: (Said) -> Unit) {
        // A second question during a look gets that look's answer.
        if (waiting.isNotEmpty()) { waiting.add(answer); return }
        val before = screen.shows()
        val fastest = screen.fastest()
        // Asked a moment ago (when the desktop was opened, then for its connection): that look is the answer, and a screen that is held
        // at 60 Hz is not waited for twice.
        last?.takeIf { it.fastest == fastest && screen.now() - lastAt in 0 until KEPT_MILLIS }?.let {
            answer(Said(maxOf(before, it.hz), it.before, fastest, it.millis)); return
        }
        if (reached(before, fastest)) { answer(Said(before, before, fastest, 0)); return }
        waiting.add(answer)
        screen.ask(fastest)
        step(screen.now(), before, before, fastest)
    }

    private fun step(since: Long, before: Int, best: Int, fastest: Int) {
        val seen = maxOf(best, screen.shows())
        val waited = screen.now() - since
        if (!reached(seen, fastest) && waited in 0 until LOOK_MILLIS) { screen.later(STEP_MILLIS) { step(since, before, seen, fastest) }; return }
        val said = Said(seen, before, fastest, waited.coerceAtLeast(0))
        last = said; lastAt = screen.now()
        val asked = waiting.toList(); waiting.clear()
        screen.done()
        for (answer in asked) answer(said)
    }

    // 119.88 Hz is rounded to 120, 59.94 to 60: one below is the same rate.
    private fun reached(hz: Int, fastest: Int) = hz >= fastest - 1

    companion object {
        /** A panel changes its rate within a few pictures. One that has not by then is held where it is. */
        const val LOOK_MILLIS = 500L
        const val STEP_MILLIS = 16L
        const val KEPT_MILLIS = 10_000L
        /** What a look asked stays this long for the stream that follows, so that the screen does not go down and up again. */
        const val HELD_MILLIS = 8_000L
    }
}
