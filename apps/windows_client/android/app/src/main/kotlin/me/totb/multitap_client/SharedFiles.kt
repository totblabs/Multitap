package me.totb.multitap_client

import java.io.Closeable
import java.io.InputStream
import java.security.MessageDigest
import java.util.Locale
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicReferenceArray

// phone-share-v1: pictures and files another app hands over with Android's "Share" go to the desktop as files dropped on its
// picture (file-drop-v1, docs/remote-session-protocol.md): the desktop asks for their list and then for each file from an offset. This
// file is the part without Android: names a Windows folder takes, and reading a shared file. AndroidShare.kt holds what was shared.

/** A failure with the wire's own reason (pullReasons in server/src/clipboard.mjs). */
internal class SharedFailure(val code: String) : Exception(code)

/**
 * One shared file. [size] is what its app says, null when it says nothing (it is measured before the list is made, see
 * [SharedFiles.measured]). [open] gives its content from the first byte; it may block (a picture that is still in the cloud).
 */
internal class SharedFile(val name: String, val size: Long?, val mtime: Long, val open: (SharedStop) -> InputStream)

/** Whether what is being read is still wanted. [stop] may come from another thread, also before the wait it ends has begun. */
internal class SharedStop {
    @Volatile var stopped = false
        private set
    /** When the reading last got further (System.nanoTime). */
    @Volatile var movedAt = System.nanoTime()
        private set
    private var ending: (() -> Unit)? = null

    /** Asked at every step of the reading. */
    fun check(): Boolean { movedAt = System.nanoTime(); return stopped }

    /** What ends the wait that begins now (Android's CancellationSignal). */
    fun ends(action: () -> Unit) { if (synchronized(this) { ending = action; stopped }) action() }

    fun stop() {
        val action = synchronized(this) { if (stopped) return; stopped = true; ending }
        try { action?.invoke() } catch (_: Exception) {}
    }
}

/**
 * One list being made, or one file being read, on a thread of its own. An app that does not answer (a picture in the cloud, no network)
 * holds this thread and nothing else: [end] answers what is still asked at once, and the next one begins on another. Everything but the
 * work itself is called on one thread; [post] brings the answers back to it.
 */
internal class SharedLane(private val post: (() -> Unit) -> Unit) {
    val stop = SharedStop()
    private val worker = Executors.newSingleThreadExecutor { Thread(it, "multitap-shared-files").apply { isDaemon = true } }
    private class Ask(val reply: (Any?, String?) -> Unit)
    private val asked = LinkedHashSet<Ask>() // not answered yet
    private var reader: SharedReader? = null // the worker's

    /** [reply] hears the value of [work], or the reason it failed with (after which the file is closed); once. */
    fun ask(reply: (Any?, String?) -> Unit, work: () -> Any?) {
        if (stop.stopped) return reply(null, "clipboard_transfer_failed")
        val ask = Ask(reply)
        asked.add(ask)
        worker.execute {
            var value: Any? = null; var failure: String? = null
            try { value = work() } catch (error: Exception) { close(); failure = (error as? SharedFailure)?.code ?: "clipboard_transfer_failed" }
            post { if (asked.remove(ask)) reply(value, failure) }
        }
    }

    // In [ask]'s work: the file of this lane.
    fun open(opened: SharedReader): Long { close(); reader = opened; return opened.size }
    fun file(): SharedReader = reader ?: throw SharedFailure("clipboard_transfer_failed")
    fun close() { reader?.close(); reader = null }

    /** Nothing more is wanted of it; what is asked and not answered yet fails with [code]. */
    fun end(code: String = "clipboard_cancelled") {
        if (stop.stopped) return
        stop.stop()
        worker.execute { close() }
        worker.shutdown()
        val open = asked.toList(); asked.clear()
        for (ask in open) ask.reply(null, code)
    }
}

internal object SharedNames {
    private const val MAX = 200
    private val forbidden = Regex("[\\x00-\\x1f\\x7f<>:\"/\\\\|?*]")

    /**
     * The names these files get on the desktop, in order. A phone's name can hold what Windows refuses ("Screenshot 12:30.png"), be
     * missing, or be there twice (two folders of one gallery); the content always arrives, under the nearest name Windows takes.
     * [extensions] are what the files' types suggest, used only for a name without one; [fallback] is the name of a file without any.
     */
    fun windows(names: List<String?>, extensions: List<String?>, fallback: String): List<String> {
        val taken = HashSet<String>()
        return names.mapIndexed { index, name -> unique(one(name, extensions.getOrNull(index), fallback), taken) }
    }

    private fun one(raw: String?, extension: String?, fallback: String): String {
        var name = wellFormed(raw.orEmpty()).replace(forbidden, "_").trim(' ', '.')
        if (name.isEmpty()) name = fallback
        val suffix = extension?.takeIf { Regex("[A-Za-z0-9]{1,10}").matches(it) }
        if (suffix != null && !Regex(".+\\.[A-Za-z0-9]{1,10}$").matches(name)) name = "$name.$suffix"
        name = shortened(name, MAX)
        return if (driveSafeName(name)) name else shortened("_$name", MAX).takeIf { driveSafeName(it) } ?: fallback
    }

    /** At most [max] UTF-16 units, the extension kept, never half a character. */
    private fun shortened(name: String, max: Int): String {
        if (name.length <= max) return name
        val dot = name.lastIndexOf('.')
        val tail = if (dot > 0 && name.length - dot <= 20) name.substring(dot) else ""
        var end = max - tail.length
        if (name[end - 1].isHighSurrogate()) end--
        return name.substring(0, end).trimEnd(' ', '.') + tail
    }

    private fun wellFormed(text: String): String {
        val out = StringBuilder(text.length)
        var i = 0
        while (i < text.length) {
            val unit = text[i]
            if (unit.isHighSurrogate() && i + 1 < text.length && text[i + 1].isLowSurrogate()) { out.append(unit).append(text[++i]) }
            else out.append(if (unit.isSurrogate()) '_' else unit)
            i++
        }
        return out.toString()
    }

    private fun unique(name: String, taken: HashSet<String>): String {
        // Windows compares names without case; a name is taken in both of its foldings, so that no pair passes here and not there.
        fun free(candidate: String): Boolean {
            val keys = listOf(candidate.uppercase(Locale.ROOT), candidate.lowercase(Locale.ROOT))
            if (keys.any { it in taken }) return false
            taken.addAll(keys)
            return true
        }
        if (free(name)) return name
        val dot = name.lastIndexOf('.').takeIf { it > 0 && name.length - it <= 20 } ?: name.length
        var number = 2
        while (true) {
            val candidate = "${name.substring(0, dot)} (${number++})${name.substring(dot)}"
            if (free(candidate)) return candidate
        }
    }
}

/**
 * What one drop on the desktop's picture holds (AndroidClipboard: keepDrop to releaseDrop). The files are read as they are asked
 * for and never copied first; a file whose app does not say its size is read into [spool] once, because the list needs it.
 */
internal class SharedFiles(val files: List<SharedFile>, private val spool: (SharedFile, SharedStop) -> SharedFile) {
    @Volatile private var ready: List<SharedFile>? = null
    // What was measured stays so when a later file fails or the list is no longer wanted: the next try goes on from there.
    private val known = AtomicReferenceArray<SharedFile>(files.size)

    /** How many files the list has so far. */
    @Volatile var counted = 0
        private set

    /** The files with their sizes; [stop] ends it with clipboard_cancelled. */
    fun measured(stop: SharedStop): List<SharedFile> {
        ready?.let { return it }
        val result = files.mapIndexed { index, file ->
            if (stop.check()) throw SharedFailure("clipboard_cancelled")
            counted = index
            if (file.size != null && file.size >= 0) file else known.get(index) ?: spool(file, stop).also { known.set(index, it) }
        }
        counted = result.size
        ready = result
        return result
    }

    /** File [index] from [offset]; only after [measured]. */
    fun open(index: Int, offset: Long, stop: SharedStop = SharedStop()): SharedReader {
        val file = ready?.getOrNull(index) ?: throw SharedFailure("clipboard_transfer_failed")
        val size = file.size!!
        if (offset < 0 || offset > size) throw SharedFailure("clipboard_transfer_failed")
        return SharedReader(file, size, offset, stop)
    }
}

/** One file from an offset to its end, hashed as it is handed out (the digest covers exactly the bytes handed out). */
internal class SharedReader(file: SharedFile, val size: Long, offset: Long, stop: SharedStop) : Closeable {
    private val hash = MessageDigest.getInstance("SHA-256")
    private var position = offset
    private val stream: InputStream = try { file.open(stop) } catch (_: Exception) { throw SharedFailure("clipboard_file_unavailable") }

    init {
        try { skip(offset) } catch (failure: SharedFailure) { close(); throw failure }
    }

    private fun skip(count: Long) {
        var left = count
        while (left > 0) {
            val moved = guarded { stream.skip(left) }
            if (moved > 0) { left -= moved; continue }
            // A stream may skip nothing without being at its end: one byte read tells.
            if (guarded { stream.read() } < 0) throw SharedFailure("clipboard_selected_file_changed")
            left--
        }
    }

    /** Exactly [length] bytes, or fewer at the end of the file (none there). A file that became shorter is a changed one. */
    fun next(length: Int): ByteArray {
        val want = minOf(length.toLong(), size - position).toInt()
        val bytes = ByteArray(want)
        var at = 0
        while (at < want) {
            val read = guarded { stream.read(bytes, at, want - at) }
            if (read < 0) throw SharedFailure("clipboard_selected_file_changed")
            at += read
        }
        hash.update(bytes)
        position += want
        return bytes
    }

    /** Only at the end; a file that goes on beyond the size of the list has changed too. */
    fun digest(): String {
        if (position != size) throw SharedFailure("clipboard_transfer_failed")
        if (guarded { stream.read() } >= 0) throw SharedFailure("clipboard_selected_file_changed")
        return ClipboardReceive.hex(hash.digest())
    }

    private inline fun <R> guarded(block: () -> R): R =
        try { block() } catch (failure: SharedFailure) { throw failure } catch (_: Exception) { throw SharedFailure("clipboard_file_unavailable") }

    override fun close() { try { stream.close() } catch (_: Exception) {} }
}
