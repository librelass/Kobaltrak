cmake_minimum_required(VERSION 3.20)
project(Kobaltrak VERSION 1.32.12 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Hide host and statically-linked symbols from .dynsym so dlopen()'d audio plugins
# never collide with Kobaltrak's bundled libc++, FreeType, SDL2, zlib, or codec libs.
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
include(CheckLinkerFlag)
check_linker_flag(CXX "-Wl,--exclude-libs,ALL" KOBALTRAK_HAS_EXCLUDE_LIBS)

set(OPENMPT_DIR "${CMAKE_SOURCE_DIR}/third_party/openmpt")
set(IMGUI_DIR   "${CMAKE_SOURCE_DIR}/third_party/imgui")
set(SDL2_DIR    "${CMAKE_SOURCE_DIR}/third_party/SDL2")
set(FT_DIR      "${CMAKE_SOURCE_DIR}/third_party/freetype")
set(CLAP_DIR    "${CMAKE_SOURCE_DIR}/third_party/clap")

# ---------------------------------------------------------------------------
# 1. zlib (BSD/zlib license, from OpenMPT 1.32.12.00)
# ---------------------------------------------------------------------------
add_library(kobaltrak_zlib STATIC
    "${OPENMPT_DIR}/include/zlib/adler32.c"
    "${OPENMPT_DIR}/include/zlib/compress.c"
    "${OPENMPT_DIR}/include/zlib/crc32.c"
    "${OPENMPT_DIR}/include/zlib/deflate.c"
    "${OPENMPT_DIR}/include/zlib/gzclose.c"
    "${OPENMPT_DIR}/include/zlib/gzlib.c"
    "${OPENMPT_DIR}/include/zlib/gzread.c"
    "${OPENMPT_DIR}/include/zlib/gzwrite.c"
    "${OPENMPT_DIR}/include/zlib/infback.c"
    "${OPENMPT_DIR}/include/zlib/inffast.c"
    "${OPENMPT_DIR}/include/zlib/inflate.c"
    "${OPENMPT_DIR}/include/zlib/inftrees.c"
    "${OPENMPT_DIR}/include/zlib/trees.c"
    "${OPENMPT_DIR}/include/zlib/uncompr.c"
    "${OPENMPT_DIR}/include/zlib/zutil.c"
)
target_include_directories(kobaltrak_zlib PUBLIC "${OPENMPT_DIR}/include/zlib")
target_compile_definitions(kobaltrak_zlib PRIVATE Z_HAVE_UNISTD_H HAVE_UNISTD_H)
target_compile_options(kobaltrak_zlib PRIVATE -O2 -w)

# ---------------------------------------------------------------------------
# 2. libogg (BSD 3-Clause)
# ---------------------------------------------------------------------------
add_library(kobaltrak_ogg STATIC
    "${OPENMPT_DIR}/include/ogg/src/bitwise.c"
    "${OPENMPT_DIR}/include/ogg/src/framing.c"
)
target_include_directories(kobaltrak_ogg PUBLIC "${OPENMPT_DIR}/include/ogg/include")
target_compile_options(kobaltrak_ogg PRIVATE -O2 -w)

# ---------------------------------------------------------------------------
# 3. libvorbis + libvorbisenc + libvorbisfile (BSD 3-Clause)
# ---------------------------------------------------------------------------
file(GLOB VORBIS_SRCS "${OPENMPT_DIR}/include/vorbis/lib/*.c")
list(FILTER VORBIS_SRCS EXCLUDE REGEX "(barkmel|psytune|tone)\\.c$")
add_library(kobaltrak_vorbis STATIC ${VORBIS_SRCS})
target_include_directories(kobaltrak_vorbis PUBLIC
    "${OPENMPT_DIR}/include/vorbis/include"
    PRIVATE "${OPENMPT_DIR}/include/vorbis/lib"
)
target_link_libraries(kobaltrak_vorbis PUBLIC kobaltrak_ogg)
target_compile_options(kobaltrak_vorbis PRIVATE -O2 -w)

# ---------------------------------------------------------------------------
# 4. libFLAC (BSD 3-Clause, strict SSE2 baseline — ZERO AVX/AVX2)
# ---------------------------------------------------------------------------
file(GLOB FLAC_SRCS "${OPENMPT_DIR}/include/flac/src/libFLAC/*.c")
list(FILTER FLAC_SRCS EXCLUDE REGEX "_intrin_(avx2|fma|neon|sse41|sse42|ssse3)\\.c$")
add_library(kobaltrak_flac STATIC ${FLAC_SRCS})
target_include_directories(kobaltrak_flac PUBLIC
    "${OPENMPT_DIR}/include/flac/include"
    PRIVATE "${OPENMPT_DIR}/include/flac/src/libFLAC/include"
)
target_compile_definitions(kobaltrak_flac PRIVATE
    FLAC__NO_DLL
    FLAC__HAS_OGG=1
    FLAC__NO_ASM
    HAVE_LROUND=1
    HAVE_STDINT_H=1
    HAVE_INTTYPES_H=1
    HAVE_SYS_PARAM_H=1
    PACKAGE_VERSION="1.4.3"
    _FILE_OFFSET_BITS=64
)
target_link_libraries(kobaltrak_flac PUBLIC kobaltrak_ogg)
target_compile_options(kobaltrak_flac PRIVATE -O2 -w)

# ---------------------------------------------------------------------------
# 5. libopus + libopusfile + libopusenc (BSD 3-Clause, strict SSE2 baseline)
# ---------------------------------------------------------------------------
file(GLOB OPUS_CELT_SRCS "${OPENMPT_DIR}/include/opus/celt/*.c")
file(GLOB OPUS_SILK_SRCS "${OPENMPT_DIR}/include/opus/silk/*.c" "${OPENMPT_DIR}/include/opus/silk/float/*.c")
file(GLOB OPUS_MAIN_SRCS "${OPENMPT_DIR}/include/opus/src/*.c")
set(OPUS_SRCS ${OPUS_CELT_SRCS} ${OPUS_SILK_SRCS} ${OPUS_MAIN_SRCS})
list(FILTER OPUS_SRCS EXCLUDE REGEX "(opus_compare|opus_demo|qext_compare|repacketizer_demo|opus_custom_demo|mini_kfft)\\.c$")

add_library(kobaltrak_opus STATIC ${OPUS_SRCS})
target_include_directories(kobaltrak_opus PUBLIC
    "${OPENMPT_DIR}/include/opus/include"
    PRIVATE
    "${OPENMPT_DIR}/include/opus"
    "${OPENMPT_DIR}/include/opus/celt"
    "${OPENMPT_DIR}/include/opus/silk"
    "${OPENMPT_DIR}/include/opus/silk/float"
    "${OPENMPT_DIR}/include/opus/src"
)
target_compile_definitions(kobaltrak_opus PRIVATE
    OPUS_BUILD
    USE_ALLOCA
    HAVE_LRINT=1
    HAVE_LRINTF=1
    FLOATING_POINT
    PACKAGE_VERSION="1.5.2"
)
target_compile_options(kobaltrak_opus PRIVATE -O2 -w)

add_library(kobaltrak_opusfile STATIC
    "${OPENMPT_DIR}/include/opusfile/src/info.c"
    "${OPENMPT_DIR}/include/opusfile/src/internal.c"
    "${OPENMPT_DIR}/include/opusfile/src/opusfile.c"
    "${OPENMPT_DIR}/include/opusfile/src/stream.c"
)
target_include_directories(kobaltrak_opusfile PUBLIC "${OPENMPT_DIR}/include/opusfile/include")
target_link_libraries(kobaltrak_opusfile PUBLIC kobaltrak_opus kobaltrak_ogg)
target_compile_options(kobaltrak_opusfile PRIVATE -O2 -w)

add_library(kobaltrak_opusenc STATIC
    "${OPENMPT_DIR}/include/opusenc/src/ogg_packer.c"
    "${OPENMPT_DIR}/include/opusenc/src/opus_header.c"
    "${OPENMPT_DIR}/include/opusenc/src/opusenc.c"
    "${OPENMPT_DIR}/include/opusenc/src/picture.c"
    "${OPENMPT_DIR}/include/opusenc/src/resample.c"
    "${OPENMPT_DIR}/include/opusenc/src/unicode_support.c"
)
target_include_directories(kobaltrak_opusenc PUBLIC "${OPENMPT_DIR}/include/opusenc/include")
target_compile_definitions(kobaltrak_opusenc PRIVATE
    OUTSIDE_SPEEX
    RANDOM_PREFIX=libopusenc
    PACKAGE_NAME="libopusenc"
    PACKAGE_VERSION="0.2.1"
    HAVE_LRINT=1
    HAVE_LRINTF=1
)
target_link_libraries(kobaltrak_opusenc PUBLIC kobaltrak_opus kobaltrak_ogg)
target_compile_options(kobaltrak_opusenc PRIVATE -O2 -w)

# ---------------------------------------------------------------------------
# 6. OpenMPT 1.32.12.00 soundlib (BSD 3-Clause — full audio/module/OPL3/DSP/save parity)
# ---------------------------------------------------------------------------
file(GLOB SOUNDLIB_SRCS
    "${OPENMPT_DIR}/src/openmpt/all/*.cpp"
    "${OPENMPT_DIR}/src/openmpt/base/*.cpp"
    "${OPENMPT_DIR}/src/openmpt/logging/*.cpp"
    "${OPENMPT_DIR}/src/openmpt/random/*.cpp"
    "${OPENMPT_DIR}/src/openmpt/fileformat_base/*.cpp"
    "${OPENMPT_DIR}/src/openmpt/soundbase/*.cpp"
    "${OPENMPT_DIR}/src/openmpt/soundfile_data/*.cpp"
    "${OPENMPT_DIR}/src/openmpt/soundfile_write/*.cpp"
    "${OPENMPT_DIR}/common/*.cpp"
    "${OPENMPT_DIR}/soundlib/*.cpp"
    "${OPENMPT_DIR}/soundlib/plugins/*.cpp"
    "${OPENMPT_DIR}/soundlib/plugins/dmo/*.cpp"
    "${OPENMPT_DIR}/sounddsp/*.cpp"
)
add_library(kobaltrak_soundlib STATIC
    ${SOUNDLIB_SRCS}
    "${OPENMPT_DIR}/include/minimp3/minimp3.c"
)
target_include_directories(kobaltrak_soundlib PUBLIC
    "${OPENMPT_DIR}"
    "${OPENMPT_DIR}/src"
    "${OPENMPT_DIR}/common"
    "${OPENMPT_DIR}/include"
)
target_compile_definitions(kobaltrak_soundlib PUBLIC
    KOBALTRAK_BUILD
    LIBOPENMPT_BUILD
    MPT_WITH_ZLIB
    MPT_WITH_FLAC
    MPT_WITH_OGG
    MPT_WITH_VORBIS
    MPT_WITH_VORBISFILE
    MPT_WITH_OPUS
    MPT_WITH_OPUSFILE
    MPT_WITH_MINIMP3
    FLAC__NO_DLL
)
target_link_libraries(kobaltrak_soundlib PUBLIC
    kobaltrak_zlib
    kobaltrak_flac
    kobaltrak_vorbis
    kobaltrak_opusfile
    kobaltrak_opusenc
    kobaltrak_ogg
)
target_compile_options(kobaltrak_soundlib PRIVATE -O2 -w)

# ---------------------------------------------------------------------------
# 7. FreeType 2.13.3 (FTL/BSD-compatible, static, offline Google Sans Flex)
# ---------------------------------------------------------------------------
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory("${FT_DIR}" "${CMAKE_BINARY_DIR}/deps_freetype" EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# 8. SDL2 2.32.4 (zlib license, static lib with Wayland/X11/PipeWire/ALSA/JACK via dlopen!)
# ---------------------------------------------------------------------------
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
set(SDL_SSE3 OFF CACHE BOOL "" FORCE)
set(SDL_ASSEMBLY OFF CACHE BOOL "" FORCE)
set(SDL_WAYLAND ON CACHE BOOL "" FORCE)
set(SDL_WAYLAND_SHARED ON CACHE BOOL "" FORCE)
set(SDL_WAYLAND_LIBDECOR ON CACHE BOOL "" FORCE)
set(SDL_WAYLAND_LIBDECOR_SHARED ON CACHE BOOL "" FORCE)
set(SDL_X11 ON CACHE BOOL "" FORCE)
set(SDL_X11_SHARED ON CACHE BOOL "" FORCE)
set(SDL_OPENGL ON CACHE BOOL "" FORCE)
set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
set(SDL_VULKAN OFF CACHE BOOL "" FORCE)
set(SDL_PIPEWIRE ON CACHE BOOL "" FORCE)
set(SDL_PIPEWIRE_SHARED ON CACHE BOOL "" FORCE)
set(SDL_PULSEAUDIO OFF CACHE BOOL "" FORCE)
set(SDL_PULSEAUDIO_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_ALSA ON CACHE BOOL "" FORCE)
set(SDL_ALSA_SHARED ON CACHE BOOL "" FORCE)
set(SDL_JACK ON CACHE BOOL "" FORCE)
set(SDL_JACK_SHARED ON CACHE BOOL "" FORCE)
set(SDL_DBUS OFF CACHE BOOL "" FORCE)
set(SDL_IBUS OFF CACHE BOOL "" FORCE)
set(SDL_SNDIO OFF CACHE BOOL "" FORCE)
set(SDL_OSS OFF CACHE BOOL "" FORCE)
set(SDL_HIDAPI OFF CACHE BOOL "" FORCE)
set(SDL_JOYSTICK OFF CACHE BOOL "" FORCE)
set(SDL_HAPTIC OFF CACHE BOOL "" FORCE)
set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
add_subdirectory("${SDL2_DIR}" "${CMAKE_BINARY_DIR}/deps_sdl2" EXCLUDE_FROM_ALL)

# Enforce required Linux audio, display, and OpenGL backends in SDL2 configuration
foreach(_sdl_req_var IN ITEMS HAVE_PIPEWIRE HAVE_JACK HAVE_ALSA HAVE_WAYLAND HAVE_X11 SDL_VIDEO_OPENGL)
    get_directory_property(_sdl_req_val DIRECTORY "${SDL2_DIR}" DEFINITION ${_sdl_req_var})
    if(NOT _sdl_req_val)
        message(FATAL_ERROR "Kobaltrak requires SDL2 ${_sdl_req_var} to be enabled, but SDL2 configured it as OFF!")
    endif()
endforeach()

# ---------------------------------------------------------------------------
# 9. Dear ImGui v1.91.8 (MIT license, FreeType + SDL2 + OpenGL3)
# ---------------------------------------------------------------------------
add_library(kobaltrak_imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/misc/freetype/imgui_freetype.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp"
)
target_include_directories(kobaltrak_imgui PUBLIC
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
    "${IMGUI_DIR}/misc/freetype"
)
target_compile_definitions(kobaltrak_imgui PUBLIC IMGUI_ENABLE_FREETYPE)
target_link_libraries(kobaltrak_imgui PUBLIC SDL2::SDL2-static freetype)
target_compile_options(kobaltrak_imgui PRIVATE -O2 -w -idirafter /usr/include)

# ---------------------------------------------------------------------------
# 10. Kobaltrak Native Linux x86-64 Executable
# ---------------------------------------------------------------------------
add_executable(kobaltrak
    src/main.cpp
    src/app_paths.cpp
    src/theme.cpp
    src/font_manager.cpp
    src/audio_engine.cpp
    src/midi_io.cpp
    src/plugin_host.cpp
    src/plugin_instances.cpp
    src/module_doc.cpp
    src/ui_pattern_editor.cpp
    src/ui_sample_inst.cpp
    src/ui_plugins.cpp
    src/ui_dialogs.cpp
    src/ui_app.cpp
)
target_include_directories(kobaltrak PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${CMAKE_SOURCE_DIR}/third_party"
    "${CLAP_DIR}/include"
)
target_link_libraries(kobaltrak PRIVATE
    kobaltrak_soundlib
    kobaltrak_imgui
    SDL2::SDL2-static
    freetype
    dl
    pthread
    m
)
target_compile_options(kobaltrak PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter -idirafter /usr/include)
target_link_options(kobaltrak PRIVATE -Wl,--as-needed -Wl,--gc-sections)
if(KOBALTRAK_HAS_EXCLUDE_LIBS)
    target_link_options(kobaltrak PRIVATE -Wl,--exclude-libs,ALL)
endif()
