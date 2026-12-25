package me.totb.multitap_client

import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.security.MessageDigest
import java.util.concurrent.Executors
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

// phone-save-v1: a copy of the desktop saved on this device, one file after another (SavedFiles.kt).
class SavedFilesTest {
    private val home = Files.createTempDirectory("saves").toFile()
    private val writer = Executors.newSingleThreadExecutor()
    private val posted = LinkedBlockingQueue<() -> Unit>()

    @After fun clean() { writer.shutdownNow(); home.deleteRecursively() }

    /** A folder; a file under way is called `.part` until it is whole. */
    private inner class Store(var room: Long = 1L shl 40, val refuse: (String, Long) -> Boolean = { _, _ -> false }) : SaveStore {
        override fun room() = room
        override fun folder(name: String): String { var one = name; var number = 1; while (File(home, one).exists()) one = "$name (${number++})"; return one }
        override fun create(folder: String, name: String, mtime: Long): SaveTarget {
            val into = File(home, folder).apply { mkdirs() }
            val part = File(into, "$name.part"); val out = part.outputStream(); var at = 0L
            return object : SaveTarget {
                override fun write(bytes: ByteArray) { if (refuse(name, at)) throw IOException("no"); out.write(bytes); at += bytes.size }
                override fun finish(): SavedFile { out.close(); val whole = File(into, name); check(!whole.exists()); check(part.renameTo(whole)); return SavedFile(name, whole.path) }
                override fun discard() { out.close(); part.delete() }
            }
        }
    }

    /** The desktop: answers what is asked with [content], unless [refused] has a reason for that file. */
    private inner class Desktop(val content: List<ByteArray>, val refused: Map<Int, String> = emptyMap(), val chunk: Int = 1000) : ClipboardSave.Desktop {
        lateinit var save: ClipboardSave
        val asked = ArrayList<Int>(); val cancelled = ArrayList<Int>(); val written = ArrayList<Long>(); val answers = ArrayList<String?>()
        var wrongDigest = -1; var holdAt = -1
        /** As the real one: the next piece goes out once the one before it is written. */
        var paced = false
        override fun ask(range: Int, index: Int) {
            asked += index
            refused[index]?.let { return save.failed(range, it) }
            val bytes = content[index]; var at = 0
            if (paced) return save.data(range, 0, bytes.copyOfRange(0, minOf(bytes.size, chunk)))
            while (at < bytes.size) { val end = minOf(bytes.size, at + chunk); save.data(range, at.toLong(), bytes.copyOfRange(at, end)); at = end; if (index == holdAt) return }
            whole(range, index)
        }
        private fun whole(range: Int, index: Int) = save.whole(range, if (index == wrongDigest) "0".repeat(64) else ClipboardReceive.hex(MessageDigest.getInstance("SHA-256").digest(content[index]))) { answers += it }
        override fun written(range: Int, index: Int, end: Long) {
            written += end
            if (!paced) return
            val bytes = content[index]; val at = end.toInt()
            if (at == bytes.size) whole(range, index) else save.data(range, end, bytes.copyOfRange(at, minOf(bytes.size, at + chunk)))
        }
        override fun cancel(range: Int) { cancelled += range }
    }

    private fun bytes(size: Int, seed: Int) = ByteArray(size) { ((it * 31 + seed) and 255).toByte() }
    private fun file(path: String, size: Int) = SaveEntry(path, size.toLong(), 0, false)
    private fun here() = home.walk().filter { it.isFile }.map { it.relativeTo(home).invariantSeparatorsPath }.sorted().toList()

    private fun run(entries: List<SaveEntry>, desktop: Desktop, store: Store = Store(), during: (ClipboardSave) -> Unit = {}): SaveResult {
        val results = ArrayList<SaveResult>()
        val save = ClipboardSave("offer-1", store, writer, desktop, { posted.put(it) }) { results += it }
        desktop.save = save
        save.start(entries)
        during(save)
        val until = System.nanoTime() + 10_000_000_000
        while (results.isEmpty()) { check(System.nanoTime() < until) { "the save never ended" }; posted.poll(200, TimeUnit.MILLISECONDS)?.invoke() }
        while (true) (posted.poll(50, TimeUnit.MILLISECONDS) ?: break).invoke()
        assertEquals("told once", 1, results.size)
        return results[0]
    }

    @Test fun oneFileArrivesWholeAndEveryPieceIsAnswered() {
        val content = bytes(2500, 1); val desktop = Desktop(listOf(content)).apply { paced = true }
        val result = run(listOf(file("보고서.pdf", 2500)), desktop)
        assertNull(result.failure); assertNull(result.folder)
        assertEquals(listOf("보고서.pdf"), result.saved.map { it.name })
        assertArrayEquals(content, File(home, "보고서.pdf").readBytes())
        assertEquals(listOf<String?>(null), desktop.answers)
        assertEquals(listOf(1000L, 2000L, 2500L), desktop.written)
    }

    @Test fun aFolderKeepsItsShapeAndEmptyFilesAreNotAskedFor() {
        val a = bytes(10, 2); val c = bytes(3000, 3)
        val entries = listOf(SaveEntry("일", 0, 0, true), file("일/a.txt", 10), file("일/empty.txt", 0), SaveEntry("일/안", 0, 0, true), file("일/안/c.bin", 3000))
        val desktop = Desktop(listOf(a, ByteArray(0), c))
        val result = run(entries, desktop)
        assertNull(result.failure); assertEquals("일", result.folder); assertEquals(3, result.total)
        // (The index counts files, not folders.)
        assertEquals(listOf(0, 2), desktop.asked)
        assertEquals(listOf("일/a.txt", "일/empty.txt", "일/안/c.bin"), here())
        assertArrayEquals(c, File(home, "일/안/c.bin").readBytes())
    }

    @Test fun theSameFolderTwiceIsTwoFolders() {
        val entries = listOf(SaveEntry("일", 0, 0, true), file("일/a.txt", 10), file("일/안/b.txt", 10)); val content = listOf(bytes(10, 1), bytes(10, 2))
        run(entries, Desktop(content))
        assertEquals("일 (1)", run(entries, Desktop(content)).folder)
        assertEquals(listOf("일 (1)/a.txt", "일 (1)/안/b.txt", "일/a.txt", "일/안/b.txt"), here())
    }

    @Test fun aFileTheDesktopCannotReadIsLeftOutAndTold() {
        val desktop = Desktop(listOf(bytes(5, 1), bytes(5, 2), bytes(5, 3)), refused = mapOf(1 to "clipboard_file_locked"))
        val result = run(listOf(file("a", 5), file("b", 5), file("c", 5)), desktop)
        assertEquals("clipboard_file_locked", result.failure)
        assertEquals(listOf("a", "c"), result.saved.map { it.name }); assertEquals(3, result.total)
        assertEquals(listOf("a", "c"), here())
    }

    @Test fun anythingElseEndsItAndWhatIsWholeStays() {
        for (reason in listOf("clipboard_offer_expired", "clipboard_policy_denied", "clipboard_transfer_failed", "clipboard_cancelled")) {
            home.listFiles()!!.forEach { it.deleteRecursively() }
            val desktop = Desktop(listOf(bytes(5, 1), bytes(5, 2), bytes(5, 3)), refused = mapOf(1 to reason))
            val result = run(listOf(file("a", 5), file("b", 5), file("c", 5)), desktop)
            assertEquals(reason, result.failure)
            assertEquals(listOf(0, 1), desktop.asked)
            assertEquals(listOf("a"), here())
        }
    }

    @Test fun aWrongDigestLeavesNoFile() {
        val desktop = Desktop(listOf(bytes(2000, 1))).apply { wrongDigest = 0 }
        val result = run(listOf(file("a", 2000)), desktop)
        assertEquals("clipboard_hash_mismatch", result.failure)
        assertEquals(listOf<String?>("clipboard_hash_mismatch"), desktop.answers)
        assertEquals(emptyList<String>(), here())
    }

    @Test fun aFullDeviceIsToldAsThatAndNothingHalfStays() {
        // Before anything is asked for.
        val early = Desktop(listOf(bytes(100, 1)))
        assertEquals("clipboard_disk_full", run(listOf(file("a", 100)), early, Store(room = ClipboardSave.SPARE_BYTES)).failure)
        assertTrue(early.asked.isEmpty())
        // While it is written: another app filled it.
        lateinit var store: Store
        store = Store { _, at -> (at >= 2000).also { if (it) store.room = 1000 } }
        val desktop = Desktop(listOf(bytes(9000, 1)))
        val result = run(listOf(file("a", 9000)), desktop, store)
        assertEquals("clipboard_disk_full", result.failure)
        assertEquals(emptyList<String>(), here())
        assertEquals("the desktop is not told of a byte that was not written", 2000L, desktop.written.lastOrNull() ?: 2000L)
    }

    @Test fun aFailedWriteIsAnsweredToTheDesktopAsAFailure() {
        val desktop = Desktop(listOf(bytes(3000, 1)))
        val result = run(listOf(file("a", 3000)), desktop, Store { _, _ -> true })
        assertEquals("clipboard_write_failed", result.failure)
        assertEquals(listOf<String?>("clipboard_write_failed"), desktop.answers)
        assertEquals(emptyList<String>(), here())
    }

    @Test fun stoppingInTheMiddleKeepsWhatIsWholeAndNothingElse() {
        val desktop = Desktop(listOf(bytes(5, 1), bytes(5000, 2))).apply { holdAt = 1 }
        val result = run(listOf(file("a", 5), file("b", 5000)), desktop) { save ->
            while (desktop.asked.size < 2 || desktop.written.isEmpty() || desktop.written.last() != 1000L) posted.take().invoke()
            save.end("clipboard_cancelled")
        }
        assertEquals("clipboard_cancelled", result.failure)
        assertEquals("the range that was running is given back", 1, desktop.cancelled.size)
        assertEquals(listOf("a"), result.saved.map { it.name })
        assertEquals(listOf("a"), here())
        // What still arrives for it is nothing.
        desktop.save.data(desktop.cancelled[0], 1000, bytes(1000, 2)); desktop.save.failed(desktop.cancelled[0], "clipboard_transfer_failed")
        var late: String? = "none"; desktop.save.whole(desktop.cancelled[0], "", { late = it })
        assertEquals("clipboard_cancelled", late)
        assertEquals(listOf("a"), here())
    }

    @Test fun aListThatIsNotOneIsRefused() {
        for (path in listOf("", "../a", "a/../b", "a//b", "a\\b", "/a", "a\u0000b", "a/")) {
            val desktop = Desktop(listOf(bytes(5, 1)))
            assertEquals(path, "clipboard_transfer_failed", run(listOf(file(path, 5)), desktop).failure)
            assertTrue(desktop.asked.isEmpty())
        }
        assertEquals("clipboard_empty", run(listOf(SaveEntry("only a folder", 0, 0, true)), Desktop(emptyList())).failure)
        assertFalse(home.listFiles()!!.any())
    }
}
