import Foundation
import FSKit
@main
struct Launcher {
    static func main() {
        if CommandLine.arguments.contains("--settings") {
            _ = FSClient.shared.openFileSystemExtensionsSettings()
        }
    }
}
