#!/bin/sh
# Build into an isolated directory. Supply a team only for a signed build.
set -eu
cd "$(dirname "$0")/../.."
out="$PWD/build/volumes"
mkdir -p "$out/fs"
cp datafriend/volume/fs/* "$out/fs/"
cp datafriend/volume/channel.* "$out/"
cd "$out/fs"
xcodegen generate
if [ -n "${DEVELOPMENT_TEAM:-}" ]; then
  set -- "DEVELOPMENT_TEAM=$DEVELOPMENT_TEAM" "$@"
else
  set -- CODE_SIGNING_ALLOWED=NO
fi
xcodebuild -project GenesisVolumes.xcodeproj -scheme GenesisVolumes -destination 'platform=macOS' -configuration Release -derivedDataPath "$out/Derived" "$@" build
