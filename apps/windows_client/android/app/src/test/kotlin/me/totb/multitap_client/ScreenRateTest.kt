package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** screen-rate-v1 (ScreenRate.kt): what a connection is told about the screen it will be shown on. */
class ScreenRateTest {
    /** A screen that stands at [idle] and goes to [takes] pictures a second [after] ms after it was asked. */
    private class Screen(var idle: Int, val fastest: Int, val takes: Int = fastest, val after: Long = 90) : ScreenRate.Port {
        var clock = 1_000L; var asked: Int? = null; var askedAt = 0L; var asks = 0; var ends = 0; var looks = 0
        private val due = ArrayList<Pair<Long, () -> Unit>>()
        override fun now() = clock
        override fun shows(): Int { looks++; return if (asked != null && clock - askedAt >= after) takes else idle }
        override fun fastest() = fastest
        override fun ask(rate: Int) { asked = rate; askedAt = clock; asks++ }
        override fun done() { ends++ }
        override fun later(millis: Long, then: () -> Unit) { due.add(clock + millis to then) }
        fun run(until: Long) { while (true) { val next = due.minByOrNull { it.first } ?: break; if (next.first > until) break; due.remove(next); clock = maxOf(clock, next.first); next.second() }; clock = maxOf(clock, until) }
        val waits get() = due.size
    }

    private fun told(screen: Screen, rate: ScreenRate = ScreenRate(screen)): ScreenRate.Said {
        var said: ScreenRate.Said? = null
        rate.look { said = it }
        screen.run(screen.clock + 5_000)
        return said!!
    }

    @Test fun anIdleTabletIsAskedAndSaysItsRealRate() {
        val screen = Screen(idle = 60, fastest = 120)
        val said = told(screen)
        assertEquals(120, said.hz); assertEquals(60, said.before); assertEquals(120, said.fastest)
        assertEquals(120, screen.asked); assertEquals(1, screen.asks); assertEquals(1, screen.ends)
        // Told as soon as the screen changed, not at the end of the time.
        assertTrue("${said.millis} ms", said.millis in 90..110)
    }

    @Test fun aScreenBelowSixtyIsNoOther() {
        assertEquals(120, told(Screen(idle = 30, fastest = 120)).hz)
        assertEquals(144, told(Screen(idle = 24, fastest = 144)).hz)
    }

    @Test fun aScreenTheUserHoldsAtSixtyIsToldAsSixty() {
        val screen = Screen(idle = 60, fastest = 120, takes = 60)
        val said = told(screen)
        assertEquals(60, said.hz); assertEquals(120, said.fastest)
        assertTrue("${said.millis} ms", said.millis in ScreenRate.LOOK_MILLIS..ScreenRate.LOOK_MILLIS + 32)
        assertEquals(1, screen.ends); assertEquals(0, screen.waits)
    }

    @Test fun aScreenThatGoesHalfWayIsToldAsThat() {
        assertEquals(90, told(Screen(idle = 60, fastest = 120, takes = 90)).hz)
    }

    @Test fun nothingIsAskedOfAScreenAtItsFastest() {
        for ((idle, fastest) in listOf(60 to 60, 120 to 120, 119 to 120, 59 to 60, 165 to 144)) {
            val screen = Screen(idle, fastest); var said: ScreenRate.Said? = null
            ScreenRate(screen).look { said = it }
            assertEquals("$idle of $fastest", idle, said!!.hz); assertEquals(0L, said!!.millis)
            assertEquals(0, screen.asks); assertEquals(0, screen.ends); assertEquals(0, screen.waits)
        }
    }

    @Test fun twoQuestionsAtOnceAreOneLook() {
        val screen = Screen(idle = 60, fastest = 120); val rate = ScreenRate(screen); val said = ArrayList<Int>()
        rate.look { said.add(it.hz) }; screen.run(screen.clock + 32); rate.look { said.add(it.hz) }
        assertTrue(said.isEmpty()); screen.run(screen.clock + 1_000)
        assertEquals(listOf(120, 120), said); assertEquals(1, screen.asks); assertEquals(1, screen.ends)
    }

    @Test fun aHeldScreenIsNotWaitedForTwice() {
        val screen = Screen(idle = 60, fastest = 120, takes = 60); val rate = ScreenRate(screen)
        told(screen, rate); var said: ScreenRate.Said? = null
        screen.clock -= 4_000; rate.look { said = it }
        // At once, with what that look found.
        assertEquals(60, said!!.hz); assertEquals(60, said!!.before); assertTrue(said!!.millis >= ScreenRate.LOOK_MILLIS); assertEquals(1, screen.asks)
        // Later it may be another: the battery saver went off.
        screen.clock += ScreenRate.KEPT_MILLIS; told(screen, rate); assertEquals(2, screen.asks)
    }

    @Test fun aScreenThatWentDownAgainIsRememberedForAMoment() {
        val screen = Screen(idle = 60, fastest = 120); val rate = ScreenRate(screen)
        rate.look { }; screen.run(screen.clock + 200); screen.asked = null
        var said: ScreenRate.Said? = null; rate.look { said = it }
        assertEquals(120, said!!.hz); assertEquals(60, said!!.before); assertEquals(1, screen.asks)
    }

    /** The desktop is opened (the look), and its connection asks while the screen still holds the rate: the record says it had to be asked. */
    @Test fun theConnectionIsToldWhatTheLookBeforeItFound() {
        val screen = Screen(idle = 60, fastest = 120); val rate = ScreenRate(screen); rate.look { }; screen.run(screen.clock + 700)
        var said: ScreenRate.Said? = null; rate.look { said = it }
        assertEquals(120, said!!.hz); assertEquals(60, said!!.before); assertTrue(said!!.millis in 90..110); assertEquals(1, screen.asks)
    }

    @Test fun anotherResolutionIsAskedAgain() {
        val small = Screen(idle = 60, fastest = 120, takes = 60); val rate = ScreenRate(object : ScreenRate.Port by small { var most = 120; override fun fastest() = most.also { most = 90 } })
        var asked = 0; rate.look { asked = it.fastest }; small.run(small.clock + 600); assertEquals(120, asked)
        rate.look { asked = it.fastest }; small.run(small.clock + 600); assertEquals(90, asked); assertEquals(2, small.asks)
    }

    @Test fun aClockThatJumpsEndsTheLook() {
        val screen = Screen(idle = 60, fastest = 120, takes = 60); val rate = ScreenRate(screen); var said: ScreenRate.Said? = null
        rate.look { said = it }; screen.clock = 1; screen.run(5_000)
        assertEquals(60, said!!.hz); assertEquals(0, screen.waits)
    }

    @Test fun noScreenIsNoAnswerToWaitFor() {
        val said = told(Screen(idle = 0, fastest = 0)); assertEquals(0, said.hz); assertEquals(0L, said.millis)
    }
}
