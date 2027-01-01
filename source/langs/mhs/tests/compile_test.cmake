# Compiles a program that uses the MIDI library to an executable and runs it.
#
# Invoked by CTest with -DPSND=<binary> -DWORK_DIR=<dir>.

if(NOT PSND OR NOT WORK_DIR)
    message(FATAL_ERROR "compile_test.cmake requires -DPSND and -DWORK_DIR")
endif()

file(REMOVE_RECURSE ${WORK_DIR})
file(MAKE_DIRECTORY ${WORK_DIR})
file(WRITE ${WORK_DIR}/Exe.hs
    "module Exe(main) where\nimport Midi\nimport Music(c4)\nmain :: IO ()\nmain = do\n  _ <- midiInit\n  o <- midiIsOpen\n  putStrLn (\"psnd-mhs-exe \" ++ show o ++ \" \" ++ show c4)\n  midiCleanup\n")

foreach(command "${PSND};mhs;-oexe;Exe.hs" "${WORK_DIR}/exe")
    execute_process(
        COMMAND ${command}
        WORKING_DIRECTORY ${WORK_DIR}
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        TIMEOUT 120
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${command} exited with ${result}\nstdout:\n${out}\nstderr:\n${err}")
    endif()
endforeach()
if(NOT out MATCHES "psnd-mhs-exe False 60")
    message(FATAL_ERROR "unexpected output:\n${out}\nstderr:\n${err}")
endif()

message(STATUS "MHS compile test passed")
