package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class AndroidShortcutsTest {
    private val id = "0123456789abcdef".repeat(2)

    @Test
    fun aDesktopOfTheAppIsTaken() {
        assertEquals(ShortcutDesktop(id, "업무 PC"), ShortcutDesktop.of(mapOf("id" to id, "name" to " 업무 PC ")))
        assertEquals(128, ShortcutDesktop.of(mapOf("id" to id, "name" to "가".repeat(300)))?.name?.length)
    }

    // Android refuses a whole list for one shortcut without a name.
    @Test
    fun oneWithoutANameOrAnIdIsLeftOut() {
        for (value in listOf(null, "text", emptyMap<String, String>(), mapOf("id" to id), mapOf("id" to id, "name" to "  "), mapOf("id" to id, "name" to 3), mapOf("id" to "pve-149", "name" to "VM"))) {
            assertNull(value.toString(), ShortcutDesktop.of(value))
        }
    }

    // Any app on the phone may start this one with something of its own in the intent.
    @Test
    fun whatComesBackIsAnIdOrNothing() {
        assertEquals(id, ShortcutDesktop.chosen(id))
        for (value in listOf(null, "", 7, id.uppercase(), id + "0", id.drop(1), "$id\n", "https://example.invalid")) assertNull("$value", ShortcutDesktop.chosen(value))
    }
}
