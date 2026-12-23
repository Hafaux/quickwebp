# Collect the same translation units as lossy/sources.py, without needing
# Python to build the C libraries. The "sources" test compares the lists.

# Upstream files which are #included once from a file in lossy/.
set(_quickwebp_included
  webp_enc.c analysis_enc.c frame_enc.c quant_enc.c tree_enc.c syntax_enc.c
  enc_neon.c picture_csp_enc.c tree_dec.c frame_dec.c vp8_dec.c)

# family is "arm" or "x86". The x86 files check the compiler's target flags
# themselves, so one list serves every instruction set level.
function(quickwebp_lossy_sources out family)
  file(GLOB lossy CONFIGURE_DEPENDS "${QuickWebP_SOURCE_DIR}/lossy/*.c")
  file(GLOB_RECURSE upstream CONFIGURE_DEPENDS
    "${QuickWebP_SOURCE_DIR}/third_party/libwebp/*.c")
  if(family STREQUAL "arm")
    set(skip "_(sse2|sse41|avx2)\\.c$")
  else()
    set(skip "_neon\\.c$")
  endif()
  set(result ${lossy})
  foreach(path IN LISTS upstream)
    get_filename_component(name "${path}" NAME)
    if(NOT name IN_LIST _quickwebp_included AND NOT name MATCHES "${skip}")
      list(APPEND result "${path}")
    endif()
  endforeach()
  set(${out} ${result} PARENT_SCOPE)
endfunction()

# The Windows module definition is the one list of exported functions.
# Write it in the form expected by the macOS or ELF linker.
function(quickwebp_write_exports out)
  set(def "${QuickWebP_SOURCE_DIR}/workbench/windows/quickwebp.def")
  set_property(DIRECTORY "${QuickWebP_SOURCE_DIR}" APPEND PROPERTY
    CMAKE_CONFIGURE_DEPENDS "${def}")
  file(STRINGS "${def}" lines)
  set(text "")
  foreach(line IN LISTS lines)
    string(STRIP "${line}" name)
    if(name MATCHES "^[A-Za-z_][A-Za-z_0-9]*$" AND NOT name STREQUAL "EXPORTS")
      if(APPLE)
        string(APPEND text "_${name}\n")
      else()
        if(NOT name MATCHES "^(wll|qw)_")
          # The Linux Python bridge uses a private prefix (see bridge.c).
          set(name "qw_${name}")
        endif()
        string(APPEND text "    ${name};\n")
      endif()
    endif()
  endforeach()
  if(NOT APPLE)
    set(text "{\n  global:\n${text}  local:\n    *;\n};\n")
  endif()
  set(path "${QuickWebP_BINARY_DIR}/quickwebp.exports")
  file(CONFIGURE OUTPUT "${path}" CONTENT "${text}" @ONLY)
  set(${out} "${path}" PARENT_SCOPE)
endfunction()
