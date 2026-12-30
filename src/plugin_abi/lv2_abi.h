#pragma once

// Clean-room minimal LV2 C ABI declarations (ISC/BSD-3-Clause compatible).
// Standard LV2 binary interface definitions for native Linux x86-64 hosting.

#include <cstdarg>
#include <cstddef>
#include <cstdint>

extern "C" {

typedef void* LV2_Handle;

typedef struct LV2_Feature {
    const char* URI;
    void* data;
} LV2_Feature;

typedef struct LV2_Descriptor {
    const char* URI;
    LV2_Handle (*instantiate)(const struct LV2_Descriptor* descriptor,
                              double sample_rate,
                              const char* bundle_path,
                              const LV2_Feature* const* features);
    void (*connect_port)(LV2_Handle instance, uint32_t port, void* data_location);
    void (*activate)(LV2_Handle instance);
    void (*run)(LV2_Handle instance, uint32_t sample_count);
    void (*deactivate)(LV2_Handle instance);
    void (*cleanup)(LV2_Handle instance);
    const void* (*extension_data)(const char* uri);
} LV2_Descriptor;

typedef const LV2_Descriptor* (*LV2_Descriptor_Function)(uint32_t index);

// LV2 URID extension (http://lv2plug.in/ns/ext/urid#map & #unmap)
typedef uint32_t LV2_URID;
typedef void* LV2_URID_Map_Handle;
typedef void* LV2_URID_Unmap_Handle;

typedef struct LV2_URID_Map {
    LV2_URID_Map_Handle handle;
    LV2_URID (*map)(LV2_URID_Map_Handle handle, const char* uri);
} LV2_URID_Map;

typedef struct LV2_URID_Unmap {
    LV2_URID_Unmap_Handle handle;
    const char* (*unmap)(LV2_URID_Unmap_Handle handle, LV2_URID urid);
} LV2_URID_Unmap;

// LV2 Atom extension (http://lv2plug.in/ns/ext/atom)
typedef struct LV2_Atom {
    uint32_t size;
    uint32_t type;
} LV2_Atom;

typedef struct LV2_Atom_Event {
    union {
        int64_t frames;
        double beats;
    } time;
    LV2_Atom body;
} LV2_Atom_Event;

typedef struct LV2_Atom_Sequence_Body {
    uint32_t unit;
    uint32_t pad;
} LV2_Atom_Sequence_Body;

typedef struct LV2_Atom_Sequence {
    LV2_Atom atom;
    LV2_Atom_Sequence_Body body;
} LV2_Atom_Sequence;

// LV2 Options extension (http://lv2plug.in/ns/ext/options#options)
typedef enum {
    LV2_OPTIONS_INSTANCE = 0,
    LV2_OPTIONS_RESOURCE = 1,
    LV2_OPTIONS_BLANK    = 2,
    LV2_OPTIONS_PORT     = 3
} LV2_Options_Context;

typedef struct LV2_Options_Option {
    LV2_Options_Context context;
    uint32_t subject;
    LV2_URID key;
    uint32_t size;
    LV2_URID type;
    const void* value;
} LV2_Options_Option;

// LV2 Log extension (http://lv2plug.in/ns/ext/log#log)
typedef void* LV2_Log_Handle;

typedef struct LV2_Log_Log {
    LV2_Log_Handle handle;
    int (*printf)(LV2_Log_Handle handle, LV2_URID type, const char* fmt, ...);
    int (*vprintf)(LV2_Log_Handle handle, LV2_URID type, const char* fmt, va_list ap);
} LV2_Log_Log;

} // extern "C"

namespace kobaltrak::lv2_uri {
inline constexpr const char* kUridMap       = "http://lv2plug.in/ns/ext/urid#map";
inline constexpr const char* kUridUnmap     = "http://lv2plug.in/ns/ext/urid#unmap";
inline constexpr const char* kOptions       = "http://lv2plug.in/ns/ext/options#options";
inline constexpr const char* kLogLog        = "http://lv2plug.in/ns/ext/log#log";
inline constexpr const char* kBufSizeMax    = "http://lv2plug.in/ns/ext/buf-size#maxBlockLength";
inline constexpr const char* kBufSizeMin    = "http://lv2plug.in/ns/ext/buf-size#minBlockLength";
inline constexpr const char* kBufSizeNom    = "http://lv2plug.in/ns/ext/buf-size#nominalBlockLength";
inline constexpr const char* kBufSizeBound  = "http://lv2plug.in/ns/ext/buf-size#boundedBlockLength";
inline constexpr const char* kHardRtCapable = "http://lv2plug.in/ns/lv2core#hardRTCapable";
inline constexpr const char* kInPlaceBroken = "http://lv2plug.in/ns/lv2core#inPlaceBroken";
inline constexpr const char* kIsLive        = "http://lv2plug.in/ns/lv2core#isLive";
inline constexpr const char* kAtomInt       = "http://lv2plug.in/ns/ext/atom#Int";
inline constexpr const char* kAtomSequence  = "http://lv2plug.in/ns/ext/atom#Sequence";
inline constexpr const char* kAtomChunk     = "http://lv2plug.in/ns/ext/atom#Chunk";
inline constexpr const char* kMidiEvent     = "http://lv2plug.in/ns/ext/midi#MidiEvent";
} // namespace kobaltrak::lv2_uri
