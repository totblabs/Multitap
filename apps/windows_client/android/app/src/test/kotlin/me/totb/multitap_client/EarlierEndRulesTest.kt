package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** android-ends-v1 (AndroidEarlierEnds.kt): which ends are told, and what is kept of them. */
class EarlierEndRulesTest {
    @Test fun ordinaryEndsAreNotTold() {
        // Android clears the app away in the background, the user swipes it away, an update replaces it.
        for (reason in listOf(0, 1, 2, 3, 8, 9, 10, 11, 12, 13, 14, 15, 16)) assertNull("reason $reason", EarlierEndRules.kind(reason, false))
        // With a desktop open each of them ended a session.
        for (reason in listOf(0, 1, 2, 3, 8, 9, 10, 11, 12, 13, 14, 15, 16)) assertEquals(EarlierEndRules.ENDED, EarlierEndRules.kind(reason, true))
        for (streaming in listOf(false, true)) {
            for (reason in listOf(4, 5, 7)) assertEquals(EarlierEndRules.CRASHED, EarlierEndRules.kind(reason, streaming))
            assertEquals(EarlierEndRules.HUNG, EarlierEndRules.kind(6, streaming))
        }
    }

    @Test fun summaryComesBack() {
        for (streaming in listOf(false, true)) {
            val kept = EarlierEndRules.summary(1001051, streaming)
            assertTrue(kept.size <= 128) // what Android accepts
            assertEquals(1001051, EarlierEndRules.version(kept))
            assertEquals(streaming, EarlierEndRules.streaming(kept))
        }
        for (other in listOf(null, ByteArray(0), ByteArray(4), ByteArray(6) { 1 })) {
            assertNull(EarlierEndRules.version(other)); assertFalse(EarlierEndRules.streaming(other))
        }
        assertNull(EarlierEndRules.version(EarlierEndRules.summary(0, true)))
    }

    @Test fun versionReadsAsTheAppLogs() {
        assertEquals(1001050, EarlierEndRules.versionNumber("1.1.50"))
        assertEquals(1001050, EarlierEndRules.versionNumber("1.1.50+329"))
        for (other in listOf(null, "", "1.1", "1.1.x", "1.1.1000", "1.-1.2")) assertEquals(0, EarlierEndRules.versionNumber(other))
    }

    @Test fun errorIsNamedByItsCauseAndItsFirstOwnPlace() {
        val inner = IllegalStateException("a text that must not leave the phone")
        inner.stackTrace = arrayOf(
            StackTraceElement("android.media.MediaCodec", "dequeue", "MediaCodec.java", 3000),
            StackTraceElement("me.totb.multitap_client.AndroidMedia${'$'}drain${'$'}1", "run", "r8-map-id-1", 412),
            StackTraceElement("me.totb.multitap_client.AndroidMedia", "run", "AndroidMedia.kt", 90))
        val place = EarlierEndRules.place(RuntimeException("outer", inner), "me.totb.multitap_client.")
        assertEquals(EarlierEndRules.Place(EarlierEndRules.hash("java.lang.IllegalStateException"), EarlierEndRules.hash("me.totb.multitap_client.AndroidMedia"), 412), place)
        // FNV-1a's published value, so a name can be found again outside the app.
        assertEquals(0xe40c292cL, EarlierEndRules.hash("a"))
        val foreign = OutOfMemoryError().also { it.stackTrace = arrayOf(StackTraceElement("java.util.HashMap", "resize", "HashMap.java", 700)) }
        assertEquals(EarlierEndRules.Place(EarlierEndRules.hash("java.lang.OutOfMemoryError"), 0, 0), EarlierEndRules.place(foreign, "me.totb.multitap_client."))
        // A cause that points back at itself ends.
        val loop = RuntimeException("one"); val other = RuntimeException("two", loop); loop.initCause(other)
        assertEquals(EarlierEndRules.hash("java.lang.RuntimeException"), EarlierEndRules.place(loop, "x").type)
    }
}
