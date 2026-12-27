package me.totb.multitap_client

import me.totb.multitap_client.AudioFocusPolicy.Moment
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

// AudioFocusPolicy (AndroidAudioFocus.kt): focus is asked for only while the VM is heard and only in passing, so
// music on the phone goes on beside a silent desktop and comes back after a sound. The VM sound follows audio
// focus by volume only, and a session is never left muted for good: a focus that is not held is asked for again
// while the VM is heard and the app is on screen.
class AudioFocusPolicyTest {
    private val p = AudioFocusPolicy()
    private val second = 1_000_000_000L
    private val none = 0
    private val lowers = AudioFocusPolicy.GAIN_TRANSIENT_MAY_DUCK
    private val pauses = AudioFocusPolicy.GAIN_TRANSIENT

    /** The VM is heard at [now]: the focus asked for then. */
    private fun AudioFocusPolicy.sound(now: Long, visible: Boolean = true, calling: Boolean = false, wanted: Boolean = true): Int {
        heard(now)
        return ask(wanted, visible, calling, Moment.SOUND, now)
    }

    /** The user comes back to the app at [now]: the focus asked for then. */
    private fun AudioFocusPolicy.back(now: Long) = ask(wanted = true, visible = true, calling = false, moment = Moment.BACK, now = now)

    /** The VM is heard for the first time at [now], and its focus is granted. */
    private fun AudioFocusPolicy.hold(now: Long = 0L) {
        assertEquals(lowers, sound(now))
        requested(AudioFocusPolicy.REQUEST_GRANTED, now)
        assertEquals(1f, volume)
    }

    @Test
    fun aSilentDesktopAsksForNothing() {
        // Connected, and nothing plays on the desktop: the music on the phone goes on, also when the user goes to
        // another app and comes back.
        assertEquals(none, p.back(second))
        assertEquals(none, p.back(60 * second))
        assertEquals(1f, p.volume)
        // The same once a sound is over.
        p.hold(61 * second)
        p.silent()
        assertEquals(AudioFocusPolicy.State.NONE, p.state)
        assertEquals(none, p.back(90 * second))
    }

    @Test
    fun aShortSoundLowersTheMusicAndSoundThatGoesOnPausesIt() {
        p.hold(0)
        assertEquals("held: nothing to ask", none, p.sound(1 * second))
        assertEquals(none, p.sound(2 * second))
        assertEquals("three seconds of sound are no notification", pauses, p.sound(3 * second))
        p.requested(AudioFocusPolicy.REQUEST_GRANTED, 3 * second)
        assertEquals(1f, p.volume)
        assertEquals(none, p.sound(4 * second))
        assertEquals(none, p.back(5 * second))
        // The next sound starts over, and right away: a grant is nothing to wait after.
        p.silent()
        assertEquals(lowers, p.sound(6 * second))
    }

    @Test
    fun aPauseInAVideoIsWaitedOutLongerThanTheEndOfAShortSound() {
        p.hold(0)
        val short = p.quietNanos
        p.sound(3 * second)
        p.requested(AudioFocusPolicy.REQUEST_GRANTED, 3 * second)
        assertTrue("$short, then ${p.quietNanos}", p.quietNanos > short)
        // The sound is reported once a second: a hold any shorter would end between two reports.
        assertTrue("$short", short >= 2 * second)
    }

    @Test
    fun aRefusedPauseKeepsWhatIsHeld() {
        p.hold(0)
        assertEquals(pauses, p.sound(3 * second))
        p.requested(AudioFocusPolicy.REQUEST_FAILED, 3 * second)
        assertEquals("the music stays lowered", AudioFocusPolicy.State.HELD, p.state)
        assertEquals(1f, p.volume)
        assertEquals("not asked every second", none, p.sound(4 * second))
    }

    @Test
    fun behindAnotherAppTheDesktopOnlyLowers() {
        // The user left the app with the desktop silent and plays something else: a sound there is heard, and what
        // the user plays is lowered for it, never paused, however long it goes on.
        assertEquals(lowers, p.sound(0, visible = false))
        p.requested(AudioFocusPolicy.REQUEST_GRANTED, 0)
        for (s in 1..60) assertEquals(none, p.sound(s * second, visible = false))
        // Back in the app with the sound still going on: now it is what the user watches.
        assertEquals(pauses, p.back(61 * second))
    }

    @Test
    fun aCallBehindTheAppIsLeftAlone() {
        // A voice call app that holds focus as any app does would lose it to a sound of the desktop.
        assertEquals(none, p.sound(0, visible = false, calling = true))
        assertEquals("muted, as after a loss to the call", 0f, p.volume)
        assertFalse(p.blocked)
        // The call is over while the sound goes on.
        assertEquals(lowers, p.sound(second, visible = false))
        assertEquals(1f, p.volume)
        // Silence ends it as well: nothing is left behind for the next sound.
        val q = AudioFocusPolicy()
        q.sound(0, visible = false, calling = true)
        q.silent()
        assertEquals(1f, q.volume)
    }

    @Test
    fun aCallInViewIsNeverPaused() {
        // The app is on screen during a call of a voice call app (a phone call grants nothing before its end, as in
        // the cases below): the desktop is heard beside it, and the call app is not told to pause.
        for (s in 0..30) {
            assertEquals("$s s", if (s == 0) lowers else none, p.sound(s * second, calling = true))
            if (s == 0) p.requested(AudioFocusPolicy.REQUEST_GRANTED, 0)
        }
        assertEquals("the call is over, the video goes on", pauses, p.sound(31 * second))
    }

    @Test
    fun aCallMutesAndItsEndRestores() {
        p.hold(0)
        p.changed(AudioFocusPolicy.LOSS_TRANSIENT, second)
        assertEquals(0f, p.volume)
        assertEquals("the platform gives it back", none, p.sound(2 * second))
        p.changed(AudioFocusPolicy.GAIN, 3 * second)
        assertEquals(1f, p.volume)
    }

    @Test
    fun duckingIsThePlatformsAndKeepsFullVolume() {
        p.hold()
        p.changed(AudioFocusPolicy.LOSS_TRANSIENT_CAN_DUCK)
        assertEquals(1f, p.volume)
    }

    @Test
    fun anotherPlayerMutesUntilAskedAgain() {
        p.hold(0)
        p.changed(AudioFocusPolicy.LOSS, second)
        assertEquals(0f, p.volume)
        assertEquals(lowers, p.sound(2 * second))
        p.requested(AudioFocusPolicy.REQUEST_GRANTED, 2 * second)
        assertEquals(1f, p.volume)
    }

    @Test
    fun aDelayedGrantDuringACallWaitsSilently() {
        assertEquals(lowers, p.sound(0))
        p.requested(AudioFocusPolicy.REQUEST_DELAYED, 0)
        assertEquals(0f, p.volume)
        assertEquals(none, p.sound(second))
        p.changed(AudioFocusPolicy.GAIN, 2 * second)
        assertEquals(1f, p.volume)
    }

    @Test
    fun aDelayedGrantIsNotWaitedForInSilence() {
        // A notification sound during a call, then silence: a grant at the end of the call would keep the music
        // from coming back, for a desktop that plays nothing.
        assertEquals(lowers, p.sound(0))
        p.requested(AudioFocusPolicy.REQUEST_DELAYED, 0)
        p.silent()
        assertEquals(AudioFocusPolicy.State.NONE, p.state)
        assertFalse(p.blocked)
        assertEquals("the next sound asks at once", lowers, p.sound(3 * second))
    }

    @Test
    fun aRefusedRequestNeverSilencesTheStream() {
        assertEquals(lowers, p.sound(0))
        p.requested(AudioFocusPolicy.REQUEST_FAILED, 0)
        assertEquals(1f, p.volume)
        p.changed(AudioFocusPolicy.LOSS_TRANSIENT_CAN_DUCK, second)
        assertEquals(1f, p.volume)
        // Asked again while the sound goes on, not every second.
        assertEquals(none, p.sound(2 * second))
        assertTrue(p.sound(AudioFocusPolicy.RETRY_NANOS) != none)
    }

    @Test
    fun aLossIsAskedBackWhenTheUserReturns() {
        p.hold(0)
        p.changed(AudioFocusPolicy.LOSS, 1 * second)
        assertEquals(0f, p.volume)
        assertEquals("the user came back to the app", lowers, p.back(2 * second))
        p.requested(AudioFocusPolicy.REQUEST_GRANTED, 2 * second)
        assertEquals(1f, p.volume)
        assertFalse(p.blocked)
        assertEquals("held again: nothing to ask", none, p.back(2 * second + 1))
        assertEquals("held again", none, p.sound(2 * second + 1))
    }

    @Test
    fun lostWithoutWindowFocusIsAskedBackWhenSoundPlaysOnScreen() {
        // Split screen or a pop-up view: another window has input focus, the app is still on screen. The VM's
        // sound asks again (no longer only the window's focus), at most every RETRY_NANOS.
        p.hold(0)
        p.changed(AudioFocusPolicy.LOSS, 0)
        assertEquals(lowers, p.sound(second))
        p.requested(AudioFocusPolicy.REQUEST_GRANTED, second)
        assertEquals(1f, p.volume)
        // Taken again by the other window's player: the next ask waits out the retry gap.
        p.changed(AudioFocusPolicy.LOSS, 2 * second)
        assertEquals(none, p.sound(3 * second))
        assertEquals("not on screen (the app went to the background): never", none, p.sound(60 * second, visible = false))
        assertEquals("no stream wants sound: never", none, p.sound(60 * second, wanted = false))
        assertEquals(pauses, p.sound(second + AudioFocusPolicy.RETRY_NANOS))
    }

    @Test
    fun aLossForGoodOutlastsSilence() {
        // The user started another player while the desktop played, then left the app. The desktop falls silent and
        // plays again: that player goes on, until the desktop is heard with the app on screen.
        p.hold(0)
        p.changed(AudioFocusPolicy.LOSS, second)
        p.silent()
        assertEquals(none, p.sound(60 * second, visible = false))
        assertEquals(0f, p.volume)
        assertEquals(lowers, p.sound(61 * second, visible = true))
    }

    @Test
    fun aPauseWhoseGainNeverCameIsAskedBack() {
        // A transient loss is the platform's to end: not asked back at once, but sound that keeps playing
        // asks after the grace period, and the user coming back asks at once.
        p.hold(0)
        p.changed(AudioFocusPolicy.LOSS_TRANSIENT, second)
        assertEquals(0f, p.volume)
        assertEquals("a call: the platform gives focus back itself", none, p.sound(2 * second))
        assertEquals(none, p.sound(second + AudioFocusPolicy.TRANSIENT_GRACE_NANOS - 1))
        val later = second + AudioFocusPolicy.TRANSIENT_GRACE_NANOS
        assertTrue("the gain never came: asked again", p.sound(later) != none)
        p.requested(AudioFocusPolicy.REQUEST_GRANTED, later)
        assertEquals(1f, p.volume)
        assertFalse(p.blocked)
        // Coming back to the app asks at once.
        p.changed(AudioFocusPolicy.LOSS_TRANSIENT, later + second)
        assertTrue(p.back(later + 3 * second) != none)
    }

    @Test
    fun aPauseDuringACallStaysMutedAndSaysSo() {
        // The call still holds focus: the ask again is refused (or delayed); the call's mute stands and the
        // app tells the user once (blocked), then the platform's gain ends it.
        p.hold(0)
        p.changed(AudioFocusPolicy.LOSS_TRANSIENT, 0)
        val later = AudioFocusPolicy.TRANSIENT_GRACE_NANOS
        assertTrue(p.sound(later) != none)
        p.requested(AudioFocusPolicy.REQUEST_FAILED, later)
        assertEquals("a refusal during the call keeps the call's mute", AudioFocusPolicy.State.PAUSED, p.state)
        assertEquals(0f, p.volume)
        assertTrue(p.blocked)
        assertEquals("rate limited", none, p.sound(later + second))
        assertTrue(p.sound(later + AudioFocusPolicy.RETRY_NANOS) != none)
        p.requested(AudioFocusPolicy.REQUEST_DELAYED, later + AudioFocusPolicy.RETRY_NANOS)
        assertEquals(AudioFocusPolicy.State.WAITING, p.state)
        assertTrue(p.blocked)
        p.changed(AudioFocusPolicy.GAIN, later + 20 * second)
        assertEquals(1f, p.volume)
        assertFalse("sound again: nothing to say", p.blocked)
    }

    @Test
    fun aDelayedGrantThatNeverCameIsAskedBack() {
        p.sound(0)
        p.requested(AudioFocusPolicy.REQUEST_DELAYED, 0)
        assertEquals(AudioFocusPolicy.State.WAITING, p.state)
        assertFalse("a first ask: nothing to say yet", p.blocked)
        assertEquals(none, p.sound(5 * second))
        assertTrue(p.sound(AudioFocusPolicy.TRANSIENT_GRACE_NANOS) != none)
        p.requested(AudioFocusPolicy.REQUEST_GRANTED, AudioFocusPolicy.TRANSIENT_GRACE_NANOS)
        assertEquals(1f, p.volume)
        // The user coming back asks a waiting grant at once.
        val q = AudioFocusPolicy()
        q.sound(0)
        q.requested(AudioFocusPolicy.REQUEST_DELAYED, 0)
        assertTrue(q.back(second) != none)
        q.requested(AudioFocusPolicy.REQUEST_DELAYED, second)
        assertEquals("not twice within a second", none, q.back(second + 1))
    }

    @Test
    fun aRefusalAfterALossPlaysWithoutFocus() {
        // Another player took it for good and the ask again is refused: the sound plays without focus
        // (never silent for a refusal alone) and nothing is said.
        p.hold(0)
        p.changed(AudioFocusPolicy.LOSS, 0)
        assertEquals(lowers, p.sound(second))
        p.requested(AudioFocusPolicy.REQUEST_FAILED, second)
        assertEquals(AudioFocusPolicy.State.NONE, p.state)
        assertEquals(1f, p.volume)
        assertFalse(p.blocked)
        // Playing without focus: asked once more when the user comes back, and by the sound after the retry gap.
        assertEquals(none, p.sound(2 * second))
        assertTrue(p.back(3 * second) != none)
    }

    @Test
    fun releaseForgetsTheFocus() {
        p.hold(0)
        p.changed(AudioFocusPolicy.LOSS, 0)
        p.released()
        assertEquals(1f, p.volume)
        assertEquals(AudioFocusPolicy.State.NONE, p.state)
        assertFalse(p.blocked)
        assertEquals("and the sound it was for", none, p.back(second))
    }

    @Test
    fun musicOnThePhoneGoesOnBesideTheDesktop() {
        // Two minutes on a phone that plays music, the app on screen. AndroidAudioFocus stands here in a few lines
        // (its request, its timer), and Android as far as another player hears of it: a focus in passing lowers or
        // pauses it until the focus is given back, a permanent one ends it.
        val notice = SoundNotice()
        val tone = ByteArray(1920) { at -> if (at % 2 == 1) 16 else 0 }
        val silence = ByteArray(1920)
        var music = "plays"
        val changes = ArrayList<String>()
        var quietAt = Long.MAX_VALUE
        fun turn(next: String, now: Long) {
            if (next == music || music == "ended") return
            music = next; changes += "${now / second} s $next"
        }
        fun ask(moment: Moment, now: Long) {
            when (p.ask(wanted = true, visible = true, calling = false, moment = moment, now = now)) {
                none -> return
                lowers -> if (music == "plays") turn("lowered", now)
                pauses -> turn("paused", now)
                else -> turn("ended", now)
            }
            p.requested(AudioFocusPolicy.REQUEST_GRANTED, now)
        }
        // In 10 ms packets: half a second of sound at 40 s, and a video from 60 s to 80 s that is silent from 70 s
        // to 73 s. From 20 s to 100 s some program there keeps an audio stream open: silence is sent as well.
        for (n in 0 until 12_000) {
            val now = n * 10_000_000L
            if (now >= quietAt) { quietAt = Long.MAX_VALUE; p.silent(); turn("plays", now) }
            // The user looks into another app now and then and comes back.
            if (n % 1_500 == 700) ask(Moment.BACK, now)
            val loud = n in 4_000 until 4_050 || n in 6_000 until 7_000 || n in 7_300 until 8_000
            if (!loud && n !in 2_000 until 10_000) continue
            if (notice.due(now, if (loud) tone else silence, 0, tone.size)) {
                p.heard(now); ask(Moment.SOUND, now); quietAt = now + p.quietNanos
            }
        }
        assertEquals(listOf("40 s lowered", "42 s plays", "60 s lowered", "63 s paused", "84 s plays"), changes)
    }
}
