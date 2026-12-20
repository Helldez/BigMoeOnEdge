package io.bigmoeonedge.app.data

import org.json.JSONObject

/**
 * A model from a Hugging Face repository, as the server reports it (docs/server-api.md, "Models"):
 * what a repository holds (`POST /api/hf/models`), what one model is before a byte of it is
 * downloaded (`POST /api/hf/inspect`), and the catalog entry it became (`POST /api/hf/add`). The
 * app shows these and downloads the entry's files itself, as it does every catalog entry; nothing
 * here reads a gguf or names an engine parameter.
 */
data class HfModel(
    /** The first file's path in the repository: what the model is called in every request. */
    val name: String,
    val quant: String,
    val bytes: Long,
    /** Shards the set declares, and whether the listing has them all. */
    val count: Int,
    val complete: Boolean,
    /** What the file name suggests it is for: a hint that only orders the listing; inspect reads the header. */
    val role: String = "model",
    /** The size of the projector the repository has for it, downloaded with it unless left out; 0 without one. */
    val projectorBytes: Long = 0,
) {
    companion object {
        fun of(o: JSONObject): HfModel = HfModel(
            name = o.getString("name"),
            quant = o.optString("quant", ""),
            bytes = o.optLong("bytes", 0),
            count = o.optInt("count", 1),
            complete = o.optBoolean("complete", true),
            role = o.optString("role", "model"),
            projectorBytes = o.optJSONObject("projector")?.optLong("bytes", 0) ?: 0,
        )
    }
}

data class HfModels(
    val repo: String,
    val revision: String,
    /** The file the request's URL named, "" when it named none. */
    val file: String,
    val models: List<HfModel>,
) {
    companion object {
        fun of(o: JSONObject): HfModels = HfModels(
            repo = o.getString("repo"),
            revision = o.optString("revision", "main"),
            file = o.optString("file", ""),
            models = o.optJSONArray("models")?.let { a -> (0 until a.length()).map { i -> HfModel.of(a.getJSONObject(i)) } }.orEmpty(),
        )
    }
}

/** The facts the server read off a model's header, and its verdict on this phone. */
data class HfFacts(
    val name: String,
    val quant: String,
    val bytes: Long,
    val files: Int,
    val complete: Boolean,
    val readable: Boolean,
    val arch: String,
    /** What the header says the file is for: "model", "projector", "draft", "adapter", "other". */
    val role: String,
    val isMoe: Boolean,
    val nExpert: Int,
    val nExpertUsed: Int,
    val nLayer: Int,
    val nMoeLayer: Int,
    val denseBytes: Long,
    val expertBytes: Long,
    val tokenCycleBytes: Long,
    val streamable: Boolean,
    val refusal: String,
    /** False when the disk cannot take the download, or the file is not a model. */
    val downloadable: Boolean,
    /** "streams", "plain mmap", "not a model" or "not readable". */
    val mode: String,
    val disk: String,
    val memory: String,
    /** The answer as a code to colour by (`fits`, `no_streaming`, `will_not_fit`, ...); "" from an older server. */
    val fit: String = "",
    /** The server's line for it, shown as the verdict's headline. */
    val headline: String = "",
) {
    /** The characteristics, as the Wizard shows them once the model is here. */
    val facts: ModelFacts
        get() = ModelFacts(arch, isMoe, nExpert, nExpertUsed, nLayer, nMoeLayer, denseBytes, expertBytes, tokenCycleBytes, bytes, files, streamable)

    companion object {
        fun of(o: JSONObject): HfFacts {
            val m = o.optJSONObject("model") ?: JSONObject()
            val v = o.optJSONObject("verdict") ?: JSONObject()
            return HfFacts(
                name = o.getString("name"),
                quant = o.optString("quant", ""),
                bytes = o.optLong("bytes", 0),
                files = o.optInt("files", 1),
                complete = o.optBoolean("complete", true),
                readable = m.optBoolean("readable", false),
                arch = m.optString("arch", ""),
                role = m.optString("role", "model"),
                isMoe = m.optBoolean("is_moe", false),
                nExpert = m.optInt("n_expert", 0),
                nExpertUsed = m.optInt("n_expert_used", 0),
                nLayer = m.optInt("n_layer", 0),
                nMoeLayer = m.optInt("n_moe_layer", 0),
                // What stays in memory: the server leaves out the tables read a row at a time.
                denseBytes = m.optLong("resident_bytes", m.optLong("dense_bytes", 0)),
                expertBytes = m.optLong("expert_bytes", 0),
                tokenCycleBytes = m.optLong("token_cycle_bytes", 0),
                streamable = m.optBoolean("streamable", false),
                refusal = m.optString("refusal", ""),
                downloadable = v.optBoolean("downloadable", false),
                mode = v.optString("mode", ""),
                disk = v.optString("disk", ""),
                memory = v.optString("memory", ""),
                fit = v.optString("fit", ""),
                headline = v.optString("headline", ""),
            )
        }
    }
}

/** One repository a search found (`POST /api/hf/search`). */
data class HfRepoHit(val id: String, val downloads: Long, val likes: Long, val modified: String, val gated: Boolean) {
    companion object {
        fun of(o: JSONObject): HfRepoHit = HfRepoHit(
            id = o.getString("id"),
            downloads = o.optLong("downloads", 0),
            likes = o.optLong("likes", 0),
            modified = o.optString("modified", ""),
            gated = o.optBoolean("gated", false),
        )
    }
}

data class HfSearch(val query: String, val repos: List<HfRepoHit>) {
    companion object {
        fun of(o: JSONObject): HfSearch = HfSearch(
            query = o.optString("query", ""),
            repos = o.optJSONArray("repos")?.let { a -> (0 until a.length()).map { i -> HfRepoHit.of(a.getJSONObject(i)) } }.orEmpty(),
        )
    }
}

/** The body of a search: the text as typed, a token where given. */
fun hfSearchBody(query: String, token: String? = null): JSONObject = JSONObject().apply {
    put("query", query.trim())
    if (!token.isNullOrBlank()) put("token", token.trim())
}

/**
 * The body of the three requests: the repository as typed, the model's name where one is meant, a token
 * where given, and [projector] false to leave the repository's projector out.
 */
fun hfRequestBody(repo: String, name: String? = null, token: String? = null, projector: Boolean = true): JSONObject = JSONObject().apply {
    if (!projector) put("projector", false)
    put("repo", repo.trim())
    if (!name.isNullOrEmpty()) put("name", name)
    if (!token.isNullOrBlank()) put("token", token.trim())
}
