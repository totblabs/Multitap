package me.totb.multitap_client

import android.app.Activity
import android.content.ComponentName
import android.content.pm.PackageManager
import android.os.Build
import android.view.WindowManager

/**
 * The keys Android acts on by itself (Alt+Tab, Alt+F4 on a Samsung desktop, the Windows key) come to this window while a desktop has
 * the keyboard, and go back to Android the moment it has not (AndroidMedia's capture: the window lost its focus, the app was left, the
 * person let go of the input).
 *
 * Android has a way of its own from Android 16 QPR2 (API 36.1) on: WindowManager.LayoutParams.setKeyboardCaptureEnabled with the
 * permission CAPTURE_KEYBOARD. The app is built against API 36, so it is looked up. Before that only Samsung lets an app have the
 * Windows key (SemWindowManager.requestMetaKeyEvent, what Moonlight uses too); Alt+Tab stays Android's there. A newer Samsung is asked
 * both ways: that Android has its way does not say that Samsung's desktop goes by it.
 */
class AndroidSystemKeys internal constructor(private val ways: List<Way>) {
    constructor(activity: Activity) : this(listOf(AndroidCapture(activity), SamsungMetaKey(activity)))

    internal interface Way {
        val code: Int
        /** False: this device does not have it, or refused. */
        fun set(on: Boolean): Boolean
    }

    @Volatile private var held: List<Way>? = null

    /** Any thread. The ways that were taken, for the diagnostics: Android's 1, Samsung's 2, both 3, none 0. */
    val code: Int get() = held?.sumOf { it.code } ?: 0

    /** Main thread. */
    fun capture(on: Boolean) {
        val taken = held
        if (!on) {
            held = null
            taken?.forEach { it.set(false) }
        } else if (taken == null) held = ways.filter { it.set(true) }
    }

    private class AndroidCapture(private val activity: Activity) : Way {
        override val code = 1
        private val setter = if (Build.VERSION.SDK_INT < 36) null else try {
            WindowManager.LayoutParams::class.java.getMethod("setKeyboardCaptureEnabled", Boolean::class.javaPrimitiveType)
        } catch (_: NoSuchMethodException) { null }

        override fun set(on: Boolean): Boolean {
            val method = setter ?: return false
            // Without the permission Android keeps the keys and says nothing.
            if (activity.checkSelfPermission("android.permission.CAPTURE_KEYBOARD") != PackageManager.PERMISSION_GRANTED) return false
            return try {
                val attributes = activity.window.attributes
                method.invoke(attributes, on)
                activity.window.attributes = attributes
                true
            } catch (_: ReflectiveOperationException) { false }
        }
    }

    private class SamsungMetaKey(private val activity: Activity) : Way {
        override val code = 2

        override fun set(on: Boolean): Boolean {
            if (!Build.MANUFACTURER.equals("samsung", ignoreCase = true)) return false
            return try {
                val type = Class.forName("com.samsung.android.view.SemWindowManager")
                val manager = type.getMethod("getInstance").invoke(null) ?: return false
                type.getDeclaredMethod("requestMetaKeyEvent", ComponentName::class.java, Boolean::class.javaPrimitiveType)
                    .invoke(manager, activity.componentName, on)
                true
            } catch (_: ReflectiveOperationException) { false } catch (_: SecurityException) { false }
        }
    }
}
