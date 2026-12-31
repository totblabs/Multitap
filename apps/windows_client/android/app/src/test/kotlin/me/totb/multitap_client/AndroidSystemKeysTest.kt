package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Test

/** system-keys-v1: which of the ways hold the keys Android keeps, and that they always go back to Android. */
class AndroidSystemKeysTest {
    private val asked = ArrayList<String>()

    private fun way(code: Int, has: Boolean) = object : AndroidSystemKeys.Way {
        override val code = code
        override fun set(on: Boolean): Boolean { asked += "$code $on"; return has }
    }

    @Test fun aNewerSamsungIsAskedBothWays() {
        val keys = AndroidSystemKeys(listOf(way(1, true), way(2, true)))
        assertEquals(0, keys.code)
        keys.capture(true)
        assertEquals(3, keys.code)
        keys.capture(false)
        assertEquals(0, keys.code)
        assertEquals(listOf("1 true", "2 true", "1 false", "2 false"), asked)
    }

    @Test fun onlyWhatWasTakenIsGivenBack() {
        val keys = AndroidSystemKeys(listOf(way(1, false), way(2, true)))
        keys.capture(true)
        assertEquals(2, keys.code)
        keys.capture(false)
        assertEquals(listOf("1 true", "2 true", "2 false"), asked)
    }

    @Test fun withoutAnyNothingIsHeldAndNothingIsGivenBack() {
        val keys = AndroidSystemKeys(listOf(way(1, false), way(2, false)))
        keys.capture(true)
        assertEquals(0, keys.code)
        asked.clear()
        keys.capture(false)
        assertEquals(emptyList<String>(), asked)
    }

    @Test fun askingAgainChangesNothing() {
        val keys = AndroidSystemKeys(listOf(way(1, true)))
        keys.capture(false)
        keys.capture(true)
        keys.capture(true)
        assertEquals(listOf("1 true"), asked)
        keys.capture(false)
        keys.capture(false)
        keys.capture(true)
        assertEquals(1, keys.code)
        assertEquals(listOf("1 true", "1 false", "1 true"), asked)
    }
}
