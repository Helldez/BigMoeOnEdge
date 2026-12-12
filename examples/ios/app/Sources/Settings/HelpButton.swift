import BmoeKit
import SwiftUI

/// The "?" beside a setting or a step (the web UI's HelpButton): what it is, in a sheet the person
/// opens. The page itself carries names and controls only.
struct HelpButton<Content: View>: View {
    let title: String
    @ViewBuilder let content: () -> Content
    @State private var open = false

    var body: some View {
        Button { open = true } label: {
            Image(systemName: "questionmark.circle").font(.system(size: 18)).foregroundStyle(Palette.muted)
                .frame(width: 44, height: 44)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(Words.t("param.help.about", ["label": title]))
        .sheet(isPresented: $open) {
            NavigationStack {
                ScrollView {
                    VStack(alignment: .leading, spacing: 12, content: content)
                        .font(.ui(16))
                        .foregroundStyle(Palette.text)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding(16)
                }
                .navigationTitle(title)
                .navigationBarTitleDisplayMode(.inline)
                .toolbar { ToolbarItem(placement: .confirmationAction) { Button(Words.t("action.close")) { open = false } } }
            }
            .presentationDetents([.medium, .large])
        }
    }
}

/// What a setting's "?" opens: what it does, what more and less of it do, why it holds the value it
/// holds, and what it adds to the command line.
struct ParamHelp: View {
    let spec: ParamSpec
    var flag = ""
    var why = ""

    var body: some View {
        HelpButton(title: spec.label) {
            if !spec.help.isEmpty { Text(spec.help) }
            ForEach(spec.effects, id: \.self) { e in Text("\(e.label): ").bold() + Text(e.text) }
            if !spec.details.isEmpty { Text(spec.details) }
            ForEach(spec.choices.filter { !$0.verdictWhy.isEmpty }, id: \.value) { c in
                Text("\(c.label): \(c.verdictWhy)").foregroundStyle(Palette.warn)
            }
            if !why.isEmpty {
                Text(Words.t("param.help.why")).bold()
                Text(why)
            }
            let command = flag.isEmpty ? spec.flag : flag
            if !command.isEmpty {
                Text(Words.t("param.help.command")).bold()
                Text(command).font(.system(size: 14, design: .monospaced)).textSelection(.enabled)
                Text("\(Words.t("param.default")) \(spec.defaultValue.display.isEmpty ? Words.t("param.none") : spec.defaultValue.display)")
                    .font(.ui(13)).foregroundStyle(Palette.muted)
            }
        }
    }
}
