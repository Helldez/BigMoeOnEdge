import SwiftUI

/// The cutting mat (docs/design.md, "Geometry"): under the machine's parts in the Wizard and under
/// the conversation. Its measures are `MatSpec`'s, shared with every UI, and its colours the
/// palette's ground and line.
private struct Mat: View {
    var body: some View {
        Canvas { ctx, size in
            var fine = Path(), firm = Path(), ticks = Path()
            for i in 0...Int(size.width / MatSpec.step) {
                let x = CGFloat(i) * MatSpec.step
                let isFirm = i.isMultiple(of: MatSpec.firmEvery)
                let end = CGPoint(x: x, y: size.height)
                if isFirm { firm.line(CGPoint(x: x, y: 0), end) } else { fine.line(CGPoint(x: x, y: 0), end) }
                ticks.line(CGPoint(x: x, y: 0), CGPoint(x: x, y: isFirm ? MatSpec.firmTick : MatSpec.fineTick))
            }
            for i in 0...Int(size.height / MatSpec.step) {
                let y = CGFloat(i) * MatSpec.step
                let isFirm = i.isMultiple(of: MatSpec.firmEvery)
                let end = CGPoint(x: size.width, y: y)
                if isFirm { firm.line(CGPoint(x: 0, y: y), end) } else { fine.line(CGPoint(x: 0, y: y), end) }
                ticks.line(CGPoint(x: 0, y: y), CGPoint(x: isFirm ? MatSpec.firmTick : MatSpec.fineTick, y: y))
            }
            ctx.stroke(fine, with: .color(Palette.line.opacity(MatSpec.fineOpacity)), lineWidth: MatSpec.fineWidth)
            ctx.stroke(firm, with: .color(Palette.line), lineWidth: MatSpec.firmWidth)
            ctx.stroke(ticks, with: .color(Palette.line), lineWidth: MatSpec.firmWidth)
        }
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}

extension View {
    /// Lays the view on the cutting mat, which runs on past the safe area at `edges` (under the tab bar).
    func mat(past edges: Edge.Set = []) -> some View {
        background(Mat().ignoresSafeArea(edges: edges)).background(Palette.bg)
    }

    /// Words laid straight on the mat: a wash of the ground, so the lines do not run through them.
    func onMat() -> some View { padding(.horizontal, 2).background(Palette.bg.opacity(MatSpec.wash)) }
}

private extension Path {
    mutating func line(_ from: CGPoint, _ to: CGPoint) {
        move(to: from)
        addLine(to: to)
    }
}
