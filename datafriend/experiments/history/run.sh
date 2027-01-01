#!/bin/sh
# Only a private build uses this extended wire format.
set -eu
cd "$(dirname "$0")/../../.."
lab="$PWD/datafriend/experiments/history"
out="$PWD/build/history"
genesis="$(cd ../genesis_studio_plus && pwd)"
if [ "${1:-}" != run ]; then
  mkdir -p "$out/datafriend" "$out/studio" "$out/drawdo/cmake"
  for folder in containers third_party littlebear datafriend/volume drawdo/ui drawdo/native drawdo/text_buffers drawdo/tools; do
    test -e "$out/$folder" || ln -s "$PWD/$folder" "$out/$folder"
  done
  cp drawdo/cmake/DrawDoMac.cmake "$out/drawdo/cmake/"
  cp *.[chm] "$lab"/history.[ch] "$out/"
  cp datafriend/CMakeLists.txt "$out/datafriend/"
  cp "$genesis"/studio/*.[chm] "$genesis/studio/test-agent" "$genesis/studio/worker.sb" "$out/studio/"
  cp -R "$genesis/studio/metal" "$genesis/studio/include" "$out/studio/"
  if [ -d "$genesis/studio/queries" ]; then cp -R "$genesis/studio/queries" "$out/studio/"; fi
  sed 's|${GENESIS_ROOT}/../turtle_software/drawdo|${CMAKE_CURRENT_SOURCE_DIR}/../drawdo|' \
    "$genesis/studio/CMakeLists.txt" > "$out/studio/CMakeLists.txt"
  printf '\ntarget_sources(datafriend PRIVATE ../history.c)\ntarget_link_libraries(datafriend PRIVATE z)\n' >> "$out/datafriend/CMakeLists.txt"
  (cd "$out" && patch -s -p0 < "$lab/prototype.patch")
  cmake -S "$out/studio" -B "$out/app" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DGENESIS_ROOT="$genesis" -DSTUDIO_WORKER_GPU=ON -DDRAWDO_METALLIB=ON
  cmake --build "$out/app" --target Genesis --parallel 5
fi
if [ "${1:-}" != build ]; then
  unset GENESIS_TEST_MOUNT GENESIS_TEST_CODEX STUDIO_TEST_PREVIEW STUDIO_TEST_TRANSCRIPT STUDIO_TEST_RENDER_BENCH
  "$out/app/Genesis Studio+.app/Contents/MacOS/Genesis Studio+" --smoke "$out/studio/test-agent"
fi
