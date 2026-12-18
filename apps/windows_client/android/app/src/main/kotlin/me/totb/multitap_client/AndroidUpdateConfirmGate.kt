package me.totb.multitap_client

/**
 * Android's install confirmation (STATUS_PENDING_USER_ACTION) can arrive while this
 * activity is not in front: the person went to another app while the APK downloaded.
 * Android 10 and later refuse, without an exception, to start a screen from an app in
 * the background, so that confirmation never opened while the dialog said Android was
 * installing, and every new try was refused as busy. It waits here for the next resume
 * instead, and opens then; a newer one replaces a kept one.
 *
 * [T] is the confirmation intent (any value in a JVM test). Main thread only: the status
 * receiver and the activity's resume and pause.
 */
class AndroidUpdateConfirmGate<T : Any> {
    // Created with the activity (onCreate), before its first resume.
    private var front = false
    private var waiting: Pair<Int, T>? = null

    /** True: open it now. False: kept for [resumed]. */
    fun arrived(session: Int, confirm: T): Boolean {
        if (front) return true
        waiting = session to confirm
        return false
    }

    /** The activity is in front: the kept confirmation, once. */
    fun resumed(): Pair<Int, T>? {
        front = true
        return waiting.also { waiting = null }
    }

    fun paused() {
        front = false
    }

    /** Disposed: nothing opens later. */
    fun clear() {
        waiting = null
    }
}
