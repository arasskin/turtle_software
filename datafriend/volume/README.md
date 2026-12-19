# GenesisDF for macOS

GenesisDF is a path-backed FSKit extension for macOS 27. It presents
directories and files on demand. The host application owns Datafriend,
checks access and implements the file operations. The extension keeps file
IDs and metadata. It never opens a database or maps the shared arena.

## Build and enable

Install Xcode with the macOS 27 SDK and XcodeGen. From Turtle Software
run the following with a development team that can sign FSKit modules.

```sh
DEVELOPMENT_TEAM=YOUR_TEAM sh datafriend/volume/build.sh -allowProvisioningUpdates
app="$PWD/build/volumes/Derived/Build/Products/Release/GenesisVolumes.app"
open "$app" --args --settings
```

Enable GenesisDF in the File System Extensions settings. Keep the signed
app at its registered location. Running the build script without a team
only compiles the extension. The IDs are in `fs/project.yml`.

## Host integration

The Studio example in `genesis_studio_plus/studio/volume.m` creates one
private resource directory and mount per active turn. The extension reads
the loopback address and random key from that resource. The agent CLI
uses local named pipes serialized by an advisory lock, so commands can
work without an outbound network permission or even a mounted volume.
The host chooses the principal for both transports. It checks the grant
on every request and invalidates mounted metadata when grants change.

`grants.c` keeps the session ID, namespace and access booleans as local
facts in the private GenesisPermissions namespace. A separate marker
distinguishes an uninitialized session from a fully revoked session. Keep
the database, other sessions' directories and authorization store private
from restricted clients. Treat unsandboxed processes running under the
host's OS account as trusted. Revoking access cannot erase data already
copied by a client.

The macOS extension is separate from the portable Datafriend library.
Studio builds the CLI, IPC host and grants implementation into its own
application build. Its README describes the paths, query grammar and tests.
