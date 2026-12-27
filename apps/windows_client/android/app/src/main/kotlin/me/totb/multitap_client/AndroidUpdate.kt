package me.totb.multitap_client

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageInfo
import android.content.pm.PackageInstaller
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel
import java.io.File
import java.util.Collections
import java.util.concurrent.Executors
import java.util.UUID

private class UpdateError(val code: String) : Exception(code)

/**
 * In-app update hand-off. Dart downloads the configured server's catalog APK
 * into app-private cache and checks its size and SHA-256; this class checks
 * package, split, version and signer, copies exactly the hashed bytes into a
 * PackageInstaller session and commits it. Android always shows its own
 * install confirmation (user action required); nothing installs silently.
 */
class AndroidUpdate(private val activity: MainActivity, engine: FlutterEngine) {
    private val channel = MethodChannel(engine.dartExecutor.binaryMessenger, "multitap/android/update")
    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private val action = "${activity.packageName}.UPDATE_STATUS"
    private val permission = "${activity.packageName}.UPDATE_STATUS_PERMISSION"
    // A late old view can never download/discard a newer Activity's APK. In the cache: Android
    // may clear it when it needs the space, and the download then starts again.
    private val directory = File(activity.cacheDir, "updates/${UUID.randomUUID()}")
    private val ownership = AndroidUpdateOwnership.shared()
    @Volatile private var disposed = false
    // A confirmation that arrives while the person is in another app opens when this
    // activity is in front again (Android 10+ refuses a background start silently).
    private val confirms = AndroidUpdateConfirmGate<Intent>()

    // Only this app (signature permission, and not exported on Android 13+)
    // can deliver a status: a forged one could otherwise launch any intent.
    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (intent.action != action) return
            val id = intent.getIntExtra(PackageInstaller.EXTRA_SESSION_ID, -1)
            if (!ownership.accepts(id)) return
            val status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE)
            if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                val confirm = if (Build.VERSION.SDK_INT >= 33) {
                    intent.getParcelableExtra(Intent.EXTRA_INTENT, Intent::class.java)
                } else {
                    @Suppress("DEPRECATION") intent.getParcelableExtra(Intent.EXTRA_INTENT)
                }
                if (confirm != null && !confirms.arrived(id, confirm)) return
                openConfirm(id, confirm)
                return
            }
            finish(id, AndroidUpdatePolicy.statusCode(status))
        }
    }

    private fun openConfirm(id: Int, confirm: Intent?) {
        var opened = false
        try {
            if (confirm == null) throw IllegalStateException()
            activity.startActivity(confirm)
            opened = true
        } catch (_: Exception) {
            try {
                if (ownership.abort(id) { activity.packageManager.packageInstaller.abandonSession(id) }) {
                    if (!disposed) channel.invokeMethod("installStatus", mapOf("status" to "installer_start_failed"))
                }
            } catch (_: Exception) {
                // OS state remains unverified: do not release another install into this session.
                if (!disposed && ownership.accepts(id)) {
                    channel.invokeMethod("installStatus", mapOf("status" to "installer_state_unverified"))
                }
            }
        }
        // A step, not a result: Android's confirmation is open and waits for the person.
        if (opened && !disposed) channel.invokeMethod("installStatus", mapOf("status" to "confirm_opened"))
    }

    /** The activity is in front: a confirmation kept while it was not opens now. */
    fun resumed() {
        val (id, confirm) = confirms.resumed() ?: return
        if (!disposed && ownership.accepts(id)) openConfirm(id, confirm)
    }

    fun paused() = confirms.paused()

    init {
        val filter = IntentFilter(action)
        if (Build.VERSION.SDK_INT >= 33) {
            activity.registerReceiver(receiver, filter, permission, null, Context.RECEIVER_NOT_EXPORTED)
        } else {
            activity.registerReceiver(receiver, filter, permission, null)
        }
        // Do not sweep sessions of another Activity/process. Retired in-process ownership
        // is cleaned by exact recorded session ID when a new mutable request arrives.
        channel.setMethodCallHandler(::call)
        folders += directory.name
        // What an app that was ended in the middle of a download could not remove.
        worker.execute { AndroidUpdatePolicy.sweep(checkNotNull(directory.parentFile)) { it in folders } }
    }

    private fun finish(id: Int, code: String) {
        if (!ownership.finish(id)) return
        if (!disposed) channel.invokeMethod("installStatus", mapOf("status" to code))
    }

    private fun versionCode(info: PackageInfo): Long =
        if (Build.VERSION.SDK_INT >= 28) info.longVersionCode else @Suppress("DEPRECATION") info.versionCode.toLong()

    private fun signers(info: PackageInfo?): Set<String> {
        if (info == null) return emptySet()
        val signatures = if (Build.VERSION.SDK_INT >= 28) {
            info.signingInfo?.apkContentsSigners
        } else {
            @Suppress("DEPRECATION") info.signatures
        }
        return signatures?.map { AndroidUpdatePolicy.hex(it.toByteArray()) }?.toSet() ?: emptySet()
    }

    // AndroidUpdatePolicy.signerFlags: an archive on Android 9 and 10 needs GET_SIGNATURES too.
    @Suppress("DEPRECATION")
    private fun flags(archive: Boolean = false): Int {
        val wanted = AndroidUpdatePolicy.signerFlags(Build.VERSION.SDK_INT, archive)
        return (if (wanted.signingCertificates) PackageManager.GET_SIGNING_CERTIFICATES else 0) or
            (if (wanted.signatures) PackageManager.GET_SIGNATURES else 0)
    }

    private fun installed(): PackageInfo = activity.packageManager.getPackageInfo(activity.packageName, flags())

    private fun retirePrevious() {
        try {
            ownership.recoverRetired { activity.packageManager.packageInstaller.abandonSession(it) }
        } catch (_: Exception) { throw UpdateError("installer_state_unverified") }
    }

    private fun call(call: MethodCall, result: MethodChannel.Result) {
        try {
            if (disposed) throw UpdateError("cancelled")
            when (call.method) {
                "abi" -> result.success(AndroidUpdatePolicy.installedAbi(versionCode(installed()), Build.SUPPORTED_ABIS.toList()))
                "directory" -> {
                    retirePrevious()
                    if (ownership.busy()) throw UpdateError("update_busy")
                    val dir = directory
                    if (!dir.isDirectory && !dir.mkdirs()) throw UpdateError("storage_failed")
                    // A previous, unfinished download never lingers, but for the one that goes on.
                    AndroidUpdatePolicy.empty(dir, call.argument<String>("keep"))
                    result.success(dir.canonicalPath)
                }
                "keepScreenOn" -> {
                    // A flag of the view: the window's own is the stream's (AndroidMedia).
                    activity.window.decorView.keepScreenOn = call.argument<Boolean>("on") == true
                    result.success(null)
                }
                "canInstall" -> result.success(activity.packageManager.canRequestPackageInstalls())
                "openInstallSettings" -> {
                    activity.startActivity(
                        Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:${activity.packageName}")),
                    )
                    result.success(true)
                }
                "discard" -> {
                    retirePrevious()
                    if (ownership.busy()) throw UpdateError("update_busy")
                    val file = File(call.argument<String>("path") ?: "")
                    if (AndroidUpdatePolicy.inside(directory, file)) file.delete()
                    result.success(null)
                }
                "install" -> install(call, result)
                else -> result.notImplemented()
            }
        } catch (error: UpdateError) {
            result.error(error.code, null, null)
        } catch (_: Exception) {
            result.error("installer_start_failed", null, null)
        }
    }

    private fun install(call: MethodCall, result: MethodChannel.Result) {
        retirePrevious()
        val request = AndroidUpdatePolicy.request(call.arguments, directory) ?: throw UpdateError("invalid_update")
        val lease = ownership.acquire() ?: throw UpdateError("update_busy")
        try {
            if (!activity.packageManager.canRequestPackageInstalls()) throw UpdateError("install_permission_required")
            worker.execute {
                var id = -1
                var failed = true
                var installer: PackageInstaller? = null
                try {
                    if (!ownership.owns(lease)) throw UpdateError("cancelled")
                    val activeInstaller = activity.packageManager.packageInstaller
                    installer = activeInstaller
                    val current = installed()
                    val archive = activity.packageManager.getPackageArchiveInfo(request.file.path, flags(archive = true))
                        ?: throw UpdateError("package_mismatch")
                    if (archive.packageName != activity.packageName || archive.versionName != request.version) {
                        throw UpdateError("package_mismatch")
                    }
                    if (!AndroidUpdatePolicy.acceptableVersionCode(versionCode(current), versionCode(archive))) {
                        throw UpdateError("not_newer")
                    }
                    if (!AndroidUpdatePolicy.signersAcceptable(signers(current), signers(archive))) {
                        throw UpdateError("package_mismatch")
                    }
                    val params = PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL).apply {
                        setAppPackageName(activity.packageName)
                        setSize(request.size)
                        setInstallReason(PackageManager.INSTALL_REASON_USER)
                        if (Build.VERSION.SDK_INT >= 31) {
                            setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_REQUIRED)
                        }
                    }
                    id = activeInstaller.createSession(params)
                    if (!ownership.bind(lease, id)) throw UpdateError("cancelled")
                    activeInstaller.openSession(id).use { open ->
                        val hashed = request.file.inputStream().use { input ->
                            open.openWrite("Multitap.apk", 0, request.size).use { output ->
                                // The dialog's bar: bytes written of the known size, about once a
                                // mebibyte and at the end. Nothing else in this hand-off has a measure.
                                var reported = 0L
                                val value = AndroidUpdatePolicy.copyVerified(input, output, request.size) { copied ->
                                    if (copied - reported >= 1024 * 1024 || copied == request.size) {
                                        reported = copied
                                        main.post {
                                            if (!disposed) {
                                                channel.invokeMethod("installProgress", mapOf("copied" to copied, "size" to request.size))
                                            }
                                        }
                                    }
                                }
                                open.fsync(output)
                                value
                            }
                        }
                        if (hashed != request.sha256) throw UpdateError("hash_mismatch")
                        val intent = Intent(action).setPackage(activity.packageName)
                        val pending = PendingIntent.getBroadcast(
                            activity, id, intent,
                            PendingIntent.FLAG_UPDATE_CURRENT or (if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0),
                        )
                        if (!ownership.runIfOwned(lease) { open.commit(pending.intentSender) }) {
                            throw UpdateError("cancelled")
                        }
                    }
                    failed = false
                    main.post { if (!disposed) result.success("handed_off") }
                } catch (error: Exception) {
                    var abandoned = true
                    if (id >= 0) try {
                        checkNotNull(installer).abandonSession(id)
                    } catch (_: Exception) { abandoned = false }
                    // A failed commit/abandon can leave OS state unknown. Keep its owner until
                    // an actual terminal callback or disposal, rather than admitting another install.
                    failed = abandoned
                    val code = if (!abandoned) "installer_state_unverified"
                        else (error as? UpdateError)?.code ?: "installer_start_failed"
                    main.post { if (!disposed) result.error(code, null, null) }
                } finally {
                    // Handed to the session, or failed: the downloaded copy is not kept.
                    ownership.workerFinished(lease, failed) { request.file.delete() }
                }
            }
        } catch (error: Exception) {
            ownership.workerFinished(lease, failed = true) { request.file.delete() }
            throw error
        }
    }

    fun dispose() {
        disposed = true
        confirms.clear()
        val session = ownership.session()
        if (session >= 0) try {
            ownership.abort(session) { activity.packageManager.packageInstaller.abandonSession(session) }
        } catch (_: Exception) { /* Exact pending OS state stays busy until independently abandoned. */ }
        ownership.dispose()
        try { activity.unregisterReceiver(receiver) } catch (_: Exception) {}
        activity.window.decorView.keepScreenOn = false
        // After an install that still reads its file.
        worker.execute {
            directory.deleteRecursively()
            folders -= directory.name
        }
        worker.shutdown()
    }

    private companion object {
        /** The download folders of this process, one of each owner: no other owner sweeps them. */
        val folders: MutableSet<String> = Collections.synchronizedSet(HashSet())
    }
}
