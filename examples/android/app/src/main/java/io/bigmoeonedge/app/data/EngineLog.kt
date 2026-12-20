package io.bigmoeonedge.app.data

import android.content.Context
import android.content.Intent
import androidx.core.content.FileProvider
import java.io.File
import java.io.FileOutputStream

/**
 * The engine's own log, kept in a file as the server writes it, for a report.
 *
 * The app shows the last lines when the server exits, but those live in memory: when the phone
 * itself goes down while a model loads, nothing of what the engine said is left, and the metrics
 * CSV is only written once a model has loaded. So every line the server writes to stderr is also
 * appended here and flushed, and the previous start's file is kept beside it: the start after a
 * failure is usually the one that comes next, and it must not overwrite what it would explain.
 * Only the engine's own lines: its plan, its memory figures, the model and device it ran on.
 *
 * Each line is synced to storage, not only flushed: a flush hands it to the kernel, and a phone that
 * restarts loses what the kernel had not yet written, which is the very end of the log - the lines a
 * load that took the phone down would be reported by (#927). A load writes a few hundred lines.
 */
object EngineLog {
    private const val DIR = "logs"
    private const val NAME = "engine.log"
    private const val PREVIOUS = "engine.1.log"

    private fun dir(ctx: Context): File? = ctx.getExternalFilesDir(null)?.let { File(it, DIR) }

    /** One start's log: every line written through to storage before the next is taken. */
    class Sink(private val out: FileOutputStream) {
        fun line(text: String) {
            runCatching {
                out.write((text + "\n").toByteArray())
                out.fd.sync()
            }
        }

        fun close() {
            runCatching { out.close() }
        }
    }

    /** Move the last start's log aside and open a fresh one, or null where there is no storage. */
    fun open(ctx: Context): Sink? {
        val d = dir(ctx) ?: return null
        if (!d.isDirectory && !d.mkdirs()) return null
        val cur = File(d, NAME)
        if (cur.length() > 0) cur.renameTo(File(d, PREVIOUS))
        return runCatching { Sink(FileOutputStream(cur)) }.getOrNull()
    }

    /** The logs there are to share, the current start's first. */
    fun files(ctx: Context): List<File> {
        val d = dir(ctx) ?: return emptyList()
        return listOf(File(d, NAME), File(d, PREVIOUS)).filter { it.length() > 0 }
    }

    /** Hand the logs to another app as content:// URIs (see the FileProvider in the manifest). */
    fun share(ctx: Context) {
        val uris = ArrayList(files(ctx).map { FileProvider.getUriForFile(ctx, "${ctx.packageName}.fileprovider", it) })
        if (uris.isEmpty()) return
        val intent = Intent(if (uris.size == 1) Intent.ACTION_SEND else Intent.ACTION_SEND_MULTIPLE).apply {
            type = "text/plain"
            if (uris.size == 1) putExtra(Intent.EXTRA_STREAM, uris[0]) else putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        runCatching { ctx.startActivity(Intent.createChooser(intent, "Share engine log").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) }
    }
}
