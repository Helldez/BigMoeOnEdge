import BmoeKit
import SwiftUI

/// Chat (docs/screens.md, docs/agent.md): a conversation held by the server, plain chat on a phone,
/// with its messages as the answer streams (the model's thinking folded above its answer, and the
/// server's notices), and the composer under them.
struct ChatView: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var chat: ChatModel
    @EnvironmentObject private var nav: Navigator
    var openModels: () -> Void

    @State private var showConversations = false
    @State private var editing: ConversationItem?
    @State private var showSystem = false
    /// Following the answer (the rule of every UI): pinned to the bottom while the reader is there;
    /// once they scroll up it stays where they are, and Jump to latest pins it again.
    @State private var following = true

    var body: some View {
        VStack(spacing: 0) {
            transcript
            Composer(sent: { following = true })
        }
        .background(Palette.bg)
        .toolbar {
            ToolbarItem(placement: .navigationBarLeading) {
                Button { showConversations = true } label: { Image(systemName: "sidebar.left") }
                    .tint(Palette.onShell)
                    .accessibilityLabel(Words.t("conversation.list"))
            }
            // The open conversation's title, the conversations being a sheet a person has to open,
            // and while it is answered the model writing it in small words under it (#803).
            ToolbarItem(placement: .principal) {
                VStack(spacing: 0) {
                    Text(chat.current?.displayTitle ?? Words.t("conversation.new"))
                        .font(.ui(16, weight: .semibold)).foregroundStyle(Palette.onShell).lineLimit(1).truncationMode(.tail)
                    if chat.running, let model = engine.info?.model?.label {
                        Text(model).font(.ui(11)).foregroundStyle(Palette.onShellMuted).lineLimit(1).truncationMode(.middle)
                    }
                }
                .accessibilityElement(children: .combine)
            }
            ToolbarItem(placement: .navigationBarTrailing) {
                HStack {
                    Button { showSystem = true } label: { Image(systemName: "info.circle") }
                        .tint(Palette.onShell)
                        .accessibilityLabel(Words.t("system.show"))
                    Button { chat.newChat() } label: { Image(systemName: "square.and.pencil") }
                        .tint(Palette.onShell)
                        .accessibilityLabel(Words.t("conversation.new"))
                }
            }
        }
        .sheet(isPresented: $showConversations) {
            ConversationsView().presentationDetents([.medium, .large])
        }
        .sheet(item: $editing) { item in
            EditMessageSheet(item: item)
        }
        .sheet(isPresented: $showSystem) {
            SystemPromptSheet(conversation: chat.current?.id, current: chat.system)
        }
        // Another conversation opens at its end.
        .onChange(of: chat.current?.id) { _ in following = true }
    }

    // MARK: the transcript

    private var transcript: some View {
        ScrollViewReader { proxy in
            ScrollView {
                LazyVStack(alignment: .leading, spacing: Grid.m) {
                    if let note = chat.migrationNote {
                        Banner(text: note, color: Palette.accent) {
                            Button(Words.t("action.dismiss")) { chat.migrationNote = nil }.buttonStyle(.appSecondary)
                        }
                    }
                    if chat.items.isEmpty && !chat.running && chat.decisions.isEmpty {
                        if chat.loadingConversation { ProgressView().frame(maxWidth: .infinity).padding(.top, Grid.xl) } else { empty }
                    }
                    ForEach(chat.items) { item in
                        ItemView(item: item, answerAgain: item.id == chat.answerAgainOn, edit: { editing = $0 })
                    }
                    if chat.running && !(chat.items.last?.streaming ?? false) {
                        WaitingRow(prefill: chat.prefill)
                    }
                    ForEach(chat.decisions) { DecisionView(card: $0) }
                    if chat.deciding {
                        HStack(spacing: Grid.s) {
                            ProgressView().controlSize(.small)
                            Text(Words.t("choose.pending")).font(.ui(14)).foregroundStyle(Palette.muted)
                        }
                    }
                    if let e = chat.error { errorBanner(e) }
                    // Back at the end by scrolling: following again, as Jump to latest would.
                    Color.clear.frame(height: 1).id(Self.bottom)
                        .onAppear { following = true }
                }
                .padding(Grid.m)
            }
            .scrollDismissesKeyboard(.interactively)
            // Only the reader's own drag up lets go of the end: an answer growing never does.
            .simultaneousGesture(DragGesture(minimumDistance: 12).onChanged { g in
                if g.translation.height > 12 { following = false }
            })
            .onChange(of: chat.items) { _ in if following { proxy.scrollTo(Self.bottom, anchor: .bottom) } }
            .onChange(of: chat.decisions.count) { _ in
                if following { withAnimation { proxy.scrollTo(Self.bottom, anchor: .bottom) } }
            }
            .overlay(alignment: .bottom) {
                if !following && !chat.items.isEmpty {
                    Button {
                        following = true
                        withAnimation { proxy.scrollTo(Self.bottom, anchor: .bottom) }
                    } label: {
                        Label(Words.t("conversation.jump"), systemImage: "arrow.down")
                            .font(.ui(14, weight: .semibold))
                    }
                    .buttonStyle(.appSecondary)
                    .padding(.bottom, Grid.s)
                }
            }
        }
    }

    private static let bottom = "bottom"

    /// The welcome: Moe over the name, the promise that nothing
    /// leaves, and the question. A phone has no folders to give a job, so the line asks only for a
    /// question; with no model loaded the way to Models is under it (the composer says to load one).
    private var empty: some View {
        VStack(spacing: 12) {
            // The state while there is one to say ("No model loaded", "Loading the model…"); the
            // promise that nothing leaves once a model can answer. Moe wears its mood.
            let said = StatusWords.say(.of(engine: engine))
            SealedLogo(mood: said.mood).padding(.bottom, 4)
            Text(said.text)
                .font(.ui(15, weight: .medium)).foregroundStyle(said.mood == .alert ? Palette.warn : Palette.muted)
            Text(Words.t("conversation.welcome"))
                .font(.display(24)).foregroundStyle(Palette.text)
                .padding(.top, Grid.s)
                .accessibilityAddTraits(.isHeader)
            Text(Words.t("conversation.welcome.plain")).font(.ui(15)).foregroundStyle(Palette.muted)
            if engine.ready && !chat.running && !chat.sending {
                // The first success is one tap away: a question that shows what the model does,
                // sent as it is, editable afterwards like any message.
                VStack(spacing: Grid.s) {
                    ForEach(Setup.tries, id: \.self) { q in
                        Button { Task { await chat.send(q) } } label: {
                            Text(q).font(.ui(15)).foregroundStyle(Palette.text).multilineTextAlignment(.leading)
                                .frame(maxWidth: .infinity, alignment: .leading)
                                .padding(.horizontal, 14).padding(.vertical, 12)
                                .box(edge: Palette.line, radius: Grid.radius)
                        }
                        .buttonStyle(.plain)
                    }
                }
                .padding(.top, Grid.m)
                .accessibilityElement(children: .contain)
                .accessibilityLabel(Words.t("conversation.try"))
            }
            if !engine.ready {
                Button(Words.t("nav.models"), action: openModels).buttonStyle(.appPrimary).padding(.top, Grid.s)
            }
        }
        .multilineTextAlignment(.center)
        .frame(maxWidth: .infinity)
        .padding(.top, 72)
    }

    /// Decided on by the error's code, never its wording (docs/server-api.md).
    private func errorBanner(_ e: TurnError) -> some View {
        let ctx = e.code == APIError.contextFull ? engine.contextAdvice : nil
        return Banner(text: ctx?.fullText ?? e.message, color: Palette.err) {
            HStack(spacing: Grid.s) {
                switch e.code {
                case APIError.contextFull:
                    Button(Words.t("conversation.new")) { chat.newChat() }.buttonStyle(.appPrimary)
                    if let ctx { Button(Words.t("context.raise", ["label": ctx.label])) { nav.openSetting(ctx.key) }.buttonStyle(.appSecondary) }
                case APIError.noModel:
                    Button(Words.t("nav.models"), action: openModels).buttonStyle(.appPrimary)
                default:
                    EmptyView()
                }
                Button(Words.t("action.dismiss")) { chat.error = nil }.buttonStyle(.appSecondary)
            }
        }
    }
}

/// A decision's card: the question with its options, each with the probability the model put on
/// it, the picked one marked.
struct DecisionView: View {
    let card: DecisionCard

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            Text(card.question).font(.ui(15)).foregroundStyle(Palette.text)
            ForEach(Array(card.result.scores.enumerated()), id: \.offset) { i, c in
                ChoiceRow(choice: c, picked: i == card.result.best)
            }
            if !card.result.metrics.isEmpty {
                Text(card.result.metrics).font(.figure(13)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
            }
            Text(Words.t("choose.notKept")).font(.ui(12)).foregroundStyle(Palette.muted)
        }
        .card(padding: 12)
    }
}

/// One option of a decision, with the probability the model put on it; the picked one marked.
struct ChoiceRow: View {
    let choice: ChoiceScore
    let picked: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                Text("\(choice.label)) \(choice.text)").font(.ui(15, weight: picked ? .semibold : .regular))
                    .foregroundStyle(picked ? Palette.accentInk : Palette.text)
                Spacer()
                Text(String(format: "%.1f%%", choice.probability * 100)).font(.figure(14)).foregroundStyle(Palette.muted)
            }
            Meter(fraction: choice.probability, color: picked ? Palette.accent : Palette.muted, height: 6)
        }
    }
}

/// Where the answer will be, before its first word: the logo breathing, a few words on the stage,
/// and while the prompt is read a thin bar that fills with the engine's own count ([Prefill]). No
/// figure: what a person needs on a long read is to see it move (the web UI's `Waiting`).
private struct WaitingRow: View {
    let prefill: Prefill?
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var chat: ChatModel
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var readingSince: Date?

    var body: some View {
        let reading = prefill?.reading ?? false
        HStack(spacing: Grid.m) {
            // Opacity 1 to 0.45 and back, 1.4 s each way: the web's breathing mark.
            TimelineView(.animation(paused: reduceMotion)) { tl in
                let phase = tl.date.timeIntervalSinceReferenceDate.truncatingRemainder(dividingBy: 2.8) / 2.8
                Logo(size: 28).opacity(reduceMotion ? 1 : 1 - 0.55 * (0.5 - 0.5 * cos(2 * .pi * phase)))
            }
            .frame(width: 28, height: 28)
            .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 6) {
                TimelineView(.periodic(from: .now, by: 1)) { tl in
                    Text(words(reading: reading, now: tl.date)).font(.ui(14)).foregroundStyle(Palette.muted)
                }
                if let p = prefill, p.worthABar {
                    GeometryReader { g in
                        ZStack(alignment: .leading) {
                            Capsule().fill(Palette.line)
                            Capsule().fill(Palette.seal).frame(width: g.size.width * p.share)
                        }
                    }
                    .frame(height: 3)
                    .animation(.easeOut(duration: 0.6), value: p.share)
                    .accessibilityHidden(true)
                }
            }
            .frame(maxWidth: 240, alignment: .leading)
        }
        .onAppear { readingSince = reading ? Date() : nil }
        .onChange(of: reading) { now in readingSince = now ? Date() : nil }
    }

    /// One order on every UI: a model still loading, the message on its way, the prompt read, then
    /// the wait for the first word.
    private func words(reading: Bool, now: Date) -> String {
        if engine.loading { return Words.t("buddy.loading") }
        if chat.sending { return Words.t("waiting.sending") }
        guard reading else { return Words.t("buddy.thinking") }
        if let since = readingSince, now.timeIntervalSince(since) > Prefill.longReadSeconds {
            return Words.t("waiting.readingLong")
        }
        return Words.t("waiting.reading")
    }
}
