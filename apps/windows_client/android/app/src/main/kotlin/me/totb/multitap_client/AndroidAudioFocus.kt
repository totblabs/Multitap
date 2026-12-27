package me.totb.multitap_client

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.os.Handler

/**
 * Audio focus of a stream's VM sound. Without it a phone call, a voice call app or another player's sound
 * mixes with the VM's at full volume.
 *
 * Focus is asked for only while the VM is heard (SoundNotice), so music on the phone goes on beside a silent
 * desktop. It is asked for in passing and given back [AudioFocusPolicy.quietNanos] after the VM was last heard,
 * so the music comes back by itself:
 *  - a short sound, as a Windows notification is, only lowers the music (AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK);
 *  - sound that goes on for [AudioFocusPolicy.LONG_NANOS], as a video does, pauses it (AUDIOFOCUS_GAIN_TRANSIENT).
 *    Not while the app is behind another one, and not during a call: what the user turned to is not paused.
 * The stream never stops for focus; only the track's volume follows it (Android's rules for a player):
 *  - a transient loss (a call rings, a voice call app, an exclusive prompt) mutes it until focus returns;
 *  - a delayed grant (asked during a call) mutes it until the platform grants it;
 *  - ducking is left to the platform (willPauseWhenDucked false: Android lowers the track itself);
 *  - a permanent loss (the user started another player) mutes it;
 *  - a refused request leaves the sound playing without focus (never silent for a refusal alone), except
 *    that a refusal while a transient loss or a delayed grant still stands keeps that mute (a call goes on);
 *  - a call that is on while the app is behind another one mutes it, and nothing is asked for: a voice call app
 *    holds focus as any player does, and a sound of the desktop would take it away.
 * A session is never left muted for good: while the app is on screen and the VM is heard, a focus that
 * is not held is asked for again ([AudioFocusPolicy.ask]): when the user comes back to the app (shown again, or
 * its window focused again) at once, and while sound plays at most every [AudioFocusPolicy.RETRY_NANOS], after a
 * transient loss or a delayed grant only once it lasted [AudioFocusPolicy.TRANSIENT_GRACE_NANOS] (the platform
 * normally gives it back within moments; a call refuses it and stays muted). An ask again that leaves the sound
 * muted is [AudioFocusPolicy.blocked]: the app says so once on screen (android_remote.dart).
 * A session restart (a resize, a reconnect) releases and takes the track again within moments; focus is given up
 * only [RELEASE_DELAY_MS] after the last track went, so another player does not resume for a moment in between.
 */
internal class AudioFocusPolicy {
    enum class State { NONE, HELD, WAITING, PAUSED, LOST }
    /** When focus is asked for: the user came back to the app, or the VM is heard. */
    enum class Moment { BACK, SOUND }

    var state = State.NONE
        private set

    /** An ask again did not bring focus back and the sound is muted (a call, another app holds it). */
    var blocked = false
        private set

    // Since when the VM is heard (null: silent), and the kind of focus last asked for since (0: none).
    private var heardAt: Long? = null
    private var kind = 0
    // A call is on while the app is behind another one: nothing is asked for, and the sound is muted.
    private var yields = false

    // When the current muted state began, and the last ask that the next one waits after.
    private var mutedAt = 0L
    private var askedAt = 0L
    private var asked = false

    /** The VM is heard at [now]: its first sound after a silence, or one that goes on. */
    fun heard(now: Long) { if (heardAt == null) heardAt = now }

    /**
     * The VM was last heard [quietNanos] ago: focus goes back, held or waited for. A permanent loss stays one: the
     * player the user started has to make way only for a sound with the app on screen.
     */
    fun silent() {
        heardAt = null; kind = 0; yields = false; asked = false; blocked = false
        if (state != State.LOST) state = State.NONE
    }

    /** The answer of requestAudioFocus to an [ask]. */
    fun requested(result: Int, now: Long = 0L) {
        val muted = volume == 0f
        val next = when (result) {
            REQUEST_GRANTED -> State.HELD
            REQUEST_DELAYED -> State.WAITING
            // A call (or another transient owner) still holds it: its mute stands. A focus that is held stays
            // held: only its change to another kind was refused.
            else -> if (state == State.LOST) State.NONE else state
        }
        enter(next, now)
        blocked = muted && volume == 0f
        // A grant while the sound played starts no gap: a loss right after it is asked back at once.
        if (muted || next != State.HELD) { asked = true; askedAt = now }
    }

    /** An OnAudioFocusChangeListener change. */
    fun changed(change: Int, now: Long = 0L) {
        val next = when (change) {
            GAIN, GAIN_TRANSIENT, GAIN_TRANSIENT_MAY_DUCK, GAIN_TRANSIENT_EXCLUSIVE -> State.HELD
            LOSS_TRANSIENT -> State.PAUSED
            LOSS_TRANSIENT_CAN_DUCK -> if (state == State.NONE) State.NONE else State.HELD
            LOSS -> State.LOST
            else -> state
        }
        enter(next, now)
        if (volume != 0f) blocked = false
    }

    fun released() { silent(); state = State.NONE }

    /** The track's volume. Ducking is the platform's, so a held focus is always full volume. */
    val volume: Float get() = when (state) { State.NONE -> if (yields) 0f else 1f; State.HELD -> 1f; else -> 0f }

    /** How long after the VM was last heard it counts as [silent]: a pause in a video is no reason to start the music. */
    val quietNanos: Long get() = if (kind == GAIN_TRANSIENT) LONG_QUIET_NANOS else SHORT_QUIET_NANOS

    /**
     * The focus to ask for at [now] ([GAIN_TRANSIENT_MAY_DUCK] or [GAIN_TRANSIENT]), 0 for none: only while a
     * stream wants sound ([wanted]) and the VM is heard. [visible]: the app is on screen; [calling]: a call is on.
     * [Moment.BACK] (the app shown again, its window focused again): any focus not held, at once (at most every
     * [BACK_GAP_NANOS]). [Moment.SOUND] (the VM is heard, also while another window has input focus, as in split
     * screen or a pop-up view): at most every [RETRY_NANOS], and a transient loss or a delayed grant only after it
     * lasted [TRANSIENT_GRACE_NANOS]. With the app behind another one, what that one took is not asked back.
     */
    fun ask(wanted: Boolean, visible: Boolean, calling: Boolean, moment: Moment, now: Long): Int {
        val since = heardAt
        if (!wanted || since == null) return 0
        yields = calling && !visible
        val long = visible && !calling && now - since >= LONG_NANOS
        val waited = !asked || now - askedAt >= if (moment == Moment.BACK) BACK_GAP_NANOS else RETRY_NANOS
        val due = when (state) {
            State.NONE -> waited && !yields
            State.HELD -> long && kind != GAIN_TRANSIENT
            State.LOST -> waited && visible
            State.PAUSED, State.WAITING -> waited && visible && (moment == Moment.BACK || now - mutedAt >= TRANSIENT_GRACE_NANOS)
        }
        if (!due) return 0
        kind = if (long) GAIN_TRANSIENT else GAIN_TRANSIENT_MAY_DUCK
        return kind
    }

    private fun enter(next: State, now: Long) {
        val mutedBefore = volume == 0f
        state = next
        // A mute that goes on in another form (a call's pause, then its delayed grant) keeps its start.
        if (volume == 0f && !mutedBefore) mutedAt = now
    }

    companion object {
        // AudioManager's values (fixed platform constants), so the policy is a plain JVM class.
        const val GAIN = 1
        const val GAIN_TRANSIENT = 2
        const val GAIN_TRANSIENT_MAY_DUCK = 3
        const val GAIN_TRANSIENT_EXCLUSIVE = 4
        const val LOSS = -1
        const val LOSS_TRANSIENT = -2
        const val LOSS_TRANSIENT_CAN_DUCK = -3
        const val REQUEST_FAILED = 0
        const val REQUEST_GRANTED = 1
        const val REQUEST_DELAYED = 2
        /** Sound that goes on this long is no notification sound: those are over by then. */
        const val LONG_NANOS = 3_000_000_000L
        /** The silence that ends a short sound (more than SoundNotice's period), and one that ends a long one. */
        const val SHORT_QUIET_NANOS = 2_000_000_000L
        const val LONG_QUIET_NANOS = 5_000_000_000L
        /** While sound plays and focus is not held: asked again at most this often. */
        const val RETRY_NANOS = 5_000_000_000L
        /** A transient loss or a delayed grant is the platform's to end; asked again only after this long. */
        const val TRANSIENT_GRACE_NANOS = 15_000_000_000L
        /** The user coming back asks at once, but not twice within this. */
        const val BACK_GAP_NANOS = 1_000_000_000L
    }
}

/** Main thread only. [apply] receives every volume change (the owner sets it on its track's thread). */
internal class AndroidAudioFocus(context: Context, private val main: Handler, private val apply: (Float) -> Unit) {
    private val manager = context.getSystemService(Context.AUDIO_SERVICE) as AudioManager?
    private val policy = AudioFocusPolicy()
    private var wanted = false

    /** The volume a new track starts with (read on the track's thread). */
    @Volatile var volume = 1f
        private set

    // To the platform the listener is the one who asks: of its two requests the newer takes the other's place, and
    // abandoning either gives back whichever is held.
    private val listener = AudioManager.OnAudioFocusChangeListener { change -> policy.changed(change, System.nanoTime()); publish() }
    private val lowers = request(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK)
    private val pauses = request(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT)

    private fun request(kind: Int): AudioFocusRequest = AudioFocusRequest.Builder(kind)
        .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
            .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE).build())
        .setAcceptsDelayedFocusGain(true)
        .setWillPauseWhenDucked(false)
        .setOnAudioFocusChangeListener(listener, main)
        .build()

    private fun giveBack() { try { manager?.abandonAudioFocusRequest(lowers) } catch (_: Exception) {} }
    private val quiet = Runnable { giveBack(); policy.silent(); publish() }
    private val abandon = Runnable {
        if (wanted) return@Runnable
        giveBack(); policy.released(); publish()
    }

    /** A call rings or is on, by phone or in a voice call app. */
    private val calling get() = try { manager != null && manager.mode != AudioManager.MODE_NORMAL } catch (_: Exception) { false }

    private fun ask(moment: AudioFocusPolicy.Moment) {
        val now = System.nanoTime()
        val kind = policy.ask(wanted, visible, calling, moment, now)
        if (kind != 0) {
            val request = if (kind == AudioFocusPolicy.GAIN_TRANSIENT) pauses else lowers
            val result = try { manager?.requestAudioFocus(request) ?: AudioFocusPolicy.REQUEST_FAILED } catch (_: Exception) { AudioFocusPolicy.REQUEST_FAILED }
            policy.requested(result, now)
        }
        publish()
    }

    /** A track with sound started: focus is asked for once the VM is heard ([soundHeard]). */
    fun start() {
        wanted = true
        main.removeCallbacks(abandon)
        publish()
    }

    /** The track went (session end or restart). */
    fun release() {
        wanted = false
        main.removeCallbacks(abandon)
        main.postDelayed(abandon, RELEASE_DELAY_MS)
    }

    // The Activity is started (on screen, also behind a dialog or in split screen).
    private var visible = true

    /** The Activity started (true) or stopped (false); being shown again is the user coming back. */
    fun visible(shown: Boolean) {
        visible = shown
        if (shown) ask(AudioFocusPolicy.Moment.BACK)
    }

    /** The Activity's window gained or lost input focus; gaining it is the user coming back. */
    fun windowFocus(focused: Boolean) { if (focused) ask(AudioFocusPolicy.Moment.BACK) }

    /** The VM is heard (SoundNotice: its first sound after a silence, then once a second while it goes on). */
    fun soundHeard() {
        if (!wanted) return
        policy.heard(System.nanoTime())
        ask(AudioFocusPolicy.Moment.SOUND)
        main.removeCallbacks(quiet)
        main.postDelayed(quiet, policy.quietNanos / 1_000_000)
    }

    /** audio-path-v1 diagnostics (any thread): AudioFocusPolicy.State's ordinal (0 none .. 4 lost). */
    @Volatile var stateCode = 0
        private set
    /** An ask again left the sound muted (AudioFocusPolicy.blocked), while a stream wants sound. */
    @Volatile var blocked = false
        private set

    private fun publish() {
        stateCode = policy.state.ordinal
        blocked = wanted && policy.blocked
        val next = policy.volume
        if (next == volume) return
        volume = next
        apply(next)
    }

    companion object {
        const val RELEASE_DELAY_MS = 2000L
    }
}
