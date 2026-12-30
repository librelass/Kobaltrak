#pragma once

#include "plugin_host.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace OpenMPT {
class CSoundFile;
}

namespace kobaltrak {

enum class ExportFormat {
    WAV_16,
    WAV_24,
    WAV_32F,
    FLAC_16,
    OGG_VORBIS,
    OPUS
};

struct ExportOptions {
    ExportFormat format = ExportFormat::WAV_16;
    int sampleRate = 48000;
    int interpolationFilter = 8;
    int loopCount = 0; // 0 = play once
    int bitrateKbps = 192;
    bool normalize = false;
};

struct PlaybackSnapshot {
    bool playing = false;
    bool paused = false;
    int currentOrder = 0;
    int currentPattern = 0;
    int currentRow = 0;
    int numOrders = 0;
    int numPatterns = 0;
    int numChannels = 0;
    double currentBpm = 125.0;
    int currentSpeed = 6;
    int rowsPerBeat = 4;
    int rowsPerMeasure = 16;
    double elapsedSeconds = 0.0;
    double totalSeconds = 0.0;
    int activeVoices = 0;
    int globalVolume = 256;
    std::vector<float> channelVu; // 0..1 per channel
};

struct PatternCellData {
    uint8_t note = 0;
    uint8_t instr = 0;
    uint8_t volCmd = 0;
    uint8_t vol = 0;
    uint8_t cmd = 0;
    uint8_t param = 0;
};

struct PatternCellDelta {
    int pattern = 0;
    int row = 0;
    int chn = 0;
    PatternCellData oldVal;
    PatternCellData newVal;
};

struct PatternEditBatch {
    std::vector<PatternCellDelta> edits;
};

struct PatternClipboard {
    int numRows = 0;
    int numChns = 0;
    std::vector<PatternCellData> cells; // row-major [r * numChns + c]
    bool empty() const { return cells.empty() || numRows <= 0 || numChns <= 0; }
};

struct PatternViewData {
    bool valid = false;
    int patternIdx = 0;
    int numRows = 64;
    int numChannels = 4;
    int numOrders = 1;
    int numPatterns = 1;
    int maxInstrument = 1;
    bool hasInstruments = false;
    bool isXMMod = false;
    std::string patternName;
    std::vector<int> orders; // -1 = end (---), -2 = skip (+++), >=0 = pattern index
    std::vector<std::string> channelNames;
    std::vector<bool> channelMuted;
    std::vector<int> channelMixPlug; // 0 = none, 1..50 = FX slot
    std::vector<PatternCellData> cells; // row-major [r * numChannels + c]
};

struct ChannelStripData {
    std::string name;
    bool muted = false;
    bool surround = false;
    int volume = 64;
    int panning = 128;
    int mixPlugin = 0; // 0 = none, 1..50 = FX slot
};

struct GeneralViewData {
    bool valid = false;
    std::string title;
    std::string artist;
    std::string formatLabel;
    int numChannels = 0;
    int numPatterns = 0;
    int numSamples = 0;
    int numInstruments = 0;
    double defaultTempo = 125.0;
    int defaultSpeed = 6;
    int globalVolume = 256;
    int samplePreAmp = 48;
    int vstiVolume = 48;
    int rowsPerBeat = 4;
    int rowsPerMeasure = 16;
    std::vector<ChannelStripData> channels;
};

struct SampleViewData {
    bool valid = false;
    int sampleIdx = 1;
    int numSamples = 0;
    std::string name;
    uint32_t length = 0;
    uint32_t c5Speed = 8363;
    int defaultVol = 64;
    int globalVol = 64;
    int panning = 128;
    bool setPan = false;
    int loopMode = 0; // 0=Off, 1=Forward, 2=PingPong
    uint32_t loopStart = 0;
    uint32_t loopEnd = 0;
    bool is16Bit = false;
    bool isStereo = false;
    bool isAdlib = false;
    bool isExternal = false;
    bool hasData = false;
    uint8_t adlib[12] = {};
    // Pre-computed min/max waveform bins so UI renders with ZERO mutex held!
    std::vector<float> waveMin;
    std::vector<float> waveMax;
};

struct EnvNodeData {
    uint16_t tick = 0;
    uint8_t value = 0;
};

struct EnvData {
    bool enabled = false;
    bool loop = false;
    bool sustain = false;
    bool carry = false;
    std::vector<EnvNodeData> nodes;
};

struct InstrumentViewData {
    bool valid = false;
    int instIdx = 1;
    int numInstruments = 0;
    int numSamples = 0;
    std::string formatLabel;
    std::string name;
    int globalVol = 64;
    int fadeOut = 0;
    int nna = 0;
    int cutoff = 127;
    bool cutoffEnabled = false;
    int resonance = 0;
    bool resonanceEnabled = false;
    int mixPlug = 0;
    int midiChannel = 0; // 0 = off, 1..16 = MIDI ch, 17 = mapped
    EnvData volEnv;
    EnvData panEnv;
    EnvData pitchEnv;
    uint16_t keyboard[120] = {};
};

struct TreeViewData {
    bool valid = false;
    std::string title;
    std::string displayFileName;
    std::string formatLabel;
    struct PatEntry { int index; int rows; std::string name; };
    std::vector<PatEntry> patterns;
    std::vector<std::string> samples;
    std::vector<std::string> instruments;
    std::vector<ModulePluginSlot> plugins;
};

class ModuleDoc {
public:
    ModuleDoc();
    ~ModuleDoc();

    bool NewModule(const std::string& typeExt); // "mptm", "it", "xm", "s3m", "mod", "mod_pc"
    bool LoadFromFile(const std::string& path, std::string& outError);
    bool SaveToFile(const std::string& path, bool compatibilityExport, std::string& outError);

    bool IsLoaded() const;
    bool IsModified() const { return m_modified.load(std::memory_order_acquire); }
    bool IsReadOnlySource() const { return m_readOnlySource.load(std::memory_order_acquire); }
    void MarkModified() { m_modified.store(true, std::memory_order_release); }

    uint64_t AudioDropoutCount() const { return m_audioDropoutCount.load(std::memory_order_acquire); }
    void ResetAudioDropoutCount() { m_audioDropoutCount.store(0, std::memory_order_release); }

    std::string FilePath() const;
    std::string DisplayFileName() const;
    std::string InternalTitle() const;
    std::string Artist() const;
    std::string FormatLabel() const;
    std::string SongMessage() const;
    int FirstValidPattern() const;

    void SetInternalTitle(const std::string& title);
    void SetArtist(const std::string& artist);
    void SetSongMessage(const std::string& msg);

    // Playback transport
    void Play();
    void PlayFromStart();
    void PlayPattern(int pattern, int startRow = 0, bool loop = false);
    void PauseToggle();
    void Stop();
    void SetLoopPattern(bool loop, int pattern);
    void SetLoopSong(bool loop);
    void SeekOrder(int order);
    void SetMixerOptions(int sampleRate, int interpFilter, int stereoSep);

    // Live audio callback entry point (real-time safe)
    void RenderAudio(float* stereoInterleaved, int frames, int sampleRate);

    // Live note preview
    void PreviewNote(int note, int sampleOrInst, bool useInstrument);
    void StopPreview();

    // Short-lock UI snapshots (never hold doc mutex across ImGui draw!)
    PlaybackSnapshot GetSnapshot() const;
    PatternViewData GetPatternSnapshot(int& inOutPattern) const;
    GeneralViewData GetGeneralSnapshot() const;
    SampleViewData GetSampleSnapshot(int sampleIdx, int maxWaveBins, float zoom) const;
    InstrumentViewData GetInstrumentSnapshot(int instIdx) const;
    TreeViewData GetTreeSnapshot() const;
    double EstimateDurationSeconds() const;

    // Pattern editing, selection clipboard, and batched Undo/Redo
    void EditCell(int pattern, int row, int chn, const PatternCellData& val);
    void EditCellsBatch(const std::vector<PatternCellDelta>& deltas);
    PatternClipboard CopyBlock(int pattern, int r0, int c0, int r1, int c1) const;
    PatternClipboard CutBlock(int pattern, int r0, int c0, int r1, int c1);
    void PasteBlock(int pattern, int startRow, int startChn, const PatternClipboard& clip);
    void ClearBlock(int pattern, int r0, int c0, int r1, int c1);
    void TransposeBlock(int pattern, int r0, int c0, int r1, int c1, int semitones);
    void InterpolateBlock(int pattern, int r0, int c0, int r1, int c1, bool doVol, bool doEffect);
    void AmplifyBlock(int pattern, int r0, int c0, int r1, int c1, float scale);
    void InsertRowInChannel(int pattern, int row, int chn);
    void DeleteRowInChannel(int pattern, int row, int chn);
    int AddNewPattern(int rows = 64);
    int ClonePattern(int srcPattern);
    void ResizePattern(int pattern, int newRows);
    void RenamePattern(int pattern, const std::string& name);
    bool IsValidPattern(int pattern) const;
    bool CanUndo() const;
    bool CanRedo() const;
    void Undo();
    void Redo();

    // Order list editing
    int AppendOrder(int pattern);
    bool InsertOrder(int pos, int pattern);
    bool DeleteOrder(int pos);
    bool MoveOrder(int pos, int delta);

    // Channel & General mutators
    void ToggleChannelMute(int chn);
    void SoloChannel(int chn);
    void UnmuteAllChannels();
    void SetChannelMute(int chn, bool muted);
    void SetChannelSurround(int chn, bool surround);
    void SetChannelName(int chn, const std::string& name);
    void SetChannelVolume(int chn, int vol);
    void SetChannelPanning(int chn, int pan);
    void SetChannelMixPlugin(int chn, int plugSlot);
    void SetDefaultTempo(double bpm);
    void SetDefaultSpeed(int speed);
    void SetGlobalVolume(int vol);
    void SetSamplePreAmp(int val);
    void SetVstiVolume(int val);
    void SetRowsPerBeatMeasure(int rpb, int rpm);

    // Sample & Instrument mutators
    enum class SampleOp { Normalize, AmplifyUp, AmplifyDown, Reverse, Invert, Silence, DcOffset, Trim };
    bool ApplySampleOp(int sampleIdx, SampleOp op);
    void SetSampleName(int sampleIdx, const std::string& name);
    void SetSampleDefVol(int sampleIdx, int vol64);
    void SetSampleGlobalVol(int sampleIdx, int vol64);
    void SetSamplePanning(int sampleIdx, int pan256);
    void SetSampleSetPan(int sampleIdx, bool enabled);
    void SetSampleC5Speed(int sampleIdx, uint32_t hz);
    void SetSampleLoopMode(int sampleIdx, int mode);
    void SetSampleLoopPoints(int sampleIdx, uint32_t loopStart, uint32_t loopEnd);
    bool LoadSampleFromFile(int sampleIdx, const std::string& path, std::string& outError);
    bool SaveSampleToWav(int sampleIdx, const std::string& path, std::string& outError) const;
    int AddNewSample();

    bool CreateFirstInstrument();
    int AddNewInstrument();
    void SetInstrumentName(int instIdx, const std::string& name);
    void SetInstrumentMixPlugin(int instIdx, int plugSlot);
    void SetInstrumentMidiChannel(int instIdx, int midiChn);
    void SetInstrumentGlobalVol(int instIdx, int vol);
    void SetInstrumentFadeOut(int instIdx, int fadeOut);
    void SetInstrumentNNA(int instIdx, int nna);
    void SetInstrumentCutoff(int instIdx, int cutoff, bool enabled);
    void SetInstrumentResonance(int instIdx, int reso, bool enabled);
    void SetInstrumentEnvFlag(int instIdx, int envTab, int flagKind, bool value);
    void SetInstrumentEnvNode(int instIdx, int envTab, int nodeIdx, uint16_t tick, uint8_t value);
    int AddInstrumentEnvNode(int instIdx, int envTab, uint16_t tick, uint8_t value);
    bool DeleteInstrumentEnvNode(int instIdx, int envTab, int nodeIdx);
    void SetInstrumentNoteSample(int instIdx, int noteIndex, uint16_t sampleIdx);
    void SetInstrumentAllNoteSample(int instIdx, uint16_t sampleIdx);

    // Plugin hosting, routing, parameter control & inspection (FX01..FX50)
    static constexpr int kMaxPluginSlots = 50;
    std::vector<ModulePluginSlot> InspectPluginSlots() const;
    PluginSlotDetail GetPluginSlotDetail(int slotIdx) const; // 1-based slotIdx (1..50)
    int FindFreePluginSlot() const;                          // returns 1..50 or 0 if full
    bool LoadNativePluginIntoSlot(int slotIdx, const PluginInfo& info, std::string& outError);
    bool LoadBuiltInPluginIntoSlot(int slotIdx, const BuiltInDspInfo& dsp, std::string& outError);
    int AssignPluginToNewInstrument(int slotIdx); // Creates pure plugin instrument (MIDI Ch 1), returns 1..N or -1
    void ClearPluginSlot(int slotIdx);

    bool SetPluginParameter(int slotIdx, uint32_t paramIdx, float normalizedVal);
    bool ResetPluginParameter(int slotIdx, uint32_t paramIdx);
    void SetPluginBypass(int slotIdx, bool bypassed);
    void SetPluginDryRatio(int slotIdx, float dryRatio);
    void SetPluginGain(int slotIdx, int gain);
    void SetPluginMixMode(int slotIdx, int mixMode);
    void SetPluginMasterEffect(int slotIdx, bool master);
    void SetPluginOutputPlugin(int slotIdx, int targetSlot); // 0 = Master, 1..50 = FX slot
    void SetPluginName(int slotIdx, const std::string& name);

    bool OpenPluginNativeGui(int slotIdx);
    void ClosePluginNativeGui(int slotIdx);
    bool HasOpenPluginNativeGui() const;
    void IdlePlugins(); // Call from main thread each frame to pump native plugin GUIs

    void PreviewPluginNote(int slotIdx, int midiNote, int velocity = 110, bool noteOn = true);
    void StopPluginNotes(int slotIdx);

    bool HasUnsupportedWindowsPlugins() const;
    std::vector<std::string> WindowsPluginWarnings() const;

    // Streaming Offline Export (WAV / FLAC / OGG Vorbis / Opus) — zero full-song RAM buffering!
    bool ExportAudio(const std::string& outPath, const ExportOptions& opts, std::string& outError,
                     std::atomic<float>* progressOut = nullptr,
                     std::atomic<bool>* cancelFlag = nullptr) const;

    // Background async export for non-blocking UI
    bool StartAsyncExport(const std::string& outPath, const ExportOptions& opts);
    void CancelAsyncExport();
    bool IsExporting() const { return m_exporting.load(); }
    float ExportProgress() const { return m_exportProgress.load(); }
    std::string ExportStatusMessage() const;
    bool ExportLastSucceeded() const { return m_exportSucceeded.load(); }
    void ClearExportStatus();

    // Formatting & parsing helpers for tracker cells (exact OpenMPT conventions)
    static void FormatNote(uint8_t note, char out[4]);
    static void FormatInstr(uint8_t instr, char out[3]);
    static void FormatVol(uint8_t volCmd, uint8_t vol, char out[4]);
    static void FormatEffect(uint8_t cmd, uint8_t param, bool isXMMod, char outCmd[2], char outParam[3]);
    static uint8_t ParseVolCmdChar(char ch);
    static uint8_t ParseEffectChar(char ch, bool isXMMod);
    static uint8_t ResolveXmModEffectF(uint8_t cmd, uint8_t param);
    static std::string DescribeVolCmd(uint8_t volCmd, uint8_t vol);
    static std::string DescribeEffect(uint8_t cmd, uint8_t param, bool isXMMod);

private:
    static constexpr int kMaxTelemetryChannels = 256;

    struct TelemetryPod {
        bool playing = false;
        bool paused = false;
        int currentOrder = 0;
        int currentPattern = 0;
        int currentRow = 0;
        int numOrders = 0;
        int numPatterns = 0;
        int numChannels = 0;
        double currentBpm = 125.0;
        int currentSpeed = 6;
        int rowsPerBeat = 4;
        int rowsPerMeasure = 16;
        double elapsedSeconds = 0.0;
        double totalSeconds = 0.0;
        int activeVoices = 0;
        int globalVolume = 256;
        float channelVu[kMaxTelemetryChannels] = {};
    };

    struct MetadataCache {
        uint64_t revision = 0;
        bool loaded = false;
        std::string filePath;
        std::string displayFileName;
        std::string internalTitle;
        std::string artist;
        std::string formatLabel = "mptm";
        std::string songMessage;
        int firstValidPattern = 0;
        bool canUndo = false;
        bool canRedo = false;
        std::vector<uint8_t> validPatternMask;
        std::vector<std::string> winPluginWarnings;
        std::vector<ModulePluginSlot> pluginSlots;
    };

    struct TreeCache {
        uint64_t revision = 0;
        TreeViewData data;
    };

    struct GeneralCache {
        uint64_t revision = 0;
        GeneralViewData data;
    };

    struct PatternCache {
        uint64_t revision = 0;
        int requestedPattern = -1;
        int resolvedPattern = -1;
        PatternViewData data;
    };

    struct SampleCache {
        uint64_t revision = 0;
        int requestedIdx = -1;
        int maxWaveBins = -1;
        float zoom = -1.0f;
        SampleViewData data;
    };

    struct InstrumentCache {
        uint64_t revision = 0;
        int requestedIdx = -1;
        InstrumentViewData data;
    };

    struct RenderDithersHolder;

    void ConfigureMixerLocked(int sampleRate);
    void NotifyPluginsSongPlayingLocked(bool playing);
    void RefreshPluginWarningsLocked();
    void SyncPluginFlagsLocked();
    void PublishTelemetryLocked();
    void BumpRevisionLocked();
    MetadataCache BuildMetadataLocked() const;
    void RefreshMetadataCacheIfNeeded() const;
    std::unique_ptr<OpenMPT::CSoundFile> CloneForExport(double& outEstDuration, std::string& outError) const;

    mutable std::recursive_mutex m_mutex;
    std::unique_ptr<OpenMPT::CSoundFile> m_snd;
    std::unique_ptr<RenderDithersHolder> m_renderDithers;

    std::string m_filePath;
    bool m_loaded = false;
    std::atomic<bool> m_loadedAtomic{false};
    std::atomic<bool> m_modified{false};
    std::atomic<bool> m_readOnlySource{false};
    std::atomic<uint64_t> m_docRevision{1};

    // Lock-free seqlock telemetry (RenderAudio writes, GetSnapshot reads with ZERO m_mutex!)
    mutable std::atomic<uint64_t> m_telemetrySeq{0};
    TelemetryPod m_telemetry{};
    std::atomic<uint64_t> m_audioDropoutCount{0};

    // Plugin fast-path flags & main-thread native plugin list (NEVER locks m_mutex in IdlePlugins/HasOpenPluginNativeGui!)
    std::atomic<bool> m_hasLoadedPlugins{false};
    std::atomic<bool> m_hasNativePlugins{false};
    std::atomic<bool> m_hasOpenNativeGui{false};
    mutable std::mutex m_nativeListMutex;
    std::vector<class INativeMixPlugin*> m_nativePluginsMainThread;

    // Revision-cached UI snapshots (NEVER acquired by RenderAudio!)
    mutable std::mutex m_uiCacheMutex;
    mutable MetadataCache m_metaCache;
    mutable TreeCache m_treeCache;
    mutable GeneralCache m_generalCache;
    mutable PatternCache m_patternCache;
    mutable SampleCache m_sampleCache;
    mutable InstrumentCache m_instrumentCache;

    std::atomic<bool> m_playing{false};
    std::atomic<bool> m_paused{false};
    bool m_loopSong = true;
    bool m_loopPattern = false;
    int m_sampleRate = 48000;
    int m_interpFilter = 8;
    int m_stereoSep = 100;
    double m_cachedDuration = 0.0;

    struct PreviewVoice {
        bool active = false;
        int sampleIdx = 0;
        double phase = 0.0;
        double phaseInc = 0.0;
        float gain = 0.5f;
        int remainingFrames = 0;
    };
    PreviewVoice m_preview;
    int m_previewPluginSlot = 0; // 1-based slot for live synth audition when transport is stopped
    int m_previewPluginFrames = 0;
    uint8_t m_previewPluginNote = 0;
    int m_previewPluginNoteOffFrames = 0;

    std::vector<PatternEditBatch> m_undoStack;
    std::vector<PatternEditBatch> m_redoStack;
    std::vector<std::string> m_winPluginWarnings;

    // Background export state
    std::atomic<bool> m_exporting{false};
    std::atomic<bool> m_exportCancel{false};
    std::atomic<float> m_exportProgress{0.0f};
    std::atomic<bool> m_exportSucceeded{false};
    mutable std::mutex m_exportMsgMutex;
    std::string m_exportStatusMsg;
    std::thread m_exportThread;
};

} // namespace kobaltrak
