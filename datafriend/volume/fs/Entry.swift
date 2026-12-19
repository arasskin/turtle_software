import ExtensionFoundation
import FSKit
@main
struct GenesisExtension: UnaryFileSystemExtension {
    var fileSystem: FSUnaryFileSystem & FSUnaryFileSystemOperations { GenesisFileSystem() }
}
