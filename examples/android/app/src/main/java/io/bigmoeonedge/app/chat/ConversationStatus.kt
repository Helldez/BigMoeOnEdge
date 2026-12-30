package io.bigmoeonedge.app.chat

import io.bigmoeonedge.app.text.Words
import io.bigmoeonedge.app.ui.Mood

/**
 * The words of an empty conversation's welcome: what the engine is doing, so a person never needs a
 * figure to know whether it is ready, loading or stuck. The same rules as the web UI's welcome chip
 * (ui/src/components/ChipBuddy.svelte) and the iPhone app's (StatusWords); the words are [Words]'.
 */
data class ConversationStatus(val text: String, val mood: Mood) {
    /** What the words are worked out from: the engine's state, nothing else. */
    data class Facts(
        val serverUp: Boolean,
        /** `GET /api/info` has answered at least once. */
        val infoKnown: Boolean,
        /** The engine's state: empty, planning, loading, ready or error. */
        val engineState: String,
    )

    companion object {
        /** The words for [f]; a model ready to answer is the promise that nothing leaves the phone. */
        fun of(f: Facts): ConversationStatus = when {
            !f.serverUp -> ConversationStatus(Words.t("buddy.unreachable"), Mood.SLEEP)
            !f.infoKnown -> ConversationStatus(Words.t("buddy.waking"), Mood.MEASURE)
            f.engineState == "planning" -> ConversationStatus(Words.t("buddy.measuring"), Mood.MEASURE)
            f.engineState == "loading" -> ConversationStatus(Words.t("buddy.loading"), Mood.LOAD)
            f.engineState == "error" -> ConversationStatus(Words.t("buddy.error"), Mood.ALERT)
            f.engineState == "empty" -> ConversationStatus(Words.t("buddy.noModel"), Mood.SLEEP)
            else -> ConversationStatus(Words.t("buddy.hello"), Mood.IDLE)
        }
    }
}
