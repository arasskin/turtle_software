# Fixtures belong to the test executable. Apps supply their own bytes.
function(text_test_fonts target)
  set(url https://raw.githubusercontent.com/matplotlib/matplotlib/v3.10.0/lib/matplotlib/mpl-data/fonts/ttf)
  set(dir "${CMAKE_CURRENT_BINARY_DIR}/text-fonts")
  file(MAKE_DIRECTORY "${dir}")
  file(DOWNLOAD "${url}/DejaVuSans.ttf" "${dir}/DejaVuSans.ttf"
    EXPECTED_HASH SHA256=3fdf69cabf06049ea70a00b5919340e2ce1e6d02b0cc3c4b44fb6801bd1e0d22 TLS_VERIFY ON)
  file(DOWNLOAD "${url}/DejaVuSerif.ttf" "${dir}/DejaVuSerif.ttf"
    EXPECTED_HASH SHA256=107244956e9962b9e96faccdc551825e0ae0898ae13737133e1b921a2fd35ffa TLS_VERIFY ON)
  if(EMSCRIPTEN)
    target_link_options(${target} PRIVATE "SHELL:--embed-file '${dir}@/text-fonts'" -sALLOW_MEMORY_GROWTH=1)
    set(dir "/text-fonts")
  endif()
  target_compile_definitions(${target} PRIVATE TEXT_FONT_DIR="${dir}/")
endfunction()
