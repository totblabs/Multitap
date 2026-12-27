package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.locks.LockSupport

// The "Multitap audio" thread (AndroidAudioOut): a Java Error in a look no longer ends it without a trace
// (overruns rising, the level frozen, no sound for the rest of the stream). AudioLoopGuard counts it and the
// thread goes on; AudioThreadKeeper starts a thread that ended anyway again; AudioPace lets it rest while nothing
// plays, and no push is missed for it; SoundNotice reports sound that goes on once a second (audio focus is asked
// for from it), and only what can be heard.
class AudioThreadGuardTest {
    @Test
    fun anErrorInALookIsCountedAndTheLoopGoesOn() {
        val guard = AudioLoopGuard()
        var looks = 0
        val results = (0 until 6).map { n ->
            guard.look(n * 5_000_000L) {
                looks++
                when (n) {
                    1 -> throw StackOverflowError()
                    2 -> throw IllegalStateException("track")
                    4 -> throw OutOfMemoryError()
                }
            }
        }
        assertEquals(listOf(true, false, false, true, false, true), results)
        assertEquals(6, looks)
        assertEquals(3L, guard.errors)
        assertEquals("the last was an Error", 2, guard.lastKind)
        guard.reset()
        assertEquals(0L, guard.errors)
    }

    @Test
    fun aRealThreadSurvivesAnErrorAndTheTrackIsMadeAgainWithinTheRate() {
        // The loop shape of AndroidAudioOut.loop with a stand-in track: a look that throws an Error gives the
        // track up; the next looks make it again at most as often as RemakeLimiter allows.
        val guard = AudioLoopGuard()
        val limiter = RemakeLimiter(perWindow = 3, windowNanos = 60_000_000_000L, gapNanos = 1_000_000_000L)
        var track: Any? = Any()
        var made = 0
        val ticks = AtomicInteger()
        val thread = Thread {
            var now = 0L
            while (ticks.get() < 2000) {
                val ok = guard.look(now) {
                    if (track == null) { if (limiter.allow(it)) { made++; track = Any() }; return@look }
                    if (ticks.get() % 400 == 7) throw AssertionError("an Error inside the track's write")
                }
                if (!ok) track = null
                ticks.incrementAndGet()
                now += 5_000_000L
            }
        }
        thread.start()
        thread.join(5000)
        assertFalse("the loop ran to its end", thread.isAlive)
        assertEquals(2000, ticks.get())
        // Over 10 s of looks (2000 x 5 ms) the track is lost four times and made again three times (the
        // minute's window); without a track the fifth would-be failure never happens.
        assertEquals(4L, guard.errors)
        assertEquals(3, made)
    }

    @Test
    fun aThreadThatEndedIsStartedAgainWithinTheRate() {
        val keeper = AudioThreadKeeper(RemakeLimiter(perWindow = 3, windowNanos = 60_000_000_000L, gapNanos = 1_000_000_000L))
        assertFalse("alive: nothing to do", keeper.restart(running = true, alive = true, now = 0))
        assertFalse("the stream ended: not again", keeper.restart(running = false, alive = false, now = 0))
        assertTrue(keeper.restart(running = true, alive = false, now = 0))
        assertFalse("not twice within a second", keeper.restart(true, false, 500_000_000L))
        assertTrue(keeper.restart(true, false, 1_000_000_000L))
        assertTrue(keeper.restart(true, false, 2_000_000_000L))
        assertFalse("three a minute", keeper.restart(true, false, 3_000_000_000L))
        assertTrue("a minute later again", keeper.restart(true, false, 61_000_000_000L))
        assertEquals(4L, keeper.restarts)
        keeper.reset()
        assertEquals(0L, keeper.restarts)
    }

    @Test
    fun aDeadThreadIsFoundAndReplaced() {
        // A thread that died of something outside the guarded look: the worker's next statistics reading
        // finds it not alive and starts another.
        val keeper = AudioThreadKeeper()
        var thread = Thread { throw StackOverflowError() }.apply { setUncaughtExceptionHandler { _, _ -> }; start() }
        thread.join(1000)
        val ran = AtomicInteger()
        if (keeper.restart(running = true, alive = thread.isAlive, now = 0)) thread = Thread { ran.incrementAndGet() }.apply { start() }
        thread.join(1000)
        assertEquals(1, ran.get())
        assertEquals(1L, keeper.restarts)
    }

    @Test
    fun aPushIsNeverMissedByAThreadGoingToRest() {
        // Each push comes 0 to 49 µs after the thread looked at the one before it: before, while and after it goes to
        // rest, over and over. A push that was missed would leave the thread parked and this test waiting for it.
        val pushed = AtomicInteger()
        val seen = AtomicInteger()
        val last = 10_000
        val pace = AudioPace(tickNanos = 5_000_000L) { seen.get() < last }
        val thread = Thread { pace.run { seen.set(pushed.get()); Long.MAX_VALUE } }.apply { isDaemon = true; start() }
        val end = System.nanoTime() + 20_000_000_000L
        for (n in 1..last) {
            val at = System.nanoTime() + n % 50 * 1000
            while (System.nanoTime() < at) {}
            pushed.set(n); pace.pushed(thread)
            while (seen.get() < n) { assertTrue("push $n was not looked at", System.nanoTime() < end); Thread.yield() }
        }
        thread.join(5000)
        assertFalse(thread.isAlive)
    }

    @Test
    fun aThreadRestsUntilAPushOrTheEndOfTheStream() {
        val looks = AtomicInteger()
        for (rest in longArrayOf(Long.MAX_VALUE, 60_000_000_000L)) {
            looks.set(0)
            val running = AtomicInteger(1)
            val pace = AudioPace(tickNanos = 5_000_000L) { running.get() == 1 }
            val thread = Thread { pace.run { looks.incrementAndGet(); rest } }.apply { isDaemon = true; start() }
            val end = System.nanoTime() + 5_000_000_000L
            while (looks.get() == 0) { assertTrue("the first look", System.nanoTime() < end); Thread.sleep(1) }
            Thread.sleep(200)
            assertEquals("looks while nothing came", 1, looks.get())
            // As AndroidAudioOut.close ends it.
            running.set(0); LockSupport.unpark(thread)
            thread.join(5000)
            assertFalse("the end wakes it", thread.isAlive)
            assertEquals(1, looks.get())
        }
        // While sound plays it goes on looking by itself, and not in a burst.
        looks.set(0)
        val pace = AudioPace(tickNanos = 5_000_000L) { looks.get() < 20 }
        val from = System.nanoTime()
        val thread = Thread { pace.run { looks.incrementAndGet(); 0L } }.apply { isDaemon = true; start() }
        thread.join(5000)
        assertFalse(thread.isAlive)
        assertTrue("twenty looks 5 ms apart", System.nanoTime() - from >= 15 * 5_000_000L)
    }

    /** A 10 ms packet whose samples are [value] and its negative by turns. */
    private fun packet(value: Int) = ByteArray(1920).also { bytes ->
        for (n in 0 until 960) PcmFade.put(bytes, n * 2, if (n % 2 == 0) value else -value)
    }

    @Test
    fun soundThatGoesOnIsReportedOnceASecond() {
        val notice = SoundNotice(periodNanos = 1_000_000_000L)
        val sound = packet(8000)
        val silence = packet(0)
        val reported = ArrayList<Int>()
        // Starts, plays 3 s, 1 s of silence (sent as well: a program there keeps its audio stream open), starts again.
        for (n in 0 until 600) {
            if (notice.due(n * 10_000_000L, if (n < 300 || n >= 400) sound else silence, 0, sound.size)) reported += n / 100
        }
        assertEquals(listOf(0, 1, 2, 4, 5), reported)
    }

    @Test
    fun onlyWhatCanBeHeardIsSound() {
        fun heard(bytes: ByteArray, offset: Int = 0) = SoundNotice().due(0, bytes, offset, 1920)
        assertFalse("digital silence", heard(packet(0)))
        assertFalse("what rounding leaves of it", heard(packet(2)))
        assertTrue("a quiet sound", heard(packet(200)))
        // One sample of a packet is enough, on either channel.
        for (sample in listOf(0, 958, 959)) assertTrue("sample $sample", heard(packet(0).also { PcmFade.put(it, sample * 2, -9000) }))
        // Only the packet's own bytes count: a PCM packet has its 12 bytes of header before it.
        assertFalse(heard(ByteArray(12) { 100 } + packet(0) + ByteArray(12) { 100 }, offset = 12))
    }
}
