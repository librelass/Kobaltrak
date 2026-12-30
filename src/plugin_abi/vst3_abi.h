#pragma once

// Clean-room Linux x86-64 VST3 COM binary interface declarations (BSD 3-Clause).
// Provides binary-compatible vtable layouts and standard IIDs for hosting
// native Linux .vst3 plugins without pulling in GPL/proprietary SDK headers.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace kobaltrak::vst3 {

using TResult = int32_t;
using TBool = uint8_t;
using ParamID = uint32_t;
using ParamValue = double;
using TChar = char16_t;
using String128 = TChar[128];
using TUID = char[16];
using SpeakerArrangement = uint64_t;
using Sample32 = float;
using Sample64 = double;
using MediaType = int32_t;
using BusDirection = int32_t;
using BusType = int32_t;
using IoMode = int32_t;
using FileDescriptor = int;
using TimerInterval = uint64_t;

inline constexpr TResult kResultOk = 0;
inline constexpr TResult kResultTrue = 0;
inline constexpr TResult kResultFalse = 1;
inline constexpr TResult kNoInterface = -1;
inline constexpr TResult kInvalidArgument = 2;
inline constexpr TResult kNotImplemented = 3;
inline constexpr TResult kInternalError = 4;

inline constexpr MediaType kAudio = 0;
inline constexpr MediaType kEvent = 1;

inline constexpr BusDirection kInput = 0;
inline constexpr BusDirection kOutput = 1;

inline constexpr BusType kMain = 0;
inline constexpr BusType kAux = 1;

inline constexpr int32_t kRealtime = 0;
inline constexpr int32_t kPrefetch = 1;
inline constexpr int32_t kOffline = 2;

inline constexpr int32_t kSample32 = 0;
inline constexpr int32_t kSample64 = 1;

inline constexpr SpeakerArrangement kSpeakerL = 1ULL << 0;
inline constexpr SpeakerArrangement kSpeakerR = 1ULL << 1;
inline constexpr SpeakerArrangement kStereo = kSpeakerL | kSpeakerR;

inline constexpr const char* kAudioMediaClass = "Audio Module Class";
inline constexpr const char* kPlatformTypeX11EmbedWindowID = "X11EmbedWindowID";

// Helper to construct a Linux/non-COM-endianness 16-byte VST3 IID from four uint32 words
constexpr void MakeIID(uint32_t l1, uint32_t l2, uint32_t l3, uint32_t l4, char out[16]) {
    out[0]  = static_cast<char>((l1 >> 24) & 0xFF);
    out[1]  = static_cast<char>((l1 >> 16) & 0xFF);
    out[2]  = static_cast<char>((l1 >>  8) & 0xFF);
    out[3]  = static_cast<char>((l1 >>  0) & 0xFF);
    out[4]  = static_cast<char>((l2 >> 24) & 0xFF);
    out[5]  = static_cast<char>((l2 >> 16) & 0xFF);
    out[6]  = static_cast<char>((l2 >>  8) & 0xFF);
    out[7]  = static_cast<char>((l2 >>  0) & 0xFF);
    out[8]  = static_cast<char>((l3 >> 24) & 0xFF);
    out[9]  = static_cast<char>((l3 >> 16) & 0xFF);
    out[10] = static_cast<char>((l3 >>  8) & 0xFF);
    out[11] = static_cast<char>((l3 >>  0) & 0xFF);
    out[12] = static_cast<char>((l4 >> 24) & 0xFF);
    out[13] = static_cast<char>((l4 >> 16) & 0xFF);
    out[14] = static_cast<char>((l4 >>  8) & 0xFF);
    out[15] = static_cast<char>((l4 >>  0) & 0xFF);
}

struct IID {
    char bytes[16];
    constexpr IID(uint32_t l1, uint32_t l2, uint32_t l3, uint32_t l4) : bytes{} {
        MakeIID(l1, l2, l3, l4, bytes);
    }
};

inline bool EqualIID(const char a[16], const char b[16]) {
    return std::memcmp(a, b, 16) == 0;
}

// Standard VST3 Interface IDs (Linux non-COM byte order)
inline constexpr IID kFUnknownIID           {0x00000000, 0x00000000, 0xC0000000, 0x00000046};
inline constexpr IID kIPluginFactoryIID     {0x7A4D811C, 0x52114A1F, 0xAED9D2EE, 0x0B43BF9F};
inline constexpr IID kIPluginFactory2IID    {0x0007B650, 0xF24B4C0B, 0xA464EDB9, 0xF00B2ABB};
inline constexpr IID kIPluginBaseIID        {0x22888DDB, 0x156E45AE, 0x8358B348, 0x08190625};
inline constexpr IID kIComponentIID         {0xE831FF31, 0xF2D54301, 0x928EBBEE, 0x25697802};
inline constexpr IID kIAudioProcessorIID    {0x42043F99, 0xB7DA453C, 0xA569E79D, 0x9AAEC33D};
inline constexpr IID kIEditControllerIID    {0xDCD7BBE3, 0x7742448D, 0xA874AACC, 0x979C759E};
inline constexpr IID kIConnectionPointIID   {0x70A4156F, 0x6E6E4026, 0x989148BF, 0xAA60D8D1};
inline constexpr IID kIHostApplicationIID   {0x58E595CC, 0xDB2D4969, 0x8B6AAF8C, 0x36A664E5};
inline constexpr IID kIComponentHandlerIID  {0x93A0BEA3, 0x0BD045DB, 0x8E890B0C, 0xC1E46AC6};
inline constexpr IID kIParameterChangesIID  {0xA4779663, 0x0BB64A56, 0xB44384A8, 0x466FEB9D};
inline constexpr IID kIParamValueQueueIID   {0x01263A18, 0xED074F6F, 0x98C9D356, 0x4686F9BA};
inline constexpr IID kIEventListIID         {0x3A2C4214, 0x346349FE, 0xB2C4F397, 0xB9695A44};
inline constexpr IID kIBStreamIID           {0xC3BF6EA2, 0x30994EF5, 0x9B6BF990, 0x7EE33E9B};
inline constexpr IID kIPlugViewIID          {0x5BC32507, 0xD06049EA, 0xA6151B52, 0x2B755B29};
inline constexpr IID kIPlugFrameIID         {0x367FAF01, 0xAFA94693, 0x8D4DA2A0, 0xED0882A3};
inline constexpr IID kIRunLoopIID           {0x18C35366, 0x97764F1A, 0x9C5B8385, 0x7A871389};
inline constexpr IID kIAttributeListIID     {0x1E5F0AEB, 0xCC7F4533, 0xA2544011, 0x38AD5EE4};
inline constexpr IID kIMessageIID           {0x936F033B, 0xC6C047DB, 0xBB0882F8, 0x13C1E613};

// Base COM interface
class FUnknown {
public:
    virtual TResult queryInterface(const TUID iid, void** obj) = 0;
    virtual uint32_t addRef() = 0;
    virtual uint32_t release() = 0;
};

struct PFactoryInfo {
    char vendor[64];
    char url[256];
    char email[128];
    int32_t flags;
};

struct PClassInfo {
    TUID cid;
    int32_t cardinality;
    char category[32];
    char name[64];
};

struct PClassInfo2 {
    TUID cid;
    int32_t cardinality;
    char category[32];
    char name[64];
    uint32_t classFlags;
    char subCategories[128];
    char vendor[64];
    char version[64];
    char sdkVersion[64];
};

class IPluginFactory : public FUnknown {
public:
    virtual TResult getFactoryInfo(PFactoryInfo* info) = 0;
    virtual int32_t countClasses() = 0;
    virtual TResult getClassInfo(int32_t index, PClassInfo* info) = 0;
    virtual TResult createInstance(const char* cid, const char* iid, void** obj) = 0;
};

class IPluginFactory2 : public IPluginFactory {
public:
    virtual TResult getClassInfo2(int32_t index, PClassInfo2* info) = 0;
};

class IBStream : public FUnknown {
public:
    enum IStreamSeekMode { kIBSeekSet = 0, kIBSeekCur = 1, kIBSeekEnd = 2 };
    virtual TResult read(void* buffer, int32_t numBytes, int32_t* numBytesRead = nullptr) = 0;
    virtual TResult write(void* buffer, int32_t numBytes, int32_t* numBytesWritten = nullptr) = 0;
    virtual TResult seek(int64_t pos, int32_t mode, int64_t* result = nullptr) = 0;
    virtual TResult tell(int64_t* pos) = 0;
};

class IPluginBase : public FUnknown {
public:
    virtual TResult initialize(FUnknown* context) = 0;
    virtual TResult terminate() = 0;
};

struct BusInfo {
    MediaType mediaType;
    BusDirection direction;
    int32_t channelCount;
    String128 name;
    BusType busType;
    uint32_t flags;
};

struct RoutingInfo {
    MediaType mediaType;
    int32_t busIndex;
    int32_t channel;
};

class IComponent : public IPluginBase {
public:
    virtual TResult getControllerClassId(TUID classId) = 0;
    virtual TResult setIoMode(IoMode mode) = 0;
    virtual int32_t getBusCount(MediaType type, BusDirection dir) = 0;
    virtual TResult getBusInfo(MediaType type, BusDirection dir, int32_t index, BusInfo& bus) = 0;
    virtual TResult getRoutingInfo(RoutingInfo& inInfo, RoutingInfo& outInfo) = 0;
    virtual TResult activateBus(MediaType type, BusDirection dir, int32_t index, TBool state) = 0;
    virtual TResult setActive(TBool state) = 0;
    virtual TResult setState(IBStream* state) = 0;
    virtual TResult getState(IBStream* state) = 0;
};

struct ProcessSetup {
    int32_t processMode;
    int32_t symbolicSampleSize;
    int32_t maxSamplesPerBlock;
    double sampleRate;
};

struct AudioBusBuffers {
    int32_t numChannels;
    uint64_t silenceFlags;
    union {
        Sample32** channelBuffers32;
        Sample64** channelBuffers64;
    };
};

class IParamValueQueue : public FUnknown {
public:
    virtual ParamID getParameterId() = 0;
    virtual int32_t getPointCount() = 0;
    virtual TResult getPoint(int32_t index, int32_t& sampleOffset, ParamValue& value) = 0;
    virtual TResult addPoint(int32_t sampleOffset, ParamValue value, int32_t& index) = 0;
};

class IParameterChanges : public FUnknown {
public:
    virtual int32_t getParameterCount() = 0;
    virtual IParamValueQueue* getParameterData(int32_t index) = 0;
    virtual IParamValueQueue* addParameterData(const ParamID& id, int32_t& index) = 0;
};

struct NoteOnEvent {
    int16_t channel;
    int16_t pitch;
    float tuning;
    float velocity;
    int32_t length;
    int32_t noteId;
};

struct NoteOffEvent {
    int16_t channel;
    int16_t pitch;
    float velocity;
    int32_t noteId;
    float tuning;
};

struct DataEvent {
    uint32_t size;
    uint32_t type;
    const uint8_t* bytes;
};

struct NoteExpressionValueEvent {
    uint32_t typeId;
    int32_t noteId;
    double value;
};

struct Event {
    enum EventTypes : uint16_t {
        kNoteOnEvent = 0,
        kNoteOffEvent = 1,
        kDataEvent = 2,
        kPolyPressureEvent = 3
    };
    int32_t busIndex;
    int32_t sampleOffset;
    double ppqPosition;
    uint16_t flags;
    uint16_t type;
    union alignas(8) {
        NoteOnEvent noteOn;
        NoteOffEvent noteOff;
        DataEvent data;
        NoteExpressionValueEvent noteExpressionValue;
        uint8_t raw[24];
    };
};

class IEventList : public FUnknown {
public:
    virtual int32_t getEventCount() = 0;
    virtual TResult getEvent(int32_t index, Event& e) = 0;
    virtual TResult addEvent(Event& e) = 0;
};

struct FrameRate {
    uint32_t framesPerSecond;
    uint32_t flags;
};

struct Chord {
    uint8_t keyNote;
    uint8_t rootNote;
    int16_t chordMask;
};

struct ProcessContext {
    enum StatesAndFlags : uint32_t {
        kPlaying = 1 << 1,
        kTempoValid = 1 << 10,
        kTimeSigValid = 1 << 13,
        kProjectTimeMusicValid = 1 << 9
    };
    uint32_t state;
    double sampleRate;
    int64_t projectTimeSamples;
    int64_t systemTime;
    int64_t continousTimeSamples;
    double projectTimeMusic;
    double barPositionMusic;
    double cycleStartMusic;
    double cycleEndMusic;
    double tempo;
    int32_t timeSigNumerator;
    int32_t timeSigDenominator;
    Chord chord;
    int32_t smpteOffsetSubframes;
    FrameRate frameRate;
    int32_t samplesToNextClock;
};

struct ProcessData {
    int32_t processMode;
    int32_t symbolicSampleSize;
    int32_t numSamples;
    int32_t numInputs;
    int32_t numOutputs;
    AudioBusBuffers* inputs;
    AudioBusBuffers* outputs;
    IParameterChanges* inputParameterChanges;
    IParameterChanges* outputParameterChanges;
    IEventList* inputEvents;
    IEventList* outputEvents;
    ProcessContext* processContext;
};

class IAudioProcessor : public FUnknown {
public:
    virtual TResult setBusArrangements(SpeakerArrangement* inputs, int32_t numIns,
                                       SpeakerArrangement* outputs, int32_t numOuts) = 0;
    virtual TResult getBusArrangement(BusDirection dir, int32_t index, SpeakerArrangement& arr) = 0;
    virtual TResult canProcessSampleSize(int32_t symbolicSampleSize) = 0;
    virtual uint32_t getLatencySamples() = 0;
    virtual TResult setupProcessing(ProcessSetup& setup) = 0;
    virtual TResult setProcessing(TBool state) = 0;
    virtual TResult process(ProcessData& data) = 0;
    virtual uint32_t getTailSamples() = 0;
};

struct ParameterInfo {
    enum ParameterFlags : int32_t {
        kCanAutomate = 1 << 0,
        kIsReadOnly  = 1 << 1,
        kIsWrapAround = 1 << 2,
        kIsList      = 1 << 3,
        kIsHidden    = 1 << 4,
        kIsProgramChange = 1 << 15,
        kIsBypass    = 1 << 16
    };
    ParamID id;
    String128 title;
    String128 shortTitle;
    String128 units;
    int32_t stepCount;
    ParamValue defaultNormalizedValue;
    int32_t unitId;
    int32_t flags;
};

struct ViewRect {
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
};

class IPlugFrame : public FUnknown {
public:
    virtual TResult resizeView(class IPlugView* view, ViewRect* newSize) = 0;
};

// Steinberg::Linux::IEventHandler / ITimerHandler / IRunLoop
class IEventHandler : public FUnknown {
public:
    virtual void onFDIsSet(FileDescriptor fd) = 0;
};

class ITimerHandler : public FUnknown {
public:
    virtual void onTimer() = 0;
};

class IRunLoop : public FUnknown {
public:
    virtual TResult registerEventHandler(IEventHandler* handler, FileDescriptor fd) = 0;
    virtual TResult unregisterEventHandler(IEventHandler* handler) = 0;
    virtual TResult registerTimer(ITimerHandler* handler, TimerInterval milliseconds) = 0;
    virtual TResult unregisterTimer(ITimerHandler* handler) = 0;
};

class IPlugView : public FUnknown {
public:
    virtual TResult isPlatformTypeSupported(const char* type) = 0;
    virtual TResult attached(void* parent, const char* type) = 0;
    virtual TResult removed() = 0;
    virtual TResult onWheel(float distance) = 0;
    virtual TResult onKeyDown(char16_t key, int16_t keyCode, int16_t modifiers) = 0;
    virtual TResult onKeyUp(char16_t key, int16_t keyCode, int16_t modifiers) = 0;
    virtual TResult getSize(ViewRect* size) = 0;
    virtual TResult onSize(ViewRect* newSize) = 0;
    virtual TResult onFocus(TBool state) = 0;
    virtual TResult setFrame(IPlugFrame* frame) = 0;
    virtual TResult canResize() = 0;
    virtual TResult checkSizeConstraint(ViewRect* rect) = 0;
};

class IComponentHandler : public FUnknown {
public:
    virtual TResult beginEdit(ParamID id) = 0;
    virtual TResult performEdit(ParamID id, ParamValue valueNormalized) = 0;
    virtual TResult endEdit(ParamID id) = 0;
    virtual TResult restartComponent(int32_t flags) = 0;
};

class IEditController : public IPluginBase {
public:
    virtual TResult setComponentState(IBStream* state) = 0;
    virtual TResult setState(IBStream* state) = 0;
    virtual TResult getState(IBStream* state) = 0;
    virtual int32_t getParameterCount() = 0;
    virtual TResult getParameterInfo(int32_t paramIndex, ParameterInfo& info) = 0;
    virtual TResult getParamStringByValue(ParamID id, ParamValue valueNormalized, String128 string) = 0;
    virtual TResult getParamValueByString(ParamID id, TChar* string, ParamValue& valueNormalized) = 0;
    virtual ParamValue normalizedParamToPlain(ParamID id, ParamValue valueNormalized) = 0;
    virtual ParamValue plainParamToNormalized(ParamID id, ParamValue plainValue) = 0;
    virtual ParamValue getParamNormalized(ParamID id) = 0;
    virtual TResult setParamNormalized(ParamID id, ParamValue value) = 0;
    virtual TResult setComponentHandler(IComponentHandler* handler) = 0;
    virtual IPlugView* createView(const char* name) = 0;
};

class IAttributeList : public FUnknown {
public:
    using AttrID = const char*;
    virtual TResult setInt(AttrID id, int64_t value) = 0;
    virtual TResult getInt(AttrID id, int64_t& value) = 0;
    virtual TResult setFloat(AttrID id, double value) = 0;
    virtual TResult getFloat(AttrID id, double& value) = 0;
    virtual TResult setString(AttrID id, const TChar* string) = 0;
    virtual TResult getString(AttrID id, TChar* string, uint32_t sizeInBytes) = 0;
    virtual TResult setBinary(AttrID id, const void* data, uint32_t sizeInBytes) = 0;
    virtual TResult getBinary(AttrID id, const void*& data, uint32_t& sizeInBytes) = 0;
};

class IMessage : public FUnknown {
public:
    virtual const char* getMessageID() = 0;
    virtual void setMessageID(const char* id) = 0;
    virtual IAttributeList* getAttributes() = 0;
};

class IConnectionPoint : public FUnknown {
public:
    virtual TResult connect(IConnectionPoint* other) = 0;
    virtual TResult disconnect(IConnectionPoint* other) = 0;
    virtual TResult notify(IMessage* message) = 0;
};

class IHostApplication : public FUnknown {
public:
    virtual TResult getName(String128 name) = 0;
    virtual TResult createInstance(TUID cid, TUID _iid, void** obj) = 0;
};

using ModuleEntryFn = bool (*) (void* sharedLibraryHandle);
using ModuleExitFn = bool (*) ();
using GetPluginFactoryFn = IPluginFactory* (*) ();

// Compile-time Linux x86-64 Steinberg VST3 binary ABI verification
static_assert(sizeof(Event) == 48, "VST3 ABI: sizeof(Event) must be 48");
static_assert(offsetof(Event, type) == 18, "VST3 ABI: offsetof(Event, type) must be 18");
static_assert(offsetof(Event, noteOn) == 24, "VST3 ABI: offsetof(Event, noteOn) must be 24");
static_assert(offsetof(Event, noteOff) == 24, "VST3 ABI: offsetof(Event, noteOff) must be 24");
static_assert(sizeof(NoteOnEvent) == 20, "VST3 ABI: sizeof(NoteOnEvent) must be 20");
static_assert(sizeof(NoteOffEvent) == 16, "VST3 ABI: sizeof(NoteOffEvent) must be 16");
static_assert(sizeof(AudioBusBuffers) == 24, "VST3 ABI: sizeof(AudioBusBuffers) must be 24");
static_assert(sizeof(ProcessData) == 80, "VST3 ABI: sizeof(ProcessData) must be 80");
static_assert(sizeof(ProcessContext) == 112, "VST3 ABI: sizeof(ProcessContext) must be 112");
static_assert(offsetof(ProcessContext, tempo) == 72, "VST3 ABI: offsetof(ProcessContext, tempo) must be 72");
static_assert(sizeof(ParameterInfo) == 792, "VST3 ABI: sizeof(ParameterInfo) must be 792");
static_assert(offsetof(ParameterInfo, defaultNormalizedValue) == 776, "VST3 ABI: offsetof(ParameterInfo, defaultNormalizedValue) must be 776");
static_assert(sizeof(BusInfo) == 276, "VST3 ABI: sizeof(BusInfo) must be 276");
static_assert(sizeof(PClassInfo2) == 440, "VST3 ABI: sizeof(PClassInfo2) must be 440");

} // namespace kobaltrak::vst3
