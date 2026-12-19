package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class AndroidPreferencePolicyTest {
    // own-sign-in-v1 (lib/data/own_sign_in.dart): three entries of a hash and a time.
    private val entry = "a".repeat(24) + ":1798000000000"

    @Test
    fun theOwnSignInsFitAndComeBack() {
        val value = List(3) { entry }.joinToString(",")
        assertTrue(AndroidPreferencePolicy.allowsValue("signin.own", value))
        assertEquals(mapOf("signin.own" to value), AndroidPreferencePolicy.read(mapOf("pref:signin.own" to value)))
        assertFalse(AndroidPreferencePolicy.allowsValue("signin.own", List(4) { entry }.joinToString(",")))
        assertFalse(AndroidPreferencePolicy.allowsValue("signin.other", entry))
    }
}
