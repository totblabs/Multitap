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

class SharedFilesTest {
    private fun names(vararg raw: String?, extensions: List<String?> = emptyList()) = SharedNames.windows(raw.toList(), extensions, "IMG_20261226_050000")
    private fun sha(bytes: ByteArray) = ClipboardReceive.hex(MessageDigest.getInstance("SHA-256").digest(bytes))
    private fun failsWith(code: String, block: () -> Unit) {
        try { block() } catch (failure: SharedFailure) { assertEquals(code, failure.code); return }
        fail("no failure, expected $code")
    }
    private val never: (SharedFile, () -> Boolean) -> SharedFile = { _, _ -> throw AssertionError("measured although the size is known") }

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
        files.measured { false }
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
        files.measured { false }
        files.open(0, 1_000).use { assertArrayEquals(bytes.copyOfRange(1_000, 5_000), it.next(9_999)); it.digest() }
    }

    @Test fun aChangedOrUnreadableFileSaysSo() {
        fun of(size: Long, open: () -> InputStream) = SharedFiles(listOf(SharedFile("f", size, 0, open)), never).also { it.measured { false } }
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
        assertEquals(listOf(3L, 7L), files.measured { false }.map { it.size })
        assertEquals(listOf("known", "unknown"), files.measured { false }.map { it.name })
        assertEquals(1, spooled)
        val stopped = SharedFiles(files.files) { _, _ -> throw AssertionError() }
        failsWith("clipboard_cancelled") { stopped.measured { true } }
        assertFalse(spooled > 1)
    }
}
