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

// LV2 Worker extension (http://lv2plug.in/ns/ext/worker)
typedef enum {
    LV2_WORKER_SUCCESS      = 0,
    LV2_WORKER_ERR_UNKNOWN  = 1,
    LV2_WORKER_ERR_NO_SPACE = 2
} LV2_Worker_Status;

typedef void* LV2_Worker_Respond_Handle;
typedef LV2_Worker_Status (*LV2_Worker_Respond_Function)(
    LV2_Worker_Respond_Handle handle,
    uint32_t size,
    const void* data);

typedef struct LV2_Worker_Interface {
    LV2_Worker_Status (*work)(LV2_Handle instance,
                              LV2_Worker_Respond_Function respond,
                              LV2_Worker_Respond_Handle handle,
                              uint32_t size,
                              const void* data);
    LV2_Worker_Status (*work_response)(LV2_Handle instance,
                                       uint32_t size,
                                       const void* body);
    LV2_Worker_Status (*end_run)(LV2_Handle instance);
} LV2_Worker_Interface;

typedef void* LV2_Worker_Schedule_Handle;
typedef struct LV2_Worker_Schedule {
    LV2_Worker_Schedule_Handle handle;
    LV2_Worker_Status (*schedule_work)(LV2_Worker_Schedule_Handle handle,
                                       uint32_t size,
                                       const void* data);
} LV2_Worker_Schedule;

// LV2 Data Access extension (http://lv2plug.in/ns/ext/data-access)
typedef struct LV2_Extension_Data_Feature {
    const void* (*data_access)(const char* uri);
} LV2_Extension_Data_Feature;

// LV2 UI extension (http://lv2plug.in/ns/extensions/ui)
typedef void* LV2UI_Widget;
typedef void* LV2UI_Handle;
typedef void* LV2UI_Controller;
typedef void* LV2UI_Feature_Handle;

typedef void (*LV2UI_Write_Function)(LV2UI_Controller controller,
                                     uint32_t port_index,
                                     uint32_t buffer_size,
                                     uint32_t port_protocol,
                                     const void* buffer);

typedef struct LV2UI_Descriptor {
    const char* URI;
    LV2UI_Handle (*instantiate)(const struct LV2UI_Descriptor* descriptor,
                                const char* plugin_uri,
                                const char* bundle_path,
                                LV2UI_Write_Function write_function,
                                LV2UI_Controller controller,
                                LV2UI_Widget* widget,
                                const LV2_Feature* const* features);
    void (*cleanup)(LV2UI_Handle ui);
    void (*port_event)(LV2UI_Handle ui,
                       uint32_t port_index,
                       uint32_t buffer_size,
                       uint32_t format,
                       const void* buffer);
    const void* (*extension_data)(const char* uri);
} LV2UI_Descriptor;

typedef const LV2UI_Descriptor* (*LV2UI_Descriptor_Function)(uint32_t index);

typedef struct LV2UI_Resize {
    LV2UI_Feature_Handle handle;
    int (*ui_resize)(LV2UI_Feature_Handle handle, int width, int height);
} LV2UI_Resize;

typedef struct LV2UI_Port_Map {
    LV2UI_Feature_Handle handle;
    uint32_t (*port_index)(LV2UI_Feature_Handle handle, const char* symbol);
} LV2UI_Port_Map;

typedef struct LV2UI_Idle_Interface {
    int (*idle)(LV2UI_Handle ui);
} LV2UI_Idle_Interface;

typedef struct LV2UI_Show_Interface {
    int (*show)(LV2UI_Handle ui);
    int (*hide)(LV2UI_Handle ui);
} LV2UI_Show_Interface;

} // extern "C"

namespace kobaltrak::lv2_uri {
inline constexpr const char* kUridMap           = "http://lv2plug.in/ns/ext/urid#map";
inline constexpr const char* kUridUnmap         = "http://lv2plug.in/ns/ext/urid#unmap";
inline constexpr const char* kOptions           = "http://lv2plug.in/ns/ext/options#options";
inline constexpr const char* kLogLog            = "http://lv2plug.in/ns/ext/log#log";
inline constexpr const char* kWorkerSchedule    = "http://lv2plug.in/ns/ext/worker#schedule";
inline constexpr const char* kWorkerInterface   = "http://lv2plug.in/ns/ext/worker#interface";
inline constexpr const char* kBufSizeMax        = "http://lv2plug.in/ns/ext/buf-size#maxBlockLength";
inline constexpr const char* kBufSizeMin        = "http://lv2plug.in/ns/ext/buf-size#minBlockLength";
inline constexpr const char* kBufSizeNom        = "http://lv2plug.in/ns/ext/buf-size#nominalBlockLength";
inline constexpr const char* kBufSizeBound      = "http://lv2plug.in/ns/ext/buf-size#boundedBlockLength";
inline constexpr const char* kHardRtCapable     = "http://lv2plug.in/ns/lv2core#hardRTCapable";
inline constexpr const char* kInPlaceBroken     = "http://lv2plug.in/ns/lv2core#inPlaceBroken";
inline constexpr const char* kIsLive            = "http://lv2plug.in/ns/lv2core#isLive";
inline constexpr const char* kStateLoadDefault  = "http://lv2plug.in/ns/ext/state#loadDefaultState";
inline constexpr const char* kAtomInt           = "http://lv2plug.in/ns/ext/atom#Int";
inline constexpr const char* kAtomSequence      = "http://lv2plug.in/ns/ext/atom#Sequence";
inline constexpr const char* kAtomChunk         = "http://lv2plug.in/ns/ext/atom#Chunk";
inline constexpr const char* kAtomEventTransfer = "http://lv2plug.in/ns/ext/atom#eventTransfer";
inline constexpr const char* kMidiEvent         = "http://lv2plug.in/ns/ext/midi#MidiEvent";
inline constexpr const char* kUiX11             = "http://lv2plug.in/ns/extensions/ui#X11UI";
inline constexpr const char* kUiParent          = "http://lv2plug.in/ns/extensions/ui#parent";
inline constexpr const char* kUiResize          = "http://lv2plug.in/ns/extensions/ui#resize";
inline constexpr const char* kUiPortMap         = "http://lv2plug.in/ns/extensions/ui#portMap";
inline constexpr const char* kUiIdleInterface   = "http://lv2plug.in/ns/extensions/ui#idleInterface";
inline constexpr const char* kUiShowInterface   = "http://lv2plug.in/ns/extensions/ui#showInterface";
inline constexpr const char* kUiNoUserResize    = "http://lv2plug.in/ns/extensions/ui#noUserResize";
inline constexpr const char* kUiFixedSize       = "http://lv2plug.in/ns/extensions/ui#fixedSize";
inline constexpr const char* kInstanceAccess    = "http://lv2plug.in/ns/ext/instance-access";
inline constexpr const char* kDataAccess        = "http://lv2plug.in/ns/ext/data-access";
} // namespace kobaltrak::lv2_uri
