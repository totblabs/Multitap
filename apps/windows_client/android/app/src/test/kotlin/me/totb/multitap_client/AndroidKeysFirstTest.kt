package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** keys-first-v1: whose keys go to the desktop before the phone's keyboard app, and what is counted of them. */
class AndroidKeysFirstTest {
    @Test fun onlyAKeyboardThatIsThere() {
        assertTrue(AndroidKeyCount.real(7, false))
        // Pulled out with a key held: Android lifts the key for a device it no longer knows.
        assertTrue(AndroidKeyCount.real(7, null))
        // The keyboard on the screen, `adb shell input` and the navigation buttons.
        assertFalse(AndroidKeyCount.real(-1, true))
        assertFalse(AndroidKeyCount.real(-1, null))
        assertFalse(AndroidKeyCount.real(0, null))
        assertFalse(AndroidKeyCount.real(3, true))
    }

    @Test fun whatTheDesktopGotAndWhatStayed() {
        val count = AndroidKeyCount()
        repeat(3) { count.down(true) }
        count.down(false)
        assertEquals(3, count.taken)
        assertEquals(1, count.left)
    }
}
