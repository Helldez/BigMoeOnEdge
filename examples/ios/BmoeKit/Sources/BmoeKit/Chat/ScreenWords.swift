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
    /// The walk through the machine's parts on Machine, one step each (the web UI's words).
    public static let machinePath = "The parts of this machine, one step each"
    public static func stepOf(_ n: Int, _ total: Int) -> String { "Step \(n) of \(total)" }
    public static func stepYours(_ n: Int) -> String { "\(n) set by you" }
    public static let stepDecided = "What the plan chose"
    public static let stepSettings = "You can also set"
    public static func stepMore(_ n: Int) -> String { "More settings (\(n))" }
    public static func stepBack(_ label: String) -> String { "Back: \(label)" }
    public static func stepNext(_ label: String) -> String { "Next: \(label)" }
    public static let machineOthers = "The plan also chose"
    /// Settings' way to the rows about how this machine runs the model.
    public static let onMachine = "How this machine runs it"
    public static let onMachineHelp = "Devices, threads, memory, the expert cache and speculative decoding live on the Machine "
        + "screen, beside the plan that chooses them, so you see what a change does before you keep it."
    public static let onMachineOpen = "Open Machine"
    public static let engineLead = "What the answer is: its length, thinking, the context and how it samples. How this "
        + "machine runs it is on the Machine screen."
    public static let advancedHelp = "Everything else about the answer that the engine lets you set, including the "
        + "experimental and debug options."
    /// Why the plan is what it is, step by step (web `machine.tab.why`, `machine.story.*`).
    public static let whyPlan = "Why this plan"
    public static let storyMemory = "Free memory"
    public static let storyModel = "The model"
    public static let storySo = "So"

    /// The network card's point, said while folded too.
    public static let serveNetwork = "Serve on the network"
    public static let serveNetworkLead = "Your computer and other devices can use this phone's model, as an OpenAI-compatible server."
}
