# A Sokol/Metal application with the common canvas and scoped Datafriend store.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  message(FATAL_ERROR "DrawDoMac requires a macOS build")
endif()
enable_language(OBJC)
get_filename_component(DRAWDO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
get_filename_component(TURTLE_SOFTWARE_ROOT "${DRAWDO_ROOT}/.." ABSOLUTE)
set(DATAFRIEND_TESTS OFF CACHE BOOL "" FORCE)
set(DATAFRIEND_SHARED OFF CACHE BOOL "" FORCE)
add_subdirectory("${TURTLE_SOFTWARE_ROOT}/datafriend" datafriend)
set(DRAWDO_MACOS ON)
add_subdirectory("${DRAWDO_ROOT}/ui" ui)
if(NOT TARGET text_buffers)
  add_subdirectory("${DRAWDO_ROOT}/text_buffers" text_buffers)
endif()
add_library(drawdo_mac STATIC
  "${TURTLE_SOFTWARE_ROOT}/drawdo_native_macos_sokol.m"
  "${TURTLE_SOFTWARE_ROOT}/drawdo_native_macos_directory.m"
  "${TURTLE_SOFTWARE_ROOT}/drawdo_ui_text_apple.m")
target_include_directories(drawdo_mac PUBLIC "${TURTLE_SOFTWARE_ROOT}/third_party")
target_compile_definitions(drawdo_mac PUBLIC SOKOL_METAL "$<$<CONFIG:Debug>:DRAWDO_RELOAD>")
target_compile_options(drawdo_mac PRIVATE "$<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>")
target_link_libraries(drawdo_mac PUBLIC drawdo_visibility
  "-framework Cocoa" "-framework QuartzCore" "-framework Metal" "-framework MetalKit")
add_library(drawdo_mac_reload STATIC EXCLUDE_FROM_ALL
  "${TURTLE_SOFTWARE_ROOT}/drawdo_native_macos_reload.m" "${TURTLE_SOFTWARE_ROOT}/drawdo_ui_snapshot.c")
target_compile_options(drawdo_mac_reload PRIVATE "$<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>")
target_include_directories(drawdo_mac_reload PRIVATE "${TURTLE_SOFTWARE_ROOT}/third_party")
target_link_libraries(drawdo_mac_reload PRIVATE drawdo_visibility)
target_link_libraries(drawdo_mac PUBLIC "$<$<CONFIG:Debug>:drawdo_mac_reload>")

function(drawdo_mac_app name identifier)
  add_executable(${name} MACOSX_BUNDLE ${ARGN})
  target_link_libraries(${name} PRIVATE drawdo_mac)
  set_target_properties(${name} PROPERTIES MACOSX_BUNDLE_GUI_IDENTIFIER "${identifier}"
                        MACOSX_BUNDLE_BUNDLE_NAME "${name}")
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/drawdo-$<CONFIG>.txt"
       CONTENT "$<TARGET_BUNDLE_DIR:${name}>\n")
endfunction()
