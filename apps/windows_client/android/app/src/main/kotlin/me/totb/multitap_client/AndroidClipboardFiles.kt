package me.totb.multitap_client

import android.os.Handler
import android.os.Looper
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel

/**
 * The file half of the clipboard adapter on Android (phone-share-v1): files shared to this app that were put down on the desktop's
 * picture. The methods are those of the Windows adapter (lib/data/native_clipboard.dart): keepDrop names them, the desktop asks for the
 * list (manifestWalk) and for each file from an offset (pullOpen, pullRead, pullDigest, pullClose), releaseDrop and closeOffers end them.
 * Every list and every file is read on a thread of its own ([SharedLane]); the bookkeeping and every answer are on the main thread.
 * [released]: files that were held here may be held no more ([holds]).
 */
internal class AndroidClipboardFiles(private val channel: MethodChannel, private val waiting: (Int) -> SharedFiles?, private val released: () -> Unit) {
    private class Drop(val owner: String, val files: SharedFiles)

    private val main = Handler(Looper.getMainLooper())
    private val drops = LinkedHashMap<String, Drop>()
    private val walks = HashMap<String, Pair<String, SharedLane>>() // by the walk's name: its owner and its lane
    private var reading: Pair<String, SharedLane>? = null
    private var disposed = false

    fun dispose() {
        disposed = true; drops.clear()
        endWalks { true }; endReading()
    }

    /** The transfer channel of [owner] is over: nothing of it is asked for any more. */
    fun end(owner: String) {
        drops.values.removeAll { it.owner == owner }
        endWalks { it == owner }
        if (reading?.first == owner) endReading()
        released()
    }

    /** A desktop may still ask for [files]. */
    fun holds(files: SharedFiles) = drops.values.any { it.files === files }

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
                    released()
                    result.success(null)
                }
            }
            "releaseDrop" -> { drops.remove(offer(call)); released(); result.success(null) }
            "manifestCancel" -> { call.argument<String>("walk")?.let { walks.remove(it)?.second?.end() }; result.success(null) }
            "manifestWalk" -> {
                val id = offer(call); val walk = call.argument<String>("walk") ?: ""; val files = drops[id]?.files
                if (files == null) result.error("clipboard_offer_expired", null, null)
                else {
                    val lane = lane()
                    walks.put(walk, owner to lane)?.second?.end()
                    val answer = reply(result)
                    lane.ask({ value, failure -> if (walks[walk]?.second === lane) walks.remove(walk); lane.end(); answer(value, failure) }) {
                        val list = files.measured(lane.stop)
                        mapOf("tops" to list.size, "skipped" to 0,
                            "items" to list.map { mapOf("size" to it.size, "name" to it.name, "kind" to "file", "attrs" to 0, "mtime" to it.mtime) })
                    }
                    // The desktop waits as long as it hears that the list is being made, also while another app fetches a file from its cloud.
                    main.postDelayed(object : Runnable {
                        override fun run() {
                            if (lane.stop.stopped) return
                            if (System.nanoTime() - lane.stop.movedAt > SILENT_NS) return lane.end("clipboard_file_unavailable")
                            progress(id, files.counted)
                            main.postDelayed(this, 1000)
                        }
                    }, 1000)
                }
            }
            "pullOpen" -> {
                val files = drops[offer(call)]?.files; val index = call.argument<Int>("index") ?: -1; val offset = call.argument<Number>("offset")?.toLong() ?: -1L
                endReading()
                if (files == null) result.error("clipboard_offer_expired", null, null)
                else {
                    val lane = lane()
                    reading = owner to lane
                    lane.ask(reply(result)) { lane.open(files.open(index, offset, lane.stop)) }
                }
            }
            "pullRead" -> {
                val length = call.argument<Int>("length") ?: 0
                read(owner, result) { require(length in 1..MAX_READ); it.file().next(length) }
            }
            "pullDigest" -> read(owner, result) { lane -> lane.file().digest().also { lane.close() } }
            // Answered at once: the app that gives the file may not answer for minutes, and the next copy waits for this one's end.
            "pullClose" -> { if (reading?.first == owner) endReading(); result.success(null) }
            else -> return false
        }
        return true
    }

    private fun offer(call: MethodCall) = (call.argument<String>("offerId") ?: "").also { require(it.length in 1..64) }
    private fun lane() = SharedLane { main.post(it) }
    private fun endReading() { val lane = reading?.second; reading = null; lane?.end() }
    private fun endWalks(of: (String) -> Boolean) {
        val ended = walks.filterValues { of(it.first) }
        walks.keys.removeAll(ended.keys)
        ended.values.forEach { it.second.end() }
    }

    private fun read(owner: String, result: MethodChannel.Result, work: (SharedLane) -> Any?) {
        val lane = reading?.takeIf { it.first == owner }?.second ?: return result.error("clipboard_transfer_failed", null, null)
        lane.ask(reply(result)) { work(lane) }
    }

    // (After dispose the engine these answers are for is gone.)
    private fun reply(result: MethodChannel.Result): (Any?, String?) -> Unit = { value, failure ->
        if (!disposed) { if (failure == null) result.success(value) else result.error(failure, null, null) }
    }

    private fun progress(offerId: String, done: Int) {
        if (!disposed) channel.invokeMethod("pull", mapOf("kind" to "manifestProgress", "rangeId" to 0, "offerId" to offerId, "index" to done, "offset" to 0))
    }

    private companion object {
        const val MAX_READ = 1 shl 20
        const val SILENT_NS = 10L * 60 * 1_000_000_000
    }
}
