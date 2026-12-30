package me.totb.multitap_client

import android.os.Build
import android.os.Handler
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import io.flutter.embedding.android.FlutterView
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel

/**
 * 게임 마우스 on Android: Android's pointer capture feeds the virtual USB
 * mouse or moveRelative (GameMouse.kt, JVM-tested). Dart decides when
 * (lib/data/relative_mouse.dart, lib/android/android_remote.dart), over the
 * Windows runner's channels:
 *
 * "multitap/relative-mouse": "engage" takes the window's pointer capture and
 * answers once Android granted it (0 refused, 1 moveRelative, 2 the virtual
 * USB mouse); "release" lets go; "armKey" {bool} keeps Ctrl+Alt+Shift+Z here;
 * "mouse" says whether a mouse is connected. Native "released" {reason}:
 * capture ended here ("focus": Android took it back or the app left the
 * front; "lost": the VM stopped reading the virtual mouse); "toggle": the key;
 * "mouse" {bool}: a mouse came or the last one left.
 *
 * "multitap/game-mouse-usb": "attached" {device}, "detached", "frame" (answered
 * "ok", "older" or "invalid"); native "send" (a frame for the relay) and
 * "confirmed" (a Host that reads ahead), as usb_game_mouse.dart expects.
 *
 * "multitap/held-mouse" (pointer-hold-v1, where nothing is turned on and the
 * mouse is always sent the way games take it; lib/android/android_held_mouse.dart):
 * "take" asks Android for the pointer and answers "taken", "refused" (Android
 * did not give it), "unfocused" (the window does not have the focus: not asked)
 * or "busy" (another request waits: not asked); "letGo" gives it back. While
 * taken, movement and the wheel go as moveRelative and a wheel without a place,
 * and native "buttons" {mask} says the five buttons as they are: Dart answers
 * for them (HeldMouse.kt). Native "lost" {reason}: the capture ended here
 * ("focus" as above; "touchpad": a touchpad that does not say how large it is,
 * which cannot be turned into movement).
 *
 * Main thread only. Under 마우스 잠금 touchpads deliver absolute positions and
 * move nothing; a finger or a pen on the screen ends capture in Dart.
 */
class AndroidGameMouse internal constructor(
    private val activity: MainActivity,
    engine: FlutterEngine,
    private val media: AndroidMedia,
) {
    private val main = Handler(activity.mainLooper)
    private val relative = MethodChannel(engine.dartExecutor.binaryMessenger, "multitap/relative-mouse")
    private val usb = MethodChannel(engine.dartExecutor.binaryMessenger, "multitap/game-mouse-usb")
    private val heldChannel = MethodChannel(engine.dartExecutor.binaryMessenger, "multitap/held-mouse")
    private var device: GameMouseDevice? = null
    private var capture: GameMouseCapture? = null
    private var view: View? = null
    private var pending: MethodChannel.Result? = null
    private var armed = false
    private var keyHeld = false
    // The mouse's buttons as the window last saw them: held ones stay out of the capture until let go.
    private var buttons = 0
    private var mouse: Boolean? = null
    private val wake = Runnable { tick() }
    private val timeout = Runnable { answer(0) }
    // pointer-hold-v1: the capture taken without anything turned on, its request, and what the
    // mouse and a touchpad each hold down under it.
    private var held: HeldMouseCapture? = null
    private var heldPending: MethodChannel.Result? = null
    private var heldView: View? = null
    // The view of a take that was given up while Android had not answered it.
    private var heldStray: View? = null
    private var pad: HeldTouchpad? = null
    private var padDevice = 0
    private var mouseButtons = 0
    private var padButtons = 0
    private val heldTimeout = Runnable { heldAnswer("refused") }

    init {
        relative.setMethodCallHandler(::relativeCall)
        usb.setMethodCallHandler(::usbCall)
        heldChannel.setMethodCallHandler(::heldCall)
    }

    private fun relativeCall(call: MethodCall, result: MethodChannel.Result) {
        when (call.method) {
            "engage" -> engage(result)
            "release" -> {
                answer(0)
                letGo()
                result.success(null)
            }
            "armKey" -> {
                armed = call.arguments == true
                result.success(null)
            }
            "mouse" -> result.success(mousePresent().also { mouse = it })
            else -> result.notImplemented()
        }
    }

    private fun usbCall(call: MethodCall, result: MethodChannel.Result) {
        when (call.method) {
            "attached" -> {
                val id = (call.arguments as? Number)?.toInt()
                if (id == null || id < 1 || id > 255) { result.error("invalid_arguments", "Expected a device number.", null); return }
                device = GameMouseDevice(id) { bytes -> usb.invokeMethod("send", bytes) }
                result.success(null)
            }
            "detached" -> {
                device = null
                if (capture?.usb == true) end("lost")
                result.success(null)
            }
            "frame" -> {
                val bytes = call.arguments as? ByteArray
                val device = device
                if (bytes == null || device == null) { result.success("invalid"); return }
                val was = device.confirmed
                val seen = device.frame(bytes, nowUs())
                if (!was && device.confirmed) usb.invokeMethod("confirmed", null)
                if (capture?.device === device) schedule()
                result.success(when (seen) {
                    GameMouseDevice.Seen.OK -> "ok"
                    GameMouseDevice.Seen.OLDER_HOST -> "older"
                    GameMouseDevice.Seen.INVALID -> "invalid"
                })
            }
            else -> result.notImplemented()
        }
    }

    private fun engage(result: MethodChannel.Result) {
        val current = capture
        if (current != null) { result.success(if (current.usb) 2 else 1); return }
        if (pending != null || heldPending != null || held != null || !activity.hasWindowFocus()) { result.success(0); return }
        // Captured events go to the focused view: Flutter's own.
        val target = flutterView(activity.window.decorView)
        if (target == null) { result.success(0); return }
        if (!target.hasFocus()) target.requestFocus()
        pending = result
        view = target
        target.setOnCapturedPointerListener { _, event -> captured(event) }
        target.requestPointerCapture()
        main.postDelayed(timeout, GRANT_MS)
        if (target.hasPointerCapture()) granted()
    }

    /** MainActivity.onPointerCaptureChanged. */
    fun captureChanged(has: Boolean) {
        val stray = heldStray
        heldStray = null
        if (heldPending != null || held != null) {
            if (has) heldGranted() else if (held != null) heldEnd("focus") else heldAnswer("refused")
            return
        }
        if (has && stray != null && pending == null && capture == null) {
            // Android answers a request that was given up before it answered: nobody would read
            // that pointer or give it back, so it goes back at once.
            stray.releasePointerCapture()
            return
        }
        if (has) granted()
        else if (capture != null) end("focus")
        else answer(0)
    }

    private fun granted() {
        if (pending == null) return
        val now = nowUs()
        val reading = device?.takesInput(now) == true
        capture = GameMouseCapture(if (reading) device else null, buttons) { event -> media.pointerInput(event) }
        schedule()
        answer(if (reading) 2 else 1)
    }

    /** Answers a waiting engage; a refusal lets go of what it took. */
    private fun answer(path: Int) {
        val result = pending ?: return
        pending = null
        main.removeCallbacks(timeout)
        if (path == 0) letGo()
        result.success(path)
    }

    /** Lets go without telling Dart: what is pending goes, every button goes up. */
    private fun letGo() {
        main.removeCallbacks(wake)
        capture?.end(nowUs())
        capture = null
        val target = view ?: return
        view = null
        target.setOnCapturedPointerListener(null)
        if (target.hasPointerCapture()) target.releasePointerCapture()
    }

    /** Capture ended here: Dart hears why. */
    private fun end(reason: String) {
        if (capture == null && pending == null) return
        answer(0)
        letGo()
        relative.invokeMethod("released", reason)
    }

    private fun heldCall(call: MethodCall, result: MethodChannel.Result) {
        when (call.method) {
            "take" -> take(result)
            "letGo" -> {
                heldAnswer("busy")
                heldLetGo()
                result.success(null)
            }
            else -> result.notImplemented()
        }
    }

    private fun take(result: MethodChannel.Result) {
        if (held != null) { result.success("taken"); return }
        if (heldPending != null || pending != null || capture != null) { result.success("busy"); return }
        // Android gives the pointer only to the window that has the focus: asked again once it has.
        if (!activity.hasWindowFocus()) { result.success("unfocused"); return }
        val target = flutterView(activity.window.decorView)
        if (target == null) { result.success("refused"); return }
        if (!target.hasFocus()) target.requestFocus()
        heldStray = null
        heldPending = result
        heldView = target
        target.setOnCapturedPointerListener { _, event -> captured(event) }
        target.requestPointerCapture()
        main.postDelayed(heldTimeout, GRANT_MS)
        if (target.hasPointerCapture()) heldGranted()
    }

    private fun heldGranted() {
        if (heldPending == null) return
        pad = null
        mouseButtons = 0
        padButtons = 0
        held = HeldMouseCapture({ event -> media.pointerInput(event) }) { mask -> heldChannel.invokeMethod("buttons", mask) }
        heldAnswer("taken")
    }

    /** Answers a waiting take; anything but "taken" lets go of what it took. */
    private fun heldAnswer(answer: String) {
        val result = heldPending ?: return
        heldPending = null
        main.removeCallbacks(heldTimeout)
        if (answer != "taken") heldLetGo()
        result.success(answer)
    }

    /** Gives the pointer back without telling Dart: movement that waits goes, the buttons stay Dart's. */
    private fun heldLetGo() {
        val was = held
        if (was != null) {
            main.removeCallbacks(wake)
            was.end(nowUs())
        }
        held = null
        pad = null
        // Only the view a take of this kind took: 마우스 잠금's own capture is not this one's to end.
        val target = heldView ?: return
        heldView = null
        target.setOnCapturedPointerListener(null)
        // A request Android has not answered yet cannot be taken back (before Android 12 a release
        // without the capture does nothing): its answer is seen to in captureChanged.
        if (target.hasPointerCapture()) target.releasePointerCapture() else heldStray = target
    }

    /** The held capture ended here: Dart hears why. A request that still waited is answered instead. */
    private fun heldEnd(reason: String) {
        if (held == null) {
            heldAnswer(if (reason == "focus") "unfocused" else "refused")
            return
        }
        heldLetGo()
        heldChannel.invokeMethod("lost", reason)
    }

    private fun heldInput(held: HeldMouseCapture, event: MotionEvent): Boolean {
        if (event.isFromSource(InputDevice.SOURCE_TOUCHPAD)) {
            touchpad(held, event)
            return true
        }
        if (!event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) return true
        // Android cancels what goes on as it takes the pointer back: that says nothing of the buttons.
        if (event.actionMasked == MotionEvent.ACTION_CANCEL) return true
        var dx = 0f; var dy = 0f; var wheel = 0f
        when (event.actionMasked) {
            // As in captured(): only the motion event's counts.
            MotionEvent.ACTION_MOVE, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP -> {
                dx = event.x; dy = event.y
                for (i in 0 until event.historySize) { dx += event.getHistoricalX(i); dy += event.getHistoricalY(i) }
            }
            MotionEvent.ACTION_SCROLL -> wheel = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
        }
        mouseButtons = event.buttonState and 0x1F
        held.input(mouseButtons or padButtons, dx, dy, wheel, nowUs())
        schedule()
        return true
    }

    /** A touchpad under the held capture: where its fingers are, as the mouse a game takes (HeldTouchpad). */
    private fun touchpad(held: HeldMouseCapture, event: MotionEvent) {
        var pad = pad
        if (pad == null || padDevice != event.deviceId) {
            val device = event.device
            val x = device?.getMotionRange(MotionEvent.AXIS_X, InputDevice.SOURCE_TOUCHPAD)
            val y = device?.getMotionRange(MotionEvent.AXIS_Y, InputDevice.SOURCE_TOUCHPAD)
            // How far a finger went is known only from the pad's own word of its size. Without it the
            // pointer goes back to Android, where the touchpad works.
            if (x == null || y == null || !(x.resolution > 0f) || !(y.resolution > 0f)) {
                heldEnd("touchpad")
                return
            }
            pad = HeldTouchpad(x.resolution, y.resolution)
            this.pad = pad
            padDevice = event.deviceId
        }
        val fingers = List(event.pointerCount) { HeldTouchpad.Finger(event.getPointerId(it), event.getX(it), event.getY(it)) }
        for (step in pad.next(event.actionMasked, event.actionIndex, event.eventTime, event.buttonState, fingers)) {
            padButtons = step.buttons
            held.input(mouseButtons or padButtons, step.dx, step.dy, step.wheel, nowUs())
        }
        schedule()
    }

    private fun captured(event: MotionEvent): Boolean {
        held?.let { return heldInput(it, event) }
        val capture = capture ?: return true
        // Under capture a mouse reports movement; a touchpad positions, which move nothing here.
        if (!event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) return true
        var dx = 0f; var dy = 0f; var wheel = 0f; var pan = 0f
        when (event.actionMasked) {
            // The press, release and scroll events of one report carry its
            // movement again: only the motion event's counts.
            MotionEvent.ACTION_MOVE, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP -> {
                dx = event.x; dy = event.y
                for (i in 0 until event.historySize) { dx += event.getHistoricalX(i); dy += event.getHistoricalY(i) }
            }
            MotionEvent.ACTION_SCROLL -> {
                wheel = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
                pan = event.getAxisValue(MotionEvent.AXIS_HSCROLL)
            }
        }
        capture.input(event.buttonState, dx, dy, wheel, pan, nowUs())
        schedule()
        return true
    }

    private fun schedule() {
        main.removeCallbacks(wake)
        val held = held
        if (held != null) {
            // Nothing to watch here but movement that waits for its turn.
            val at = held.wake() ?: return
            main.postDelayed(wake, ((at - nowUs() + 999) / 1000).coerceIn(0, TICK_MS))
            return
        }
        val capture = capture ?: return
        val at = capture.wake()
        val delay = if (at == null) TICK_MS else ((at - nowUs() + 999) / 1000).coerceIn(0, TICK_MS)
        main.postDelayed(wake, delay)
    }

    private fun tick() {
        val held = held
        if (held != null) {
            held.tick(nowUs())
            schedule()
            return
        }
        val capture = capture ?: return
        if (!capture.tick(nowUs())) { end("lost"); return }
        schedule()
    }

    /** MainActivity.dispatchKeyEvent: Ctrl+Alt+Shift+Z (both its down and its up) stays here while armed. */
    fun key(event: KeyEvent): Boolean {
        if (event.keyCode != KeyEvent.KEYCODE_Z) return false
        if (event.action == KeyEvent.ACTION_UP && keyHeld) { keyHeld = false; return true }
        if (!armed || event.action != KeyEvent.ACTION_DOWN || !event.isCtrlPressed || !event.isAltPressed || !event.isShiftPressed) return false
        keyHeld = true
        if (event.repeatCount == 0) relative.invokeMethod("toggle", null)
        return true
    }

    /** MainActivity's dispatch of an ordinary (uncaptured) event: a mouse's buttons. */
    fun observe(event: MotionEvent) {
        if (event.isFromSource(InputDevice.SOURCE_MOUSE)) buttons = event.buttonState and 0x1F
    }

    /** The window lost focus or the app left the front. */
    fun background() {
        end("focus")
        heldEnd("focus")
    }

    /** InputManager: a device came, went or changed. */
    fun devicesChanged() {
        val now = mousePresent()
        if (mouse != null && mouse != now) relative.invokeMethod("mouse", now)
        mouse = now
    }

    fun dispose() {
        answer(0)
        letGo()
        heldAnswer("busy")
        heldLetGo()
        device = null
        relative.setMethodCallHandler(null)
        usb.setMethodCallHandler(null)
        heldChannel.setMethodCallHandler(null)
    }

    private fun mousePresent() = InputDevice.getDeviceIds().any { id ->
        val device = InputDevice.getDevice(id)
        // Also the mouse this app has captured: Android gives it another source meanwhile.
        device != null && !device.isVirtual && pointsOrIsCaptured(device.sources) &&
            (Build.VERSION.SDK_INT < 29 || device.isExternal)
    }

    private fun flutterView(view: View): View? {
        if (view is FlutterView) return view
        if (view is ViewGroup) for (i in 0 until view.childCount) flutterView(view.getChildAt(i))?.let { return it }
        return null
    }

    private fun nowUs() = SystemClock.elapsedRealtimeNanos() / 1000

    companion object {
        /** Android grants capture within a frame or two; longer is a refusal. */
        const val GRANT_MS = 500L
        /** The liveness check while held (the Windows window timer's pace). */
        const val TICK_MS = 16L
    }
}
