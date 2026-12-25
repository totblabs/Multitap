package me.totb.multitap_client

import android.app.Activity
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.webkit.MimeTypeMap
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodChannel
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors

/**
 * phone-share-v1: "Share" in another app -> Multitap. Android starts this in the other app's own task; it hands what was shared to the
 * app's one activity (with the right to read it) and is gone, so a desktop that is open stays as it is.
 */
class ShareActivity : Activity() {
    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        if (state == null) try { AndroidShare.handOver(this, intent)?.let { startActivity(it) } } catch (_: Exception) { /* nothing to hand over */ }
        finish()
    }
}

/**
 * What was shared last, until a desktop took it (lib/android/android_share.dart). Nothing is read, copied or sent here: the person
 * picks the place on the desktop first, and AndroidClipboard then reads the files as the desktop asks for them. Only `content:`
 * addresses are taken: a `file:` one could name this app's own files.
 */
class AndroidShare(private val activity: Activity, engine: FlutterEngine) {
    private class Waiting(val token: Int, val files: SharedFiles, val about: Map<String, Any?>)

    private val channel = MethodChannel(engine.dartExecutor.binaryMessenger, "multitap/share")
    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor { Thread(it, "multitap-share").apply { isDaemon = true } }
    private val spool = File(activity.cacheDir, "shared")
    private var waiting: Waiting? = null
    private var tokens = 0
    private var picking: MethodChannel.Result? = null
    private var disposed = false

    init {
        // Copies of an earlier run (a file without a size is read once, see measure).
        worker.execute { spool.deleteRecursively() }
        channel.setMethodCallHandler { call, result ->
            when (call.method) {
                "waiting" -> result.success(waiting?.about)
                "discard" -> { if (waiting?.token == call.argument<Int>("token")) waiting = null; result.success(null) }
                "pick" -> pick(result)
                else -> result.notImplemented()
            }
        }
    }

    fun dispose() {
        disposed = true; waiting = null
        picking?.success(false); picking = null
        channel.setMethodCallHandler(null)
        worker.shutdownNow()
    }

    /** The files [token] stands for, as long as they wait (AndroidClipboard keepDrop). */
    internal fun files(token: Int): SharedFiles? = waiting?.takeIf { it.token == token }?.files

    /** An intent of [handOver]. */
    fun receive(intent: Intent?) {
        if (intent?.action != ACTION || intent.flags and Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY != 0) return
        val clip = intent.clipData
        val uris = contents(clip, emptyList())
        val text = intent.getStringExtra(TEXT)
        // One share is taken once: Android keeps the activity's intent and would show it again.
        intent.action = Intent.ACTION_MAIN; intent.clipData = null; intent.removeExtra(TEXT)
        when {
            uris.isNotEmpty() -> keep(uris)
            text != null -> {
                (activity.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager).setPrimaryClip(ClipData.newPlainText("Multitap", text))
                channel.invokeMethod("sharedText", null)
            }
            else -> channel.invokeMethod("shareFailed", mapOf("reason" to "nothing"))
        }
    }

    private fun keep(uris: List<Uri>) {
        if (uris.size > MAX_FILES) return channel.invokeMethod("shareFailed", mapOf("reason" to "too_many"))
        worker.execute {
            // Asked of the apps that own the files, so not on the main thread: one of them may be slow.
            val rows = uris.map(::describe)
            val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.ROOT).format(Date())
            val names = SharedNames.windows(rows.map { it.name }, rows.map { it.extension }, stamp)
            val files = rows.mapIndexed { index, row -> SharedFile(names[index], null, row.modified) { open(row.uri) } }
            val sizes = rows.map { it.size }
            main.post {
                if (disposed) return@post
                val token = ++tokens
                val about = mapOf(
                    "token" to token, "count" to files.size, "name" to names.first(),
                    "bytes" to if (sizes.any { it == null }) null else sizes.sumOf { it!! },
                    "pictures" to rows.all { it.type?.startsWith("image/") == true },
                )
                val byName = files.zip(rows).associate { (file, row) -> file.name to row }
                waiting = Waiting(token, SharedFiles(files) { file, stopped -> measure(file, byName.getValue(file.name), token, stopped) }, about)
                channel.invokeMethod("shared", about)
            }
        }
    }

    private class Row(val uri: Uri, val name: String?, val size: Long?, val modified: Long, val type: String?, val extension: String?)

    private fun describe(uri: Uri): Row {
        val resolver = activity.contentResolver
        var name: String? = null; var size: Long? = null; var modified = 0L
        try {
            resolver.query(uri, null, null, null, null)?.use { row ->
                if (row.moveToFirst()) {
                    fun at(column: String) = row.getColumnIndex(column).takeIf { it >= 0 && !row.isNull(it) }
                    name = at(OpenableColumns.DISPLAY_NAME)?.let(row::getString)
                    size = at(OpenableColumns.SIZE)?.let(row::getLong)?.takeIf { it >= 0 }
                    // Documents say milliseconds, the media store seconds.
                    modified = at("last_modified")?.let(row::getLong) ?: at("date_modified")?.let { row.getLong(it) * 1000 } ?: 0L
                }
            }
        } catch (_: Exception) { /* A name is made up; whether it can be read shows when the desktop asks for it. */ }
        val type = try { resolver.getType(uri) } catch (_: Exception) { null }
        return Row(uri, name, size, modified.takeIf { it in 1..MAX_TIME } ?: System.currentTimeMillis(), type, MimeTypeMap.getSingleton().getExtensionFromMimeType(type))
    }

    // Not openInputStream: that one also reads `file:` and this app's own resources.
    private fun open(uri: Uri) = descriptor(uri).createInputStream()
    private fun descriptor(uri: Uri) = activity.contentResolver.openAssetFileDescriptor(uri, "r") ?: throw SharedFailure("clipboard_file_unavailable")

    /**
     * The size the desktop's list needs. A real file has one (what the providing app says about it may be out of date). Anything
     * else comes through a pipe (a picture still in the cloud): the size that app stated, or, without one, the content read once into this
     * app's cache.
     */
    private fun measure(file: SharedFile, row: Row, token: Int, stopped: () -> Boolean): SharedFile {
        val exact = try {
            descriptor(row.uri).use { opened ->
                val regular = opened.parcelFileDescriptor.statSize
                if (regular < 0) null else if (opened.declaredLength >= 0) opened.declaredLength else regular - opened.startOffset
            }
        } catch (_: Exception) { throw SharedFailure("clipboard_file_unavailable") }
        (exact ?: row.size?.takeIf { it > 0 })?.let { return SharedFile(file.name, it, file.mtime, file.open) }
        val folder = File(spool, token.toString()).apply { mkdirs() }
        val copy = File.createTempFile("file", null, folder)
        try {
            var total = 0L
            file.open().use { input -> FileOutputStream(copy).use { output ->
                val block = ByteArray(1 shl 16)
                while (true) {
                    if (stopped()) throw SharedFailure("clipboard_cancelled")
                    if (folder.usableSpace < SPARE_BYTES) throw SharedFailure("clipboard_disk_full")
                    val read = input.read(block)
                    if (read < 0) break
                    output.write(block, 0, read); total += read
                }
            } }
            return SharedFile(file.name, total, file.mtime) { FileInputStream(copy) }
        } catch (failure: Exception) {
            copy.delete()
            throw failure as? SharedFailure ?: SharedFailure("clipboard_file_unavailable")
        }
    }

    /** Pictures and videos picked in Android's own picker (no permission); they wait like shared ones. */
    private fun pick(result: MethodChannel.Result) {
        if (picking != null) return result.success(false)
        val ask = if (Build.VERSION.SDK_INT >= 33) Intent(MediaStore.ACTION_PICK_IMAGES).putExtra(MediaStore.EXTRA_PICK_IMAGES_MAX, minOf(100, MediaStore.getPickImagesMaxLimit()))
            else Intent(Intent.ACTION_GET_CONTENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE)
                .putExtra(Intent.EXTRA_MIME_TYPES, arrayOf("image/*", "video/*")).putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
        picking = result
        try {
            @Suppress("DEPRECATION") activity.startActivityForResult(ask, REQUEST)
        } catch (_: Exception) {
            picking = null; result.error("picker_unavailable", null, null)
        }
    }

    fun activityResult(request: Int, code: Int, data: Intent?): Boolean {
        if (request != REQUEST) return false
        val asked = picking; picking = null
        val uris = if (code == Activity.RESULT_OK) contents(data?.clipData, listOfNotNull(data?.data)) else emptyList()
        if (uris.isNotEmpty()) keep(uris)
        asked?.success(uris.isNotEmpty())
        return true
    }

    companion object {
        private const val ACTION = "me.totb.multitap_client.SHARED"
        private const val TEXT = "text"
        private const val REQUEST = 7402
        private const val MAX_FILES = 1000
        private const val MAX_TIME = 253402300799000L // the year 9999
        private const val SPARE_BYTES = 200L * 1024 * 1024

        private fun contents(clip: ClipData?, more: List<Uri>): List<Uri> {
            val all = (if (clip == null) emptyList() else (0 until clip.itemCount).mapNotNull { clip.getItemAt(it).uri }) + more
            return all.filter { it.scheme == "content" }.distinct()
        }

        /** What [given] (another app's ACTION_SEND or ACTION_SEND_MULTIPLE) shares, for this app's activity; null when it is neither. */
        @Suppress("DEPRECATION")
        fun handOver(context: Context, given: Intent): Intent? {
            val streams = when (given.action) {
                Intent.ACTION_SEND -> listOfNotNull(given.getParcelableExtra<Uri>(Intent.EXTRA_STREAM))
                Intent.ACTION_SEND_MULTIPLE -> given.getParcelableArrayListExtra<Uri>(Intent.EXTRA_STREAM)?.filterNotNull().orEmpty()
                else -> return null
            }
            val uris = contents(null, streams)
            val next = Intent(context, MainActivity::class.java).setAction(ACTION)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_GRANT_READ_URI_PERMISSION)
            if (uris.isEmpty()) return next.putExtra(TEXT, given.getCharSequenceExtra(Intent.EXTRA_TEXT)?.toString()?.takeIf { it.isNotBlank() && it.length <= 100_000 })
            next.clipData = ClipData.newRawUri(null, uris.first()).also { clip -> uris.drop(1).forEach { clip.addItem(ClipData.Item(it)) } }
            return next
        }
    }
}
