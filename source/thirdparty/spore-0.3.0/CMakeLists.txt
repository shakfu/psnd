# psnd's build of spore 0.3.0 (MIT), https://github.com/shakfu/spore
#
# The sources are unmodified. Only the core and the WebSocket module are
# vendored; static.c, which psnd does not use, is not available on Windows.
find_package(Threads REQUIRED)

add_library(spore STATIC
    src/buf.c src/http.c src/json.c src/server.c src/sha1.c src/ws.c)
set_target_properties(spore PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON)
target_include_directories(spore PUBLIC include PRIVATE src)
target_link_libraries(spore PUBLIC Threads::Threads)
if(WIN32)
    target_link_libraries(spore PUBLIC ws2_32)
endif()
