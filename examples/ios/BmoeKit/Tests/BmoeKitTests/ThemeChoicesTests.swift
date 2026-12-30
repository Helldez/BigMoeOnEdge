import XCTest
@testable import BmoeKit

/// The theme a person chose: "system" or a palette's id, the old light/dark choice carried over.
final class ThemeChoicesTests: XCTestCase {
    private let themes = ThemeChoices(palettes: ["night", "day", "plum"], light: "day", dark: "night", fallback: "night")

    func testSystemComesFirstThenEveryPalette() {
        XCTAssertEqual(themes.choices, ["system", "night", "day", "plum"])
    }

    func testNothingStoredIsTheDefault() {
        XCTAssertEqual(themes.restore(nil), "night")
    }

    func testTheOldLightAndDarkBecomeTheirAppearancesPalettes() {
        XCTAssertEqual(themes.restore("light"), "day")
        XCTAssertEqual(themes.restore("dark"), "night")
    }

    func testAChoiceStillOfferedIsKept() {
        for c in themes.choices { XCTAssertEqual(themes.restore(c), c) }
    }

    func testAnUnknownIdIsTheDefault() {
        XCTAssertEqual(themes.restore("sepia"), "night")
        XCTAssertEqual(themes.restore(""), "night")
        XCTAssertEqual(themes.restore("Day"), "night", "ids are matched exactly")
    }

    func testADefaultOfSystemIsAllowed() {
        let t = ThemeChoices(palettes: ["night", "day"], light: "day", dark: "night", fallback: ThemeChoices.system)
        XCTAssertEqual(t.restore(nil), "system")
        XCTAssertEqual(t.restore("sepia"), "system")
    }

    func testSystemFollowsTheDevicesAppearance() {
        XCTAssertEqual(themes.palette(for: "system", deviceDark: false), "day")
        XCTAssertEqual(themes.palette(for: "system", deviceDark: true), "night")
    }

    func testAPaletteIgnoresTheDevicesAppearance() {
        XCTAssertEqual(themes.palette(for: "plum", deviceDark: false), "plum")
        XCTAssertEqual(themes.palette(for: "plum", deviceDark: true), "plum")
        XCTAssertEqual(themes.palette(for: "sepia", deviceDark: false), "night", "an unknown id shows the default")
    }

    func testLabels() {
        XCTAssertEqual(ThemeChoices.label("system"), "System")
        XCTAssertEqual(ThemeChoices.label("plum"), "Plum")
        XCTAssertEqual(ThemeChoices.label(""), "")
    }
}
