# Only the HarfBuzz implementation requires C++. No C++ types cross the API.
enable_language(CXX)
include(FetchContent)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(text_freetype
  URL https://codeload.github.com/freetype/freetype/tar.gz/refs/tags/VER-2-14-1
  URL_HASH SHA256=44bd69d1f0750603410cfd4f26f1c5523c5a3a087a2dfa8639b757dc7c6677be)
FetchContent_Declare(text_harfbuzz
  URL https://codeload.github.com/harfbuzz/harfbuzz/tar.gz/refs/tags/12.3.2
  URL_HASH SHA256=3ca6621821e19266710ec1a0cb6146fdc832a75828f7c55fea5502c2a810c3c8
  SOURCE_SUBDIR src/no-cmake)
FetchContent_Declare(text_bidi
  URL https://codeload.github.com/Tehreer/SheenBidi/tar.gz/refs/tags/v2.6
  URL_HASH SHA256=f538f51a7861dd95fb9e3f4ad885f39204b5c670867019b5adb7c4b410c8e0d9)
FetchContent_Declare(text_utf8
  URL https://codeload.github.com/JuliaStrings/utf8proc/tar.gz/refs/tags/v2.11.2
  URL_HASH SHA256=a9b8d8fd57fb3aeca2aede62fd58958036d3bd29871afc1b871e3916c48420a7
  SOURCE_SUBDIR src/no-cmake)

# Keep the same dependency graph on native and WebAssembly builds.
function(text_fetch_freetype)
  set(SKIP_INSTALL_ALL ON)
  foreach(dep ZLIB BZIP2 PNG BROTLI HARFBUZZ)
    set(FT_DISABLE_${dep} ON CACHE BOOL "Build FreeType without ${dep}")
  endforeach()
  FetchContent_MakeAvailable(text_freetype)
endfunction()
text_fetch_freetype()
FetchContent_MakeAvailable(text_harfbuzz text_bidi text_utf8)
add_library(text_shaping STATIC
  ${text_harfbuzz_SOURCE_DIR}/src/harfbuzz.cc
  ${text_bidi_SOURCE_DIR}/Source/SheenBidi.c
  ${text_utf8_SOURCE_DIR}/utf8proc.c)
target_include_directories(text_shaping SYSTEM PUBLIC
  ${text_harfbuzz_SOURCE_DIR}/src ${text_bidi_SOURCE_DIR}/Headers ${text_utf8_SOURCE_DIR})
target_compile_features(text_shaping PRIVATE cxx_std_17)
# Hosts linking the archive from C or Objective-C need no exception runtime.
target_compile_options(text_shaping PRIVATE
  "$<$<COMPILE_LANG_AND_ID:CXX,AppleClang,Clang,GNU>:-fno-exceptions;-fno-rtti>")
target_compile_definitions(text_shaping PUBLIC UTF8PROC_STATIC PRIVATE
  SB_CONFIG_UNITY HB_NO_SUBSET HB_NO_GETENV HB_NO_OPEN HB_NO_MMAP HB_NO_SETLOCALE)
target_sources(text PRIVATE ../text_portable.c)
target_link_libraries(text PRIVATE text_shaping freetype)
if(NOT MSVC)
  target_link_libraries(text PRIVATE m)
endif()
