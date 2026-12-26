package me.totb.multitap_client

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.ShortcutInfo
import android.content.pm.ShortcutManager
import android.graphics.drawable.Icon
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodChannel

/** One desktop as the app names it (lib/android/android_shortcuts.dart). */
internal data class ShortcutDesktop(val id: String, val name: String) {
    companion object {
        private val ID = Regex("[0-9a-f]{32}")
        fun of(value: Any?): ShortcutDesktop? {
            val map = value as? Map<*, *> ?: return null
            val id = chosen(map["id"]) ?: return null
            val name = (map["name"] as? String)?.trim()?.takeIf { it.isNotEmpty() }?.take(128) ?: return null
            return ShortcutDesktop(id, name)
        }
        /** A shortcut's id as it comes back: any app may start this one with something else in its place. */
        fun chosen(value: Any?): String? = (value as? String)?.takeIf(ID::matches)
    }
}

/**
 * home-shortcuts-v1: holding the app's icon names the desktops used most (Android's dynamic shortcuts), and one of them can be put on
 * the home screen. Choosing one only brings the app up with its id; what happens then is up to the desktop list, which knows the
 * desktops of whoever is signed in and asks before it connects.
 */
class AndroidShortcuts(private val activity: Activity, engine: FlutterEngine) {
    private val channel = MethodChannel(engine.dartExecutor.binaryMessenger, "multitap/android/shortcuts")
    // Null where Android has none (some TVs).
    private val manager: ShortcutManager? = activity.getSystemService(ShortcutManager::class.java)
    private var chosen: String? = null
    private var listening = false

    init {
        channel.setMethodCallHandler { call, result ->
            when (call.method) {
                "start" -> {
                    listening = true
                    result.success(mapOf("canPin" to canPin(), "chosen" to chosen)); chosen = null
                }
                "show" -> { show((call.arguments as? List<*>).orEmpty().mapNotNull(ShortcutDesktop::of)); result.success(null) }
                "pin" -> result.success(ShortcutDesktop.of(call.arguments)?.let(::pin) ?: false)
                else -> result.notImplemented()
            }
        }
    }

    fun dispose() = channel.setMethodCallHandler(null)

    /** An intent of [open], once: Android keeps the activity's intent and would show it again. */
    fun receive(intent: Intent?) {
        if (intent == null || !intent.hasExtra(DESKTOP)) return
        val id = ShortcutDesktop.chosen(try { intent.getStringExtra(DESKTOP) } catch (_: RuntimeException) { null })
        intent.removeExtra(DESKTOP)
        if (id == null || intent.flags and Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY != 0) return
        if (listening) channel.invokeMethod("chosen", id) else chosen = id
    }

    private fun canPin() = try { manager?.isRequestPinShortcutSupported == true } catch (_: RuntimeException) { false }

    private fun show(desktops: List<ShortcutDesktop>) {
        val shortcuts = manager ?: return
        // Refused while the phone is locked for the first time, or asked too often: the icon keeps what it had.
        try {
            val room = minOf(SHOWN, shortcuts.maxShortcutCountPerActivity)
            shortcuts.dynamicShortcuts = desktops.take(room).mapIndexed { rank, desktop -> info(desktop, rank) }
            // One on the home screen follows its desktop's new name.
            val named = desktops.drop(room).associateBy { it.id }
            val renamed = shortcuts.pinnedShortcuts.mapNotNull { old -> named[old.id]?.takeIf { it.name != old.shortLabel?.toString() } }
            if (renamed.isNotEmpty()) shortcuts.updateShortcuts(renamed.map { info(it, 0) })
        } catch (_: RuntimeException) { }
    }

    private fun pin(desktop: ShortcutDesktop): Boolean = try {
        canPin() && manager?.requestPinShortcut(info(desktop, 0), null) == true
    } catch (_: RuntimeException) { false }

    private fun info(desktop: ShortcutDesktop, rank: Int): ShortcutInfo = ShortcutInfo.Builder(activity, desktop.id)
        .setShortLabel(desktop.name).setLongLabel(desktop.name).setRank(rank)
        .setIcon(Icon.createWithResource(activity, R.mipmap.shortcut_desktop))
        .setIntent(open(activity, desktop.id)).build()

    companion object {
        /** What launchers show of an app at once. */
        private const val SHOWN = 4
        internal const val DESKTOP = "me.totb.multitap_client.DESKTOP"

        /** The launcher's own intent with the desktop in it, as AndroidShare.handOver: it finds the window that is open. */
        internal fun open(context: Context, id: String): Intent = Intent(context, MainActivity::class.java)
            .setAction(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER).putExtra(DESKTOP, id)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP)
    }
}
