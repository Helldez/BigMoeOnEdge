/// The stage of a conversation's round, as Moe's mood and the words beside it: one order on every UI
/// (the web UI's `roundStage`).
public struct RoundStage: Equatable, Sendable {
    public let mood: Mood
    public let text: String

    /// `done`: the round is over, its answer just finished.
    public init(loading: Bool = false, sending: Bool = false, reading: Bool = false, longRead: Bool = false,
                writing: Bool = false, done: Bool = false) {
        if done {
            (mood, text) = (.glad, Words.t("waiting.done"))
        } else if loading {
            (mood, text) = (.load, Words.t("buddy.loading"))
        } else if sending {
            (mood, text) = (.read, Words.t("waiting.sending"))
        } else if reading {
            (mood, text) = (.read, longRead ? Words.t("waiting.readingLong") : Words.t("waiting.reading"))
        } else if writing {
            (mood, text) = (.write, Words.t("status.generating"))
        } else {
            (mood, text) = (.write, Words.t("buddy.thinking"))
        }
    }
}
