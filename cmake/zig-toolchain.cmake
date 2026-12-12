set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(KOBALTRAK_SCRIPTS_DIR "${CMAKE_CURRENT_LIST_DIR}/../scripts")
set(CMAKE_C_COMPILER "${KOBALTRAK_SCRIPTS_DIR}/zig-cc")
set(CMAKE_CXX_COMPILER "${KOBALTRAK_SCRIPTS_DIR}/zig-cxx")
set(CMAKE_AR "${KOBALTRAK_SCRIPTS_DIR}/zig-ar" CACHE FILEPATH "Archiver" FORCE)
set(CMAKE_RANLIB "${KOBALTRAK_SCRIPTS_DIR}/zig-ranlib" CACHE FILEPATH "Ranlib" FORCE)

# Allow finding system headers & SONAMEs (Wayland, X11, ALSA, PipeWire, JACK) for SDL2 dlopen interfaces
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)

# Support Debian/Ubuntu multiarch library directories in Zig cross-compile mode
if(EXISTS "/usr/lib/x86_64-linux-gnu")
    set(CMAKE_LIBRARY_ARCHITECTURE "x86_64-linux-gnu")
    list(APPEND CMAKE_SYSTEM_LIBRARY_PATH "/usr/lib/x86_64-linux-gnu")
    list(APPEND CMAKE_SYSTEM_PREFIX_PATH "/usr")
endif()
