package io.bigmoeonedge.app.chat

import io.bigmoeonedge.app.text.Words
import io.bigmoeonedge.app.ui.Mood

/** The stage of a conversation's round, as Moe's mood and the words beside it: one order on every UI (the web UI's `roundStage`). */
data class RoundStage(val mood: Mood, val text: String) {
    /** What is known of the round. [done]: it is over, its answer just finished. */
    data class Facts(
        val loading: Boolean = false,
        val sending: Boolean = false,
        val reading: Boolean = false,
        val longRead: Boolean = false,
        val writing: Boolean = false,
        val done: Boolean = false,
    )

    companion object {
        fun of(f: Facts): RoundStage = when {
            f.done -> RoundStage(Mood.GLAD, Words.t("waiting.done"))
            f.loading -> RoundStage(Mood.LOAD, Words.t("buddy.loading"))
            f.sending -> RoundStage(Mood.READ, Words.t("waiting.sending"))
            f.reading -> RoundStage(Mood.READ, if (f.longRead) Words.t("waiting.readingLong") else Words.t("waiting.reading"))
            f.writing -> RoundStage(Mood.WRITE, Words.t("status.generating"))
            else -> RoundStage(Mood.WRITE, Words.t("buddy.thinking"))
        }
    }
}
