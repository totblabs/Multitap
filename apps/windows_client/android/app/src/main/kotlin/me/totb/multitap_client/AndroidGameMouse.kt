package me.totb.multitap_client

import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Build
import android.os.Handler
import android.os.SystemClock
import android.util.Log
import android.view.Display
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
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
 * "keep" {left, top, right, bottom} in pixels of the Flutter view, or null, on
 * the same channel (pointer-keep-v1, KeptPointer.kt): while a desktop is shown,
 * there, the app keeps Android's pointer captured from the mouse's
 * first movement on and moves one of its own, so that Android's bars and side
 * panels do not come out at the edges of the screen. Both captures above go on
 * from it and fall back to it. A touchpad too from Android 17 on, which goes on
 * reading it while the pointer is captured and says movement, clicks, taps, drags
 * and scrolling as a mouse does (what a pinch or three fingers mean is not said
 * then, and Android itself does nothing of it either). Before that a captured
 * touchpad says only where its fingers are, and its gestures are Android's: its
 * first event gives the pointer back, and the next one of a mouse keeps it again.
 * Not kept in a split screen or a window of its own (the pointer has to
 * reach the others), while Android's keyboard is on the screen (a window of its
 * own too), on a TV, and before Android 12: no mouse can be plugged into an
 * emulator there, so it has never been seen to work (tools/android-device-qa).
 *
 * Main thread only. Under 마우스 잠금 touchpads deliver absolute positions and
 * move nothing before Android 17; a finger or a pen on the screen ends capture in Dart.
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
    private var padLies = PadTurn.NONE
    private var padButtons = 0
    private val padWait = TouchpadWait()
    // Under any capture: what the mice hold down together.
    private val mice = MiceButtons()
    private val heldTimeout = Runnable { heldAnswer("refused") }
    // pointer-keep-v1: wanted, asked of Android for this view, and where the mouse was then.
    private var keep = false
    private var keepAsked: View? = null
    private var keepNotBefore = 0L
    private var keepX = 0f
    private var keepY = 0f
    private var fromPad = false
    // The touchpad that moved Android's pointer last, 0: none. It is there although no mouse is ([mousePresent] leaves out
    // what is built in, as a keyboard cover's may be).
    private var padSeen = 0
    private var giving = false
    // What a press that Android began while it was asked holds down, and what the mouse held down under the last capture.
    private var early = 0
    // What [isPad] asked Android last: once for each device, not for each of its events.
    private var askedDevice = 0
    private var askedIsPad = false
    private var capturedButtons = 0
    // pad-frame-v1: how the axes of each touchpad lie on each side the screen can be on, what strokes showed otherwise than the rule
    // at an earlier time, and the last one asked for.
    private val frames = HashMap<String, PadFrame>()
    private val framesKept by lazy { activity.getSharedPreferences("multitap.pad-frames", Context.MODE_PRIVATE) }
    private var frame: PadFrame? = null
    private var frameKey = ""
    private var frameDevice = 0
    private var frameRotation = 0
    private val panel by lazy { activity.getSystemService(DisplayManager::class.java)?.getDisplay(Display.DEFAULT_DISPLAY) }
    private val gesture = OneGesture()
    // The last event of a finger or a pen that the window got, to cancel its gesture with.
    private var drawn: MotionEvent? = null
    private val kept = AndroidKeptPointer(activity, { event -> give { activity.dispatchTouchEvent(event) } }, { event -> give { activity.dispatchGenericMotionEvent(event) } }, ::endDrawn)
    // Android did not answer: an answer that comes later is still seen to (captureChanged).
    private val keepTimeout = Runnable { keepAsked?.let { keepAsked = null; heldStray = it; keepNotBefore = SystemClock.uptimeMillis() + KEEP_REST_MS } }
    private val keepLook = object : Runnable {
        override fun run() { if (!kept.shown) return; if (!mayKeep()) { unkeep(); return }; kept.look(); main.postDelayed(this, LOOK_MS) }
    }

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
        // Before it and after it the window hears the buttons from Android's own pointer.
        mice.clear()
        val stray = heldStray ?: keepAsked
        heldStray = null
        keepAsked = null
        main.removeCallbacks(keepTimeout)
        if (!has && kept.shown) {
            // Whatever took it may take it again at once: not before a moment.
            keepNotBefore = SystemClock.uptimeMillis() + KEEP_REST_MS
            kept.stop()
        }
        if (heldPending != null || held != null) {
            if (has) heldGranted() else if (held != null) heldEnd("focus") else heldAnswer("refused")
            return
        }
        if (has && stray != null && pending == null && capture == null) {
            // Android answers a request of pointer-keep-v1, or one that was given up before it answered:
            // nobody else would read that pointer or give it back.
            if (!keepOn(stray, early)) drop(stray)
            early = 0
            return
        }
        if (has) granted()
        else if (capture != null) end("focus")
        else answer(0)
    }

    private fun granted() {
        if (pending == null) return
        // The buttons down now. The window does not see all of them while the pointer is the app's own.
        if (!kept.shown) capturedButtons = buttons
        kept.stop()
        val now = nowUs()
        val reading = device?.takesInput(now) == true
        capture = GameMouseCapture(if (reading) device else null, capturedButtons) { event -> media.pointerInput(event) }
        view?.let { atOnce(it, true) }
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
        // A button still held was let go of on the desktop just now: it is no new press, which would lock the mouse again.
        if (!keepOn(target, capturedButtons)) drop(target)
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
                val at = (call.arguments as? List<*>)?.map { (it as? Number)?.toFloat() }
                heldAnswer("busy")
                // The application shows its cursor again: the app's pointer goes on where that one is, not where it was before the game.
                if (held != null && at?.size == 2) pointerAt(at[0], at[1])
                heldLetGo()
                result.success(null)
            }
            "keep" -> {
                val at = (call.arguments as? List<*>)?.map { (it as? Number)?.toInt() ?: 0 }
                keep = at?.size == 4
                if (at?.size == 4) kept.inside.set(at[0], at[1], at[2], at[3]) else unkeep()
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
        // A press on the app's own pointer is cancelled, as Android does it with one on its own: it goes on in the capture.
        kept.stop()
        pad = null
        padButtons = 0
        padWait.done()
        held = HeldMouseCapture({ event -> media.pointerInput(event) }) { mask -> heldChannel.invokeMethod("buttons", mask) }
        heldView?.let { atOnce(it, true) }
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
        // What is held down stays down on the desktop, and the press goes on there: Dart knows it by its button.
        if (keepOn(target, 0)) return
        // A request Android has not answered yet cannot be taken back (before Android 12 a release
        // without the capture does nothing): its answer is seen to in captureChanged.
        if (!target.hasPointerCapture()) heldStray = target
        drop(target)
    }

    /** Where the app's pointer goes on, in pixels of the Flutter view. */
    private fun pointerAt(x: Float?, y: Float?) {
        val target = heldView ?: return
        if (x == null || y == null) return
        val place = IntArray(2)
        target.getLocationInWindow(place)
        keepX = x + place[0]
        keepY = y + place[1]
    }

    /**
     * A game's mouse does not wait for the screen: Android gives an app the mouse's movement once for each picture of the
     * screen (up to 16 ms later) unless it asks for every report as it comes. Only while a game has the mouse: the app's own
     * pointer is drawn with the pictures anyway.
     */
    private fun atOnce(target: View, on: Boolean) {
        if (Build.VERSION.SDK_INT >= 30) target.requestUnbufferedDispatch(if (on) InputDevice.SOURCE_CLASS_TRACKBALL else InputDevice.SOURCE_CLASS_NONE)
    }

    // --- pointer-keep-v1 ---

    /** Nobody has the pointer, and nobody asked for it. */
    private fun free() = held == null && heldPending == null && capture == null && pending == null && !kept.shown

    private fun mayKeep() = keep && Build.VERSION.SDK_INT >= 31 && (mouse != false || padSeen != 0) && activity.hasWindowFocus() && !activity.isInMultiWindowMode &&
        !activity.televisionMode && !keyboardShown()

    private fun keyboardShown(): Boolean {
        val insets = activity.window.decorView.rootWindowInsets ?: return false
        return Build.VERSION.SDK_INT >= 30 && insets.isVisible(WindowInsets.Type.ime())
    }

    /**
     * MainActivity: a pointer event as Android gave it, before anything reads it. The first movement of a mouse or a
     * touchpad without a button down asks for the pointer: a press that has begun stays Android's to its end.
     */
    fun ordinary(event: MotionEvent) {
        if (giving || !keep || !event.isFromSource(InputDevice.SOURCE_MOUSE)) return
        // Android calls a touchpad's tool a finger (AndroidTouchpad.kt).
        val pad = event.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER
        if (pad && !padIsRead(Build.VERSION.SDK_INT) || !pad && event.getToolType(0) != MotionEvent.TOOL_TYPE_MOUSE) return
        if (event.actionMasked != MotionEvent.ACTION_HOVER_MOVE || event.buttonState != 0) return
        // Which way a touchpad's finger goes, to compare with what the capture says of it. Until one stroke has borne out how its axes
        // lie, the pointer is asked for as soon as that way is plain.
        var plain = true
        if (pad) { padSeen = event.deviceId; padFrame(event.deviceId).let { it.ordinary(event.x, event.y, event.eventTime); plain = it.sure || it.plain } }
        keepX = event.x
        keepY = event.y
        if (!plain || keepAsked != null || !free() || event.eventTime < keepNotBefore || !mayKeep()) return
        val target = flutterView(activity.window.decorView) ?: return
        if (!target.hasFocus()) target.requestFocus()
        heldStray = null
        fromPad = false
        early = 0
        keepAsked = target
        target.setOnCapturedPointerListener { _, captured -> captured(captured) }
        target.requestPointerCapture()
        main.postDelayed(keepTimeout, GRANT_MS)
        if (target.hasPointerCapture()) captureChanged(true)
    }

    /**
     * MainActivity: a touch event as Android gave it, before anything reads it. True: it goes no further, as a finger or a
     * pen that comes while a button of the kept mouse is down (OneGesture).
     */
    fun blocksTouch(event: MotionEvent): Boolean {
        if (giving) return false
        val action = event.actionMasked
        // Cancelled as the pointer comes to the app: the button is still down then.
        if (keepAsked != null && event.isFromSource(InputDevice.SOURCE_MOUSE) && action != MotionEvent.ACTION_CANCEL)
            early = if (action == MotionEvent.ACTION_UP) 0 else event.buttonState
        if (gesture.touch(action, kept.pressed)) return true
        drawn?.recycle()
        drawn = if (keep && action != MotionEvent.ACTION_UP && action != MotionEvent.ACTION_CANCEL) MotionEvent.obtainNoHistory(event) else null
        return false
    }

    /** The kept mouse presses: what a finger or a pen draws is cancelled for the window, as Android does it. */
    private fun endDrawn() {
        if (!gesture.pressed()) return
        val event = drawn ?: return
        drawn = null
        event.action = MotionEvent.ACTION_CANCEL
        try { give { activity.dispatchTouchEvent(event) } } finally { event.recycle() }
    }

    /** The same for a pen above the screen. That it went away is always heard. */
    fun blocksPen(event: MotionEvent): Boolean {
        if (giving || !kept.pressed || !event.isFromSource(InputDevice.SOURCE_CLASS_POINTER) || event.actionMasked == MotionEvent.ACTION_HOVER_EXIT) return false
        val tool = event.getToolType(0)
        return tool == MotionEvent.TOOL_TYPE_STYLUS || tool == MotionEvent.TOOL_TYPE_ERASER
    }

    /**
     * The app has the pointer and nobody else wants it: it is the app's own from here on. False where it is not to be kept.
     * [ignored]: buttons of a press that is over for the app (KeptPointer).
     */
    private fun keepOn(target: View, ignored: Int): Boolean {
        if (fromPad || !target.hasPointerCapture() || !mayKeep()) return false
        target.setOnCapturedPointerListener { _, captured -> captured(captured) }
        atOnce(target, false)
        kept.start(target, keepX, keepY, ignored)
        main.removeCallbacks(keepLook)
        main.postDelayed(keepLook, LOOK_MS)
        return true
    }

    /** Android's again. */
    private fun drop(target: View) {
        target.setOnCapturedPointerListener(null)
        atOnce(target, false)
        if (target.hasPointerCapture()) target.releasePointerCapture()
    }

    private fun unkeep() {
        if (!kept.shown) return
        kept.stop()
        main.removeCallbacks(keepLook)
        flutterView(activity.window.decorView)?.let(::drop)
    }

    private fun give(dispatch: () -> Unit) {
        giving = true
        try { dispatch() } finally { giving = false }
    }

    private fun keptInput(event: MotionEvent): Boolean {
        // Where a touchpad says only its fingers, its gestures are Android's; and once the sign-in ended nothing goes on.
        if (fromPad || !keep || !ClientAuthActivity.check()) { unkeep(); return true }
        if (!event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) return true
        val pad = isPad(event.deviceId)
        kept.input(event, mice.all, pad, if (pad) padTurn(event) ?: return true else PadTurn.NONE)
        kept.x?.let { keepX = it }
        kept.y?.let { keepY = it }
        return true
    }

    /**
     * A touchpad says that it is one beside being a mouse, captured or not. Where Android does not read a captured one, what comes
     * as movement is a mouse's, also of a keyboard that has both in one.
     */
    private fun isPad(device: Int): Boolean {
        if (!padIsRead(Build.VERSION.SDK_INT)) return false
        if (device != askedDevice) { askedDevice = device; askedIsPad = InputDevice.getDevice(device)?.supportsSource(InputDevice.SOURCE_TOUCHPAD) == true }
        return askedIsPad
    }

    /** How this touchpad's axes lie, as the panel is turned now (the app may be on another screen). An update of Android may change what strokes showed. */
    private fun padFrame(device: Int): PadFrame {
        val rotation = panel?.rotation ?: 0
        frame?.let { if (device == frameDevice && rotation == frameRotation) return it }
        val pad = InputDevice.getDevice(device)
        frameKey = "${pad?.descriptor}/$rotation/${Build.VERSION.INCREMENTAL}"
        frameDevice = device
        frameRotation = rotation
        return frames.getOrPut(frameKey) {
            val lies = PadFrame.lies(Build.MANUFACTURER, Build.VERSION.SDK_INT < 29 || pad?.isExternal != false, pad?.name.orEmpty())
            val known = framesKept.getString(frameKey, null)?.let { name -> PadTurn.entries.find { it.name == name } }
            PadFrame(if (lies) PadTurn.of(rotation) else PadTurn.NONE, known, PLAIN_DP * activity.resources.displayMetrics.density)
        }.also { frame = it }
    }

    /** How the axes of the touchpad lie that says [event], which is compared with what went before it. Null: the pointer is Android's again. */
    private fun padTurn(event: MotionEvent): PadTurn? {
        val frame = padFrame(event.deviceId)
        var back = false
        if (event.buttonState == 0 && (event.actionMasked == MotionEvent.ACTION_MOVE || event.actionMasked == MotionEvent.ACTION_HOVER_MOVE)) {
            var dx = event.x; var dy = event.y
            for (i in 0 until event.historySize) { dx += event.getHistoricalX(i); dy += event.getHistoricalY(i) }
            val turn = frame.turn; val said = frame.said
            back = frame.captured(dx, dy, event.eventTime)
            if (frame.said !== said) Log.i("Multitap", "touchpad: ${frame.said}")
            if (frame.turn != turn) framesKept.edit().putString(frameKey, frame.turn.name).apply()
        }
        media.padTurn = frame.code
        if (!back) return frame.turn
        unkeep()
        keepNotBefore = SystemClock.uptimeMillis() + PAD_REST_MS
        return null
    }

    /** The source a mouse's side button has as a key: a mouse's, while the app's own pointer stands for Android's. */
    fun keySource(event: KeyEvent) = if (kept.shown && event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) InputDevice.SOURCE_MOUSE else event.source

    /** The held capture ended here: Dart hears why. A request that still waited is answered instead. */
    private fun heldEnd(reason: String) {
        if (held == null) {
            heldAnswer(if (reason == "focus") "unfocused" else "refused")
            return
        }
        heldLetGo()
        heldChannel.invokeMethod("lost", reason)
    }

    /** The same under a game's capture, where nothing is compared. Null: it is no touchpad. */
    private fun padKnown(event: MotionEvent) = if (isPad(event.deviceId)) padFrame(event.deviceId).turn else null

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
                padKnown(event)?.let { turn -> val x = turn.x(dx, dy); dy = turn.y(dx, dy); dx = x }
            }
            MotionEvent.ACTION_SCROLL -> {
                wheel = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
                padKnown(event)?.let { wheel = it.y(event.getAxisValue(MotionEvent.AXIS_HSCROLL), wheel) }
            }
        }
        held.input(mice.all or padButtons, dx, dy, wheel, nowUs())
        schedule()
        return true
    }

    /** A touchpad under the held capture: where its fingers are, as the mouse a game takes (HeldTouchpad). */
    private fun touchpad(held: HeldMouseCapture, event: MotionEvent) {
        var pad = pad
        val turn = padFrame(event.deviceId).turn
        if (pad == null || padDevice != event.deviceId || padLies != turn) {
            val device = event.device
            val x = device?.getMotionRange(MotionEvent.AXIS_X, InputDevice.SOURCE_TOUCHPAD)
            val y = device?.getMotionRange(MotionEvent.AXIS_Y, InputDevice.SOURCE_TOUCHPAD)
            // How far a finger went is known only from the pad's own word of its size. That may come a moment
            // after the first finger; without it the pointer goes back to Android, where the touchpad works.
            if (x == null || y == null || !(x.resolution > 0f) || !(y.resolution > 0f)) {
                if (padWait.over(nowUs() / 1000)) heldEnd("touchpad")
                return
            }
            padWait.done()
            pad = HeldTouchpad(x.resolution, y.resolution, turn)
            this.pad = pad
            padDevice = event.deviceId
            padLies = turn
        }
        val fingers = List(event.pointerCount) { HeldTouchpad.Finger(event.getPointerId(it), event.getX(it), event.getY(it)) }
        for (step in pad.next(event.actionMasked, event.actionIndex, event.eventTime, event.buttonState, fingers)) {
            padButtons = step.buttons
            held.input(mice.all or padButtons, step.dx, step.dy, step.wheel, nowUs())
        }
        schedule()
    }

    private fun captured(event: MotionEvent): Boolean {
        fromPad = event.isFromSource(InputDevice.SOURCE_TOUCHPAD)
        // A cancel is Android's word on the capture or on the device, not on its buttons.
        if (event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE) && event.actionMasked != MotionEvent.ACTION_CANCEL) capturedButtons = mice.said(event.deviceId, event.buttonState)
        held?.let { return heldInput(it, event) }
        if (kept.shown) return keptInput(event)
        val capture = capture ?: return true
        // Under capture a mouse reports movement; a touchpad before Android 17 positions, which move nothing here.
        if (!event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) return true
        var dx = 0f; var dy = 0f; var wheel = 0f; var pan = 0f
        when (event.actionMasked) {
            // The press, release and scroll events of one report carry its
            // movement again: only the motion event's counts.
            MotionEvent.ACTION_MOVE, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP -> {
                dx = event.x; dy = event.y
                for (i in 0 until event.historySize) { dx += event.getHistoricalX(i); dy += event.getHistoricalY(i) }
                padKnown(event)?.let { turn -> val x = turn.x(dx, dy); dy = turn.y(dx, dy); dx = x }
            }
            MotionEvent.ACTION_SCROLL -> {
                wheel = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
                pan = event.getAxisValue(MotionEvent.AXIS_HSCROLL)
                padKnown(event)?.let { turn -> val x = turn.x(pan, wheel); wheel = turn.y(pan, wheel); pan = x }
            }
        }
        capture.input(mice.all, dx, dy, wheel, pan, nowUs())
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
        unkeep()
    }

    /** InputManager: a device came, went or changed. */
    fun devicesChanged() {
        val now = mousePresent()
        if (mouse != null && mouse != now) relative.invokeMethod("mouse", now)
        mouse = now
        val devices = InputDevice.getDeviceIds().toSet()
        if (padSeen !in devices) padSeen = 0
        askedDevice = 0
        frame = null
        if (!now && padSeen == 0) unkeep()
        released(devices)
    }

    /** Only [devices] are left: what one that went away in a press held down is let go of. */
    private fun released(devices: Set<Int>) {
        var gone = mice.only(devices)
        if (pad != null && padDevice !in devices) {
            pad = null
            gone = gone || padButtons != 0
            padButtons = 0
        }
        if (!gone) return
        capturedButtons = mice.all
        held?.input(mice.all or padButtons, 0f, 0f, 0f, nowUs())
        capture?.input(mice.all, 0f, 0f, 0f, 0f, nowUs())
        kept.held(mice.all)
        schedule()
    }

    fun dispose() {
        keep = false
        answer(0)
        letGo()
        heldAnswer("busy")
        heldLetGo()
        unkeep()
        kept.dispose()
        drawn?.recycle()
        drawn = null
        main.removeCallbacks(keepTimeout)
        main.removeCallbacks(keepLook)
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
        /** After Android took the pointer back or did not give it, it is not asked for again before this. */
        const val KEEP_REST_MS = 1000L
        /** How often the arrow is set right by what Flutter shows under a mouse that rests. */
        const val LOOK_MS = 100L

        // pad-frame-v1: so far Android's own pointer has to go to show which way a finger does; and how long it stays Android's after
        // strokes that said another way than the rule.
        const val PLAIN_DP = 8f
        const val PAD_REST_MS = 200L
    }
}
