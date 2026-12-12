import SwiftUI
import UniformTypeIdentifiers

extension View {
    /// The system's file picker for one gguf: the one way in for a file already on the phone, a model
    /// or one that goes with a model. `Engine.importModel` then copies it where the engine opens it.
    func ggufImporter(isPresented: Binding<Bool>, onPick: @escaping (URL) -> Void) -> some View {
        fileImporter(isPresented: isPresented, allowedContentTypes: [UTType(filenameExtension: "gguf") ?? .data, .data]) { result in
            if case let .success(url) = result { onPick(url) }
        }
    }
}
