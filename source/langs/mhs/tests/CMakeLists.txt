# MHS (MicroHaskell) language tests
#
# Only build tests when MHS integration is enabled

if(NOT ENABLE_MHS_INTEGRATION)
    message(STATUS "MHS tests: Skipped (MHS integration disabled)")
    return()
endif()

# Helper macro for mhs tests
macro(add_mhs_test TEST_NAME)
    add_executable(test_mhs_${TEST_NAME}
        test_${TEST_NAME}.c
        ${PSND_ROOT_DIR}/source/testing/test_framework.c
    )
    target_include_directories(test_mhs_${TEST_NAME} PRIVATE
        ${PSND_ROOT_DIR}/source/testing
        ${PSND_ROOT_DIR}/source/core/include
        ${PSND_ROOT_DIR}/source/core/shared
        ${CMAKE_CURRENT_SOURCE_DIR}/..
    )
    target_link_libraries(test_mhs_${TEST_NAME} PRIVATE
        mhs
        shared
        $<$<NOT:$<PLATFORM_ID:Windows>>:m>
    )
    add_test(
        NAME mhs_${TEST_NAME}_tests
        COMMAND $<TARGET_FILE:test_mhs_${TEST_NAME}>
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(mhs_${TEST_NAME}_tests PROPERTIES LABELS "unit")
endmacro()

# Add MHS tests
add_mhs_test(midi_ffi)
add_mhs_test(context)

# End-to-end smoke test: runs Smoke.hs through the psnd binary, exercising the
# VFS and the embedded base and music packages. The unit tests above never
# start the interpreter, so this is the only coverage of that path.
add_test(
    NAME mhs_smoke_tests
    COMMAND ${CMAKE_COMMAND}
        -DPSND=$<TARGET_FILE:psnd_bin>
        -DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/smoke_test.cmake
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)
set_tests_properties(mhs_smoke_tests PROPERTIES LABELS "integration" TIMEOUT 180)

# Regression test: a module that changed on disk must run its new code. The
# smoke test reruns one fixed file, so it cannot see a stale cache entry.
add_test(
    NAME mhs_reload_tests
    COMMAND ${CMAKE_COMMAND}
        -DPSND=$<TARGET_FILE:psnd_bin>
        -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/reload
        -P ${CMAKE_CURRENT_SOURCE_DIR}/reload_test.cmake
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)
set_tests_properties(mhs_reload_tests PROPERTIES LABELS "integration" TIMEOUT 180)

# patches/0002 and mhs_cache.c: when the cache is saved, where, and for how long.
if(MHS_PATCH_MHS)
    add_test(
        NAME mhs_cache_tests
        COMMAND ${CMAKE_COMMAND}
            -DPSND=$<TARGET_FILE:psnd_bin>
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/cache
            -DPACKAGES=${PSND_MHS_USE_PKG}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cache_test.cmake
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(mhs_cache_tests PROPERTIES LABELS "integration" TIMEOUT 180)
endif()

# mhs-midi must find MicroHs and Midi.hs from the build tree without MHSDIR.
if(BUILD_MHS_STANDALONE)
    add_test(
        NAME mhs_midi_paths_tests
        COMMAND ${CMAKE_COMMAND}
            -DMHS_MIDI=$<TARGET_FILE:mhs-midi>
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/mhs-midi
            -P ${CMAKE_CURRENT_SOURCE_DIR}/mhs_midi_test.cmake
    )
    set_tests_properties(mhs_midi_paths_tests PROPERTIES LABELS "integration" TIMEOUT 180)
endif()

# Every C import in Midi.hs needs an entry in psnd's FFI table. A missing one
# fails only when an interpreted program calls it.
add_test(
    NAME mhs_ffi_table_tests
    COMMAND ${CMAKE_COMMAND}
        -DMHS_SRC=${CMAKE_CURRENT_SOURCE_DIR}/..
        -P ${CMAKE_CURRENT_SOURCE_DIR}/ffi_table_test.cmake
)
set_tests_properties(mhs_ffi_table_tests PROPERTIES LABELS "unit")

# The REPL reads MicroHs through a PTY and replaces its prompt, so a changed
# upstream prompt or error message only shows up here.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(
    NAME mhs_repl_tests
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/repl_test.py
        $<TARGET_FILE:psnd_bin>
        ${CMAKE_CURRENT_BINARY_DIR}/repl
        $<IF:$<BOOL:${MHS_PATCH_MHS}>,ON,OFF>
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)
set_tests_properties(mhs_repl_tests PROPERTIES LABELS "integration" TIMEOUT 180)

# Compile to an executable from the embedded runtime. Not under ASAN: the
# embedded libraries are instrumented, and mhs links without the ASAN runtime.
if(MHS_ENABLE_COMPILATION AND NOT PSND_ENABLE_ASAN AND (APPLE OR ALSA_FOUND))
    add_test(
        NAME mhs_compile_tests
        COMMAND ${CMAKE_COMMAND}
            -DPSND=$<TARGET_FILE:psnd_bin>
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/compile
            -P ${CMAKE_CURRENT_SOURCE_DIR}/compile_test.cmake
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(mhs_compile_tests PROPERTIES LABELS "integration" TIMEOUT 180)
endif()

# Keep test caches out of the user's cache folder. cache_test.cmake sets its own.
get_property(mhs_tests DIRECTORY PROPERTY TESTS)
set_tests_properties(${mhs_tests} PROPERTIES
    ENVIRONMENT "XDG_CACHE_HOME=${CMAKE_BINARY_DIR}/test-cache")
