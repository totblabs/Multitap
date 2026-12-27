package me.totb.multitap_client

import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files

// What stays of an APK download in the app's cache (AndroidUpdatePolicy.empty and sweep).
class AndroidUpdateFilesTest {
    private val cache = Files.createTempDirectory("update-cache").toFile()
    private val updates = File(cache, "updates")

    @After fun clean() { cache.deleteRecursively() }

    private fun file(folder: String, name: String) = File(updates, "$folder/$name").apply { parentFile!!.mkdirs(); writeText(name) }
    private fun names(folder: String) = File(updates, folder).list()!!.sorted()

    @Test fun onlyTheUnfinishedFileThatGoesOnStays() {
        val mine = file("mine", "aaaa.part").parentFile!!
        file("mine", "bbbb.part")
        file("mine", "Multitap-1.0.1-android-arm64-v8a.apk")
        AndroidUpdatePolicy.empty(mine, "aaaa.part")
        assertEquals(listOf("aaaa.part"), names("mine"))
        // A new release goes on with nothing of the last one.
        AndroidUpdatePolicy.empty(mine, "cccc.part")
        assertEquals(emptyList<String>(), names("mine"))
        file("mine", "aaaa.part")
        AndroidUpdatePolicy.empty(mine, null)
        assertEquals(emptyList<String>(), names("mine"))
    }

    @Test fun aFolderThatAnEndedAppLeftGoesAndOneInUseStays() {
        file("ended", "aaaa.part")
        file("mine", "aaaa.part")
        file("other", "bbbb.part")
        AndroidUpdatePolicy.sweep(updates) { it == "mine" || it == "other" }
        assertEquals(listOf("mine", "other"), updates.list()!!.sorted())
        assertEquals(listOf("aaaa.part"), names("mine"))
        assertTrue(File(updates, "other/bbbb.part").isFile)
    }

    @Test fun beforeTheFirstUpdateThereIsNothingToSweep() {
        AndroidUpdatePolicy.sweep(updates) { false }
        assertFalse(updates.exists())
    }
}
