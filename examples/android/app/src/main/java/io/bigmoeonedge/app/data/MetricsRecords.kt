package io.bigmoeonedge.app.data

import android.content.Context
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.engine.catching
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File

/** One per-token record the server keeps: [current] is the one it is writing now. */
data class MetricsRecord(val name: String, val bytes: Long, val modified: Long, val current: Boolean)

/** Whether the server records, and the records it keeps, newest first (`GET /api/metrics/records`). */
data class MetricsRecords(val recording: Boolean, val records: List<MetricsRecord>) {
    companion object {
        fun of(o: JSONObject): MetricsRecords {
            val a = o.optJSONArray("records")
            val list = (0 until (a?.length() ?: 0)).mapNotNull { i ->
                val r = a!!.optJSONObject(i) ?: return@mapNotNull null
                val name = r.optString("name")
                if (name.isEmpty()) null
                else MetricsRecord(name, r.optLong("bytes"), r.optLong("modified"), r.optBoolean("current"))
            }
            return MetricsRecords(o.optBoolean("recording"), list)
        }
    }
}

/**
 * The server writes one CSV per loaded model when recording is on (the same file on every UI); the
 * app lists them, and reads or shares one from a copy in its cache, since the screens parse a file
 * ([Csv]) and a share sheet hands one over through the FileProvider. The copy is fetched again when
 * the server's file has grown since, or is the one being written.
 */
object MetricsRecordStore {
    private const val DIR = "metrics"

    suspend fun list(): Result<MetricsRecords> = io { MetricsRecords.of(Engine.api().metricsRecords()) }

    suspend fun setRecording(on: Boolean): Result<Boolean> = io { Engine.api().setMetricsRecording(on).optBoolean("recording", on) }

    suspend fun delete(ctx: Context, r: MetricsRecord): Result<Unit> = io {
        Engine.api().deleteMetricsRecord(r.name)
        cached(ctx, r.name).delete()
        Unit
    }

    /** The record as a file in the app's cache, fetched when the copy there is missing or stale. */
    suspend fun file(ctx: Context, r: MetricsRecord): Result<File> = io {
        val f = cached(ctx, r.name)
        if (r.current || !f.isFile || f.length() != r.bytes) {
            f.parentFile?.mkdirs()
            val tmp = File(f.parentFile, f.name + ".part")
            tmp.writeText(Engine.api().metricsRecord(r.name))
            if (!tmp.renameTo(f)) error("could not keep a copy of ${r.name}")
        }
        f
    }

    /** The last [lines] lines the server logged. */
    suspend fun log(lines: Int): Result<List<String>> = io {
        val a = Engine.api().log(lines).optJSONArray("lines")
        (0 until (a?.length() ?: 0)).map { a!!.optString(it) }
    }

    // The name is the server's, checked by it; only its last segment is used, so it never leaves the folder.
    private fun cached(ctx: Context, name: String) = File(File(ctx.cacheDir, DIR), File(name).name)

    private suspend fun <T> io(block: () -> T): Result<T> = withContext(Dispatchers.IO) { catching(block) }
}
