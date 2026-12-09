/// The plan screen's and the network card's words: the web UI's where it has them
/// (ui/src/lib/text/en.ts, keys `plan.apply*`, `machine.tab.why`, `machine.story.*`), kept in one
/// place with Android's (chat/Words.kt) so the three UIs say the same thing.
public enum ScreenWords {
    /// The plan screen's Apply and its line (web `plan.apply`, `plan.apply.help`).
    public static let applyPlan = "Apply plan"
    public static let applying = "Applying…"
    public static let applyHelp = "Loads the model on this plan. Values you set yourself are never changed."
    /// The plan's choices, each changed where it is read.
    public static let choices = "Choices"
    public static let choicesHint = "Tap a choice to change it here. Values you set are kept over the plan's."
    /// Why the plan is what it is, step by step (web `machine.tab.why`, `machine.story.*`).
    public static let whyPlan = "Why this plan"
    public static let storyMemory = "Free memory"
    public static let storyModel = "The model"
    public static let storySo = "So"

    /// The network card's point, said while folded too.
    public static let serveNetwork = "Serve on the network"
    public static let serveNetworkLead = "Your computer and other devices can use this phone's model, as an OpenAI-compatible server."
}
