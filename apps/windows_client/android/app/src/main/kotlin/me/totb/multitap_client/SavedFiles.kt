package me.totb.multitap_client

import java.security.MessageDigest
import java.util.concurrent.ExecutorService

// phone-save-v1: files copied on the desktop, saved on this device when the person asks for them. The desktop hands them over as it does for
// a paste (its offer, docs/remote-session-protocol.md): one file after another is asked for and written as it arrives. This file is the
// part without Android; AndroidSaves.kt is where the files go.

/** One entry of the copy: a folder, or a file with its size. [path] is relative, with `/` between folders. */
internal class SaveEntry(val path: String, val size: Long, val mtime: Long, val folder: Boolean)

/** A file that is on this device now; [place] is how it is opened (Android's address of it). */
internal class SavedFile(val name: String, val place: Any?)

/** Where files are saved. Called on the thread that writes, and may throw [SharedFailure] or anything of the system. */
internal interface SaveStore {
    /** Bytes that can still be written. */
    fun room(): Long

    /** [name], or the nearest name (`보고서 (1)`) that no earlier save has given to a folder: two copies are never mixed up. */
    fun folder(name: String): String

    /** A new file; an earlier one of the same name stays and this one gets the nearest name. [folder] is `""` or `a/b`. */
    fun create(folder: String, name: String, mtime: Long): SaveTarget
}

/** A file that is being written; nobody else sees it before [finish]. */
internal interface SaveTarget {
    fun write(bytes: ByteArray)
    fun finish(): SavedFile
    fun discard()
}

/** How a save ended: [saved] of [total] files are there. [failure] says why the rest is not, null when nothing is missing. */
internal class SaveResult(val offerId: String, val saved: List<SavedFile>, val total: Int, val folder: String?, val failure: String?)

/**
 * One save. Everything but the writing is called on one thread, and [post] brings the answers back to it. What a file of it cannot have
 * (it is locked on the desktop, it is gone) leaves that file out; anything else ends the save. A file is there whole or not at all.
 */
internal class ClipboardSave(
    val offerId: String,
    private val store: SaveStore,
    private val writer: ExecutorService,
    private val desktop: Desktop,
    private val post: (() -> Unit) -> Unit,
    private val ended: (SaveResult) -> Unit,
) {
    /** What the desktop is asked and told (the `pull` events of lib/data/native_clipboard.dart). */
    interface Desktop {
        /** File [index] of the copy (folders are not counted) from its first byte, as [range]. */
        fun ask(range: Int, index: Int)
        /** Everything up to [end] is written. */
        fun written(range: Int, index: Int, end: Long)
        /** [range] is not wanted any more. */
        fun cancel(range: Int)
    }

    private class Range(val id: Int, val index: Int, val entry: SaveEntry) {
        var target: SaveTarget? = null // the writer's
        val hash: MessageDigest = MessageDigest.getInstance("SHA-256") // the writer's
        var broken: String? = null // the writer's: what went wrong first
        var over = false
    }

    private var files = emptyList<SaveEntry>()
    private val saved = ArrayList<SavedFile>()
    private val folders = HashMap<String, String>() // the writer's: the copy's own top folders and what they are called here
    private var next = 0
    private var range: Range? = null
    private var left: String? = null // why the first file that is missing is missing
    var over = false
        private set

    /** The list of the copy. */
    fun start(entries: List<SaveEntry>) {
        if (over || files.isNotEmpty()) return
        if (entries.isEmpty() || entries.any { entry -> entry.size < 0 || entry.path.split('/').let { it.size > 64 || !it.all(::usable) } }) return end("clipboard_transfer_failed")
        files = entries.filter { !it.folder }
        if (files.isEmpty()) return end("clipboard_empty")
        val bytes = files.sumOf { it.size }
        work({ store.room() }) { room, failure -> if (failure == null && bytes > (room as Long) - SPARE_BYTES) end("clipboard_disk_full") else ask() }
    }

    private fun usable(name: String) = name.isNotEmpty() && name != "." && name != ".." && name.length <= 255 && name.none { it < ' ' || it == '\\' }

    private fun ask() {
        if (over) return
        if (next == files.size) return end(left)
        val one = Range(++ranges, next, files[next]); next++
        range = one
        if (one.entry.size > 0) return desktop.ask(one.id, one.index)
        // Nothing to ask for: an empty file.
        work({ target(one).finish() }) { file, failure -> done(one, file, failure) }
    }

    /** The next bytes of [id], in order. */
    fun data(id: Int, offset: Long, bytes: ByteArray) {
        val one = range?.takeIf { it.id == id && !it.over } ?: return
        work({ writing(one) { target(one).write(bytes); one.hash.update(bytes) } }) { _, failure ->
            if (range !== one || one.over) return@work
            if (failure == null) desktop.written(id, one.index, offset + bytes.size)
            else { one.over = true; desktop.cancel(id); done(one, null, failure) }
        }
    }

    /** The desktop says [id] is whole: [answer] hears null once it is there, or why it is not. */
    fun whole(id: Int, digest: String, answer: (String?) -> Unit) {
        val one = range?.takeIf { it.id == id && !it.over } ?: return answer("clipboard_cancelled")
        one.over = true
        work({
            writing(one) {
                if (ClipboardReceive.hex(one.hash.digest()) != digest) throw SharedFailure("clipboard_hash_mismatch")
                target(one).finish()
            }
        }) { file, failure -> answer(failure); done(one, file, failure) }
    }

    /** [id] does not arrive. */
    fun failed(id: Int, reason: String) {
        val one = range?.takeIf { it.id == id && !it.over } ?: return
        one.over = true
        done(one, null, reason)
    }

    private fun done(one: Range, file: Any?, failure: String?) {
        if (range !== one) return
        range = null
        if (failure == null) saved += file as SavedFile
        else {
            work({ one.target?.discard() }) { _, _ -> }
            if (failure !in single) return end(failure)
            if (left == null) left = failure
        }
        ask()
    }

    /** Nothing more of it is wanted, or can be had; [failure] is why. What is whole stays. */
    fun end(failure: String?) {
        if (over) return
        over = true
        val one = range; range = null
        if (one != null) {
            if (!one.over) { one.over = true; desktop.cancel(one.id) }
            work({ one.target?.discard() }) { _, _ -> }
        }
        val top = files.map { it.path.substringBefore('/') }.distinct().singleOrNull()?.takeIf { files.any { file -> '/' in file.path } }
        // (After everything that is being written.)
        work({ top?.let { folders[it] } }) { folder, _ -> ended(SaveResult(offerId, saved, files.size, folder as String?, failure)) }
    }

    // On the writer: nothing more is written to a file after its first failure, which is the one that is told.
    private fun <R> writing(one: Range, step: () -> R): R {
        one.broken?.let { throw SharedFailure(it) }
        try { return step() } catch (error: Exception) { throw SharedFailure(reason(error).also { one.broken = it }) }
    }

    private fun target(one: Range): SaveTarget = one.target ?: run {
        val path = one.entry.path
        val inside = path.substringBeforeLast('/', "")
        val top = inside.substringBefore('/')
        val folder = if (inside.isEmpty()) "" else folders.getOrPut(top) { store.folder(top) } + inside.substring(top.length)
        store.create(folder, path.substringAfterLast('/'), one.entry.mtime).also { one.target = it }
    }

    private fun work(step: () -> Any?, then: (Any?, String?) -> Unit) = writer.execute {
        var value: Any? = null; var failure: String? = null
        try { value = step() } catch (error: Exception) { failure = reason(error) }
        post { then(value, failure) }
    }

    private fun reason(error: Exception): String = (error as? SharedFailure)?.code
        ?: if (try { store.room() < FULL_BYTES } catch (_: Exception) { false }) "clipboard_disk_full" else "clipboard_write_failed"

    companion object {
        private var ranges = 0
        /** Left free on the device: other apps go on working. */
        const val SPARE_BYTES = 100L * 1024 * 1024
        private const val FULL_BYTES = 8L * 1024 * 1024
        /** What is wrong with one file only. */
        private val single = setOf("clipboard_file_unavailable", "clipboard_file_locked", "clipboard_selected_file_changed", "clipboard_read_failed")
    }
}
