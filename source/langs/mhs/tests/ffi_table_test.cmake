# Checks that midi_ffi_wrappers.c lists every C function lib/Midi.hs imports.
#
# Invoked by CTest with -DMHS_SRC=<source/langs/mhs>.

file(READ ${MHS_SRC}/midi_ffi_wrappers.c wrappers)
file(STRINGS ${MHS_SRC}/lib/Midi.hs imports REGEX "^foreign import")
if(NOT imports)
    message(FATAL_ERROR "no foreign imports found in Midi.hs")
endif()

set(missing "")
foreach(line IN LISTS imports)
    if(NOT line MATCHES "\"midi_ffi\\.h ([a-z_0-9]+)\"")
        message(FATAL_ERROR "cannot read the C name in: ${line}")
    endif()
    set(name ${CMAKE_MATCH_1})
    if(NOT wrappers MATCHES "{ \"${name}\",")
        list(APPEND missing ${name})
    endif()
endforeach()
if(missing)
    message(FATAL_ERROR "missing from midi_ffi_table: ${missing}")
endif()
