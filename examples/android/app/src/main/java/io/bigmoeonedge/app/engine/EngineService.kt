package io.bigmoeonedge.app.engine

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.os.IBinder
import android.os.PowerManager
import android.system.Os
import android.util.Log
import io.bigmoeonedge.app.R
import io.bigmoeonedge.app.data.AppPrefs
import io.bigmoeonedge.app.data.EngineLog
import io.bigmoeonedge.app.data.ModelManager
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.collect
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.launch
import java.io.BufferedReader
import java.io.File
import java.io.InputStreamReader
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

/**
 * The engine, as a process of its own: `libbmoe-server.so`, the same bmoe-server the desktop
 * runs, started from the app's native library directory with its data beside the app's files.
 * The app is then an HTTP client of it on loopback, like the web UI is on a desktop
 * (docs/application-framework.md). A process of its own is the crash boundary: a driver that
 * ends the engine ends this process, not the app.
 */
class ServerProcess(private val ctx: Context) {
    @Volatile var process: Process? = null
        private set

    /** The last lines the server wrote to stderr: what to show when it dies. */
    private val errTail = StringBuilder()

    /**
     * Start the server, always with [apiKey] required: loopback on a phone is reachable by every
     * installed app, and without a key any of them could read a conversation off the event stream.
     * With [share] it listens on every interface too. The key travels in a file only this app can
     * read (`--api-key-file`), never on the command line. [port] is the one the person chose, 0 for
     * the server's default; the server moves past it when it is in use and writes the port it took
     * to [ListenPort.file], which [onListening] is given once it is there. [onExit] runs once, on a
     * thread of its own, when the process ends.
     */
    fun start(
        share: Boolean,
        apiKey: String,
        port: Int,
        onListening: (port: Int) -> Unit,
        onExit: (code: Int, stderrTail: String) -> Unit,
    ) {
        val nativeDir = ctx.applicationInfo.nativeLibraryDir
        val dataDir = dataDir(ctx)
        // An earlier run's file would name a port that may be another program's by now.
        val portFile = ListenPort.file(ctx).apply { delete() }
        val argv = mutableListOf(
            ModelManager.serverPath(ctx),
            "--host", if (share) "0.0.0.0" else "127.0.0.1",
            "--port-fallback",
            "--port-file", portFile.absolutePath,
            "--data-dir", dataDir.absolutePath,
            "--models-dir", ModelManager.internalModelsDir(ctx).absolutePath,
            "--catalog", stageCatalog(ctx).absolutePath,
            "--api-key-file", writeKeyFile(ctx, apiKey).absolutePath,
            // A phone is a chat client: its conversations are plain chat, the agent is the
            // desktop's (docs/agent.md).
            "--chat-only",
        )
        if (port > 0) argv += listOf("--port", port.toString())
        // The web UI the server hands a browser on the network; on loopback only this app talks to it.
        stageWebUi(ctx)?.let { argv += listOf("--ui-dir", it.absolutePath) }
        // The other places a model can sit: the server lists what they hold and loads it in place.
        for (d in ModelManager.scanDirs(ctx)) argv += listOf("--scan-dir", d.absolutePath)

        val pb = ProcessBuilder(argv)
        pb.redirectErrorStream(false)
        // The engine's own directory first: the backends are modules there, and a module whose
        // driver library is missing is not loaded, which is how one APK runs on every phone. Then
        // the system directory, then the vendor one, and in that order. A process started from the
        // app links in the linker's default namespace, which may open a vendor library (the phone's
        // OpenCL, the DSP's libcdsprpc) only from a directory named on this path - a symlink to one
        // from anywhere else is refused, so without /vendor/lib64 here the OpenCL and Hexagon
        // modules fail to load and the engine says nothing. Last, it shadows nothing: a library the
        // system directory has is found there first.
        // How the backends are configured once found is the server's (server/platform.cpp).
        pb.environment()["LD_LIBRARY_PATH"] = "$nativeDir:/system/lib64:/vendor/lib64"
        // The one environment entry a backend documents it needs to find its own files: a DSP-side
        // library is resolved through this path and not the linker's. Set whatever backends are
        // present; where none reads it, it costs nothing.
        pb.environment()["ADSP_LIBRARY_PATH"] = nativeDir
        pb.directory(dataDir)
        val p = pb.start()
        process = p
        errTail.setLength(0)
        val log = EngineLog.open(ctx)
        thread(name = "bmoe-server-err") {
            try {
                BufferedReader(InputStreamReader(p.errorStream)).forEachLine { line ->
                    synchronized(errTail) {
                        errTail.append(line).append('\n')
                        if (errTail.length > 6000) errTail.delete(0, errTail.length - 4000)
                    }
                    log?.line(line)
                }
            } catch (_: Throwable) {
                // the stream closes with the process
            }
            // How it ended goes in the log a report carries: 128 + the signal for a process that was
            // killed or crashed, which the engine cannot write itself.
            val code = runCatching { p.waitFor() }.getOrNull()
            log?.line("app: the engine process ended (exit ${code ?: "unknown"})")
            log?.close()
        }
        // The port, once the server has bound it: before its slow start-up (the compute backends),
        // so the app connects and waits in the listen queue rather than guess. Given up when the
        // process ends first; its exit then says why.
        thread(name = "bmoe-server-port") {
            while (p.isAlive) {
                val bound = ListenPort.read(portFile)
                if (bound != null) {
                    if (process === p) onListening(bound)
                    return@thread
                }
                runCatching { Thread.sleep(PORT_POLL_MS) }
            }
        }
        thread(name = "bmoe-server-out") {
            try {
                BufferedReader(InputStreamReader(p.inputStream)).forEachLine { /* the start-up banner */ }
            } catch (_: Throwable) {
            }
            val code = runCatching { p.waitFor() }.getOrDefault(-1)
            if (process === p) process = null
            onExit(code, synchronized(errTail) { errTail.toString() })
        }
    }

    /**
     * Ask the server to stop, and make sure it does: it holds a model-sized amount of memory. Blocks
     * for up to [EXIT_GRACE_MS] + [EXIT_FORCE_MS]: never call it on the main thread.
     */
    fun stop() {
        val p = process ?: return
        process = null
        runCatching { p.destroy() }
        runCatching {
            if (!p.waitFor(EXIT_GRACE_MS, TimeUnit.MILLISECONDS)) {
                p.destroyForcibly()
                p.waitFor(EXIT_FORCE_MS, TimeUnit.MILLISECONDS)
            }
        }
    }

    companion object {
        /** The app's own server on [port], on loopback whatever else it listens on. */
        fun baseUrl(port: Int) = "http://127.0.0.1:$port"

        /** The server's data directory (its settings.json and the catalog), beside the app's files. */
        fun dataDir(ctx: Context): File = File(ctx.filesDir, "bmoe").apply { mkdirs() }

        /**
         * The catalog is the project's one data file, shipped in the APK as an asset and copied out
         * on every start, so an app update brings the new catalog and the server reads a plain file.
         */
        fun stageCatalog(ctx: Context): File {
            val dir = File(dataDir(ctx), "catalog").apply { mkdirs() }
            // sources.json beside it: the publishers the server discovers models from; devices.json:
            // the pictures a plan's parts are shown with.
            for (name in listOf("models.json", "sources.json", "devices.json")) {
                val out = File(dir, name)
                runCatching {
                    ctx.assets.open(name).use { src -> out.outputStream().use { dst -> src.copyTo(dst) } }
                }
            }
            return File(dir, "models.json")
        }

        /**
         * The web UI, shipped in the APK's assets under `ui/` and copied out beside the catalog, so the
         * server serves it as plain files to a browser on the network (#864). Copied again only when
         * the app was installed or updated since the last copy, so a start costs nothing; null where
         * the APK carries no UI (a local build without `ui/dist`), and the server then says so at `/`.
         */
        fun stageWebUi(ctx: Context): File? {
            val assets = ctx.assets
            if (assets.list(WEB_UI_ASSETS)?.contains("index.html") != true) return null
            val dir = File(dataDir(ctx), WEB_UI_ASSETS)
            val stamp = File(dataDir(ctx), "$WEB_UI_ASSETS.installed")
            val installed = runCatching {
                ctx.packageManager.getPackageInfo(ctx.packageName, 0).lastUpdateTime.toString()
            }.getOrDefault("")
            if (installed.isNotEmpty() && File(dir, "index.html").isFile &&
                runCatching { stamp.readText() }.getOrNull() == installed
            ) return dir
            return runCatching {
                dir.deleteRecursively()
                copyAssetTree(assets, WEB_UI_ASSETS, dir)
                stamp.writeText(installed)
                dir
            }.getOrNull()
        }

        /** Copy an asset folder, its subfolders included: a name that lists children is a folder. */
        private fun copyAssetTree(assets: android.content.res.AssetManager, path: String, to: File) {
            val children = assets.list(path).orEmpty()
            if (children.isEmpty()) {
                to.parentFile?.mkdirs()
                assets.open(path).use { src -> to.outputStream().use { dst -> src.copyTo(dst) } }
                return
            }
            to.mkdirs()
            for (name in children) copyAssetTree(assets, "$path/$name", File(to, name))
        }

        /**
         * The key, in a file of the app's private storage that only its owner may read or write
         * (0600), made so before the key is written, and kept out of backups. Rewritten every launch.
         */
        private fun writeKeyFile(ctx: Context, key: String): File {
            val f = File(ctx.noBackupFilesDir, "server-api-key")
            f.delete()
            f.createNewFile()
            Os.chmod(f.absolutePath, MODE_OWNER_RW)
            f.writeText(key)
            return f
        }

        private const val MODE_OWNER_RW = 0x180 // 0600
        private const val WEB_UI_ASSETS = "ui"
        private const val EXIT_GRACE_MS = 3000L
        private const val EXIT_FORCE_MS = 3000L
        private const val PORT_POLL_MS = 50L
    }
}

/**
 * The foreground service that keeps the server process alive while the app is in the background
 * (a generation or a download in progress must not be killed with the activity) and holds a wake
 * lock while the engine generates. It owns the process; [Engine] owns the state and is what the
 * screens observe.
 *
 * Starting and stopping the process run one at a time, in order, on a background thread: a stop
 * waits for the process to end (seconds, for a model-sized one) and must not block the main thread,
 * and a restart must not start the next server before the previous one has let go of the port.
 */
class EngineService : Service() {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private var wake: PowerManager.WakeLock? = null
    private var watcher: Job? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                Engine.serverStopping()
                lifecycle { stopServer() }
                releaseWake()
                stopForeground(STOP_FOREGROUND_REMOVE)
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_RESTART -> {
                startForeground(NOTIF_ID, notification("Restarting the engine…"))
                Engine.serverStopping()
                lifecycle {
                    stopServer()
                    startServer()
                }
                if (watcher == null) watcher = scope.launch { follow() }
            }
            else -> {
                startForeground(NOTIF_ID, notification("Starting the engine…"))
                lifecycle { startServer() }
                if (watcher == null) watcher = scope.launch { follow() }
            }
        }
        return START_NOT_STICKY
    }

    private fun startServer() {
        if (server?.process != null) return
        val share = AppPrefs.shareOnNetwork(this)
        // The key lives with the install in both modes: a client on this phone (a script, another
        // app) needs the same key across engine restarts, and loopback alone still bounds who can
        // reach the server.
        val key = AppPrefs.apiKey(this)
        val launch = Engine.serverStarting(share, key)
        val s = ServerProcess(applicationContext)
        server = s
        try {
            s.start(
                share, key, AppPrefs.port(this),
                onListening = { port -> Engine.serverListening(launch, port) },
                onExit = { code, tail ->
                    // A crash nobody asked for: the engine comes back without a model (Engine.serverExited).
                    if (Engine.serverExited(launch, code, tail)) lifecycle { startServer() }
                },
            )
        } catch (t: Throwable) {
            server = null
            Engine.serverExited(launch, -1, t.message ?: t.toString())
        }
    }

    private fun stopServer() {
        server?.stop()
        server = null
    }

    /** The notification follows the engine, and the wake lock follows a generation. */
    private suspend fun follow() {
        Engine.state.map { Triple(it.serverUp, it.info?.state, it.info?.generating == true) }
            .distinctUntilChanged()
            .collect { (up, state, generating) ->
                val text = when {
                    !up -> "Engine not running"
                    generating -> "Generating…"
                    state == "planning" -> "Measuring the phone…"
                    state == "loading" -> "Loading model…"
                    state == "ready" -> "Model ready"
                    state == "error" -> "Engine error"
                    else -> "Engine ready"
                }
                runCatching { notify(text) }
                if (generating) acquireWake() else releaseWake()
            }
    }

    @Synchronized
    private fun acquireWake() {
        if (wake?.isHeld == true) return
        wake = (getSystemService(Context.POWER_SERVICE) as PowerManager)
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "bmoe:gen")
            .apply { setReferenceCounted(false); acquire(60 * 60 * 1000L) }
    }

    @Synchronized
    private fun releaseWake() {
        wake?.let { if (it.isHeld) it.release() }
        wake = null
    }

    // Swiped away from the recent apps, the engine stops with the app, its notification and the
    // model's memory with it (#465). Shared on the network it stays: other devices are its clients.
    override fun onTaskRemoved(rootIntent: Intent?) {
        if (!AppPrefs.shareOnNetwork(this)) {
            Engine.serverStopping()
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
        }
        super.onTaskRemoved(rootIntent)
    }

    override fun onDestroy() {
        watcher?.cancel()
        // The process outlives this object for the seconds a stop takes: stopped on the lifecycle
        // thread, which this service's own scope (cancelled below) is not.
        lifecycle { stopServer() }
        releaseWake()
        scope.cancel()
        super.onDestroy()
    }

    private fun notification(text: String): Notification {
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        nm.createNotificationChannel(NotificationChannel(CHANNEL, "Engine", NotificationManager.IMPORTANCE_LOW))
        return Notification.Builder(this, CHANNEL)
            .setContentTitle("BigMoeOnEdge")
            .setContentText(text)
            // Still, never a system transfer icon: that one is an endless animation, and this notification
            // stays for as long as the engine runs (#869).
            .setSmallIcon(R.drawable.ic_logo)
            .setOngoing(true)
            .build()
    }

    private fun notify(text: String) {
        (getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager).notify(NOTIF_ID, notification(text))
    }

    companion object {
        const val ACTION_START = "io.bigmoeonedge.app.ENGINE_START"
        const val ACTION_STOP = "io.bigmoeonedge.app.ENGINE_STOP"
        const val ACTION_RESTART = "io.bigmoeonedge.app.ENGINE_RESTART"
        private const val CHANNEL = "engine"
        private const val NOTIF_ID = 1

        // The process is the app's, not one service instance's: held here, and touched only by the
        // one consumer below, on the lifecycle scope, which no service's destruction cancels.
        private var server: ServerProcess? = null
        private val lifecycleScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

        // Starts and stops run one at a time and in the order they were asked for: a queue with a
        // single reader, where separate launches behind a lock would run in whatever order they
        // reached it, and a stop asked right after a start could end up before it.
        private val lifecycleQueue = Channel<() -> Unit>(Channel.UNLIMITED).also { q ->
            lifecycleScope.launch {
                for (block in q) runCatching(block).onFailure { Log.e("bmoe", "engine lifecycle step failed", it) }
            }
        }

        private fun lifecycle(block: () -> Unit) {
            lifecycleQueue.trySend(block)
        }
    }
}
