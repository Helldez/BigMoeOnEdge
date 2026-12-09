import SwiftUI

/// A box of the language. A sheet (a card, an answer) is a fill with a soft 14-point corner and a
/// hairline edge, an inner box the same at 9 points; flat: only what floats over
/// the page (a menu, a dialog) casts a shadow, and the system draws those.
struct Box: ViewModifier {
    var fill = Palette.surface
    var edge: Color?
    var radius = Grid.radius

    func body(content: Content) -> some View {
        let shape = RoundedRectangle(cornerRadius: radius, style: .continuous)
        content
            .background(shape.fill(fill))
            .overlay(shape.strokeBorder(edge ?? Palette.line, lineWidth: Grid.line))
    }
}

extension View {
    func box(fill: Color = Palette.surface, edge: Color? = nil, radius: CGFloat = Grid.radius) -> some View {
        modifier(Box(fill: fill, edge: edge, radius: radius))
    }

    /// A card: the padding of the grid inside the box.
    func card(padding: CGFloat = Grid.m) -> some View {
        self.padding(padding).frame(maxWidth: .infinity, alignment: .leading).box()
    }
}

/// A button of the language: the primary one (one a screen) filled with the accent's fill, a
/// secondary on the second surface, a destructive one in the error's tint. Pressed, it dims: the
/// system's feedback.
struct AppButtonStyle: ButtonStyle {
    enum Kind { case primary, secondary, destructive }
    var kind: Kind = .secondary
    @Environment(\.isEnabled) private var enabled

    func makeBody(configuration: Configuration) -> some View {
        let shape = RoundedRectangle(cornerRadius: Grid.control, style: .continuous)
        return configuration.label
            .font(.ui(15, weight: .semibold))
            .lineLimit(1)
            .padding(.horizontal, 14)
            .padding(.vertical, 9)
            .foregroundStyle(foreground)
            .background(shape.fill(fill))
            .overlay(shape.strokeBorder(kind == .secondary ? Palette.line : .clear, lineWidth: Grid.line))
            .opacity(enabled ? (configuration.isPressed ? 0.7 : 1) : 0.45)
            .contentShape(shape)
    }

    private var fill: Color {
        switch kind {
        case .primary: return Palette.accentFill
        case .secondary: return Palette.surface2
        case .destructive: return Palette.errTint
        }
    }

    private var foreground: Color {
        switch kind {
        case .primary: return Palette.onAccent
        case .secondary: return Palette.text
        case .destructive: return Palette.err
        }
    }
}

extension ButtonStyle where Self == AppButtonStyle {
    static var appSecondary: AppButtonStyle { AppButtonStyle() }
    static var appPrimary: AppButtonStyle { AppButtonStyle(kind: .primary) }
    static var appDestructive: AppButtonStyle { AppButtonStyle(kind: .destructive) }
}

/// A short label on its colour's tint, round-ended, in sentence case: a state, a source, a level.
struct Badge: View {
    let text: String
    var color: Color = Palette.muted

    var body: some View {
        Text(text)
            .font(.caps(12))
            // The accent is too light for words on its tint in the light scheme: its ink says them.
            .foregroundStyle(color == Palette.accent ? Palette.accentInk : color)
            .padding(.horizontal, 8)
            .padding(.vertical, 2)
            .background(RoundedRectangle(cornerRadius: Grid.control).fill(Palette.tint(color)))
    }
}

/// A meter: the second surface as the track, the fill, rounded ends (a track is the one pill of the
/// language beside a switch), and where there is one a
/// mark at a second figure (what a plan credited, beside what was measured).
struct Meter: View {
    let fraction: Double
    var color: Color = Palette.accent
    var height: CGFloat = 8
    var mark: Double?

    var body: some View {
        GeometryReader { g in
            ZStack(alignment: .leading) {
                Capsule().fill(Palette.surface2)
                Capsule().fill(color).frame(width: g.size.width * min(1, max(0, fraction)))
                if let mark {
                    Rectangle().fill(Palette.text).frame(width: 2)
                        .offset(x: max(0, g.size.width * min(1, max(0, mark)) - 2))
                }
            }
        }
        .frame(height: height)
        .clipShape(Capsule())
    }
}

/// A section title.
struct SectionTitle: View {
    let text: String
    var trailing: String?

    init(_ text: String, trailing: String? = nil) {
        self.text = text
        self.trailing = trailing
    }

    var body: some View {
        HStack(alignment: .firstTextBaseline) {
            Text(text).font(.display(18)).foregroundStyle(Palette.text)
            Spacer()
            if let trailing { Text(trailing).font(.figure(13)).foregroundStyle(Palette.muted) }
        }
    }
}

/// A banner: a message on a semantic colour's tint, with an action when there is one to take.
struct Banner<Actions: View>: View {
    let text: String
    var color: Color = Palette.warn
    @ViewBuilder var actions: Actions

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            Text(text).font(.ui(15)).foregroundStyle(Palette.text).fixedSize(horizontal: false, vertical: true)
            actions
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(RoundedRectangle(cornerRadius: Grid.small, style: .continuous).fill(Palette.tint(color)))
        .overlay(alignment: .leading) {
            Rectangle().fill(color).frame(width: 3).padding(.vertical, 8)
        }
    }
}

extension Banner where Actions == EmptyView {
    init(text: String, color: Color = Palette.warn) {
        self.init(text: text, color: color) { EmptyView() }
    }
}

/// A text field of the language: the surface, the strong line of a field's edge, the accent while
/// focused.
struct AppField: View {
    let placeholder: String
    @Binding var text: String
    var mono = false
    var axis: Axis = .horizontal
    @FocusState private var focused: Bool

    var body: some View {
        // A one-line field is round-ended; one that grows is a small part's corner.
        let shape = RoundedRectangle(cornerRadius: axis == .vertical ? Grid.small : Grid.control, style: .continuous)
        TextField(placeholder, text: $text, axis: axis)
            .font(mono ? .code : .ui(17))
            .foregroundStyle(Palette.text)
            .tint(Palette.accent)
            .focused($focused)
            .padding(.horizontal, 12)
            .padding(.vertical, 10)
            .background(shape.fill(Palette.surface))
            .overlay(shape.strokeBorder(focused ? Palette.focus : Palette.lineStrong, lineWidth: focused ? 2 : Grid.line))
    }
}

/// A figure and its name, as the engine reports it.
struct Figure: View {
    let value: String
    let label: String

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(value).font(.figure(20, bold: true)).foregroundStyle(Palette.text)
            Text(label).font(.ui(12)).foregroundStyle(Palette.muted)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}

/// A card that opens on a tap: a title, a line on what it holds, and its rows. Open or shut on its
/// own, or by `isOpen` where a link has to open it.
struct Fold<Content: View>: View {
    let title: String
    /// How many rows it holds, said beside the title in the muted figure face.
    var count: Int?
    var hint = ""
    var open = false
    var isOpen: Binding<Bool>?
    var boxed = true
    @ViewBuilder var content: Content
    @State private var shown: Bool?

    var body: some View {
        let opened = isOpen?.wrappedValue ?? shown ?? open
        let column = VStack(alignment: .leading, spacing: Grid.s) {
            Button {
                withAnimation(.easeInOut(duration: 0.15)) {
                    if let isOpen { isOpen.wrappedValue = !opened } else { shown = !opened }
                }
            } label: {
                // The chevron after the words, turning when it opens (docs/design.md, "Disclosures").
                HStack(alignment: .firstTextBaseline, spacing: Grid.s) {
                    Text(title).font(.display(17)).foregroundStyle(Palette.text).multilineTextAlignment(.leading)
                    if let count { Text("\(count)").font(.figure(14)).foregroundStyle(Palette.muted) }
                    Spacer()
                    Image(systemName: "chevron.down").font(.caption.bold())
                        .rotationEffect(.degrees(opened ? 180 : 0))
                        .foregroundStyle(Palette.muted)
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            if !hint.isEmpty { Text(hint).font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true) }
            if opened { content }
        }
        if boxed { column.card() } else { column.frame(maxWidth: .infinity, alignment: .leading) }
    }
}

/// The steps of a guided flow in one line, the current one marked, the ones behind it done.
struct Steps: View {
    let labels: [String]
    let current: Int

    var body: some View {
        HStack(spacing: 6) {
            ForEach(labels.indices, id: \.self) { i in
                Text("\(i + 1) \(labels[i])")
                    .font(.caps(13))
                    .foregroundStyle(i == current ? Palette.onAccent : i < current ? Palette.ok : Palette.muted)
                    .padding(.horizontal, 8).padding(.vertical, 3)
                    .background(RoundedRectangle(cornerRadius: Grid.control)
                        .fill(i == current ? Palette.accentFill : i < current ? Palette.okTint : Palette.surface2))
                    .accessibilityAddTraits(i == current ? .isSelected : [])
            }
        }
    }
}

/// A screen's body: the page colour and the grid's gutters, scrolled.
struct Page<Content: View>: View {
    @ViewBuilder var content: Content

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: Grid.l) { content }
                .padding(Grid.m)
        }
        .background(Palette.bg.ignoresSafeArea())
        .scrollDismissesKeyboard(.interactively)
    }
}

/// A dot in a state's colour, beside a line that names the state.
struct StateDot: View {
    let color: Color

    var body: some View { Circle().fill(color).frame(width: 8, height: 8) }
}
