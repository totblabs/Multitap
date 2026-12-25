package me.totb.multitap_client

import android.os.Handler
import android.os.Looper
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException

/**
 * The file half of the clipboard adapter on Android (phone-share-v1): files shared to this app that were put down on the desktop's
 * picture. The methods are those of the Windows adapter (lib/data/native_clipboard.dart): keepDrop names them, the desktop asks for the
 * list (manifestWalk) and for each file from an offset (pullOpen, pullRead, pullDigest, pullClose), releaseDrop and closeOffers end them.
 * Reading happens on a thread of its own, one request at a time; the bookkeeping and every answer are on the main thread.
 */
internal class AndroidClipboardFiles(private val channel: MethodChannel, private val waiting: (Int) -> SharedFiles?) {
    private class Drop(val owner: String, val files: SharedFiles)
    private class Open(val owner: String, val reader: SharedReader)

    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor { Thread(it, "multitap-clipboard-files").apply { isDaemon = true } }
    private val drops = LinkedHashMap<String, Drop>()
    private val stoppedWalks = ConcurrentHashMap.newKeySet<String>()
    @Volatile private var disposed = false
    private var open: Open? = null // the worker's

    fun dispose() {
        disposed = true; drops.clear()
        try { worker.execute { close(null) } } catch (_: RejectedExecutionException) {}
        worker.shutdown()
    }

    /** The transfer channel of [owner] is over: nothing of it is asked for any more. */
    fun end(owner: String) {
        drops.values.removeAll { it.owner == owner }
        run { close(owner) }
    }

    /** False for a method that is not one of these. */
    fun call(call: MethodCall, owner: String, result: MethodChannel.Result): Boolean {
        when (call.method) {
            "keepDrop" -> {
                val files = waiting(call.argument<Int>("token") ?: -1)
                if (files == null) result.error("clipboard_offer_expired", null, null)
                else {
                    drops[offer(call)] = Drop(owner, files)
                    // As many as the relay keeps (maxKeptDrops in server/src/clipboard.mjs).
                    while (drops.size > 8) drops.remove(drops.keys.first())
                    result.success(null)
                }
            }
            "releaseDrop" -> { drops.remove(offer(call)); result.success(null) }
            "manifestCancel" -> { call.argument<String>("walk")?.let { stoppedWalks.add(it) }; result.success(null) }
            "manifestWalk" -> {
                val id = offer(call); val walk = call.argument<String>("walk") ?: ""; val drop = drops[id]
                answer(result) {
                    val began = System.nanoTime(); var told = 0L; var done = 0
                    try {
                        val files = (drop ?: throw SharedFailure("clipboard_offer_expired")).files.measured {
                            // The desktop waits as long as it hears that the list is being made.
                            val seconds = (System.nanoTime() - began) / 1_000_000_000
                            if (seconds > told) { told = seconds; main.post { progress(id, done) } }
                            disposed || walk in stoppedWalks
                        }
                        done = files.size
                        mapOf("tops" to files.size, "skipped" to 0,
                            "items" to files.map { mapOf("size" to it.size, "name" to it.name, "kind" to "file", "attrs" to 0, "mtime" to it.mtime) })
                    } finally { stoppedWalks.remove(walk) }
                }
            }
            "pullOpen" -> {
                val drop = drops[offer(call)]; val index = call.argument<Int>("index") ?: -1; val offset = call.argument<Number>("offset")?.toLong() ?: -1L
                answer(result) {
                    close(null)
                    val files = (drop ?: throw SharedFailure("clipboard_offer_expired")).files
                    val reader = files.open(index, offset)
                    open = Open(owner, reader)
                    reader.size
                }
            }
            "pullRead" -> {
                val length = call.argument<Int>("length") ?: 0
                answer(result) { require(length in 1..MAX_READ); reading(owner).next(length) }
            }
            "pullDigest" -> answer(result) { reading(owner).digest().also { close(owner) } }
            "pullClose" -> answer(result) { close(owner); null }
            else -> return false
        }
        return true
    }

    private fun offer(call: MethodCall) = (call.argument<String>("offerId") ?: "").also { require(it.length in 1..64) }
    private fun reading(owner: String) = open?.takeIf { it.owner == owner }?.reader ?: throw SharedFailure("clipboard_transfer_failed")
    private fun close(owner: String?) { open?.takeIf { owner == null || it.owner == owner }?.let { it.reader.close(); open = null } }

    private fun progress(offerId: String, done: Int) {
        if (!disposed) channel.invokeMethod("pull", mapOf("kind" to "manifestProgress", "rangeId" to 0, "offerId" to offerId, "index" to done, "offset" to 0))
    }

    private fun run(work: () -> Unit) { try { worker.execute { try { work() } catch (_: Exception) {} } } catch (_: RejectedExecutionException) {} }

    private fun answer(result: MethodChannel.Result, work: () -> Any?) {
        val job = Runnable {
            val outcome = try { Result.success(work()) } catch (failure: Exception) { close(null); Result.failure(failure) }
            main.post {
                if (!disposed) outcome.fold({ result.success(it) }, { result.error((it as? SharedFailure)?.code ?: "clipboard_transfer_failed", null, null) })
            }
        }
        try { worker.execute(job) } catch (_: RejectedExecutionException) { /* the engine these answers are for is gone */ }
    }

    private companion object { const val MAX_READ = 1 shl 20 }
}
