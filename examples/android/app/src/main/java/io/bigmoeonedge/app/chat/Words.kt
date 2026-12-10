package io.bigmoeonedge.app.chat

/**
 * The words of the conversation's status line, its welcome, the figures under an answer and the
 * theme setting: the web UI's (ui/src/lib/text/en.ts, keys `buddy.*`, `conversation.welcome*`,
 * `figure.*` and `settings.theme*`, and the plan screen's `plan.apply*` and `machine.story.*`), kept in one place so the three UIs say the same thing. Where the web says "this computer" the phone says
 * "this phone"; the welcome drops the folder clause, since a phone has no workspaces.
 */
object Words {
    const val UNREACHABLE = "The engine is not running."
    const val CONNECTING = "Connecting…"
    const val MEASURING = "Measuring this phone…"
    const val LOADING = "Loading the model…"
    /** A measurement asked for on Machine, which loads nothing after (web `status.measuring.long`). */
    const val MEASURING_PLAN = "Measuring this phone for the plan…"
    /** Stop on a measurement or a load, and the words while it takes effect (web `status.stop*`). */
    const val STOP = "Stop"
    const val STOPPING = "Stopping…"
    /** What a Stop ended, said like a failed load but not as an error (web `status.stopped.*`). */
    const val LOAD_STOPPED = "The load was stopped. Load a model again from Models when you want one."
    const val MEASURE_STOPPED = "The measurement was stopped. The plan shown is the one held before it."
    const val START_AGAIN = "Load it again"
    const val LOAD_ERROR = "The model did not load. See Models."
    const val WRITING_UNSEEN = "Writing an answer"
    const val THINKING = "Thinking…"
    const val SENDING = "Sending…"
    const val READING = "Reading your message…"
    const val READING_LONG = "Still reading: a long message takes a while…"
    const val NO_MODEL = "No model loaded"
    const val STOPPED = "Stopped"

    const val PRIVATE = "Private: everything stays on this phone."
    const val WELCOME = "What shall we do?"
    const val WELCOME_LINE = "Ask a question."
    /** Questions to try on an empty conversation, once a model can answer them. */
    val TRIES = listOf(
        "Plan three days in Lisbon in March, cheap and walkable.",
        "Explain compound interest with a simple example.",
        "Write a short, friendly email declining a meeting.",
    )
    const val COMPOSER_LOADING = "The model is loading; you can write as soon as it is ready."

    const val SPEED = "Answer speed"
    const val SPEED_HINT = "Tokens written per second. A token is a piece of a word: about three quarters of a word in " +
        "English. The plan expected rate is what the plan predicted for this phone."
    const val CACHE = "Found in memory"
    const val CACHE_HINT = "Of the parts of the model each token needed, how many were already in memory instead of read " +
        "from the disk (the expert cache). More is faster."
    const val TIME = "Where each token's time went"
    const val TIME_HINT = "The time it took to write each token, split into what it was spent on. The parts add up to 100%."
    const val PROMPT = "Reading the message"
    const val PROMPT_HINT = "How fast the engine read what was new in this turn before writing. Earlier turns kept in the " +
        "context are not read again."
    const val CONTEXT = "Context used"
    const val CONTEXT_HINT = "How much of the model's memory for text (its context) this conversation takes. When it is " +
        "full, the conversation cannot go on: start a new one, or raise the context in Settings."
    const val DRAFTS = "Guesses kept"
    const val DRAFTS_HINT = "The share of tokens guessed ahead that the model confirmed. More kept means faster answers."
    const val STOPPED_HINT = "The answer was stopped before it finished."
    const val FIGURES_OPEN = "How it ran"
    const val TO_PLAN = "See the plan"
    const val TO_METRICS = "All figures"

    /** The plan screen's Apply and its line (web `plan.apply`, `plan.apply.help`). */
    const val APPLY_PLAN = "Apply plan"
    const val APPLYING = "Applying…"
    const val APPLY_HELP = "Loads the model on this plan. Values you set yourself are never changed."
    /** The plan's choices, each changed where it is read. */
    const val CHOICES = "Choices"
    const val CHOICES_HINT = "Tap a choice to change it here. Values you set are kept over the plan's."
    /** The walk through the machine's parts, one step each (web `machine.path`, `machine.step.*`). */
    const val PATH = "The parts of this machine, one step each"
    const val STEP_DECIDED = "What the plan chose"
    const val STEP_SETTINGS = "You can also set"
    fun stepOf(n: Int, total: Int) = "Step $n of $total"
    fun stepYours(n: Int) = "$n set by you"
    fun stepMore(n: Int) = "More settings ($n)"
    fun stepBack(label: String) = "Back: $label"
    fun stepNext(label: String) = "Next: $label"
    /** Settings' way to the Machine screen (web `settings.onMachine*`, `settings.advanced.help`). */
    const val ON_MACHINE = "How this machine runs it"
    const val ON_MACHINE_HELP = "Devices, threads, memory, the expert cache and speculative decoding live on the Machine " +
        "screen, beside the plan that chooses them, so you see what a change does before you keep it."
    const val ON_MACHINE_OPEN = "Open Machine"
    const val ADVANCED_HELP = "Everything else about the answer that the engine lets you set, including the experimental and debug options."
    /** Why the plan is what it is, step by step (web `machine.tab.why`, `machine.story.*`). */
    const val WHY_PLAN = "Why this plan"
    const val STORY_MEMORY = "Free memory"
    const val STORY_MODEL = "The model"
    const val STORY_SO = "So"
    /** What a failed call says when the server gave no message of its own. */
    const val NOT_SAVED = "Saving failed; your change is not applied yet. Try again."
    const val NOT_RESET = "The reset failed. Try again."
    const val NOT_APPLIED = "The plan could not be applied. Try again."

    /** The network card's point, said while folded too. */
    const val SERVE_NETWORK = "Serve on the network"
    const val SERVE_NETWORK_LEAD = "Your computer and other devices can use this phone's model, as an OpenAI-compatible server."

    const val THEME = "Theme"
    const val THEME_SYSTEM = "System"

    /** Each palette's name, by its id (ui/Palettes.kt). A test checks that every palette has one. */
    val PALETTE_NAMES = mapOf(
        "ink" to "Ink",
        "mist" to "Mist",
    )

    /** A palette's name; an id with none here reads as itself, capitalised, rather than as nothing. */
    fun paletteName(id: String): String = PALETTE_NAMES[id] ?: id.replaceFirstChar { it.uppercaseChar() }

    /** What System does, naming the palettes it picks: [light] by day, [dark] by night. */
    fun themeHint(light: String, dark: String) = "System follows the device: ${paletteName(light)} by day, ${paletteName(dark)} by night."
}
