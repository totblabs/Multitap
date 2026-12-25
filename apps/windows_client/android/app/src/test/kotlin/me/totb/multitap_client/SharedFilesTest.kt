package me.totb.multitap_client

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.IOException
import java.io.InputStream
import java.security.MessageDigest
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

class SharedFilesTest {
    private fun names(vararg raw: String?, extensions: List<String?> = emptyList()) = SharedNames.windows(raw.toList(), extensions, "IMG_20261226_050000")
    private fun sha(bytes: ByteArray) = ClipboardReceive.hex(MessageDigest.getInstance("SHA-256").digest(bytes))
    private fun failsWith(code: String, block: () -> Unit) {
        try { block() } catch (failure: SharedFailure) { assertEquals(code, failure.code); return }
        fail("no failure, expected $code")
    }
    private val never: (SharedFile, SharedStop) -> SharedFile = { _, _ -> throw AssertionError("measured although the size is known") }

    @Test fun ordinaryNamesStayAsTheyAre() {
        assertEquals(listOf("20261226_051233.jpg", "회의록 최종.pdf", ".nomedia".trim('.'), "a.tar.gz"), names("20261226_051233.jpg", "회의록 최종.pdf", ".nomedia", "a.tar.gz"))
    }

    @Test fun whatWindowsRefusesIsReplaced() {
        assertEquals(listOf("Screenshot 12_30_05.png"), names("Screenshot 12:30:05.png"))
        assertEquals(listOf("_CON.txt", "_nul", "_Com1.jpg"), names("CON.txt", "nul", "Com1.jpg"))
        assertEquals(listOf("a_b_c", "tail"), names("a\u0001b/c", " tail. . "))
        assertEquals(listOf("x_y.png"), names("x\uD83Dy.png"))      // half an emoji
        assertEquals(listOf("x\uD83D\uDE00y.png"), names("x\uD83D\uDE00y.png"))
    }

    @Test fun aMissingNameOrExtensionIsFilledIn() {
        assertEquals(listOf("IMG_20261226_050000.jpg", "IMG_20261226_050000 (2).jpg", "IMG_20261226_050000"), names(null, "", "...", extensions = listOf("jpg", "jpg", null)))
        assertEquals(listOf("1000012345.jpg", "report.pdf", "v1.2 notes.txt"), names("1000012345", "report.pdf", "v1.2 notes", extensions = listOf("jpg", "txt", "txt")))
        assertEquals(listOf("odd"), names("odd", extensions = listOf("../x")))
    }

    @Test fun namesThatWindowsHoldsForOneAreToldApart() {
        assertEquals(listOf("a.jpg", "A (2).JPG", "a (2) (2).jpg", "a (3).jpg"), names("a.jpg", "A.JPG", "a (2).jpg", "a.jpg"))
        val many = names(*Array(300) { "사진.jpg" })
        assertEquals(300, many.map { it.uppercase() }.toSet().size)
    }

    @Test fun aLongNameKeepsItsExtensionAndIsSafe() {
        val long = names("가".repeat(300) + ".jpeg", "\uD83D\uDE00".repeat(150) + ".png", "x".repeat(400))
        assertTrue(long[0].endsWith(".jpeg") && long[1].endsWith(".png"))
        for (name in long) { assertTrue(name, driveSafeName(name)); assertTrue(name.length <= 210) }
        val hostile = names("a".repeat(195) + " .................", "\u202Egpj.exe", "aux.", "COM¹.txt", "\u0000", "..", "-", "%2e%2e%2f")
        for (name in hostile) assertTrue(name, driveSafeName(name))
    }

    @Test fun aFileIsReadFromAnyOffsetAndHashedAsHandedOut() {
        val bytes = ByteArray(200_001) { (it * 31).toByte() }
        val files = SharedFiles(listOf(SharedFile("a.bin", bytes.size.toLong(), 0) { ByteArrayInputStream(bytes) }), never)
        failsWith("clipboard_transfer_failed") { files.open(0, 0) } // the list comes first
        files.measured(SharedStop())
        for (offset in listOf(0L, 1L, 65_536L, 200_000L, 200_001L)) files.open(0, offset).use { reader ->
            var got = ByteArray(0)
            while (true) { val part = reader.next(46_080); if (part.isEmpty()) break; got += part }
            val rest = bytes.copyOfRange(offset.toInt(), bytes.size)
            assertArrayEquals(rest, got); assertEquals(sha(rest), reader.digest())
        }
        failsWith("clipboard_transfer_failed") { files.open(0, 200_002) }
        failsWith("clipboard_transfer_failed") { files.open(0, -1) }
        failsWith("clipboard_transfer_failed") { files.open(1, 0) }
        files.open(0, 0).use { reader -> reader.next(10); failsWith("clipboard_transfer_failed") { reader.digest() } }
    }

    @Test fun aStreamThatGivesLittleAtATimeOrSkipsNothingIsReadWhole() {
        val bytes = ByteArray(5_000) { it.toByte() }
        class Slow : InputStream() {
            private val inner = ByteArrayInputStream(bytes)
            override fun read() = inner.read()
            override fun read(target: ByteArray, at: Int, count: Int) = inner.read(target, at, minOf(count, 7))
            override fun skip(count: Long) = 0L
        }
        val files = SharedFiles(listOf(SharedFile("slow", 5_000, 0) { Slow() }), never)
        files.measured(SharedStop())
        files.open(0, 1_000).use { assertArrayEquals(bytes.copyOfRange(1_000, 5_000), it.next(9_999)); it.digest() }
    }

    @Test fun aChangedOrUnreadableFileSaysSo() {
        fun of(size: Long, open: () -> InputStream) = SharedFiles(listOf(SharedFile("f", size, 0) { open() }), never).also { it.measured(SharedStop()) }
        failsWith("clipboard_selected_file_changed") { of(10) { ByteArrayInputStream(ByteArray(4)) }.open(0, 0).next(10) }
        failsWith("clipboard_selected_file_changed") { of(10) { ByteArrayInputStream(ByteArray(4)) }.open(0, 8) }
        of(4) { ByteArrayInputStream(ByteArray(10)) }.open(0, 0).use { it.next(4); failsWith("clipboard_selected_file_changed") { it.digest() } }
        failsWith("clipboard_file_unavailable") { of(4) { throw SecurityException("no longer shared") }.open(0, 0) }
        var closed = false
        val broken = object : InputStream() { override fun read() = throw IOException("card gone"); override fun close() { closed = true } }
        failsWith("clipboard_file_unavailable") { of(4) { broken }.open(0, 0).next(4) }
        failsWith("clipboard_file_unavailable") { of(4) { broken }.open(0, 2) }
        assertTrue("a reader that failed to begin leaves its file open", closed)
    }

    @Test fun onlyAFileWithoutASizeIsMeasuredAndOnce() {
        var spooled = 0
        val files = SharedFiles(listOf(SharedFile("known", 3, 1) { ByteArrayInputStream(ByteArray(3)) }, SharedFile("unknown", null, 2) { ByteArrayInputStream(ByteArray(7)) })) { file, _ ->
            spooled++; SharedFile(file.name, 7, file.mtime) { ByteArrayInputStream(ByteArray(7)) }
        }
        assertEquals(listOf(3L, 7L), files.measured(SharedStop()).map { it.size })
        assertEquals(listOf("known", "unknown"), files.measured(SharedStop()).map { it.name })
        assertEquals(1, spooled)
        val stopped = SharedFiles(files.files) { _, _ -> throw AssertionError() }
        failsWith("clipboard_cancelled") { stopped.measured(SharedStop().apply { stop() }) }
        assertFalse(spooled > 1)
    }

    @Test fun whatWasMeasuredIsNotReadAgainWhenALaterFileFails() {
        val read = ArrayList<String>(); var broken = true
        val files = SharedFiles(listOf("a", "b", "c").map { SharedFile(it, null, 0) { ByteArrayInputStream(ByteArray(5)) } }) { file, _ ->
            read += file.name
            if (file.name == "b" && broken) throw SharedFailure("clipboard_file_unavailable")
            SharedFile(file.name, 5, 0, file.open)
        }
        failsWith("clipboard_file_unavailable") { files.measured(SharedStop()) }
        assertEquals(1, files.counted)
        broken = false
        assertEquals(listOf(5L, 5L, 5L), files.measured(SharedStop()).map { it.size })
        assertEquals(listOf("a", "b", "b", "c"), read)
        assertEquals(3, files.counted)
    }

    @Test fun aStopReachesTheWaitWheneverItComes() {
        var ended = 0
        SharedStop().apply { ends { ended++ }; assertFalse(check()); stop(); stop(); assertTrue(check()) }
        assertEquals(1, ended)
        SharedStop().apply { stop(); ends { ended++ } } // stopped before the wait began
        assertEquals(2, ended)
    }

    /** The main thread's part of a lane: answers wait here until they are taken. */
    private class Desk {
        val posted = LinkedBlockingQueue<() -> Unit>()
        val answers = ArrayList<Pair<Any?, String?>>()
        val lane = SharedLane { posted.add(it) }
        fun reply(value: Any?, failure: String?) { answers += value to failure }
        fun run(within: Long = 3000): Boolean = posted.poll(within, TimeUnit.MILLISECONDS)?.let { it(); true } ?: false
    }

    @Test fun anAppThatDoesNotAnswerHoldsUpNothingElse() {
        val cloud = CountDownLatch(1); val opened = CountDownLatch(1); val closed = CountDownLatch(1); var signalled = false
        val stuck = SharedFiles(listOf(SharedFile("cloud.mp4", 9, 0) { stop ->
            stop.ends { signalled = true }
            opened.countDown(); cloud.await()
            object : ByteArrayInputStream(ByteArray(9)) { override fun close() { closed.countDown() } }
        }), never).also { it.measured(SharedStop()) }
        val first = Desk()
        first.lane.ask(first::reply) { first.lane.open(stuck.open(0, 0, first.lane.stop)) }
        assertTrue(opened.await(3, TimeUnit.SECONDS))
        // The session ends, or the person gives up: what was asked is answered now, not when the other app answers.
        first.lane.end()
        assertEquals(listOf<Pair<Any?, String?>>(null to "clipboard_cancelled"), first.answers)
        assertTrue("the other app was not told", signalled)
        first.lane.end()
        first.lane.ask(first::reply) { 1 }
        assertEquals("clipboard_transfer_failed", first.answers.last().second)
        // Meanwhile another file is read.
        val second = Desk(); val bytes = ByteArray(300) { it.toByte() }
        val files = SharedFiles(listOf(SharedFile("a", 300, 0) { ByteArrayInputStream(bytes) }), never).also { it.measured(SharedStop()) }
        second.lane.ask(second::reply) { second.lane.open(files.open(0, 0, second.lane.stop)) }
        assertTrue(second.run()); assertEquals(300L to null, second.answers.last())
        second.lane.ask(second::reply) { second.lane.file().next(300) }
        assertTrue(second.run()); assertArrayEquals(bytes, second.answers.last().first as ByteArray)
        second.lane.ask(second::reply) { second.lane.file().digest() }
        assertTrue(second.run()); assertEquals(sha(bytes), second.answers.last().first)
        second.lane.end()
        // The other app answers after all: its file is closed and nobody hears of it.
        cloud.countDown()
        assertTrue("the late file stayed open", closed.await(3, TimeUnit.SECONDS))
        first.run(200)
        assertEquals(2, first.answers.size)
    }

    @Test fun aFailedReadClosesTheFileAndSaysWhy() {
        val desk = Desk(); val closed = CountDownLatch(1)
        val files = SharedFiles(listOf(SharedFile("short", 10, 0) { object : ByteArrayInputStream(ByteArray(4)) { override fun close() { closed.countDown() } } }), never).also { it.measured(SharedStop()) }
        desk.lane.ask(desk::reply) { desk.lane.open(files.open(0, 0, desk.lane.stop)) }
        desk.lane.ask(desk::reply) { desk.lane.file().next(10) }
        desk.lane.ask(desk::reply) { desk.lane.file().next(1) }
        repeat(3) { assertTrue(desk.run()) }
        assertEquals(listOf(null, "clipboard_selected_file_changed", "clipboard_transfer_failed"), desk.answers.map { it.second })
        assertTrue(closed.await(3, TimeUnit.SECONDS))
        desk.lane.end()
    }
}
