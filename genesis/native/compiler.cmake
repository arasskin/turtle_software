# Keep the frontend changes private to Genesis. Use the pinned fork's parsed
# definition positions to compare functions, without parsing C a second time.
set(mir "${turtle}/mir")
set(frontend "${mir}/c2mir/c2mir.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${frontend}")
file(READ "${frontend}" unit)
function(insert_after marker addition)
  string(FIND "${unit}" "${marker}" first)
  string(FIND "${unit}" "${marker}" last REVERSE)
  if(first EQUAL -1 OR NOT first EQUAL last)
    message(FATAL_ERROR "Review Genesis frontend integration near ${marker}")
  endif()
  string(REPLACE "${marker}" "${marker}\n${addition}" unit "${unit}")
  set(unit "${unit}" PARENT_SCOPE)
endfunction()
string(FIND "${unit}" "  *content = NULL;
  assert (t->code == T_STR || t->code == T_HEADER);" begin)
string(FIND "${unit}" "static int digits_p (" end)
if(begin EQUAL -1 OR end LESS_EQUAL begin)
  message(FATAL_ERROR "Review C2MIR header lookup")
endif()
string(SUBSTRING "${unit}" 0 ${begin} prefix)
string(SUBSTRING "${unit}" ${end} -1 suffix)
set(lookup [=[
  extern const char *genesis_include (const char *);
  name = t->node->u.s.s;
  if ((*content = genesis_include (name)) != NULL) return name;
  for (size_t i = 0; i < sizeof (standard_includes) / sizeof (string_include_t); i++)
    if (standard_includes[i].name && strcmp (name, standard_includes[i].name) == 0) {
      *content = standard_includes[i].content;
      return name;
    }
  error (c2m_ctx, t->pos, "missing program header %s", name);
  *content = "";
  return name;
}

]=])
set(unit "${prefix}${lookup}${suffix}")
insert_after("        gen_mir (c2m_ctx, r);" [=[
        if (!n_errors) {
#include "genesis_native_definitions.h"
        }
]=])
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/frontend.c" CONTENT "${unit}" @ONLY)
add_library(genesis_mir STATIC "${mir}/mir.c" "${mir}/mir-gen.c" "${CMAKE_CURRENT_BINARY_DIR}/frontend.c")
target_include_directories(genesis_mir SYSTEM PUBLIC "${mir}" "${mir}/c2mir")
target_include_directories(genesis_mir PRIVATE "${turtle}")
target_compile_definitions(genesis_mir PRIVATE C2MIR_PARALLEL)
target_compile_options(genesis_mir PRIVATE -w -fsigned-char)
if(NOT APPLE)
  target_link_libraries(genesis_mir PUBLIC m)
endif()

# Build the same ABI into the compiler as the host. No source tree needed at runtime.
set(sdk "")
set(arrays "")
set(headers genesis.h genesis_sdk_string.h datafriend_db.h datafriend_core.h datafriend_c_api.h datafriend_spaces.h)
if(GENESIS_FILES)
  list(APPEND headers genesis_files.h)
endif()
if(GENESIS_SOKOL)
  list(APPEND headers genesis_graphics.h third_party/sokol/sokol_gfx.h)
endif()
foreach(path IN LISTS headers)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${turtle}/${path}")
  file(READ "${turtle}/${path}" source)
  string(REPLACE "#pragma once" "" source "${source}")
  if(path STREQUAL "third_party/sokol/sokol_gfx.h")
    # Only embed the public declarations, excluding the manual and backend code.
    string(FIND "${source}" "#define SOKOL_GFX_INCLUDED (1)" start)
    string(FIND "${source}" "#endif // SOKOL_GFX_INCLUDED" end)
    if(start LESS 0 OR end LESS_EQUAL start)
      message(FATAL_ERROR "Cannot locate Sokol public header")
    endif()
    math(EXPR length "${end} - ${start}")
    string(SUBSTRING "${source}" ${start} ${length} declarations)
    set(source "#ifndef SOKOL_GFX_INCLUDED\n${declarations}#endif\n")
  endif()
  string(HEX "${source}" body)
  get_filename_component(name "${path}" NAME)
  if(name STREQUAL "genesis_sdk_string.h")
    set(name "string.h")
  endif()
  string(REGEX REPLACE "(..)" "0x\\1," bytes "${body}00")
  string(MAKE_C_IDENTIFIER "${name}" id)
  string(APPEND arrays "static const char sdk_${id}[] = {${bytes}};\n")
  string(APPEND sdk "{\"${name}\", sdk_${id}},\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/arrays.inc" CONTENT "${arrays}" @ONLY)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sdk.inc" CONTENT "${sdk}" @ONLY)
