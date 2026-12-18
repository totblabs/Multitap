package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

// AndroidUpdateConfirmGate without a device: a String stands for Android's
// install confirmation intent, an Int for its PackageInstaller session.
class AndroidUpdateConfirmGateTest {
    @Test fun aConfirmationWhileInFrontOpensAtOnce() {
        val gate = AndroidUpdateConfirmGate<String>()
        assertNull(gate.resumed())
        assertTrue(gate.arrived(7, "confirm"))
        // Nothing was kept for a later resume.
        gate.paused()
        assertNull(gate.resumed())
    }

    @Test fun oneThatArrivesWhileAwayOpensAtTheNextResumeOnce() {
        val gate = AndroidUpdateConfirmGate<String>()
        gate.resumed()
        gate.paused()
        assertFalse(gate.arrived(7, "confirm"))
        assertEquals(7 to "confirm", gate.resumed())
        // Back from Android's confirmation: it does not open again.
        gate.paused()
        assertNull(gate.resumed())
    }

    @Test fun beforeItsFirstResumeTheActivityIsNotInFront() {
        val gate = AndroidUpdateConfirmGate<String>()
        assertFalse(gate.arrived(7, "confirm"))
        assertEquals(7 to "confirm", gate.resumed())
    }

    @Test fun aNewerConfirmationReplacesAKeptOne() {
        val gate = AndroidUpdateConfirmGate<String>()
        assertFalse(gate.arrived(7, "old"))
        assertFalse(gate.arrived(8, "new"))
        assertEquals(8 to "new", gate.resumed())
        assertNull(gate.resumed())
    }

    @Test fun aClearedGateOpensNothingLater() {
        val gate = AndroidUpdateConfirmGate<String>()
        assertFalse(gate.arrived(7, "confirm"))
        gate.clear()
        assertNull(gate.resumed())
        // Still in front after a clear: the next one opens at once.
        assertTrue(gate.arrived(9, "confirm"))
    }
}
