import BmoeKit
import SwiftUI

/// The server's conversations, newest first: title, state, when it changed. Open, rename, delete,
/// new, and a filter on the titles (the web sidebar's search).
struct ConversationsView: View {
    @EnvironmentObject private var chat: ChatModel
    @Environment(\.dismiss) private var dismiss
    @State private var renaming: ConversationSummary?
    @State private var newTitle = ""
    @State private var query = ""

    private var shown: [ConversationSummary] {
        let q = query.trimmingCharacters(in: .whitespaces)
        return q.isEmpty ? chat.conversations : chat.conversations.filter { $0.displayTitle.localizedCaseInsensitiveContains(q) }
    }

    var body: some View {
        NavigationStack {
            List {
                ForEach(shown) { c in
                    Button {
                        chat.open(c.id)
                        dismiss()
                    } label: {
                        HStack(spacing: Grid.s) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(c.displayTitle).font(.ui(16, weight: c.id == chat.current?.id ? .semibold : .regular))
                                    .foregroundStyle(Palette.onShell).lineLimit(1)
                                if let u = c.updated {
                                    Text(u.formatted(.relative(presentation: .named))).font(.ui(12)).foregroundStyle(Palette.onShellMuted).lineLimit(1)
                                }
                            }
                            Spacer()
                            if c.state == "running" { ProgressView().controlSize(.small).tint(Palette.onShell) }
                            else if c.state == "error" { Badge(text: Words.t("state.error"), color: Palette.err) }
                        }
                    }
                    .listRowBackground(c.id == chat.current?.id ? Palette.shellHi : Palette.shell)
                    .listRowSeparatorTint(Palette.shellHi)
                    .accessibilityAddTraits(c.id == chat.current?.id ? .isSelected : [])
                    .swipeActions {
                        Button(role: .destructive) { chat.delete(c.id) } label: { Label(Words.t("action.delete"), systemImage: "trash") }
                        Button {
                            newTitle = c.title
                            renaming = c
                        } label: { Label(Words.t("conversation.rename"), systemImage: "pencil") }
                    }
                }
            }
            // The drawer of the other UIs: the navigation's ink, the open conversation raised in it.
            .listStyle(.plain)
            .scrollContentBackground(.hidden)
            .background(Palette.shell.ignoresSafeArea())
            .refreshable { await chat.refreshConversations() }
            .searchable(text: $query, placement: .navigationBarDrawer(displayMode: .always), prompt: Words.t("conversation.search"))
            .overlay {
                if shown.isEmpty {
                    Text(chat.conversations.isEmpty ? Words.t("conversation.none") : Words.t("conversation.noMatch"))
                        .font(.ui(15)).foregroundStyle(Palette.onShellMuted).multilineTextAlignment(.center).padding(Grid.m)
                }
            }
            .navigationTitle(Words.t("conversation.list"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button(Words.t("conversation.new")) {
                        chat.newChat()
                        dismiss()
                    }
                    .tint(Palette.onShell)
                }
            }
            .shellBar()
            .alert(Words.t("conversation.rename"), isPresented: Binding(get: { renaming != nil }, set: { if !$0 { renaming = nil } })) {
                TextField(Words.t("conversation.untitled"), text: $newTitle)
                Button(Words.t("action.save")) { if let c = renaming { chat.rename(c.id, to: newTitle) } }
                Button(Words.t("action.cancel"), role: .cancel) {}
            }
        }
    }
}

/// The conversation's system prompt (#625), or the new chat's when `conversation` is nil: the
/// person's own, written here, and what the model reads before the conversation, exactly as the next
/// message sends it. Without a folder the person's text is all the model gets, as in llama.cpp's web UI.
struct SystemPromptSheet: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var chat: ChatModel
    @Environment(\.dismiss) private var dismiss
    let conversation: String?
    let current: String
    @State private var prompt: SystemPrompt?
    @State private var own = ""
    @State private var error = ""
    @State private var saving = false

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: Grid.s) {
                    if prompt?.external == true {
                        Text(Words.t("system.external")).font(.ui(15))
                    } else {
                        Text(Words.t("system.lead"))
                            .font(.ui(13)).foregroundStyle(Palette.muted)
                        TextEditor(text: $own)
                            .font(.ui(15))
                            .frame(minHeight: 140)
                            .padding(Grid.s / 2)
                            .overlay(RoundedRectangle(cornerRadius: Grid.small).stroke(Palette.muted.opacity(0.4)))
                            .disabled(saving)
                            .accessibilityLabel(Words.t("system.title"))
                        if !error.isEmpty { Text(error).font(.ui(13)).foregroundStyle(Palette.warn) }
                        if let p = prompt, !p.added.isEmpty {
                            Text(Words.t("system.sent") + ":").font(.ui(13)).foregroundStyle(Palette.muted)
                            Text(p.added).font(.system(size: 13, design: .monospaced)).textSelection(.enabled)
                        }
                        if let n = prompt?.tokens {
                            Text(Words.tp("system.tokens", n)).font(.ui(13)).foregroundStyle(Palette.muted)
                        }
                    }
                }
                .padding(Grid.m)
            }
            .background(Palette.surface)
            .navigationTitle(Words.t("system.title"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button(Words.t("action.close")) { dismiss() } }
                if prompt?.external != true {
                    ToolbarItem(placement: .confirmationAction) {
                        Button(Words.t("action.save")) { Task { await save() } }.disabled(own == current || saving)
                    }
                }
            }
        }
        .task { await load() }
    }

    private func load() async {
        own = current
        guard let id = conversation else { return }
        do {
            let p = try await engine.api.systemPrompt(conversation: id)
            prompt = p
            own = p.own
        } catch {
            self.error = "\(Words.t("conversation.openFailed")) \(error.localizedDescription)"
        }
    }

    private func save() async {
        saving = true
        error = ""
        defer { saving = false }
        guard await chat.setSystem(own) else {
            error = "\(Words.t("system.failed")) \(chat.error?.message ?? "")"
            return
        }
        if conversation == nil { dismiss() } else { await load() }
    }
}

/// Edit and send again: the person's message, changed, replaces it and everything after it. The
/// images it carried go again as they were (the web UI's rule: an edit changes the words).
struct EditMessageSheet: View {
    @EnvironmentObject private var chat: ChatModel
    @Environment(\.dismiss) private var dismiss
    let item: ConversationItem
    @State private var text = ""

    var body: some View {
        NavigationStack {
            VStack(alignment: .leading, spacing: Grid.s) {
                if !item.images.isEmpty {
                    WrapRow {
                        ForEach(Array(item.images.enumerated()), id: \.offset) { _, url in DataURLThumbnail(dataURL: url, side: 64) }
                    }
                    .padding(.horizontal, Grid.m).padding(.top, Grid.s)
                }
                TextEditor(text: $text)
                    .font(.ui(17))
                    .padding(Grid.s)
                    .scrollContentBackground(.hidden)
            }
            .background(Palette.surface)
            .navigationTitle(Words.t("message.edit"))
            .navigationBarTitleDisplayMode(.inline)
            .safeAreaInset(edge: .bottom) {
                Text(Words.t("message.edit.hint"))
                    .font(.ui(13)).foregroundStyle(Palette.muted).padding(Grid.m)
            }
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button(Words.t("action.cancel")) { dismiss() }.tint(Palette.onShell) }
                ToolbarItem(placement: .confirmationAction) {
                    Button(Words.t("message.edit.send")) {
                        chat.edit(item, to: text, images: item.images)
                        dismiss()
                    }
                    .tint(Palette.onShell)
                    .disabled(text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty && item.images.isEmpty)
                }
            }
            .shellBar()
        }
        .onAppear { text = item.text }
    }
}

