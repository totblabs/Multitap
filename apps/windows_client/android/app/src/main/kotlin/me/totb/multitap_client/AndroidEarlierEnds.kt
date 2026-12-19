package me.totb.multitap_client

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.Context
import android.os.Build
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodChannel
import java.nio.ByteBuffer

/**
 * android-ends-v1: why earlier runs of this app ended (lib/data/earlier_ends.dart, the Android side).
 *
 * A session that stopped while the phone was in a pocket leaves nothing behind: the app that was ended cannot say so,
 * and the server sees a client that went away, as it does for a lost network. Android 11 and later keep the reason of
 * every end; the next run reads it and tells the server once. Numbers only: Android's own reason and status, how
 * important the app was then, the version that ended and whether a desktop was open. Of an error in the app's own code
 * also its class and the class of this app it came from, as hashes of names that are in the source, and a line. Those
 * names are kept in a release (proguard-rules.pro); its line is read with that release's mapping.txt. No text or trace.
 */
internal object EarlierEndRules {
    const val CRASHED = 1
    const val HUNG = 2
    const val ENDED = 3
    private const val BYTES = 5

    // ApplicationExitInfo's reasons: 4 an error in the app's code, 5 in native code, 7 it could not start, 6 it did not
    // answer. Any other end is ordinary (Android clears away an app nobody looks at) unless a desktop was open.
    fun kind(reason: Int, streaming: Boolean): Int? = when (reason) {
        4, 5, 7 -> CRASHED
        6 -> HUNG
        else -> if (streaming) ENDED else null
    }

    // What Android keeps with the end (ActivityManager.setProcessStateSummary).
    fun summary(version: Int, streaming: Boolean): ByteArray =
        ByteBuffer.allocate(BYTES).putInt(version).put(if (streaming) 1 else 0).array()
    fun version(summary: ByteArray?): Int? = summary?.takeIf { it.size == BYTES }?.let { ByteBuffer.wrap(it).int }?.takeIf { it > 0 }
    fun streaming(summary: ByteArray?): Boolean = summary?.size == BYTES && summary[BYTES - 1] == 1.toByte()

    // "1.1.50" as 1001050 (logVersion in product_log.dart).
    fun versionNumber(name: String?): Int {
        val parts = name?.substringBefore('+')?.substringBefore('-')?.split('.')?.map { it.toIntOrNull() ?: return 0 } ?: return 0
        if (parts.size != 3 || parts.any { it < 0 || it > 999 }) return 0
        return parts[0] * 1_000_000 + parts[1] * 1_000 + parts[2]
    }

    /** FNV-1a, 32 bits: the same number for the same name, and no name from the number. */
    fun hash(name: String): Long {
        var value = 0x811c9dc5L
        for (byte in name.toByteArray(Charsets.UTF_8)) value = ((value xor (byte.toLong() and 0xff)) * 0x01000193L) and 0xffffffffL
        return value
    }

    /** The class of the error that began it, and its first place in this app's own code (0, 0 without one). */
    data class Place(val type: Long, val owner: Long, val line: Int)
    fun place(error: Throwable, own: String): Place {
        var root = error
        for (step in 0 until 8) root = root.cause ?: break
        val frame = root.stackTrace.firstOrNull { it.className.startsWith(own) } ?: error.stackTrace.firstOrNull { it.className.startsWith(own) }
        return Place(hash(root.javaClass.name), frame?.className?.substringBefore('$')?.let(::hash) ?: 0, (frame?.lineNumber ?: 0).coerceAtLeast(0))
    }
}

class AndroidEarlierEnds(private val context: Context, engine: FlutterEngine) {
    init {
        MethodChannel(engine.dartExecutor.binaryMessenger, "multitap/android/earlier-ends").setMethodCallHandler { call, result ->
            when (call.method) {
                "earlierEnds" -> result.success(mapOf("lost" to null, "ends" to try { read() } catch (_: Exception) { emptyList() }))
                "earlierEndsReported" -> {
                    (call.arguments as? Number)?.toLong()?.let { store(context).edit().putLong(REPORTED, it).apply() }
                    result.success(null)
                }
                else -> result.notImplemented()
            }
        }
    }

    private fun read(): List<Map<String, Any>> {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return emptyList()
        val kept = store(context)
        val since = maxOf(kept.getLong(REPORTED, 0), System.currentTimeMillis() - OLDEST_MS)
        val ends = context.getSystemService(ActivityManager::class.java).getHistoricalProcessExitReasons(context.packageName, 0, 16)
        return ends.filter { it.timestamp > since && it.processName == context.packageName }.mapNotNull { end ->
            val streaming = EarlierEndRules.streaming(end.processStateSummary)
            val kind = EarlierEndRules.kind(end.reason, streaming) ?: return@mapNotNull null
            buildMap {
                put("kind", kind); put("at", end.timestamp); put("reason", end.reason); put("status", end.status.coerceAtLeast(0))
                put("importance", end.importance); put("streaming", streaming)
                EarlierEndRules.version(end.processStateSummary)?.let { put("version", it) }
                // The error of that end: noted by this app a moment before Android wrote the end down.
                if (end.reason == ApplicationExitInfo.REASON_CRASH && end.timestamp - kept.getLong(ERROR_AT, 0) in 0L..30_000L) {
                    put("type", kept.getLong(ERROR_TYPE, 0)); put("place", kept.getLong(ERROR_PLACE, 0)); put("line", kept.getInt(ERROR_LINE, 0))
                }
            }
        }
    }

    companion object {
        private const val STORE = "earlier-ends"
        private const val REPORTED = "reported"
        private const val ERROR_AT = "errorAt"
        private const val ERROR_TYPE = "errorType"
        private const val ERROR_PLACE = "errorPlace"
        private const val ERROR_LINE = "errorLine"
        private const val OLDEST_MS = 7L * 24 * 3600 * 1000
        private var watching = false
        private fun store(context: Context) = context.applicationContext.getSharedPreferences(STORE, Context.MODE_PRIVATE)

        /** What Android keeps with this run's end: its version, and whether a desktop is open. */
        fun mark(context: Context, streaming: Boolean) {
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return
            try {
                val version = EarlierEndRules.versionNumber(context.packageManager.getPackageInfo(context.packageName, 0).versionName)
                context.getSystemService(ActivityManager::class.java).setProcessStateSummary(EarlierEndRules.summary(version, streaming))
            } catch (_: Exception) {}
        }

        /** Once per run: notes where an error that ends the app came from, then lets it end as before. */
        fun watch(context: Context) {
            mark(context, false)
            if (watching) return
            watching = true
            val kept = store(context)
            val before = Thread.getDefaultUncaughtExceptionHandler()
            Thread.setDefaultUncaughtExceptionHandler { thread, error ->
                try {
                    val place = EarlierEndRules.place(error, "me.totb.multitap_client.")
                    kept.edit().putLong(ERROR_AT, System.currentTimeMillis()).putLong(ERROR_TYPE, place.type)
                        .putLong(ERROR_PLACE, place.owner).putInt(ERROR_LINE, place.line).commit()
                } catch (_: Throwable) {}
                before?.uncaughtException(thread, error)
            }
        }
    }
}
