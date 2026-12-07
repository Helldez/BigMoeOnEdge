// Renders the app icon from the mark: the lines, circles and rects of docs/assets/logo/icon-ink.svg
// (the mark for a dark ground, generated from design/logo.json) in white on the icon's gradient, at
// the icon's share of the side, both read from design/logo.json's `icon` (docs/design.md, "The
// app icon"), at the one size the asset catalog needs.
//
//   xcrun swift examples/ios/app/Resources/make-icon.swift docs/assets/logo/icon-ink.svg \
//       design/logo.json examples/ios/app/Resources/Assets.xcassets/AppIcon.appiconset/icon-1024.png
import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

let args = CommandLine.arguments
precondition(args.count == 4, "usage: make-icon.swift <icon-ink.svg> <logo.json> <out.png>")
let svg = try String(contentsOfFile: args[1], encoding: .utf8)
let side: CGFloat = 1024
let icon = (try JSONSerialization.jsonObject(with: Data(contentsOf: URL(fileURLWithPath: args[2]))) as! [String: Any])["icon"] as! [String: Any]
/// The mark's box takes this share of the side; the rest is the ground around it, so the system's
/// rounded mask cuts nothing of it.
let fill = CGFloat(icon["scale"] as! Double)
let white = CGColor(red: 1, green: 1, blue: 1, alpha: 1)

func attribute(_ name: String, _ tag: Substring) -> String? {
    guard let r = tag.range(of: " \(name)=\"") else { return nil }
    let rest = tag[r.upperBound...]
    return rest.firstIndex(of: "\"").map { String(rest[..<$0]) }
}

func color(_ hex: String) -> CGColor? {
    guard hex.hasPrefix("#"), let v = UInt32(hex.dropFirst(), radix: 16) else { return nil }
    // In sRGB, the space the hex values are written in: CGColor(red:green:blue:) is generic RGB and
    // would shift them on the way into the sRGB bitmap.
    let c = [CGFloat((v >> 16) & 0xFF) / 255, CGFloat((v >> 8) & 0xFF) / 255, CGFloat(v & 0xFF) / 255, 1]
    return CGColor(colorSpace: CGColorSpace(name: CGColorSpace.sRGB)!, components: c)
}

let ctx = CGContext(data: nil, width: Int(side), height: Int(side), bitsPerComponent: 8, bytesPerRow: 0,
                    space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!
// The gradient from the bottom left to the top right (CoreGraphics' y grows up here).
let stops = (icon["gradient"] as! [String]).compactMap(color)
let gradient = CGGradient(colorsSpace: CGColorSpace(name: CGColorSpace.sRGB), colors: stops as CFArray, locations: [0, 1])!
ctx.drawLinearGradient(gradient, start: CGPoint(x: 0, y: 0), end: CGPoint(x: side, y: side), options: [])

// The SVG's viewBox onto the middle of the icon, its y growing down as the SVG's does.
let box = (attribute("viewBox", svg[...]) ?? "0 0 100 100").split(separator: " ").compactMap { Double($0) }.map { CGFloat($0) }
let unit = side * fill / box[2]
ctx.translateBy(x: 0, y: side)
ctx.scaleBy(x: 1, y: -1)
ctx.translateBy(x: (side - box[2] * unit) / 2, y: (side - box[3] * unit) / 2)
ctx.scaleBy(x: unit, y: unit)
ctx.translateBy(x: -box[0], y: -box[1])

var rest = svg[...]
while let start = rest.range(of: "<"), let end = rest[start.upperBound...].range(of: ">") {
    let tag = rest[start.upperBound..<end.lowerBound]
    rest = rest[end.upperBound...]
    let n = { (k: String) in CGFloat(Double(attribute(k, tag) ?? "") ?? 0) }
    let path = CGMutablePath()
    if tag.hasPrefix("line ") {
        path.move(to: CGPoint(x: n("x1"), y: n("y1")))
        path.addLine(to: CGPoint(x: n("x2"), y: n("y2")))
    } else if tag.hasPrefix("circle ") {
        path.addEllipse(in: CGRect(x: n("cx") - n("r"), y: n("cy") - n("r"), width: 2 * n("r"), height: 2 * n("r")))
    } else if tag.hasPrefix("rect ") {
        let r = n("rx")
        path.addRoundedRect(in: CGRect(x: n("x"), y: n("y"), width: n("width"), height: n("height")), cornerWidth: r, cornerHeight: r)
    } else {
        continue
    }
    // The mark is white on the icon, whatever ink the dark ground's file uses.
    if attribute("fill", tag).flatMap(color) != nil {
        ctx.addPath(path)
        ctx.setFillColor(white)
        ctx.fillPath()
    }
    if attribute("stroke", tag).flatMap(color) != nil, n("stroke-width") > 0 {
        ctx.addPath(path)
        ctx.setStrokeColor(white)
        ctx.setLineCap(attribute("stroke-linecap", tag) == "round" ? .round : .butt)
        ctx.setLineWidth(n("stroke-width"))
        ctx.strokePath()
    }
}

let out = CGImageDestinationCreateWithURL(URL(fileURLWithPath: args[3]) as CFURL, UTType.png.identifier as CFString, 1, nil)!
CGImageDestinationAddImage(out, ctx.makeImage()!, nil)
precondition(CGImageDestinationFinalize(out))
