import SwiftUI

/// The cutting mat (docs/design.md, "Geometry"): under the machine's parts in the Wizard and under
/// the conversation. Its measures are `MatSpec`'s, shared with every UI, and its colours the
/// palette's ground and line.
private struct Mat: View {
    var body: some View {
        Canvas { ctx, size in
            var fine = Path(), firm = Path()
            // Centred: line 0 is the firm one through the middle, and the rest count out from it both
            // ways, so no edge of the view starts the grid.
            func lines(_ extent: CGFloat, _ draw: (inout Path, CGFloat) -> Void) {
                let middle = extent / 2, reach = Int(middle / MatSpec.step)
                for i in -reach...reach {
                    let at = middle + CGFloat(i) * MatSpec.step
                    if i.isMultiple(of: MatSpec.firmEvery) { draw(&firm, at) } else { draw(&fine, at) }
                }
            }
            lines(size.width) { path, x in path.line(CGPoint(x: x, y: 0), CGPoint(x: x, y: size.height)) }
            lines(size.height) { path, y in path.line(CGPoint(x: 0, y: y), CGPoint(x: size.width, y: y)) }
            ctx.stroke(fine, with: .color(Palette.line.opacity(MatSpec.fineOpacity)), lineWidth: MatSpec.fineWidth)
            ctx.stroke(firm, with: .color(Palette.line), lineWidth: MatSpec.firmWidth)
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
