add_library(drawdo_ui STATIC ui.c text_cache.c)
target_include_directories(drawdo_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set_target_properties(drawdo_ui PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(drawdo_ui PRIVATE -Wall -Wextra -Werror -pedantic-errors)
if(ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "iOS" OR DRAWDO_MACOS)
  target_sources(drawdo_ui PRIVATE gpu.c)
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
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders.h" "${embedded}" "${CMAKE_OSX_DEPLOYMENT_TARGET}"
    DEPENDS metallib.janet shaders.h ../tools/support.janet
    BYPRODUCTS shape_vs.metal shape_fs.metal text_vs.metal text_fs.metal
               shape_vs.metallib shape_fs.metallib text_vs.metallib text_fs.metallib
    VERBATIM)
  target_sources(drawdo_ui PRIVATE "${embedded}")
  target_include_directories(drawdo_ui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(drawdo_ui PRIVATE DRAWDO_METALLIB)
endif()

if(TARGET datafriend::datafriend)
  add_library(drawdo_visibility STATIC visibility.c)
  target_link_libraries(drawdo_visibility PUBLIC drawdo_ui datafriend::datafriend)
  set_target_properties(drawdo_visibility PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_compile_options(drawdo_visibility PRIVATE -Wall -Wextra -Werror -pedantic-errors)
endif()

if(DRAWDO_LIBRARY_TESTS AND NOT CMAKE_CROSSCOMPILING)
  foreach(name ui visibility)
    add_executable(${name}_test ../tests/${name}_test.c)
    target_link_libraries(${name}_test PRIVATE drawdo_${name} m)
    add_test(NAME ${name} COMMAND ${name}_test)
  endforeach()
endif()
