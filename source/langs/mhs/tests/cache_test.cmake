# The compile cache is saved when a module changed, and only then. It is one file
# per program in the user cache folder, or one for all without packages.
#
# Invoked by CTest with -DPSND=<binary> -DWORK_DIR=<dir> -DPACKAGES=<bool>.

if(NOT PSND OR NOT WORK_DIR)
    message(FATAL_ERROR "cache_test.cmake requires -DPSND and -DWORK_DIR")
endif()

file(REMOVE_RECURSE ${WORK_DIR})
file(MAKE_DIRECTORY ${WORK_DIR}/home)
set(ENV{XDG_CACHE_HOME} ${WORK_DIR}/home)
set(CACHE_DIR ${WORK_DIR}/home/psnd/mhs)

# Names and contents of the cache files
function(cache_state out)
    file(GLOB files ${CACHE_DIR}/*)
    set(state "")
    foreach(f IN LISTS files)
        if(NOT f MATCHES "/[0-9a-f]+\\.mhscache$")
            message(FATAL_ERROR "unexpected file in the cache folder: ${f}")
        endif()
        file(MD5 ${f} md5)
        list(APPEND state ${f}=${md5})
    endforeach()
    set(${out} "${state}" PARENT_SCOPE)
endfunction()

# Run a program, check its output, and check whether the cache was written.
# Further arguments go to mhs.
function(run_cached module expected saved)
    cache_state(before)
    execute_process(
        COMMAND ${PSND} mhs ${ARGN} -r ${module}.hs
        WORKING_DIRECTORY ${WORK_DIR}
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        TIMEOUT 120
    )
    if(NOT result EQUAL 0 OR NOT out MATCHES "${expected}")
        message(FATAL_ERROR
            "${module}: exit ${result}, expected '${expected}'\nstdout:\n${out}\nstderr:\n${err}")
    endif()
    cache_state(after)
    if(saved AND before STREQUAL after)
        message(FATAL_ERROR "${module} (${expected}): cache not saved after a change")
    elseif(NOT saved AND NOT before STREQUAL after)
        message(FATAL_ERROR "${module} (${expected}): cache rewritten without a change")
    endif()
    if(EXISTS ${WORK_DIR}/.mhscache)
        message(FATAL_ERROR ".mhscache written to the working directory")
    endif()
endfunction()

# Lib is imported by A; A and B define the same instance.
function(write_lib text)
    file(WRITE ${WORK_DIR}/Lib.hs
        "module Lib(name) where\nname :: String\nname = \"${text}\"\n")
endfunction()
set(instance "instance Semigroup Int where { (<>) = (+) }\n")
write_lib(one)
file(WRITE ${WORK_DIR}/A.hs
    "module A(main) where\nimport Lib\n${instance}main :: IO ()\nmain = putStrLn (\"A-\" ++ name ++ show ((3::Int) <> 4))\n")
file(WRITE ${WORK_DIR}/B.hs
    "module B(main) where\n${instance}main :: IO ()\nmain = putStrLn (\"B-\" ++ show ((3::Int) <> 4))\n")

run_cached(A "A-one7" TRUE)
run_cached(A "A-one7" FALSE)

# An edit to an imported module is compiled once, then cached
write_lib(two)
run_cached(A "A-two7" TRUE)
run_cached(A "A-two7" FALSE)

# Another program in the same directory
run_cached(B "B-7" TRUE)
run_cached(B "B-7" FALSE)
if(PACKAGES)
    run_cached(A "A-two7" FALSE)  # still has its own cache
else()
    run_cached(A "A-two7" TRUE)
endif()

# A moves its import to a copy of Lib with the same instance as the original
file(WRITE ${WORK_DIR}/Old.hs "module Old(name) where\n${instance}name :: String\nname = \"old\"\n")
file(WRITE ${WORK_DIR}/New.hs "module New(name) where\n${instance}name :: String\nname = \"new\"\n")
foreach(lib Old New)
    file(WRITE ${WORK_DIR}/C.hs
        "module C(main) where\nimport ${lib}\nmain :: IO ()\nmain = putStrLn (\"C-\" ++ name ++ show ((3::Int) <> 4))\n")
    string(TOLOWER ${lib} text)
    run_cached(C "C-${text}7" TRUE)
endforeach()

# A changed flag must not reuse what was compiled with the old one. mhs runs an
# external cpphs for CPP, so stand in for it: replace LEVEL.
file(WRITE ${WORK_DIR}/cpphs [=[#!/bin/sh
for arg; do
    case "$arg" in
        -DLEVEL=*) level=${arg#-DLEVEL=} ;;
        -O*) out=${arg#-O} ;;
        -*) ;;
        *) in=$arg ;;
    esac
done
sed "s/LEVEL/$level/" "$in" > "$out"
]=])
file(CHMOD ${WORK_DIR}/cpphs PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
set(ENV{MHSCPPHS} ${WORK_DIR}/cpphs)
file(WRITE ${WORK_DIR}/D.hs
    "{-# LANGUAGE CPP #-}\nmodule D(main) where\nmain :: IO ()\nmain = putStrLn (\"D-\" ++ show (LEVEL :: Int))\n")
run_cached(D "D-1" TRUE -DLEVEL=1)
run_cached(D "D-2" TRUE -DLEVEL=2)

# Creating a cache deletes those unused for 30 days, and the oldest above 50MB
file(REMOVE_RECURSE ${CACHE_DIR})
file(MAKE_DIRECTORY ${CACHE_DIR})
string(REPEAT "x" 30000000 filler)
file(WRITE ${CACHE_DIR}/0000000000000001.mhscache "expired")
file(WRITE ${CACHE_DIR}/0000000000000002.mhscache "${filler}")
file(WRITE ${CACHE_DIR}/0000000000000003.mhscache "${filler}")
file(WRITE ${CACHE_DIR}/notes.txt "not a cache")
execute_process(COMMAND touch -t 202001010000 ${CACHE_DIR}/0000000000000001.mhscache)
execute_process(COMMAND sh -c "touch -t $(date -v-1d +%Y%m%d%H%M 2>/dev/null || date -d yesterday +%Y%m%d%H%M) ${CACHE_DIR}/0000000000000002.mhscache")
execute_process(COMMAND ${PSND} mhs -r B.hs WORKING_DIRECTORY ${WORK_DIR}
    OUTPUT_VARIABLE out RESULT_VARIABLE result)
foreach(gone 1 2)
    if(EXISTS ${CACHE_DIR}/000000000000000${gone}.mhscache)
        message(FATAL_ERROR "cache file ${gone} was not cleaned up")
    endif()
endforeach()
if(NOT EXISTS ${CACHE_DIR}/0000000000000003.mhscache OR NOT EXISTS ${CACHE_DIR}/notes.txt)
    message(FATAL_ERROR "cleaning up deleted too much")
endif()

# No usable cache folder: run without one
set(ENV{XDG_CACHE_HOME} ${WORK_DIR}/B.hs)
execute_process(COMMAND ${PSND} mhs -r B.hs WORKING_DIRECTORY ${WORK_DIR}
    OUTPUT_VARIABLE out RESULT_VARIABLE result)
if(NOT result EQUAL 0 OR NOT out MATCHES "B-7" OR EXISTS ${WORK_DIR}/.mhscache)
    message(FATAL_ERROR "without a cache folder: exit ${result}\n${out}")
endif()

message(STATUS "MHS cache test passed")
