package me.totb.multitap_client

import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

// The process-wide sign-in owner (ClientAuthActivity in MainActivity.kt) on a
// test clock. Back finishes the Activity on Android 15 and earlier and the
// process stays cached: the next Activity of that process starts with a new
// engine that bound nothing, so it must never get a shield only the old
// engine could lift (a black screen that takes no touch).
class ClientAuthActivityTest {
    private var now = 1_000_000L
    private val timers = mutableListOf<Pair<Runnable, Long>>()
    private val events = mutableListOf<Map<String, String>>()
    private val first = "a".repeat(32)
    private val second = "b".repeat(32)

    @Before fun testClock() {
        ClientAuthActivity.clock = { now }
        ClientAuthActivity.schedule = { task, delay -> timers += task to now + delay }
        ClientAuthActivity.unschedule = { task -> timers.removeAll { it.first === task } }
    }

    @After fun nothingLeft() {
        ClientAuthActivity.owner?.let { ClientAuthActivity.release(it) }
    }

    private fun advance(ms: Long) {
        now += ms
        for ((task, at) in timers.toList()) {
            if (at <= now) {
                timers.removeAll { it.first === task }
                task.run()
            }
        }
    }

    @Test fun aDestroyedActivityTakesItsTimedOutSignInWithIt() {
        assertTrue(ClientAuthActivity.bind(first, 1000L) { events += it })
        advance(2000)
        // The idle time ran out in the cached process: the sign-in retired,
        // and the Activity that bound it shields its own picture.
        assertEquals(
            listOf(mapOf("owner" to first, "kind" to "terminal", "reason" to "session_idle_timeout")),
            events,
        )
        assertTrue(ClientAuthActivity.isRetired(first))
        assertTrue(ClientAuthActivity.shieldOnResume(first))
        // Back finished that Activity, its engine with it (onDestroy).
        ClientAuthActivity.release(first)
        // The next Activity of the process bound nothing yet: no shield.
        assertFalse(ClientAuthActivity.shieldOnResume(null))
        assertFalse(ClientAuthActivity.isRetired(first))
        assertNull(ClientAuthActivity.owner)
        // Its sign-in binds as on a fresh start, without a shield.
        assertTrue(ClientAuthActivity.bind(second, 1_800_000L) { events += it })
        assertFalse(ClientAuthActivity.shieldOnResume(second))
        assertEquals(1, events.size)
    }

    @Test fun aReleaseBeforeTheDeadlineDropsIt() {
        assertTrue(ClientAuthActivity.bind(first, 1000L) { events += it })
        ClientAuthActivity.release(first)
        advance(2000)
        assertTrue(events.isEmpty())
        assertTrue(timers.isEmpty())
        assertNull(ClientAuthActivity.owner)
        assertTrue(ClientAuthActivity.check())
    }

    @Test fun onlyTheActivityThatBoundASignInReleasesIt() {
        assertTrue(ClientAuthActivity.bind(first, null) { events += it })
        ClientAuthActivity.release(second)
        ClientAuthActivity.release(null)
        assertEquals(first, ClientAuthActivity.owner)
        assertTrue(ClientAuthActivity.check())
        assertFalse(ClientAuthActivity.isRetired(first))
    }

    // 마우스 잠금: captured mouse input never passes the Activity's dispatch
    // (Android hands it to the focused view), so the capture reports it as a
    // person's input itself; once the sign-in ended it reaches the desktop no
    // more.
    @Test fun lockedMouseInputCountsAsActivity() {
        val injected = mutableListOf<Map<String, Any>>()
        assertTrue(ClientAuthActivity.bind(first, 1000L) { events += it })
        val capture = GameMouseCapture(null, 0) { injected += it }
        capture.input(0, 5f, 0f, 0f, 0f, 1000)
        assertEquals(listOf(mapOf("owner" to first, "kind" to "human")), events)
        assertEquals(1, injected.size)
        // The idle time ran out: the next movement goes nowhere.
        advance(2000)
        capture.input(0, 5f, 0f, 0f, 0f, 100_000)
        assertEquals(1, injected.size)
        assertEquals("terminal", events.last()["kind"])
    }

    @Test fun theActivityThatBoundItKeepsItsShieldUntilItsUiIsReady() {
        assertTrue(ClientAuthActivity.bind(first, 1000L) { events += it })
        advance(2000)
        assertTrue(ClientAuthActivity.shieldOnResume(first))
        assertTrue(ClientAuthActivity.markUiReady(first))
        assertFalse(ClientAuthActivity.shieldOnResume(first))
    }
}
