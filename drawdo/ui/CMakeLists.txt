add_library(drawdo_ui STATIC ../../drawdo_ui.c ../../drawdo_ui_text_cache.c)
target_include_directories(drawdo_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set_target_properties(drawdo_ui PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(drawdo_ui PRIVATE -Wall -Wextra -Werror -pedantic-errors)
# Selection geometry only needs TextKit. It also works in a CPU-only build.
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  target_sources(drawdo_ui PRIVATE ../../drawdo_ui_text_geometry.m ../../drawdo_ui_font_apple.m)
  target_compile_definitions(drawdo_ui PRIVATE DRAWDO_NATIVE_FONTS)
  target_link_libraries(drawdo_ui PUBLIC "-framework CoreText")
  set_source_files_properties(../../drawdo_ui_text_geometry.m ../../drawdo_ui_font_apple.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(drawdo_ui PUBLIC "-framework Cocoa")
endif()

if(ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "iOS" OR DRAWDO_MACOS)
  target_sources(drawdo_ui PRIVATE ../../drawdo_ui_gpu.c)
  target_include_directories(drawdo_ui PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party")
  if(ANDROID)
    target_compile_definitions(drawdo_ui PRIVATE SOKOL_GLES3)
  else()
    target_compile_definitions(drawdo_ui PRIVATE SOKOL_METAL)
  endif()
endif()

if(DRAWDO_MACOS AND DRAWDO_METALLIB)
  set(embedded "${CMAKE_CURRENT_BINARY_DIR}/drawdo_metallib.h")
  add_custom_command(OUTPUT "${embedded}"
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/../tools/janet" "${CMAKE_CURRENT_SOURCE_DIR}/metallib.janet"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../drawdo_ui_shaders.h" "${embedded}" "${CMAKE_OSX_DEPLOYMENT_TARGET}"
    DEPENDS metallib.janet ../../drawdo_ui_shaders.h ../tools/support.janet
    BYPRODUCTS shape_vs.metal shape_fs.metal text_vs.metal text_fs.metal
               shape_vs.metallib shape_fs.metallib text_vs.metallib text_fs.metallib
    VERBATIM)
  target_sources(drawdo_ui PRIVATE "${embedded}")
  target_include_directories(drawdo_ui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(drawdo_ui PRIVATE DRAWDO_METALLIB)
endif()

# Optional layout and command adapter. No Datafriend dependency.
add_library(drawdo_clay STATIC EXCLUDE_FROM_ALL ../../drawdo_ui_clay.c ../../drawdo_ui_clay_canvas.c)
target_include_directories(drawdo_clay SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party")
target_link_libraries(drawdo_clay PUBLIC drawdo_ui)
set_target_properties(drawdo_clay PROPERTIES POSITION_INDEPENDENT_CODE ON)
set_source_files_properties(../../drawdo_ui_clay_canvas.c PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")

if(TARGET datafriend::datafriend)
  add_library(drawdo_visibility STATIC ../../drawdo_ui_visibility.c)
  target_link_libraries(drawdo_visibility PUBLIC drawdo_ui datafriend::datafriend)
  set_target_properties(drawdo_visibility PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_compile_options(drawdo_visibility PRIVATE -Wall -Wextra -Werror -pedantic-errors)
endif()

if(DRAWDO_LIBRARY_TESTS AND NOT CMAKE_CROSSCOMPILING)
  foreach(name ui visibility clay)
    add_executable(${name}_test ../tests/${name}_test.c)
    target_link_libraries(${name}_test PRIVATE drawdo_${name} m)
    add_test(NAME ${name} COMMAND ${name}_test)
  endforeach()
  target_compile_options(clay_test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  add_executable(text_selection_test ../tests/text_selection_test.c)
  target_link_libraries(text_selection_test PRIVATE drawdo_visibility m)
  target_compile_options(text_selection_test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  add_test(NAME text-selection COMMAND text_selection_test)
  if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_executable(text_geometry_test ../tests/text_geometry_test.c)
    target_link_libraries(text_geometry_test PRIVATE drawdo_ui)
    target_compile_options(text_geometry_test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    add_test(NAME text-geometry COMMAND text_geometry_test)
  endif()
endif()
