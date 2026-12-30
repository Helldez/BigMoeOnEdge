package io.bigmoeonedge.app.chat

import android.content.Context
import io.bigmoeonedge.app.data.Conversation
import io.bigmoeonedge.app.data.ConversationStore
import io.bigmoeonedge.app.engine.ApiException
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.engine.catching
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File

/** The chat as the screens observe it. */
data class ChatUi(
    val conversations: List<ConversationSummary> = emptyList(),
    /** The open conversation, or null for a new chat not sent yet. */
    val open: ConversationSummary? = null,
    val items: List<ChatItem> = emptyList(),
    val opening: Boolean = false,
    /** A send on its way to the server (the `202` not back yet). */
    val sending: Boolean = false,
    val error: String? = null,
    val errorCode: String = "",
    /** The server answered the conversation routes with 404: a build without them. */
    val unsupported: Boolean = false,
    /** How each finished answer ran, by its item id: the engine's `done` summary, held while the app runs. */
    val figures: Map<String, TurnSummary> = emptyMap(),
    /** A new chat's system prompt, sent when its first message makes the conversation. */
    val draftSystem: String = "",
    /** How far the open conversation's round is through reading its prompt, until its answer starts. */
    val prefill: Prefill? = null,
) {
    /** The system prompt the person set: the open conversation's, else the new chat's. */
    val system get() = open?.system ?: draftSystem

    /** An answer is being written in the open conversation: Stop instead of Send. */
    val running get() = open?.busy == true || items.any { it.streaming }
}

/**
 * The conversations, held by the server (docs/agent.md) and plain chat, since the app starts its
 * server with `--chat-only`: this object lists them, opens one, sends, and follows the
 * `conversation`, `item` and `delta` events the engine's one event stream carries. Nothing of a
 * conversation is kept on the phone: an answer goes on in the server process whether a screen is
 * open or not, and the transcript is rebuilt from the server.
 */
object Chat {
    private val _state = MutableStateFlow(ChatUi())
    val state: StateFlow<ChatUi> = _state.asStateFlow()

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    @Volatile private var appContext: Context? = null
    @Volatile private var migrated = false

    fun init(ctx: Context) {
        appContext = ctx.applicationContext
    }

    /** The folder the app's own conversations were kept in before the server held them. */
    private fun legacyDir(ctx: Context) = File(ctx.filesDir, "conversations")

    // ── what the engine's event stream hands over ──

    /** The server is up (again): the conversations kept on the phone carried over once, the list and the open one re-read. */
    fun onServerUp() {
        scope.launch {
            migrateOnce()
            refreshConversations()
            _state.value.open?.id?.let { reopen(it) }
        }
    }

    fun onEvent(event: String, data: JSONObject) {
        when (event) {
            "conversation" -> _state.update { s ->
                val id = data.optString("id")
                val list = ItemReducer.conversation(s.conversations, data)
                val row = list.firstOrNull { it.id == id }
                val ended = s.open?.id == id && row != null && !row.busy
                s.copy(
                    conversations = list,
                    open = if (s.open?.id == id && row != null) s.open!!.copy(title = row.title, state = row.state, updated = row.updated) else s.open,
                    prefill = if (ended) null else s.prefill,
                )
            }
            "item", "delta" -> _state.update { s ->
                // Something of the round shows: what was read is behind it.
                val mine = s.open?.id == data.optString("conversation")
                val shows = event == "delta" || data.optJSONObject("item")?.optString("kind") != ChatItem.KIND_USER
                s.copy(items = ItemReducer.apply(s.open?.id, s.items, event, data), prefill = if (mine && shows) null else s.prefill)
            }
            "prefill" -> _state.update { s ->
                if (s.open?.id != data.optString("conversation")) s else s.copy(prefill = Prefill.of(data))
            }
        }
    }

    /**
     * A turn ended (the engine's `done` event, with the context the model has): its figures belong
     * to the open conversation's newest answer. A choice among options runs outside the conversation
     * and keeps its own figures.
     */
    fun onTurnDone(summary: JSONObject, nCtx: Int, choosing: Boolean) {
        if (choosing) return
        _state.update { s ->
            val answer = s.items.lastOrNull { it.kind == ChatItem.KIND_ASSISTANT }
            if (s.open == null || answer == null) s else s.copy(figures = s.figures + (answer.id to TurnSummary(summary, nCtx)))
        }
    }

    // ── conversations ──

    suspend fun refreshConversations() = withContext(Dispatchers.IO) {
        try {
            val list = ConversationSummary.list(Engine.api().conversations())
            _state.update { it.copy(conversations = list, unsupported = false) }
        } catch (e: ApiException) {
            if (e.status == 404) _state.update { it.copy(unsupported = true) }
        } catch (_: Throwable) {
        }
    }

    /** The conversations this app kept on the phone, once per launch while any are left. */
    private fun migrateOnce() {
        if (migrated) return
        val ctx = appContext ?: return
        val dir = legacyDir(ctx)
        if (!dir.isDirectory) {
            migrated = true
            return
        }
        // A stop between the server coming up and this leaves no client: tried again on the next start.
        val api = runCatching { Engine.api() }.getOrNull() ?: return
        val r = Migration.run(StoreConversations(ConversationStore(dir)), api)
        if (r.error == null) migrated = true
        if (r.kept == 0 && r.error == null) dir.listFiles()?.isEmpty()?.let { empty -> if (empty) dir.delete() }
    }

    fun newConversation() {
        // A system prompt is the conversation's own: a new chat starts without one, as llama.cpp's web UI does.
        _state.update { it.copy(open = null, items = emptyList(), error = null, errorCode = "", draftSystem = "", prefill = null) }
    }

    /**
     * The person's own system prompt for the open conversation, or for the new chat until its first
     * message. [onDone] hears whether it was kept (the error card says why when it was not).
     */
    fun setSystem(text: String, onDone: (Boolean) -> Unit = {}) {
        val id = _state.value.open?.id
        if (id == null) {
            _state.update { it.copy(draftSystem = text) }
            onDone(true)
            return
        }
        scope.launch {
            catching { ConversationSummary.of(Engine.api().patchConversation(id, JSONObject().put("system", text))) }.onSuccess { c ->
                _state.update { s ->
                    s.copy(
                        open = if (s.open?.id == id) c else s.open,
                        conversations = s.conversations.map { if (it.id == id) c else it },
                    )
                }
                onDone(true)
            }.onFailure {
                fail(it)
                onDone(false)
            }
        }
    }

    fun open(id: String) {
        _state.update { it.copy(opening = true, error = null, errorCode = "", prefill = null) }
        scope.launch { reopen(id) }
    }

    private fun reopen(id: String) {
        try {
            val c = ConversationFull.of(Engine.api().conversation(id))
            _state.update { it.copy(open = c.summary, items = c.items, opening = false) }
        } catch (t: Throwable) {
            _state.update { it.copy(opening = false, error = t.message ?: "The conversation could not be read.", errorCode = (t as? ApiException)?.code.orEmpty()) }
        }
    }

    fun delete(id: String) {
        scope.launch {
            catching { Engine.api().deleteConversation(id) }.onSuccess {
                _state.update { s ->
                    val wasOpen = s.open?.id == id
                    s.copy(conversations = s.conversations.filter { it.id != id }, open = if (wasOpen) null else s.open, items = if (wasOpen) emptyList() else s.items)
                }
            }.onFailure { fail(it) }
        }
    }

    fun rename(id: String, title: String) {
        scope.launch {
            catching { ConversationSummary.of(Engine.api().patchConversation(id, JSONObject().put("title", title))) }.onSuccess { c ->
                if (c.id.isEmpty()) {
                    refreshConversations()
                    return@onSuccess
                }
                _state.update { s ->
                    s.copy(
                        open = if (s.open?.id == id) c else s.open,
                        conversations = s.conversations.map { if (it.id == id) c else it },
                    )
                }
            }.onFailure { fail(it) }
        }
    }

    /** Whether a message can go now; the reason in the error card when it cannot. */
    private fun canSend(): Boolean {
        if (Engine.current.ready) return true
        val up = Engine.current.serverUp
        _state.update {
            it.copy(
                error = if (up) "Load a model first, from Models." else "The engine is not running.",
                errorCode = if (up) ApiException.CODE_NO_MODEL else "",
            )
        }
        return false
    }

    /**
     * Send [text], with [images] (data URLs) when there are any, to the open conversation, making it
     * first when this is a new chat. [onDone] hears whether the server took it, so the composer can
     * put back what it was asked to send when it did not (the error card says why). [think] is the
     * composer's Thinking for this message, null to leave it to the settings.
     */
    fun send(text: String, images: List<String> = emptyList(), think: Boolean? = null, onDone: (Boolean) -> Unit = {}) {
        val prompt = text.trim()
        val s = _state.value
        if ((prompt.isEmpty() && images.isEmpty()) || s.sending || s.running || !canSend()) {
            onDone(false)
            return
        }
        _state.update { it.copy(sending = true, error = null, errorCode = "") }
        scope.launch {
            try {
                val api = Engine.api()
                var open = _state.value.open
                if (open == null) {
                    val body = JSONObject().put("title", Conversation.titleFor(prompt))
                    if (_state.value.draftSystem.isNotEmpty()) body.put("system", _state.value.draftSystem)
                    open = ConversationSummary.of(api.createConversation(body))
                    val made = open
                    _state.update { it.copy(open = made, items = emptyList(), draftSystem = "", conversations = listOf(made) + it.conversations.filter { c -> c.id != made.id }) }
                }
                val r = api.sendMessage(open.id, prompt, images, think)
                r.optJSONObject("item")?.let { o -> _state.update { it.copy(items = ItemReducer.upsert(it.items, ChatItem.of(o))) } }
                _state.update { it.copy(sending = false) }
                onDone(true)
            } catch (t: Throwable) {
                fail(t)
                _state.update { it.copy(sending = false) }
                onDone(false)
            }
        }
    }

    /**
     * Drop [item] (the person's message) and everything after it, then send [text] in its place,
     * with [images]: the ones it carried, unchanged, since an edit changes what was asked and not
     * what was shown.
     */
    fun editAndResend(item: String, text: String, images: List<String> = emptyList()) {
        val open = _state.value.open ?: return
        val t = text.trim()
        if ((t.isEmpty() && images.isEmpty()) || _state.value.running || !canSend()) return
        _state.update { s -> s.copy(items = ItemReducer.before(s.items, item), error = null, errorCode = "") }
        scope.launch { catching { Engine.api().editMessage(open.id, item, t, images) }.onFailure { fail(it); reopen(open.id) } }
    }

    /** Answer again: the last question, resent as it was, images included, as the web UI does. */
    fun answerAgain() {
        val last = ItemReducer.lastUser(_state.value.items) ?: return
        editAndResend(last.id, last.text, last.images)
    }

    fun stop() {
        val open = _state.value.open ?: return
        scope.launch { catching { Engine.api().stopConversation(open.id) }.onFailure { fail(it) } }
    }

    fun clearError() = _state.update { it.copy(error = null, errorCode = "") }

    private fun fail(t: Throwable) {
        _state.update { it.copy(error = t.message ?: t.javaClass.simpleName, errorCode = (t as? ApiException)?.code.orEmpty()) }
    }
}
