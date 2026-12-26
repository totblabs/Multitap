package me.totb.multitap_client

import android.Manifest
import android.app.Activity
import android.app.DownloadManager
import android.content.ClipData
import android.content.ComponentName
import android.content.ContentValues
import android.content.Intent
import android.content.pm.PackageManager
import android.media.MediaScannerConnection
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.os.StatFs
import android.provider.MediaStore
import android.webkit.MimeTypeMap
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel
import java.io.File
import java.io.FileOutputStream
import java.io.OutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

/**
 * phone-save-v1: what was copied on the desktop, saved on this device (lib/android/android_save.dart). Files go to Download/Multitap, a
 * copied picture to Pictures/Multitap; Android 10 and later needs no permission for that, an earlier one asks for its storage
 * permission. Only a copy the person asked for comes here: saveNext names the read whose copy is taken, once.
 *
 * The desktop's side of it is what a paste has on Windows: publishOffer, manifestDeliver, pullData, pullEnd and pullFail arrive from
 * lib/data/native_clipboard.dart, and `pull` events ask it for the list and for one file after another from saveStart on. [sequence] is
 * the clipboard's own: a save changes nothing there.
 */
internal class AndroidSaves(private val activity: Activity, private val channel: MethodChannel, private val sequence: () -> Long) {
    /** [entries] is null while the desktop has not given the list yet. */
    private class Current(val owner: String, val save: ClipboardSave, val operation: Int, var entries: List<SaveEntry>?) { var begun = false }

    private val main = Handler(Looper.getMainLooper())
    private val writer = Executors.newSingleThreadExecutor { Thread(it, "multitap-saves").apply { isDaemon = true } }
    private val files = AndroidSaveStore(activity.applicationContext, picture = false)
    private val pictures = AndroidSaveStore(activity.applicationContext, picture = true)
    private var wanted: Pair<String, String>? = null // the session, and the read whose copy is saved
    private var current: Current? = null
    private var pushed: Pushed? = null
    private var last = emptyList<SavedFile>()
    private var asking: MethodChannel.Result? = null
    private var operations = 0
    private var disposed = false

    /** A picture the desktop sends at once, without an offer. */
    private class Pushed(val owner: String, val request: String, val receive: PushedPicture)

    fun dispose() {
        disposed = true; wanted = null
        current?.save?.end("clipboard_cancelled"); pushed?.receive?.end()
        asking?.error("clipboard_cancelled", null, null); asking = null
        writer.shutdown()
    }

    /** The clipboard channel of [owner] is over. */
    fun end(owner: String, reason: String) {
        if (wanted?.first == owner) wanted = null
        if (current?.owner == owner) current?.save?.end(reason)
        if (pushed?.owner == owner) { pushed?.receive?.end(); pushed = null }
    }

    /** What the desktop sends of one file: these calls name no session, the range is enough. False for another method. */
    fun range(call: MethodCall, result: MethodChannel.Result): Boolean {
        val save = current?.save
        val id = call.argument<Any>("rangeId") as? Int ?: 0
        when (call.method) {
            "pullData" -> {
                save?.data(id, call.argument<Number>("offset")?.toLong() ?: 0, call.argument<ByteArray>("bytes") ?: ByteArray(0))
                result.success(null)
            }
            "pullEnd" ->
                if (save == null) result.error("clipboard_cancelled", null, null)
                else save.whole(id, call.argument<String>("digest") ?: "") { failure ->
                    if (!disposed) { if (failure == null) result.success(null) else result.error(failure, null, null) }
                }
            "pullFail" -> { save?.failed(id, call.argument<String>("reason") ?: "clipboard_transfer_failed"); result.success(null) }
            else -> return false
        }
        return true
    }

    /** False for a method that is not one of these. */
    fun call(call: MethodCall, owner: String, result: MethodChannel.Result): Boolean {
        fun id() = call.argument<String>("offerId") ?: ""
        fun mine() = current?.takeIf { it.owner == owner && it.save.offerId == id() }
        when (call.method) {
            "saveNext" -> {
                val request = call.argument<String>("requestId") ?: ""
                require(request.length in 1..64)
                // One that never began (its read was cancelled just then) is nobody's any more.
                current?.takeIf { !it.begun }?.let { current = null; it.save.end("clipboard_cancelled") }
                if (current != null) result.error("clipboard_busy", null, null)
                else { wanted = owner to request; result.success(null) }
            }
            "saveAllowed" -> allowed(result)
            "publishOffer" -> {
                if (wanted != owner to id()) return false
                wanted = null
                val picture = call.argument<String>("format") == "image"
                if (!picture && call.argument<String>("format") != "tree") return false
                val entries = if (call.argument<Boolean>("deferred") == true) null else entries(call.argument<List<*>>("items"), picture)
                val offer = id()
                val save = ClipboardSave(offer, if (picture) pictures else files, writer, Desktop(offer), { main.post(it) }) { ended(it) }
                current = Current(owner, save, ++operations, entries)
                result.success(mapOf("sequence" to sequence()))
            }
            // The session knows the offer now, and may be asked for it.
            "saveStart" -> {
                val one = mine() ?: return result.error("clipboard_offer_expired", null, null).let { true }
                if (!one.begun) {
                    one.begun = true
                    event("operation", one.operation, one.save.offerId, reason = "start")
                    one.entries?.let(one.save::start) ?: event("manifest", 0, one.save.offerId)
                }
                result.success(null)
            }
            "manifestDeliver" -> { mine()?.save?.start(entries(call.argument<List<*>>("items"), false)); result.success(null) }
            "manifestFail" -> { mine()?.save?.end(call.argument<String>("reason") ?: "clipboard_transfer_failed"); result.success(null) }
            "manifestProgress" -> result.success(null)
            "pullAbort" -> { if (current?.owner == owner) current?.save?.end("clipboard_cancelled"); result.success(null) }
            "pullRetire" -> { mine()?.save?.end("clipboard_offer_expired"); result.success(null) }
            "openSaved" -> open(call.argument<String>("how") ?: "", result)
            // A picture of a few hundred kilobytes comes without an offer.
            "begin" -> {
                val request = call.argument<String>("requestId") ?: ""
                if (wanted != owner to request) return false
                wanted = null
                val item = call.argument<List<*>>("items")?.singleOrNull() as? Map<*, *>
                if (call.argument<String>("format") != "image" || item == null) return false
                val size = (item["size"] as? Number)?.toLong() ?: 0
                require(size in 1..MAX_PICTURE)
                pushed = Pushed(owner, request, PushedPicture(pictures, writer, size) { main.post(it) })
                result.success(null)
            }
            "append", "finish", "commit" -> {
                val picture = pushed?.takeIf { it.owner == owner && it.request == call.argument<String>("requestId") } ?: return false
                val answer: (Any?, String?) -> Unit = { value, failure -> if (!disposed) { if (failure == null) result.success(value) else result.error(failure, null, null) } }
                when (call.method) {
                    "append" -> picture.receive.append(call.argument<Number>("offset")?.toLong() ?: -1, call.argument<ByteArray>("bytes") ?: ByteArray(0), answer)
                    "finish" -> picture.receive.whole(call.argument<String>("digest") ?: "", answer)
                    else -> picture.receive.commit { file, failure ->
                        if (pushed === picture) pushed = null
                        if (failure != null) picture.receive.end()
                        answer(mapOf("sequence" to sequence()), failure)
                        if (file != null) tell(SaveResult(picture.request, listOf(file), 1, null, null))
                    }
                }
            }
            "cancel", "release" -> {
                // Also AndroidClipboard's: it ends what it has of this session itself.
                if (wanted?.first == owner && call.method == "release") wanted = null
                if (pushed?.owner == owner) { pushed?.receive?.end(); pushed = null }
                return false
            }
            else -> return false
        }
        return true
    }

    private fun entries(items: List<*>?, picture: Boolean): List<SaveEntry> = items.orEmpty().map { item ->
        val one = item as Map<*, *>
        SaveEntry(if (picture) pictureName() else one["name"] as? String ?: "", (one["size"] as? Number)?.toLong() ?: 0,
            (one["mtime"] as? Number)?.toLong() ?: 0, one["kind"] == "dir")
    }

    private inner class Desktop(private val offer: String) : ClipboardSave.Desktop {
        override fun ask(range: Int, index: Int) = event("request", range, offer, index = index, offset = 0)
        override fun written(range: Int, index: Int, end: Long) = event("ack", range, offer, index = index, end = end)
        override fun cancel(range: Int) = event("cancel", range, offer)
    }

    private fun event(kind: String, range: Int, offer: String, index: Int? = null, offset: Long? = null, end: Long? = null, reason: String? = null) {
        if (!disposed) channel.invokeMethod("pull", mapOf("kind" to kind, "rangeId" to range, "offerId" to offer, "index" to index, "offset" to offset, "end" to end, "reason" to reason))
    }

    private fun ended(result: SaveResult) {
        val one = current?.takeIf { it.save.offerId == result.offerId } ?: return
        current = null
        if (one.begun) event("operation", one.operation, result.offerId, reason = "end")
        tell(result)
    }

    private fun tell(result: SaveResult) {
        if (result.saved.isNotEmpty()) last = result.saved
        if (!disposed) channel.invokeMethod("saved", mapOf(
            "offerId" to result.offerId, "saved" to result.saved.size, "total" to result.total,
            "name" to (result.folder ?: result.saved.firstOrNull()?.name), "folder" to (result.folder != null),
            "failure" to result.failure, "shareable" to (result.saved.size in 1..MAX_SHARED)))
    }

    // ---- Opening what was saved ----

    private fun open(how: String, result: MethodChannel.Result) {
        val files = last
        if (files.isEmpty()) return result.error("clipboard_empty", null, null)
        try {
            if (how == "share") activity.startActivity(sharing(files))
            else if (files.size == 1) try { activity.startActivity(viewing(files[0])) } catch (_: Exception) { activity.startActivity(downloads()) }
            else activity.startActivity(downloads())
            result.success(null)
        } catch (_: Exception) { result.error("no_application", null, null) }
    }

    private fun type(file: SavedFile) = AndroidSaveStore.type(file.name)
    private fun downloads() = Intent(DownloadManager.ACTION_VIEW_DOWNLOADS).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
    private fun viewing(file: SavedFile) = Intent(Intent.ACTION_VIEW).setDataAndType(file.place as Uri, type(file))
        .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)

    private fun sharing(files: List<SavedFile>): Intent {
        val places = files.take(MAX_SHARED).map { it.place as Uri }
        val types = files.map(::type).distinct()
        val type = types.singleOrNull() ?: types.map { it.substringBefore('/') }.distinct().singleOrNull()?.let { "$it/*" } ?: "*/*"
        val send = (if (places.size == 1) Intent(Intent.ACTION_SEND).putExtra(Intent.EXTRA_STREAM, places[0])
            else Intent(Intent.ACTION_SEND_MULTIPLE).putParcelableArrayListExtra(Intent.EXTRA_STREAM, ArrayList(places))).setType(type)
        send.clipData = ClipData.newRawUri(null, places.first()).also { clip -> places.drop(1).forEach { clip.addItem(ClipData.Item(it)) } }
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        // Not back to this app itself.
        return Intent.createChooser(send, null).putExtra(Intent.EXTRA_EXCLUDE_COMPONENTS, arrayOf(ComponentName(activity, ShareActivity::class.java)))
    }

    // ---- Android 9 and earlier: the storage permission ----

    private fun allowed(result: MethodChannel.Result) {
        if (Build.VERSION.SDK_INT >= 29 || activity.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED) return result.success(null)
        if (asking != null) return result.error("clipboard_busy", null, null)
        asking = result
        try { activity.requestPermissions(arrayOf(Manifest.permission.WRITE_EXTERNAL_STORAGE), REQUEST) }
        catch (_: Exception) { asking = null; result.error("storage_permission", null, null) }
    }

    /** MainActivity.onRequestPermissionsResult: true when it was this one's. */
    fun permissionResult(request: Int, results: IntArray): Boolean {
        if (request != REQUEST) return false
        val asked = asking ?: return true
        asking = null
        if (results.firstOrNull() == PackageManager.PERMISSION_GRANTED) asked.success(null)
        else asked.error("storage_permission", null, null)
        return true
    }

    companion object {
        private const val REQUEST = 7403
        private const val MAX_SHARED = 100
        private const val MAX_PICTURE = 512L * 1024 * 1024
        /** A copied picture has no name of its own; what a phone calls its own pictures, in any language. */
        fun pictureName(): String = "Multitap_" + stamp() + ".png"
        fun stamp(): String = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.ROOT).format(Date())
    }
}

/** A picture that comes at once: written as it arrives, there once it is whole. Called on the main thread. */
internal class PushedPicture(private val store: SaveStore, private val writer: java.util.concurrent.ExecutorService, private val size: Long, private val post: (() -> Unit) -> Unit) {
    private val hash = java.security.MessageDigest.getInstance("SHA-256")
    private var target: SaveTarget? = null
    private var at = 0L
    private var whole = false

    private fun work(then: (Any?, String?) -> Unit, step: () -> Any?) = writer.execute {
        var value: Any? = null; var failure: String? = null
        try { value = step() } catch (error: Exception) { failure = (error as? SharedFailure)?.code ?: if (store.room() < 8L * 1024 * 1024) "clipboard_disk_full" else "clipboard_write_failed" }
        post { then(value, failure) }
    }

    fun append(offset: Long, bytes: ByteArray, answer: (Any?, String?) -> Unit) = work(answer) {
        if (offset != at || at + bytes.size > size) throw SharedFailure("clipboard_transfer_failed")
        val to = target ?: store.create("", AndroidSaves.pictureName(), 0).also { target = it }
        to.write(bytes); hash.update(bytes); at += bytes.size
        null
    }
    fun whole(digest: String, answer: (Any?, String?) -> Unit) = work(answer) {
        if (at != size || ClipboardReceive.hex(hash.digest()) != digest) throw SharedFailure("clipboard_transfer_failed")
        whole = true
        null
    }
    fun commit(answer: (SavedFile?, String?) -> Unit) = work({ file, failure -> answer(file as SavedFile?, failure) }) {
        if (!whole) throw SharedFailure("clipboard_transfer_failed")
        target!!.finish().also { target = null }
    }
    fun end() = work({ _, _ -> }) { target?.discard(); target = null; null }
}

/** Download/Multitap, or Pictures/Multitap for a copied picture. */
internal class AndroidSaveStore(private val context: android.content.Context, private val picture: Boolean) : SaveStore {
    private val home = if (picture) "Pictures/Multitap" else "Download/Multitap"
    @androidx.annotation.RequiresApi(29)
    private fun collection(): Uri = if (picture) MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
        else MediaStore.Downloads.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)

    override fun room(): Long = StatFs(Environment.getExternalStorageDirectory().path).availableBytes

    override fun folder(name: String): String {
        val taken = HashSet<String>()
        if (Build.VERSION.SDK_INT >= 29) {
            val base = "$home/"
            // What this app saved before (Android shows it nothing else there).
            context.contentResolver.query(collection(), arrayOf(MediaStore.MediaColumns.RELATIVE_PATH),
                "${MediaStore.MediaColumns.RELATIVE_PATH} LIKE ?", arrayOf("$base%"), null)?.use { row ->
                while (row.moveToNext()) row.getString(0)?.removePrefix(base)?.substringBefore('/')?.let { taken += it.lowercase(Locale.ROOT) }
            }
        } else directory(home).list()?.forEach { taken += it.lowercase(Locale.ROOT) }
        if (name.lowercase(Locale.ROOT) !in taken) return name
        var number = 1
        while ("$name ($number)".lowercase(Locale.ROOT) in taken) number++
        return "$name ($number)"
    }

    override fun create(folder: String, name: String, mtime: Long): SaveTarget {
        val path = if (folder.isEmpty()) home else "$home/$folder"
        return if (Build.VERSION.SDK_INT >= 29) Stored(path, name) else Plain(directory(path), name, mtime)
    }

    @Suppress("DEPRECATION")
    private fun directory(path: String) = File(Environment.getExternalStorageDirectory(), path)

    /** Android 10 and later: the media store holds it back until it is whole. */
    @androidx.annotation.RequiresApi(29)
    private inner class Stored(path: String, private val name: String) : SaveTarget {
        private val resolver = context.contentResolver
        // The media store numbers a name that is taken, up to (31); from there on the time makes it another one. Android 10 gives the name
        // here, a later one as the file is finished.
        private val place: Uri = (try { insert(path, name) } catch (_: Exception) { null }) ?: insert(path, stamped(name)) ?: throw SharedFailure("clipboard_write_failed")
        private val out: OutputStream = try { resolver.openOutputStream(place, "w") ?: throw SharedFailure("clipboard_write_failed") }
            catch (failure: Exception) { remove(); throw failure }

        private fun insert(path: String, called: String): Uri? = resolver.insert(collection(), ContentValues().apply {
            put(MediaStore.MediaColumns.DISPLAY_NAME, called)
            put(MediaStore.MediaColumns.MIME_TYPE, type(called))
            put(MediaStore.MediaColumns.RELATIVE_PATH, path)
            put(MediaStore.MediaColumns.IS_PENDING, 1)
        })
        private fun remove() { try { resolver.delete(place, null, null) } catch (_: Exception) {} }
        override fun write(bytes: ByteArray) = out.write(bytes)
        override fun discard() { try { out.close() } catch (_: Exception) {}; remove() }
        override fun finish(): SavedFile {
            out.close()
            val whole = ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }
            val there = try { resolver.update(place, whole, null, null) } catch (_: IllegalStateException) {
                resolver.update(place, whole.apply { put(MediaStore.MediaColumns.DISPLAY_NAME, stamped(name)) }, null, null)
            }
            if (there < 1) throw SharedFailure("clipboard_write_failed")
            // The name it got: another file may have had this one.
            val called = try {
                resolver.query(place, arrayOf(MediaStore.MediaColumns.DISPLAY_NAME), null, null, null)?.use { if (it.moveToFirst()) it.getString(0) else null }
            } catch (_: Exception) { null }
            return SavedFile(called ?: name, place)
        }
    }

    /** Android 9 and earlier: an ordinary file, shown to the gallery and the file list once it is whole. */
    private inner class Plain(folder: File, name: String, private val mtime: Long) : SaveTarget {
        private val file: File
        private val out: FileOutputStream

        init {
            if (!folder.isDirectory && !folder.mkdirs() && !folder.isDirectory) throw SharedFailure("clipboard_write_failed")
            val dot = name.lastIndexOf('.').takeIf { it > 0 } ?: name.length
            var one = File(folder, name); var number = 1 // as the media store counts
            while (!one.createNewFile()) one = File(folder, "${name.substring(0, dot)} (${number++})${name.substring(dot)}")
            file = one
            out = FileOutputStream(one)
        }

        override fun write(bytes: ByteArray) = out.write(bytes)
        override fun discard() { try { out.close() } catch (_: Exception) {}; file.delete() }
        override fun finish(): SavedFile {
            out.close()
            if (mtime > 0) file.setLastModified(mtime)
            val done = CountDownLatch(1); val place = AtomicReference<Uri?>()
            MediaScannerConnection.scanFile(context, arrayOf(file.path), arrayOf(type(file.name))) { _, uri -> place.set(uri); done.countDown() }
            done.await(20, TimeUnit.SECONDS)
            return SavedFile(file.name, place.get() ?: throw SharedFailure("clipboard_write_failed"))
        }
    }

    companion object {
        /** `보고서_20261226_063000.pdf`. */
        private fun stamped(name: String): String {
            val dot = name.lastIndexOf('.').takeIf { it > 0 } ?: name.length
            return name.substring(0, dot) + "_" + AndroidSaves.stamp() + name.substring(dot)
        }
        fun type(name: String): String =
            MimeTypeMap.getSingleton().getMimeTypeFromExtension(name.substringAfterLast('.', "").lowercase(Locale.ROOT)) ?: "application/octet-stream"
    }
}
