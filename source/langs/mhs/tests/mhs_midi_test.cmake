# Runs a program that imports Midi with the standalone mhs-midi.
#
# Invoked by CTest with -DMHS_MIDI=<binary> -DWORK_DIR=<dir>.

if(NOT MHS_MIDI OR NOT WORK_DIR)
    message(FATAL_ERROR "mhs_midi_test.cmake requires -DMHS_MIDI and -DWORK_DIR")
endif()

file(REMOVE_RECURSE ${WORK_DIR})
file(MAKE_DIRECTORY ${WORK_DIR})
file(WRITE ${WORK_DIR}/Paths.hs
    "module Paths(main) where\nimport Midi\nmain :: IO ()\nmain = midiIsOpen >>= \\o -> putStrLn (\"mhs-midi \" ++ show o)\n")

unset(ENV{MHSDIR})
execute_process(
    COMMAND ${MHS_MIDI} -r Paths.hs
    WORKING_DIRECTORY ${WORK_DIR}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    TIMEOUT 120
)
if(NOT result EQUAL 0 OR NOT out MATCHES "mhs-midi False")
    message(FATAL_ERROR "mhs-midi exited with ${result}\nstdout:\n${out}\nstderr:\n${err}")
endif()
