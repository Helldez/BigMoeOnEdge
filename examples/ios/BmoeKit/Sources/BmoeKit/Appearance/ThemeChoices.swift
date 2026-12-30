import Foundation

/// How the app looks: "system", or one palette's id. The palettes themselves are the app's (generated
/// from design/palettes.json by scripts/design.py); this is the rule over their ids, so it names none.
public struct ThemeChoices: Equatable {
    /// The choice that follows the device's appearance.
    public static let system = "system"

    /// Every palette's id, in the order a person is offered them.
    public let palettes: [String]
    /// The palettes the device's light and dark appearances pick under "system".
    public let light: String
    public let dark: String
    /// What a person who never chose sees: a palette's id, or "system".
    public let fallback: String

    public init(palettes: [String], light: String, dark: String, fallback: String) {
        self.palettes = palettes
        self.light = light
        self.dark = dark
        self.fallback = fallback
    }

    /// What Settings offers: "system" first, then every palette.
    public var choices: [String] { [Self.system] + palettes }

    /// A stored choice read back. The choice was once "light" or "dark", the system's two
    /// appearances: each becomes the palette that appearance picks now. Anything not offered any
    /// more (a palette since removed, nothing stored) is the fallback.
    public func restore(_ stored: String?) -> String {
        switch stored {
        case "light": return light
        case "dark": return dark
        case let s? where choices.contains(s): return s
        default: return fallback
        }
    }

    /// The palette a choice shows on a device in its light or dark appearance.
    public func palette(for choice: String, deviceDark: Bool) -> String {
        let c = restore(choice)
        return c == Self.system ? (deviceDark ? dark : light) : c
    }

    /// A choice's name in Settings: the id, capitalised ("system" is "System").
    public static func label(_ choice: String) -> String { choice.prefix(1).uppercased() + choice.dropFirst() }
}
