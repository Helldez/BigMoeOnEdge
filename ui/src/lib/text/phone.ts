// The phone apps' own words, over en.ts: a key of en.ts said another way on a phone ("this phone"
// where the web says "this computer"), or a word only the phones show. scripts/words.py writes the
// Android and iOS dictionaries from en.ts with these on top; the web UI never reads this file.
// One entry per line, as in en.ts. An override keeps the {placeholders} of the word it replaces.
export const phone = {
  // Android: "this phone" where the web says "this computer".
  'buddy.measuring': 'Measuring this phone…',
  'buddy.hello': 'Private: everything stays on this phone.',
  'status.measuring.long': 'Measuring this phone for the plan. This can take a minute.',
  'machine.runs.note': 'Words a second, the last answer of each run. Load again opens a run with the settings and the plan it ran with, without measuring this phone again.',
  'figure.speed.hint': 'Tokens written per second. A token is a piece of a word: about three quarters of a word in English. The plan expected rate is what the plan predicted for this phone.',
  'network.help': 'Other devices on this network use this phone\'s engine as an OpenAI-compatible server. Changing this restarts the engine.',
  // A phone has no folders to work in: the welcome drops the folder clause.
  'conversation.welcome.plain': 'Ask a question.',
  // Words only the phones show.
  // The status line names the model ready, beside Unload (the web UI's model card names it on its own).
  'status.loadedModel': '{model} is loaded',
  'network.allow': 'Allow',
  'plan.applying': 'Applying…',
  'plan.applyFailed': 'The plan could not be applied. Try again.',
  'machine.choices.hint': 'In the order the plan decides them. A value you set stays yours until you give it back.',
  // Android's metrics records: shared through the system's share sheet, and read against each other.
  'metrics.records.share': 'Share',
  'metrics.records.selected': '{n} selected',
  'metrics.records.correlate.open': 'Side by side',
  'metrics.records.correlate.pick': 'Figures ({n})',
  'metrics.records.correlate.pivot': 'the one the others are read against',
  'metrics.records.config': 'What it ran with',
  'metrics.records.config.help': 'The top of every record: the settings the model was loaded with, beside what it then measured. Two records whose engine or settings differ are two experiments, not one comparison.',
  'metrics.records.config.waiting': 'The settings are explained once the engine is running.',
  'choose.off': 'Back to a message',
  // iOS: "this phone" where the web says "this computer" or "this browser".
  'composer.placeholder': 'Ask this phone…',
  'conversation.imported.one': 'Your earlier conversation was moved from this phone to the engine, where every conversation is kept.',
  'conversation.imported.other': 'Your {n} earlier conversations were moved from this phone to the engine, where every conversation is kept.',
  'advisor.calibrated': "Set by this phone's own answers: they ran at {share}% of the speed this list priced them at, so the plan's {planned} tok/s is scaled to match.",
  'advisor.kept': 'From the last time this phone was measured: loading a model measures it again.',
  'plan.noModel': 'Choose a model on Models: a plan is for one model on this phone.',
  'plan.measureFor': 'Measure this phone to see what the plan does with {name}.',
  'plan.measureNeedsModel': 'A plan is for one model on this phone: choose one, and loading it measures this phone.',
  'plan.progress.title': 'Measuring this phone',
  // Words only the iOS app shows: the engine runs inside it, and its composer has a camera.
  'conversation.importKept.one': 'One saved conversation stays on this phone for now: the engine did not take it whole, and the next start tries again.',
  'conversation.importKept.other': '{n} saved conversations stay on this phone for now: the engine did not take them whole, and the next start tries again.',
  'engine.start': 'Start',
  'engine.stopped': 'The engine was stopped.',
  'engine.exited': 'The engine stopped (exit {code}).',
  'engine.portTaken': 'Port {port} answers as a server this app did not start, so the engine is not used there. Start the engine again; if it persists, choose another port under Serve on the network.',
  'composer.add': 'Add',
  'composer.camera': 'Take a photo',
  'composer.image.unreadable': 'The image could not be read',
  'choose.notKept': 'A decision is not part of the conversation and is not kept.',
  'message.images.one': '1 image',
  'message.images.other': '{n} images',
  'models.downloads.one': '{n} download',
  'models.downloads.other': '{n} downloads',
  'models.addedNotFetchable': 'The server added the model, but its files are not ones this app can download.',
  'settings.thisApp': 'This app',
  'settings.notNumber': 'Enter a number',
  'settings.notNumber.auto': 'Enter a number or auto',
  'settings.atLeast': 'At least {min}',
  'settings.atMost': 'At most {max}',
  // Android's first run: a phone where the web says a computer, a file picked where it adds a folder.
  'setup.title': 'A private AI on this phone',
  'setup.lead': 'Big models run here, and nothing you write leaves this phone. Setting up is one download.',
  'setup.check.pending': 'Checking {name} on this phone…',
  'setup.other.have': 'Use a gguf file on this phone',
  'setup.download.keep': 'You can use the phone meanwhile; the model loads by itself when the download ends.',
  'setup.starting.help': 'The engine measures this phone once, then loads the model. The conversation opens by itself.',
  'setup.have': 'Already have a gguf file? Pick it on the phone',
  'setup.machine.title': 'This phone can hold {size} of a model in memory.',
  'setup.machine.unknown': 'How much of a model this phone can hold is not measured yet.',
  // Where a decision of the plan came from, beside it.
  'machine.source.measured': 'Measured here',
  'machine.source.derived': 'Worked out',
  'machine.source.policy': 'Rule',
  'machine.source.operator': 'Your setting',
  'machine.source.unprobed': 'Not measured yet',
} as const;
