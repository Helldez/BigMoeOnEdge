import BmoeKit
import PhotosUI
import SwiftUI

/// The composer: the message with the images attached to it, or a question and its options to
/// choose from; and, when the model can think, whether this message lets it (the web's switch).
struct Composer: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var chat: ChatModel
    /// A message went: the transcript follows its answer again.
    var sent: () -> Void = {}
    @State private var input = ""
    /// Thinking for the next messages, set here; nil follows the setting.
    @State private var think: Bool?
    @State private var choosing = false
    @State private var options = ""
    /// The images going with the message, until the server takes it: a refused message keeps them.
    @State private var images: [PendingImage] = []
    @State private var imageError: String?
    @State private var picking = false
    @State private var picked: [PhotosPickerItem] = []
    @State private var takingPhoto = false

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            if engine.loading {
                Text(Words.t("composer.loading"))
                    .font(.ui(13)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
            }
            if !images.isEmpty { attachments }
            if let imageError {
                Text(imageError).font(.ui(13)).foregroundStyle(Palette.err).fixedSize(horizontal: false, vertical: true)
            }
            if choosing {
                Text(Words.t("choose.hint"))
                    .font(.ui(13)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
                AppField(placeholder: Words.t("choose.options.placeholder"), text: $options, axis: .vertical)
                    .lineLimit(2...6)
            }
            TextField(choosing ? Words.t("choose.question")
                      : engine.ready || engine.loading ? Words.t("composer.placeholder") : Words.t("composer.placeholder.noModel"),
                      text: $input, axis: .vertical)
                .lineLimit(1...6)
                .font(.ui(17))
                .foregroundStyle(Palette.text)
                .tint(Palette.accent)
                .padding(.horizontal, 4)
                .padding(.top, 2)
            HStack(alignment: .center, spacing: Grid.s) {
                controls
                Spacer(minLength: 0)
                if chat.running {
                    Button { chat.stop() } label: { Image(systemName: "stop.fill").frame(width: 22, height: 22) }
                        .buttonStyle(.appDestructive)
                        .accessibilityLabel(Words.t("composer.stop"))
                } else {
                    Button(action: submit) { Image(systemName: "arrow.up").frame(width: 22, height: 22) }
                        .buttonStyle(.appPrimary)
                        .disabled(!canSubmit)
                        .accessibilityLabel(choosing ? Words.t("choose.send") : Words.t("composer.send"))
                }
            }
        }
        // A sheet of its own: the field's strong edge, a soft shadow, a control's corner.
        .padding(12)
        .box(edge: Palette.lineStrong, radius: Grid.radius)
        .padding(.horizontal, Grid.m)
        .padding(.top, Grid.s)
        .padding(.bottom, 12)
        // The system's photo picker, up to what the message still has room for, images only.
        .photosPicker(isPresented: $picking, selection: $picked, maxSelectionCount: max(1, ImageAttachments.maxImages - images.count),
                      matching: .images)
        .onChange(of: picked) { items in
            guard !items.isEmpty else { return }
            picked = []
            Task { await attach(items) }
        }
        .fullScreenCover(isPresented: $takingPhoto) {
            CameraPicker { data in
                imageError = PickedImage.attach(mime: ImageAttachments.fallbackMIME, data: data, to: &images)
            }
            .ignoresSafeArea()
        }
    }

    /// The Thinking switch of the loaded model, nil when there is nothing to switch.
    private var thinkSwitch: ThinkingSwitch? {
        engine.ready ? ThinkingSwitch(model: engine.info?.model, config: engine.config) : nil
    }
    private var canThink: Bool { thinkSwitch != nil }
    private var thinkDefault: Bool { thinkSwitch?.startsOn ?? false }
    private var thinking: Bool { think ?? thinkDefault }

    /// What goes with the message: Thinking, when the model can, Choose from options, which turns
    /// the composer into a question and its options, and an image, from the library or the camera.
    /// The image entries stay in the menu when the model cannot read one, disabled, with the reason.
    private var controls: some View {
        HStack(spacing: Grid.s) {
            Menu {
                if canThink {
                    Toggle(isOn: Binding(get: { thinking }, set: { think = $0 })) {
                        Text(Words.t("composer.think"))
                        Text(thinkSwitch?.alwaysThinks == true ? Words.t("composer.think.budget") : Words.t("composer.think.hint"))
                    }
                }
                Toggle(isOn: $choosing) {
                    Label(Words.t("choose.toggle"), systemImage: "checklist")
                }
                Button { picking = true } label: {
                    Text(Words.t("composer.image.add"))
                    if let imageReason { Text(imageReason) }
                    Image(systemName: "photo")
                }
                .disabled(imageReason != nil)
                if CameraPicker.available {
                    Button { takingPhoto = true } label: {
                        Text(Words.t("composer.camera"))
                        if let imageReason { Text(imageReason) }
                        Image(systemName: "camera")
                    }
                    .disabled(imageReason != nil)
                }
            } label: {
                chip(choosing ? Words.t("choose.on") : Words.t("composer.add"), icon: choosing ? "checklist.checked" : "plus", on: choosing)
            }
            .accessibilityLabel(choosing ? Words.t("choose.on") : Words.t("composer.more"))
            // Said only when this message departs from the setting: a default is not news.
            if canThink, let think, think != thinkDefault {
                Text(think ? Words.t("composer.think") : Words.t("composer.think.off"))
                    .font(.caps(12)).foregroundStyle(Palette.accentInk).lineLimit(1)
            }
        }
    }

    /// Why an image cannot be attached now: a decision is its question and options only; otherwise
    /// what the loaded model can read.
    private var imageReason: String? {
        choosing ? Words.t("composer.image.choose") : chat.imageReason
    }

    /// The images attached so far, each with its remove button, above the words.
    private var attachments: some View {
        WrapRow {
            ForEach(images) { image in
                DataURLThumbnail(dataURL: image.dataURL, side: 64)
                    .overlay(alignment: .topTrailing) {
                        Button {
                            images.removeAll { $0.id == image.id }
                            imageError = nil
                        } label: {
                            Image(systemName: "xmark.circle.fill")
                                .font(.ui(18))
                                .foregroundStyle(Palette.text, Palette.surface)
                                .padding(2)
                        }
                        .accessibilityLabel(Words.t("composer.image.remove"))
                    }
            }
        }
    }

    /// Reads what was picked and attaches each under the composer's rules; the first refusal is
    /// shown and the rest still go in, until the message is full (nothing more is read then).
    private func attach(_ items: [PhotosPickerItem]) async {
        var refused: String?
        for item in items {
            if images.count >= ImageAttachments.maxImages {
                refused = refused ?? ImageAttachments.accept(mime: ImageAttachments.fallbackMIME, bytes: 0, count: images.count)
                break
            }
            // A library item that loads nothing: a photo still in iCloud, or one the system could
            // not hand over.
            guard let loaded = await PickedImage.load(item) else {
                refused = refused ?? Words.t("composer.image.unreadable")
                continue
            }
            if let why = PickedImage.attach(mime: loaded.mime, data: loaded.data, to: &images) { refused = refused ?? why }
        }
        imageError = refused
    }

    private func chip(_ text: String, icon: String, on: Bool = false) -> some View {
        HStack(spacing: 4) {
            Image(systemName: icon).font(.ui(12))
            Text(text).font(.caps(13)).lineLimit(1)
        }
        .foregroundStyle(on ? Palette.accentInk : Palette.text)
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .background(RoundedRectangle(cornerRadius: Grid.control).fill(on ? Palette.accentTint : Palette.surface2))
    }

    private var canSubmit: Bool {
        let hasText = !input.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
        guard engine.serverUp else { return false }
        if choosing { return hasText && engine.ready && !chat.deciding && Decide.parseOptions(options).count >= 2 }
        return (hasText || !images.isEmpty) && !chat.sending
    }

    private func submit() {
        if choosing {
            chat.choose(input, options: Decide.parseOptions(options))
            input = ""
            return
        }
        // The words and the images stay in the composer until the server takes them: a refused
        // message (a model without its projector, an image too large to decode) is still there to
        // change and send again, with the server's reason in the error banner.
        let text = input, attached = images
        imageError = nil
        Task {
            if await chat.send(text, images: attached.map(\.dataURL), think: canThink ? thinking : nil) {
                input = ""
                images.removeAll { image in attached.contains { $0.id == image.id } }
                sent()
            }
        }
    }
}

