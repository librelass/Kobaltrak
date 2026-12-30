#include "module_doc.h"
#include "app_paths.h"
#include "plugin_instances.h"

#include "common/stdafx.h"
#include "common/FileReader.h"
#include "common/mptFileIO.h"
#include "mpt/io_file/inputfile.hpp"
#include "soundlib/AudioReadTarget.h"
#include "soundlib/ModSample.h"
#include "soundlib/Sndfile.h"
#include "soundlib/mod_specifications.h"
#include "soundlib/modsmp_ctrl.h"
#include "soundlib/plugins/PlugInterface.h"
#include "soundlib/plugins/PluginManager.h"

#include <FLAC/stream_encoder.h>
#include <ogg/ogg.h>
#include <opusenc.h>
#include <vorbis/vorbisenc.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <type_traits>
#include <vector>

namespace fs = std::filesystem;

namespace OpenMPT {
void AssertHandler(const mpt::source_location &loc, const char *expr, const char *msg) {
    (void)loc; (void)expr; (void)msg;
}
}

namespace kobaltrak {

namespace {

struct EditableSoundFile : OpenMPT::CSoundFile {
    using OpenMPT::CSoundFile::InitializeGlobals;
};

// In-memory std::streambuf with POSIX-like sparse seekp-past-EOF semantics
// (required by OpenMPT::CSoundFile::SaveS3M which seeks past header holes before back-patching).
class MemoryOutBuf final : public std::streambuf {
public:
    const std::vector<char>& Data() const { return m_buf; }

protected:
    int_type overflow(int_type ch) override {
        if (ch == traits_type::eof()) return traits_type::not_eof(ch);
        char c = static_cast<char>(ch);
        return (xsputn(&c, 1) == 1) ? ch : traits_type::eof();
    }

    std::streamsize xsputn(const char* s, std::streamsize n) override {
        if (n <= 0) return 0;
        const size_t need = m_pos + static_cast<size_t>(n);
        if (need > m_buf.size()) m_buf.resize(need, '\0');
        std::memcpy(m_buf.data() + m_pos, s, static_cast<size_t>(n));
        m_pos = need;
        return n;
    }

    pos_type seekoff(off_type off, std::ios_base::seekdir way, std::ios_base::openmode) override {
        int64_t base = 0;
        if (way == std::ios_base::cur) base = static_cast<int64_t>(m_pos);
        else if (way == std::ios_base::end) base = static_cast<int64_t>(m_buf.size());
        int64_t next = base + static_cast<int64_t>(off);
        if (next < 0) return pos_type(off_type(-1));
        m_pos = static_cast<size_t>(next);
        return pos_type(static_cast<off_type>(m_pos));
    }

    pos_type seekpos(pos_type sp, std::ios_base::openmode which) override {
        return seekoff(off_type(sp), std::ios_base::beg, which);
    }

private:
    std::vector<char> m_buf;
    size_t m_pos = 0;
};

int MapInterpFilterToSrcMode(int f) {
    if (f <= 1) return OpenMPT::SRCMODE_NEAREST;
    if (f <= 2) return OpenMPT::SRCMODE_LINEAR;
    if (f <= 4) return OpenMPT::SRCMODE_CUBIC;
    return OpenMPT::SRCMODE_SINC8;
}

std::string CleanCString(const char* s, size_t maxLen) {
    if (!s) return {};
    size_t n = 0;
    while (n < maxLen && s[n] != '\0') ++n;
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\n')) --n;
    return std::string(s, n);
}

void WriteLE16(std::ofstream& f, uint16_t v) {
    char b[2] = { char(v & 0xFF), char((v >> 8) & 0xFF) };
    f.write(b, 2);
}

void WriteLE32(std::ofstream& f, uint32_t v) {
    char b[4] = { char(v & 0xFF), char((v >> 8) & 0xFF), char((v >> 16) & 0xFF), char((v >> 24) & 0xFF) };
    f.write(b, 4);
}

EnvData ExtractEnv(const OpenMPT::InstrumentEnvelope& e) {
    EnvData out;
    out.enabled = e.dwFlags[OpenMPT::ENV_ENABLED];
    out.loop = e.dwFlags[OpenMPT::ENV_LOOP];
    out.sustain = e.dwFlags[OpenMPT::ENV_SUSTAIN];
    out.carry = e.dwFlags[OpenMPT::ENV_CARRY];
    out.nodes.reserve(e.size());
    for (const auto& pt : e) {
        out.nodes.push_back({static_cast<uint16_t>(pt.tick), static_cast<uint8_t>(pt.value)});
    }
    return out;
}

void ConfigureRenderSoundFile(OpenMPT::CSoundFile& snd, int sr, int interpFilter, int loopCount) {
    OpenMPT::MixerSettings ms = snd.m_MixerSettings;
    ms.gdwMixingFreq = static_cast<uint32_t>(sr);
    ms.gnChannels = 2;
    ms.m_nMaxMixChannels = 256;
    ms.m_nPreAmp = 128;
    ms.SetVolumeRampUpMicroseconds(363);
    ms.SetVolumeRampDownMicroseconds(952);
    snd.SetMixerSettings(ms);

    OpenMPT::CResamplerSettings rs = snd.m_Resampler.m_Settings;
    rs.SrcMode = static_cast<OpenMPT::ResamplingMode>(MapInterpFilterToSrcMode(interpFilter));
    rs.gdWFIRCutoff = 0.97;
    snd.SetResamplerSettings(rs);

    snd.SetRepeatCount(std::max(0, loopCount));
    snd.ResetPlayPos();
    for (int i = 0; i < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++i) {
        if (auto* p = snd.m_MixPlugins[i].pMixPlugin) {
            if (!p->IsResumed()) p->Resume();
        }
    }
}

} // namespace

struct ModuleDoc::RenderDithersHolder {
    OpenMPT::DithersOpenMPT dithers;
    RenderDithersHolder()
        : dithers(OpenMPT::mpt::global_prng(), OpenMPT::DithersOpenMPT::DefaultDither, 2) {}
};

namespace {

std::string FormatLabelFromSnd(const OpenMPT::CSoundFile* snd) {
    if (!snd) return "mptm";
    switch (snd->GetType()) {
        case OpenMPT::MOD_TYPE_MPT: return "mptm";
        case OpenMPT::MOD_TYPE_IT:  return "it";
        case OpenMPT::MOD_TYPE_XM:  return "xm";
        case OpenMPT::MOD_TYPE_S3M: return "s3m";
        case OpenMPT::MOD_TYPE_MOD: return "mod";
        default: return snd->GetModSpecifications().fileExtension;
    }
}

std::vector<ModulePluginSlot> InspectPluginSlotsFromSnd(const OpenMPT::CSoundFile* snd) {
    std::vector<ModulePluginSlot> out;
    if (!snd) return out;
    for (int i = 0; i < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++i) {
        const auto& plug = snd->m_MixPlugins[i];
        if (!plug.IsValidPlugin()) continue;
        ModulePluginSlot s;
        s.slotIndex = i + 1;
        s.name = CleanCString(plug.Info.szName.buf, sizeof(plug.Info.szName.buf));
        s.libraryName = CleanCString(plug.Info.szLibraryName.buf, sizeof(plug.Info.szLibraryName.buf));
        s.bypassed = plug.IsBypassed();
        if (plug.pMixPlugin != nullptr) {
            s.isInstrument = plug.pMixPlugin->IsInstrument();
            if (auto* nat = AsNativeMixPlugin(plug.pMixPlugin)) {
                s.isNativeActive = true;
                s.format = nat->NativeFormat();
                s.statusNote = std::string("Active (Native Linux ") + PluginHost::FormatName(s.format) + ")";
            } else {
                s.isBuiltInActive = true;
                s.format = PluginInfo::BuiltInDsp;
                s.statusNote = "Active (OpenMPT built-in DSP)";
            }
        } else {
            s.isWindowsOnly = true;
            s.format = PluginInfo::WindowsUnsupported;
            s.statusNote = "Skipped cleanly (Windows-only VST/DMO)";
        }
        out.push_back(std::move(s));
    }
    return out;
}

} // namespace

ModuleDoc::ModuleDoc()
    : m_snd(std::make_unique<OpenMPT::CSoundFile>())
    , m_renderDithers(std::make_unique<RenderDithersHolder>()) {
    NewModule("mptm");
}

ModuleDoc::~ModuleDoc() {
    CancelAsyncExport();
    if (m_exportThread.joinable()) m_exportThread.join();
    Stop();
    {
        std::lock_guard<std::mutex> nlk(m_nativeListMutex);
        m_nativePluginsMainThread.clear();
    }
    m_hasLoadedPlugins.store(false, std::memory_order_release);
    m_hasNativePlugins.store(false, std::memory_order_release);
    m_hasOpenNativeGui.store(false, std::memory_order_release);
}

void ModuleDoc::BumpRevisionLocked() {
    m_docRevision.fetch_add(1, std::memory_order_release);
}

void ModuleDoc::SyncPluginFlagsLocked() {
    bool anyLoaded = false;
    bool anyNative = false;
    bool anyOpenGui = false;
    std::vector<INativeMixPlugin*> natives;
    if (m_snd) {
        for (int i = 0; i < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++i) {
            if (auto* p = m_snd->m_MixPlugins[i].pMixPlugin) {
                anyLoaded = true;
                if (auto* nat = AsNativeMixPlugin(p)) {
                    anyNative = true;
                    natives.push_back(nat);
                    if (nat->IsNativeGuiOpen()) anyOpenGui = true;
                }
            }
        }
    }
    {
        std::lock_guard<std::mutex> nlk(m_nativeListMutex);
        m_nativePluginsMainThread = std::move(natives);
    }
    m_hasLoadedPlugins.store(anyLoaded, std::memory_order_release);
    m_hasNativePlugins.store(anyNative, std::memory_order_release);
    m_hasOpenNativeGui.store(anyOpenGui, std::memory_order_release);
}

void ModuleDoc::PublishTelemetryLocked() {
    static_assert(std::is_trivially_copyable_v<TelemetryPod>, "TelemetryPod must be trivially copyable for seqlock");
    static_assert(kMaxTelemetryChannels >= OpenMPT::MAX_CHANNELS, "Telemetry channel buffer too small");
    // Zero-allocation seqlock publish (called under m_mutex: single writer serialized)
    const uint64_t s = m_telemetrySeq.load(std::memory_order_relaxed);
    m_telemetrySeq.store(s + 1, std::memory_order_relaxed); // odd = writer active
    std::atomic_thread_fence(std::memory_order_release);

    m_telemetry.playing = m_playing.load(std::memory_order_relaxed);
    m_telemetry.paused = m_paused.load(std::memory_order_relaxed);
    if (m_snd) {
        m_telemetry.currentOrder = static_cast<int>(m_snd->GetCurrentOrder());
        m_telemetry.currentPattern = static_cast<int>(m_snd->GetCurrentPattern());
        m_telemetry.currentRow = static_cast<int>(m_snd->m_PlayState.m_nRow);
        m_telemetry.numOrders = static_cast<int>(m_snd->Order().GetLengthTailTrimmed());
        m_telemetry.numPatterns = static_cast<int>(m_snd->Patterns.Size());
        const int nChn = std::clamp(static_cast<int>(m_snd->GetNumChannels()), 0, kMaxTelemetryChannels);
        m_telemetry.numChannels = nChn;
        m_telemetry.currentBpm = m_snd->GetCurrentBPM();
        m_telemetry.currentSpeed = static_cast<int>(m_snd->GetMusicSpeed());
        m_telemetry.rowsPerBeat = std::max(1, static_cast<int>(m_snd->m_nDefaultRowsPerBeat));
        m_telemetry.rowsPerMeasure = std::max(1, static_cast<int>(m_snd->m_nDefaultRowsPerMeasure));
        m_telemetry.elapsedSeconds = (m_sampleRate > 0) ? (double(m_snd->GetTotalSampleCount()) / double(m_sampleRate)) : 0.0;
        m_telemetry.totalSeconds = m_cachedDuration;
        m_telemetry.globalVolume = static_cast<int>(m_snd->m_PlayState.m_nGlobalVolume);

        int voices = 0;
        for (int c = 0; c < nChn && c < static_cast<int>(OpenMPT::MAX_CHANNELS); ++c) {
            const auto& ch = m_snd->m_PlayState.Chn[c];
            if (ch.nLength > 0 && ch.nRealVolume > 0) ++voices;
            float vu = static_cast<float>(ch.nLeftVU + ch.nRightVU) / 510.0f;
            m_telemetry.channelVu[c] = std::clamp(vu, 0.0f, 1.0f);
        }
        m_telemetry.activeVoices = voices;
    } else {
        m_telemetry.numChannels = 0;
        m_telemetry.activeVoices = 0;
    }

    std::atomic_thread_fence(std::memory_order_release);
    m_telemetrySeq.store(s + 2, std::memory_order_release); // even = stable
}

ModuleDoc::MetadataCache ModuleDoc::BuildMetadataLocked() const {
    MetadataCache mc;
    mc.revision = m_docRevision.load(std::memory_order_acquire);
    mc.loaded = m_loaded && m_snd != nullptr;
    mc.filePath = m_filePath;
    mc.formatLabel = FormatLabelFromSnd(m_snd.get());
    mc.displayFileName = m_filePath.empty() ? ("Untitled." + mc.formatLabel) : fs::path(m_filePath).filename().string();
    mc.canUndo = !m_undoStack.empty();
    mc.canRedo = !m_redoStack.empty();
    mc.winPluginWarnings = m_winPluginWarnings;
    if (m_snd) {
        mc.internalTitle = m_snd->GetTitle();
        mc.artist = OpenMPT::mpt::ToCharset(OpenMPT::mpt::Charset::UTF8, m_snd->m_songArtist);
        mc.songMessage = m_snd->m_songMessage.GetFormatted(OpenMPT::SongMessage::leLF);

        int firstValid = 0;
        if (m_snd->Order().GetLength() > 0 && m_snd->Patterns.IsValidPat(m_snd->Order()[0])) {
            firstValid = static_cast<int>(m_snd->Order()[0]);
        } else {
            for (OpenMPT::PATTERNINDEX p = 0; p < m_snd->Patterns.Size(); ++p) {
                if (m_snd->Patterns.IsValidPat(p)) {
                    firstValid = static_cast<int>(p);
                    break;
                }
            }
        }
        mc.firstValidPattern = firstValid;

        const size_t nPats = static_cast<size_t>(m_snd->Patterns.Size());
        mc.validPatternMask.resize(nPats, 0);
        for (size_t p = 0; p < nPats; ++p) {
            mc.validPatternMask[p] = m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(p)) ? 1 : 0;
        }
        mc.pluginSlots = InspectPluginSlotsFromSnd(m_snd.get());
    }
    return mc;
}

void ModuleDoc::RefreshMetadataCacheIfNeeded() const {
    const uint64_t rev = m_docRevision.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (m_metaCache.revision == rev) return;
    }
    MetadataCache fresh;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        fresh = BuildMetadataLocked();
    }
    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (fresh.revision >= m_metaCache.revision) {
            m_metaCache = std::move(fresh);
        }
    }
}

void ModuleDoc::ConfigureMixerLocked(int sampleRate) {
    if (!m_snd) return;
    m_sampleRate = std::clamp(sampleRate, 8000, 192000);

    OpenMPT::MixerSettings ms = m_snd->m_MixerSettings;
    ms.gdwMixingFreq = static_cast<uint32_t>(m_sampleRate);
    ms.gnChannels = 2;
    ms.m_nMaxMixChannels = 256; // OpenMPT.exe function 0x14034f280 (0x100)
    ms.m_nPreAmp = 128;         // OpenMPT.exe function 0x14034f280 (0x80)
    ms.m_nStereoSeparation = std::clamp(m_stereoSep, 0, 200) * 128 / 100;
    ms.SetVolumeRampUpMicroseconds(363);   // OpenMPT.exe function 0x14034f280 (0x16b)
    ms.SetVolumeRampDownMicroseconds(952); // OpenMPT.exe function 0x14034f280 (0x3b8)
    m_snd->SetMixerSettings(ms);

    OpenMPT::CResamplerSettings rs = m_snd->m_Resampler.m_Settings;
    rs.SrcMode = static_cast<OpenMPT::ResamplingMode>(MapInterpFilterToSrcMode(m_interpFilter));
    rs.gdWFIRCutoff = 0.97; // OpenMPT.exe function 0x1403ab180 (0x1407d50c0)
    m_snd->SetResamplerSettings(rs);

    m_snd->SetRepeatCount(m_loopSong ? -1 : 0);
    for (int i = 0; i < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++i) {
        if (auto* p = m_snd->m_MixPlugins[i].pMixPlugin) {
            if (!p->IsResumed()) p->Resume();
        }
    }
}

bool ModuleDoc::NewModule(const std::string& typeExt) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    m_playing.store(false);
    m_paused.store(false);
    m_preview.active = false;
    m_previewPluginSlot = 0;
    m_previewPluginFrames = 0;
    m_previewPluginNote = 0;
    m_previewPluginNoteOffFrames = 0;
    m_undoStack.clear();
    m_redoStack.clear();
    m_winPluginWarnings.clear();

    m_snd = std::make_unique<EditableSoundFile>();
    m_snd->Create(OpenMPT::FileReader(), OpenMPT::CSoundFile::loadCompleteModule);

    OpenMPT::MODTYPE mt = OpenMPT::MOD_TYPE_MPT;
    OpenMPT::CHANNELINDEX chns = 8;
    if (typeExt == "it") { mt = OpenMPT::MOD_TYPE_IT; chns = 8; }
    else if (typeExt == "xm") { mt = OpenMPT::MOD_TYPE_XM; chns = 8; }
    else if (typeExt == "s3m") { mt = OpenMPT::MOD_TYPE_S3M; chns = 8; }
    else if (typeExt == "mod") { mt = OpenMPT::MOD_TYPE_MOD; chns = 4; }
    else if (typeExt == "mod_pc") { mt = OpenMPT::MOD_TYPE_MOD; chns = 8; }
    else { mt = OpenMPT::MOD_TYPE_MPT; chns = 8; }

    static_cast<EditableSoundFile*>(m_snd.get())->InitializeGlobals(mt, chns);
    m_snd->Order().SetDefaultTempoInt(125);
    m_snd->Order().SetDefaultSpeed(6);
    m_snd->m_nDefaultRowsPerBeat = 4;
    m_snd->m_nDefaultRowsPerMeasure = 16;
    m_snd->m_nDefaultGlobalVolume = OpenMPT::MAX_GLOBAL_VOLUME;
    m_snd->m_nSamplePreAmp = 48;
    m_snd->m_nVSTiVolume = 48;
    m_snd->m_songName = "Untitled";
    m_snd->m_songArtist.clear();
    m_snd->m_songMessage.clear();

    for (OpenMPT::CHANNELINDEX c = 0; c < chns; ++c) {
        m_snd->ChnSettings[c] = OpenMPT::ModChannelSettings();
        m_snd->ChnSettings[c].nVolume = 64;
        m_snd->ChnSettings[c].nPan = (mt == OpenMPT::MOD_TYPE_MOD) ? ((c % 4 == 0 || c % 4 == 3) ? 64 : 192) : 128;
    }

    m_snd->Patterns.ResizeArray(1);
    m_snd->Patterns.Insert(0, 64);
    m_snd->Order().resize(1);
    m_snd->Order()[0] = 0;

    // Create 1 default sine sample so user can immediately enter & hear notes
    m_snd->m_nSamples = 1;
    auto& smp = m_snd->GetSample(1);
    smp.Initialize(mt);
    smp.nLength = 256;
    smp.nC5Speed = 8363 * 4;
    smp.nVolume = 256;
    smp.nGlobalVol = 64;
    smp.nLoopStart = 0;
    smp.nLoopEnd = 256;
    smp.uFlags.set(OpenMPT::CHN_16BIT | OpenMPT::CHN_LOOP);
    smp.AllocateSample();
    if (smp.sample16()) {
        for (OpenMPT::SmpLength i = 0; i < 256; ++i) {
            double ph = 2.0 * 3.14159265358979323846 * double(i) / 256.0;
            double val = 0.70 * std::sin(ph) + 0.22 * std::sin(2.0 * ph) + 0.08 * std::sin(3.0 * ph);
            smp.sample16()[i] = static_cast<int16_t>(val * 24000.0);
        }
        smp.PrecomputeLoops(*m_snd, false);
    }
    m_snd->m_szNames[1] = "Init Sine Lead";

    m_snd->ResetPlayPos();
    ConfigureMixerLocked(m_sampleRate);

    auto lens = m_snd->GetLength(OpenMPT::eNoAdjust);
    m_cachedDuration = lens.empty() ? 0.0 : lens.back().duration;

    m_filePath.clear();
    m_loaded = true;
    m_loadedAtomic.store(true, std::memory_order_release);
    m_modified.store(false, std::memory_order_release);
    m_readOnlySource.store(false, std::memory_order_release);
    SyncPluginFlagsLocked();
    PublishTelemetryLocked();
    BumpRevisionLocked();
    return true;
}

bool ModuleDoc::LoadFromFile(const std::string& path, std::string& outError) {
    outError.clear();

    // Load outside the audio mutex so live playback never stutters during disk I/O
    OpenMPT::mpt::PathString mptPath = OpenMPT::mpt::PathString::FromUTF8(path);
    mpt::IO::InputFile inputFile(mptPath, true);
    if (!inputFile.IsValid()) {
        outError = "Could not open file: " + path;
        return false;
    }

    auto fresh = std::make_unique<OpenMPT::CSoundFile>();
    OpenMPT::FileReader reader = OpenMPT::GetFileReader(inputFile);
    if (!fresh->Create(reader, OpenMPT::CSoundFile::loadCompleteModule)) {
        outError = "Unsupported or corrupted tracker module: " + path;
        return false;
    }

    auto lens = fresh->GetLength(OpenMPT::eNoAdjust);
    double dur = lens.empty() ? 0.0 : lens.back().duration;
    fresh->ResetPlayPos();

    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    m_playing.store(false);
    m_paused.store(false);
    m_preview.active = false;
    m_previewPluginSlot = 0;
    m_previewPluginFrames = 0;
    m_previewPluginNote = 0;
    m_previewPluginNoteOffFrames = 0;
    m_undoStack.clear();
    m_redoStack.clear();

    m_snd = std::move(fresh);
    ConfigureMixerLocked(m_sampleRate);
    m_cachedDuration = dur;
    RefreshPluginWarningsLocked();

    m_filePath = path;
    m_loaded = true;
    m_loadedAtomic.store(true, std::memory_order_release);
    m_modified.store(false, std::memory_order_release);
    m_readOnlySource.store(AppPaths::IsInsideAppDir(path) || (path.find("/ExampleSongs/") != std::string::npos), std::memory_order_release);
    SyncPluginFlagsLocked();
    PublishTelemetryLocked();
    BumpRevisionLocked();
    return true;
}

bool ModuleDoc::SaveToFile(const std::string& path, bool compatibilityExport, std::string& outError) {
    outError.clear();
    if (AppPaths::IsInsideAppDir(path)) {
        outError = "Cannot save inside read-only AppImage directory. Choose a writable path.";
        return false;
    }

    std::string ext = fs::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });

    // Serialize into an in-memory buffer under m_mutex so disk open/write/flush NEVER stalls audio!
    std::vector<char> serialized;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        if (!m_snd || !m_loaded) {
            outError = "No module loaded.";
            return false;
        }
        // Persist latest native/built-in plugin parameter state chunks before serializing module
        for (int i = 0; i < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++i) {
            if (m_snd->m_MixPlugins[i].pMixPlugin) {
                m_snd->m_MixPlugins[i].pMixPlugin->SaveAllParameters();
            }
        }
        MemoryOutBuf memBuf;
        std::ostream ss(&memBuf);
        bool ok = false;
        if (ext == ".xm") {
            ok = m_snd->SaveXM(ss, compatibilityExport);
        } else if (ext == ".s3m") {
            ok = m_snd->SaveS3M(ss);
        } else if (ext == ".mod") {
            ok = m_snd->SaveMod(ss);
        } else {
            ok = m_snd->SaveIT(ss, OpenMPT::mpt::PathString::FromUTF8(path), compatibilityExport);
        }
        if (!ok || !ss.good()) {
            outError = "Failed to serialize module to: " + path;
            return false;
        }
        serialized = memBuf.Data();
    }

    // Perform ALL disk I/O completely outside m_mutex
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            outError = "Failed to open destination file for writing: " + path;
            return false;
        }
        out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        out.flush();
        if (!out.good()) {
            outError = "Failed to write module to disk: " + path;
            return false;
        }
    }

    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        m_filePath = path;
        m_modified.store(false, std::memory_order_release);
        m_readOnlySource.store(false, std::memory_order_release);
        BumpRevisionLocked();
    }
    return true;
}

bool ModuleDoc::IsLoaded() const {
    return m_loadedAtomic.load(std::memory_order_acquire);
}

std::string ModuleDoc::FilePath() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.filePath;
}

std::string ModuleDoc::DisplayFileName() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.displayFileName;
}

std::string ModuleDoc::InternalTitle() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.internalTitle;
}

std::string ModuleDoc::Artist() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.artist;
}

std::string ModuleDoc::FormatLabel() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.formatLabel;
}

std::string ModuleDoc::SongMessage() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.songMessage;
}

int ModuleDoc::FirstValidPattern() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.firstValidPattern;
}

void ModuleDoc::SetInternalTitle(const std::string& title) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->m_songName = title;
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetArtist(const std::string& artist) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->m_songArtist = OpenMPT::mpt::ToUnicode(OpenMPT::mpt::Charset::UTF8, artist);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetSongMessage(const std::string& msg) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->m_songMessage.SetRaw(msg);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::NotifyPluginsSongPlayingLocked(bool playing) {
    if (!m_snd) return;
    for (int i = 0; i < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++i) {
        if (m_snd->m_MixPlugins[i].pMixPlugin) {
            m_snd->m_MixPlugins[i].pMixPlugin->NotifySongPlaying(playing);
        }
    }
}

void ModuleDoc::Play() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->m_PlayState.m_flags.reset(OpenMPT::SONG_PAUSED);
    m_paused.store(false);
    m_playing.store(true);
    NotifyPluginsSongPlayingLocked(true);
    PublishTelemetryLocked();
}

void ModuleDoc::PlayFromStart() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->ResetPlayPos();
    m_snd->SetCurrentOrder(0);
    m_snd->m_PlayState.m_flags.reset(OpenMPT::SONG_PAUSED | OpenMPT::SONG_PATTERNLOOP);
    m_loopPattern = false;
    m_paused.store(false);
    m_playing.store(true);
    NotifyPluginsSongPlayingLocked(true);
    PublishTelemetryLocked();
}

void ModuleDoc::PlayPattern(int pattern, int startRow, bool loop) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return;
    if (loop) {
        m_snd->LoopPattern(static_cast<OpenMPT::PATTERNINDEX>(pattern), static_cast<OpenMPT::ROWINDEX>(startRow));
    } else {
        m_snd->DontLoopPattern(static_cast<OpenMPT::PATTERNINDEX>(pattern), static_cast<OpenMPT::ROWINDEX>(startRow));
    }
    m_loopPattern = loop;
    m_snd->m_PlayState.m_flags.reset(OpenMPT::SONG_PAUSED);
    m_paused.store(false);
    m_playing.store(true);
    NotifyPluginsSongPlayingLocked(true);
    PublishTelemetryLocked();
}

void ModuleDoc::PauseToggle() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    if (!m_playing.load()) {
        Play();
        return;
    }
    bool nowPaused = !m_paused.load();
    m_paused.store(nowPaused);
    m_snd->m_PlayState.m_flags.set(OpenMPT::SONG_PAUSED, nowPaused);
    NotifyPluginsSongPlayingLocked(!nowPaused);
    PublishTelemetryLocked();
}

void ModuleDoc::Stop() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    m_playing.store(false);
    m_paused.store(false);
    m_preview.active = false;
    m_previewPluginSlot = 0;
    m_previewPluginFrames = 0;
    m_previewPluginNote = 0;
    m_previewPluginNoteOffFrames = 0;
    if (m_snd) {
        NotifyPluginsSongPlayingLocked(false);
        for (int i = 0; i < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++i) {
            if (m_snd->m_MixPlugins[i].pMixPlugin) {
                m_snd->m_MixPlugins[i].pMixPlugin->HardAllNotesOff();
            }
        }
        m_snd->ResetPlayPos();
    }
    PublishTelemetryLocked();
}

void ModuleDoc::SetLoopPattern(bool loop, int pattern) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    m_loopPattern = loop;
    if (!m_snd) return;
    if (loop && m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) {
        m_snd->LoopPattern(static_cast<OpenMPT::PATTERNINDEX>(pattern), m_snd->m_PlayState.m_nRow);
    } else {
        m_snd->m_PlayState.m_flags.reset(OpenMPT::SONG_PATTERNLOOP);
    }
}

void ModuleDoc::SetLoopSong(bool loop) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    m_loopSong = loop;
    if (m_snd) m_snd->SetRepeatCount(loop ? -1 : 0);
}

void ModuleDoc::SeekOrder(int order) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    if (order >= 0 && order < static_cast<int>(m_snd->Order().GetLength())) {
        m_snd->SetCurrentOrder(static_cast<OpenMPT::ORDERINDEX>(order));
        PublishTelemetryLocked();
    }
}

void ModuleDoc::SetMixerOptions(int sampleRate, int interpFilter, int stereoSep) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    m_interpFilter = interpFilter;
    m_stereoSep = stereoSep;
    ConfigureMixerLocked(sampleRate);
}

void ModuleDoc::PreviewNote(int note, int sampleOrInst, bool useInstrument) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || note < 1 || note > 120) return;

    int smpIdx = sampleOrInst;
    if (useInstrument && sampleOrInst >= 1 && sampleOrInst <= static_cast<int>(m_snd->GetNumInstruments())) {
        auto* ins = m_snd->Instruments[sampleOrInst];
        if (ins) {
            if (ins->nMixPlug >= 1 && ins->nMixPlug <= static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) {
                auto* plug = m_snd->m_MixPlugins[ins->nMixPlug - 1].pMixPlugin;
                if (plug && plug->CanRecieveMidiEvents()) {
                    int midiNote = std::clamp(note - 1, 0, 127);
                    PreviewPluginNote(ins->nMixPlug, midiNote, 110, true);
                    m_previewPluginNote = static_cast<uint8_t>(midiNote);
                    m_previewPluginNoteOffFrames = std::max(1, m_sampleRate / 3);
                    if (ins->Keyboard[std::clamp(note - 1, 0, 119)] == 0) {
                        return; // Pure plugin instrument, don't layer fallback sine
                    }
                }
            }
            smpIdx = ins->Keyboard[std::clamp(note - 1, 0, 119)];
        }
    }

    double midiNote = double(note - 1);
    double freq = 440.0 * std::pow(2.0, (midiNote - 69.0) / 12.0);

    m_preview.active = true;
    m_preview.sampleIdx = smpIdx;
    m_preview.phase = 0.0;
    if (smpIdx >= 1 && smpIdx <= static_cast<int>(m_snd->GetNumSamples()) && m_snd->GetSample(smpIdx).HasSampleData()) {
        const auto& s = m_snd->GetSample(smpIdx);
        // Exact ModSample::TransposeToFrequency formula (OpenMPT.exe function 0x1403513f0)
        double baseC5 = (s.nC5Speed > 0)
            ? double(s.nC5Speed)
            : std::round(8363.0 * std::pow(2.0, (double(s.RelativeTone) * 128.0 + double(s.nFineTune)) / 1536.0));
        double ratio = std::pow(2.0, (midiNote - 60.0) / 12.0);
        m_preview.phaseInc = (baseC5 * ratio) / double(std::max(8000, m_sampleRate));
        m_preview.remainingFrames = m_sampleRate;
    } else {
        m_preview.sampleIdx = 0;
        m_preview.phaseInc = (2.0 * 3.14159265358979323846 * freq) / double(std::max(8000, m_sampleRate));
        m_preview.remainingFrames = m_sampleRate / 2;
    }
    m_preview.gain = 0.35f;
}

void ModuleDoc::StopPreview() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    m_preview.active = false;
}

void ModuleDoc::RenderAudio(float* stereoInterleaved, int frames, int sampleRate) {
    std::memset(stereoInterleaved, 0, static_cast<size_t>(frames) * 2 * sizeof(float));
    std::unique_lock<std::recursive_mutex> lk(m_mutex, std::try_to_lock);
    if (!lk.owns_lock()) {
        m_audioDropoutCount.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (!m_snd) return;

    if (sampleRate != m_sampleRate && sampleRate >= 8000) {
        ConfigureMixerLocked(sampleRate);
    }

    if (m_playing.load() && !m_paused.load()) {
        mpt::audio_span_interleaved<float> span(stereoInterleaved, 2, static_cast<size_t>(frames));
        OpenMPT::AudioTargetBuffer<mpt::audio_span_interleaved<float>> target(span, m_renderDithers->dithers);
        auto rendered = m_snd->Read(static_cast<OpenMPT::samplecount_t>(frames), target);
        if (rendered == 0 && !m_loopSong) {
            m_playing.store(false);
            NotifyPluginsSongPlayingLocked(false);
        }
    }

    // Mix live keyboard note audition
    if (m_preview.active && m_preview.remainingFrames > 0) {
        const OpenMPT::ModSample* smp = nullptr;
        if (m_preview.sampleIdx >= 1 && m_preview.sampleIdx <= static_cast<int>(m_snd->GetNumSamples())) {
            const auto& s = m_snd->GetSample(m_preview.sampleIdx);
            if (s.HasSampleData() && s.nLength > 0) smp = &s;
        }
        for (int i = 0; i < frames && m_preview.remainingFrames > 0; ++i, --m_preview.remainingFrames) {
            float env = (m_preview.remainingFrames < 1024) ? (float(m_preview.remainingFrames) / 1024.0f) : 1.0f;
            float sl = 0.0f, sr = 0.0f;
            if (smp) {
                size_t idx = static_cast<size_t>(m_preview.phase);
                if (idx >= smp->nLength) {
                    if (smp->uFlags[OpenMPT::CHN_LOOP] && smp->nLoopEnd > smp->nLoopStart) {
                        m_preview.phase = double(smp->nLoopStart) + std::fmod(m_preview.phase - double(smp->nLoopStart), double(smp->nLoopEnd - smp->nLoopStart));
                        idx = static_cast<size_t>(m_preview.phase);
                    } else {
                        m_preview.active = false;
                        break;
                    }
                }
                if (idx < smp->nLength) {
                    if (smp->uFlags[OpenMPT::CHN_16BIT] && smp->sample16()) {
                        if (smp->uFlags[OpenMPT::CHN_STEREO]) {
                            sl = smp->sample16()[idx * 2] / 32768.0f;
                            sr = smp->sample16()[idx * 2 + 1] / 32768.0f;
                        } else {
                            sl = sr = smp->sample16()[idx] / 32768.0f;
                        }
                    } else if (smp->sample8()) {
                        if (smp->uFlags[OpenMPT::CHN_STEREO]) {
                            sl = smp->sample8()[idx * 2] / 128.0f;
                            sr = smp->sample8()[idx * 2 + 1] / 128.0f;
                        } else {
                            sl = sr = smp->sample8()[idx] / 128.0f;
                        }
                    }
                }
            } else {
                sl = sr = std::sin(static_cast<float>(m_preview.phase));
            }
            m_preview.phase += m_preview.phaseInc;
            stereoInterleaved[i * 2] += sl * m_preview.gain * env;
            stereoInterleaved[i * 2 + 1] += sr * m_preview.gain * env;
        }
        if (m_preview.remainingFrames <= 0) m_preview.active = false;
    }

    // Live synth plugin audition when song transport is stopped/paused
    if ((!m_playing.load() || m_paused.load()) && m_previewPluginSlot >= 1 &&
        m_previewPluginSlot <= static_cast<int>(OpenMPT::MAX_MIXPLUGINS) && m_previewPluginFrames > 0) {
        auto* plug = m_snd->m_MixPlugins[m_previewPluginSlot - 1].pMixPlugin;
        if (plug && !m_snd->m_MixPlugins[m_previewPluginSlot - 1].IsBypassed()) {
            if (m_previewPluginNoteOffFrames > 0) {
                m_previewPluginNoteOffFrames -= frames;
                if (m_previewPluginNoteOffFrames <= 0 && m_previewPluginNote > 0) {
                    if (auto* nat = AsNativeMixPlugin(plug)) {
                        nat->SendRawMidi(0x80, m_previewPluginNote, 0);
                    }
                    m_previewPluginNote = 0;
                }
            }
            int remaining = frames;
            int offset = 0;
            float tmpL[MIXBUFFERSIZE];
            float tmpR[MIXBUFFERSIZE];
            while (remaining > 0) {
                uint32_t chunk = static_cast<uint32_t>(std::min<int>(remaining, MIXBUFFERSIZE));
                std::memset(tmpL, 0, chunk * sizeof(float));
                std::memset(tmpR, 0, chunk * sizeof(float));
                plug->m_mixBuffer.ClearInputBuffers(chunk);
                plug->Process(tmpL, tmpR, chunk);
                for (uint32_t i = 0; i < chunk; ++i) {
                    stereoInterleaved[(offset + i) * 2] += tmpL[i];
                    stereoInterleaved[(offset + i) * 2 + 1] += tmpR[i];
                }
                offset += static_cast<int>(chunk);
                remaining -= static_cast<int>(chunk);
            }
            m_previewPluginFrames = std::max(0, m_previewPluginFrames - frames);
        } else {
            m_previewPluginFrames = 0;
        }
    }

    PublishTelemetryLocked();
}

PlaybackSnapshot ModuleDoc::GetSnapshot() const {
    // Lock-free seqlock read: ZERO m_mutex acquisition!
    TelemetryPod snap{};
    for (int attempt = 0; attempt < 64; ++attempt) {
        uint64_t s1 = m_telemetrySeq.load(std::memory_order_acquire);
        if (s1 & 1ULL) {
            std::this_thread::yield();
            continue;
        }
        std::memcpy(&snap, &m_telemetry, sizeof(TelemetryPod));
        std::atomic_thread_fence(std::memory_order_acquire);
        uint64_t s2 = m_telemetrySeq.load(std::memory_order_acquire);
        if (s1 == s2) break;
    }

    PlaybackSnapshot s;
    s.playing = snap.playing;
    s.paused = snap.paused;
    s.currentOrder = snap.currentOrder;
    s.currentPattern = snap.currentPattern;
    s.currentRow = snap.currentRow;
    s.numOrders = snap.numOrders;
    s.numPatterns = snap.numPatterns;
    s.numChannels = snap.numChannels;
    s.currentBpm = snap.currentBpm;
    s.currentSpeed = snap.currentSpeed;
    s.rowsPerBeat = snap.rowsPerBeat;
    s.rowsPerMeasure = snap.rowsPerMeasure;
    s.elapsedSeconds = snap.elapsedSeconds;
    s.totalSeconds = snap.totalSeconds;
    s.activeVoices = snap.activeVoices;
    s.globalVolume = snap.globalVolume;
    int nChn = std::clamp(snap.numChannels, 0, kMaxTelemetryChannels);
    s.channelVu.assign(snap.channelVu, snap.channelVu + nChn);
    return s;
}

PatternViewData ModuleDoc::GetPatternSnapshot(int& inOutPattern) const {
    const uint64_t rev = m_docRevision.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (m_patternCache.revision == rev &&
            (m_patternCache.requestedPattern == inOutPattern || m_patternCache.resolvedPattern == inOutPattern)) {
            inOutPattern = m_patternCache.resolvedPattern;
            return m_patternCache.data;
        }
    }

    const int reqPat = inOutPattern;
    int resolvedPat = inOutPattern;
    PatternViewData out;
    uint64_t snapRev = rev;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        snapRev = m_docRevision.load(std::memory_order_acquire);
        if (m_snd) {
            int numPats = std::max(1, static_cast<int>(m_snd->Patterns.Size()));
            if (resolvedPat < 0 || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(resolvedPat))) {
                resolvedPat = 0;
                for (int p = 0; p < numPats; ++p) {
                    if (m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(p))) {
                        resolvedPat = p;
                        break;
                    }
                }
            }
            if (m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(resolvedPat))) {
                const auto& pat = m_snd->Patterns[static_cast<OpenMPT::PATTERNINDEX>(resolvedPat)];
                out.valid = true;
                out.patternIdx = resolvedPat;
                out.numRows = std::max(1, static_cast<int>(pat.GetNumRows()));
                out.numChannels = std::max(1, static_cast<int>(m_snd->GetNumChannels()));
                out.numPatterns = numPats;
                out.numOrders = std::max(1, static_cast<int>(m_snd->Order().GetLengthTailTrimmed()));
                out.hasInstruments = (m_snd->GetNumInstruments() > 0);
                out.maxInstrument = std::max(1, static_cast<int>(out.hasInstruments ? m_snd->GetNumInstruments() : m_snd->GetNumSamples()));
                out.isXMMod = static_cast<bool>(m_snd->GetType() & (OpenMPT::MOD_TYPE_MOD | OpenMPT::MOD_TYPE_XM));
                out.patternName = pat.GetName();

                int ordLim = std::min(out.numOrders, 256);
                out.orders.resize(ordLim);
                for (int o = 0; o < ordLim; ++o) {
                    auto pIdx = m_snd->Order()[o];
                    if (pIdx == OpenMPT::PATTERNINDEX_INVALID) out.orders[o] = -1;
                    else if (pIdx == OpenMPT::PATTERNINDEX_SKIP) out.orders[o] = -2;
                    else out.orders[o] = static_cast<int>(pIdx);
                }

                out.channelNames.resize(out.numChannels);
                out.channelMuted.resize(out.numChannels);
                out.channelMixPlug.resize(out.numChannels);
                for (int c = 0; c < out.numChannels; ++c) {
                    out.channelNames[c] = m_snd->ChnSettings[c].szName.str();
                    out.channelMuted[c] = m_snd->ChnSettings[c].dwFlags[OpenMPT::CHN_MUTE];
                    out.channelMixPlug[c] = static_cast<int>(m_snd->ChnSettings[c].nMixPlugin);
                }

                out.cells.resize(static_cast<size_t>(out.numRows) * out.numChannels);
                for (int r = 0; r < out.numRows; ++r) {
                    for (int c = 0; c < out.numChannels; ++c) {
                        const auto* mc = pat.GetpModCommand(static_cast<OpenMPT::ROWINDEX>(r),
                                                            static_cast<OpenMPT::CHANNELINDEX>(c));
                        auto& dst = out.cells[static_cast<size_t>(r) * out.numChannels + c];
                        dst.note = mc->note;
                        dst.instr = mc->instr;
                        dst.volCmd = static_cast<uint8_t>(mc->volcmd);
                        dst.vol = mc->vol;
                        dst.cmd = static_cast<uint8_t>(mc->command);
                        dst.param = mc->param;
                    }
                }
            }
        }
    }

    inOutPattern = resolvedPat;
    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (snapRev >= m_patternCache.revision) {
            m_patternCache.revision = snapRev;
            m_patternCache.requestedPattern = reqPat;
            m_patternCache.resolvedPattern = resolvedPat;
            m_patternCache.data = out;
        }
    }
    return out;
}

GeneralViewData ModuleDoc::GetGeneralSnapshot() const {
    const uint64_t rev = m_docRevision.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (m_generalCache.revision == rev) return m_generalCache.data;
    }

    GeneralViewData out;
    uint64_t snapRev = rev;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        snapRev = m_docRevision.load(std::memory_order_acquire);
        if (m_snd) {
            out.valid = true;
            out.title = m_snd->GetTitle();
            out.artist = OpenMPT::mpt::ToCharset(OpenMPT::mpt::Charset::UTF8, m_snd->m_songArtist);
            out.formatLabel = FormatLabelFromSnd(m_snd.get());
            out.numChannels = static_cast<int>(m_snd->GetNumChannels());
            out.numPatterns = static_cast<int>(m_snd->Patterns.Size());
            out.numSamples = static_cast<int>(m_snd->GetNumSamples());
            out.numInstruments = static_cast<int>(m_snd->GetNumInstruments());
            out.defaultTempo = m_snd->Order().GetDefaultTempo().ToDouble();
            out.defaultSpeed = static_cast<int>(m_snd->Order().GetDefaultSpeed());
            out.globalVolume = static_cast<int>(m_snd->m_nDefaultGlobalVolume);
            out.samplePreAmp = static_cast<int>(m_snd->m_nSamplePreAmp);
            out.vstiVolume = static_cast<int>(m_snd->m_nVSTiVolume);
            out.rowsPerBeat = static_cast<int>(m_snd->m_nDefaultRowsPerBeat);
            out.rowsPerMeasure = static_cast<int>(m_snd->m_nDefaultRowsPerMeasure);

            out.channels.resize(out.numChannels);
            for (int c = 0; c < out.numChannels; ++c) {
                out.channels[c].name = m_snd->ChnSettings[c].szName.str();
                out.channels[c].muted = m_snd->ChnSettings[c].dwFlags[OpenMPT::CHN_MUTE];
                out.channels[c].surround = m_snd->ChnSettings[c].dwFlags[OpenMPT::CHN_SURROUND];
                out.channels[c].volume = static_cast<int>(m_snd->ChnSettings[c].nVolume);
                out.channels[c].panning = static_cast<int>(m_snd->ChnSettings[c].nPan);
                out.channels[c].mixPlugin = static_cast<int>(m_snd->ChnSettings[c].nMixPlugin);
            }
        }
    }

    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (snapRev >= m_generalCache.revision) {
            m_generalCache.revision = snapRev;
            m_generalCache.data = out;
        }
    }
    return out;
}

SampleViewData ModuleDoc::GetSampleSnapshot(int sampleIdx, int maxWaveBins, float zoom) const {
    const uint64_t rev = m_docRevision.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (m_sampleCache.revision == rev &&
            m_sampleCache.requestedIdx == sampleIdx &&
            m_sampleCache.maxWaveBins == maxWaveBins &&
            std::fabs(m_sampleCache.zoom - zoom) < 1e-4f) {
            return m_sampleCache.data;
        }
    }

    const int reqIdx = sampleIdx;
    SampleViewData out;
    uint64_t snapRev = rev;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        snapRev = m_docRevision.load(std::memory_order_acquire);
        if (m_snd) {
            out.numSamples = static_cast<int>(m_snd->GetNumSamples());
            if (out.numSamples <= 0) {
                out.valid = true;
                out.sampleIdx = 0;
            } else {
                int clampedIdx = std::clamp(sampleIdx, 1, out.numSamples);
                const auto& smp = m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(clampedIdx));
                out.valid = true;
                out.sampleIdx = clampedIdx;
                out.name = CleanCString(m_snd->m_szNames[clampedIdx].buf, sizeof(m_snd->m_szNames[clampedIdx].buf));
                out.length = smp.nLength;
                out.c5Speed = smp.nC5Speed;
                out.defaultVol = static_cast<int>(smp.nVolume / 4);
                out.globalVol = static_cast<int>(smp.nGlobalVol);
                out.panning = static_cast<int>(smp.nPan);
                out.setPan = smp.uFlags[OpenMPT::CHN_PANNING];
                out.loopMode = smp.uFlags[OpenMPT::CHN_LOOP] ? (smp.uFlags[OpenMPT::CHN_PINGPONGLOOP] ? 2 : 1) : 0;
                out.loopStart = smp.nLoopStart;
                out.loopEnd = smp.nLoopEnd;
                out.is16Bit = smp.uFlags[OpenMPT::CHN_16BIT];
                out.isStereo = smp.uFlags[OpenMPT::CHN_STEREO];
                out.isAdlib = smp.uFlags[OpenMPT::CHN_ADLIB];
                out.isExternal = smp.uFlags[OpenMPT::SMP_KEEPONDISK];
                out.hasData = smp.HasSampleData() && smp.nLength > 0;
                std::memcpy(out.adlib, smp.adlib.data(), std::min<size_t>(sizeof(out.adlib), smp.adlib.size()));

                if (out.hasData && !out.isAdlib && maxWaveBins > 0) {
                    int bins = std::clamp(maxWaveBins, 64, 2048);
                    out.waveMin.resize(bins, 0.0f);
                    out.waveMax.resize(bins, 0.0f);
                    size_t chns = out.isStereo ? 2 : 1;
                    size_t visibleLen = std::max<size_t>(1, static_cast<size_t>(double(smp.nLength) / std::max(1.0f, zoom)));
                    for (int px = 0; px < bins; ++px) {
                        size_t i0 = (size_t(px) * visibleLen) / size_t(bins);
                        size_t i1 = std::min(visibleLen, std::max(i0 + 1, ((size_t(px + 1) * visibleLen) / size_t(bins))));
                        float vmin = 1.0f, vmax = -1.0f;
                        size_t step = std::max<size_t>(1, (i1 - i0) / 32);
                        for (size_t i = i0; i < i1; i += step) {
                            float v = out.is16Bit ? (smp.sample16()[i * chns] / 32768.0f) : (smp.sample8()[i * chns] / 128.0f);
                            if (v < vmin) vmin = v;
                            if (v > vmax) vmax = v;
                        }
                        out.waveMin[px] = vmin;
                        out.waveMax[px] = vmax;
                    }
                }
            }
        }
    }

    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (snapRev >= m_sampleCache.revision) {
            m_sampleCache.revision = snapRev;
            m_sampleCache.requestedIdx = reqIdx;
            m_sampleCache.maxWaveBins = maxWaveBins;
            m_sampleCache.zoom = zoom;
            m_sampleCache.data = out;
        }
    }
    return out;
}

InstrumentViewData ModuleDoc::GetInstrumentSnapshot(int instIdx) const {
    const uint64_t rev = m_docRevision.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (m_instrumentCache.revision == rev && m_instrumentCache.requestedIdx == instIdx) {
            return m_instrumentCache.data;
        }
    }

    const int reqIdx = instIdx;
    InstrumentViewData out;
    uint64_t snapRev = rev;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        snapRev = m_docRevision.load(std::memory_order_acquire);
        if (m_snd) {
            out.formatLabel = FormatLabelFromSnd(m_snd.get());
            out.numInstruments = static_cast<int>(m_snd->GetNumInstruments());
            out.numSamples = static_cast<int>(m_snd->GetNumSamples());
            if (out.numInstruments > 0) {
                int clampedIdx = std::clamp(instIdx, 1, out.numInstruments);
                const auto* ins = m_snd->Instruments[clampedIdx];
                if (ins) {
                    out.valid = true;
                    out.instIdx = clampedIdx;
                    out.name = CleanCString(ins->name.buf, sizeof(ins->name.buf));
                    out.globalVol = static_cast<int>(ins->nGlobalVol);
                    out.fadeOut = static_cast<int>(ins->nFadeOut);
                    out.nna = static_cast<int>(ins->nNNA);
                    out.cutoff = ins->GetCutoff();
                    out.cutoffEnabled = ins->IsCutoffEnabled();
                    out.resonance = ins->GetResonance();
                    out.resonanceEnabled = ins->IsResonanceEnabled();
                    out.mixPlug = static_cast<int>(ins->nMixPlug);
                    out.midiChannel = static_cast<int>(ins->nMidiChannel);
                    out.volEnv = ExtractEnv(ins->VolEnv);
                    out.panEnv = ExtractEnv(ins->PanEnv);
                    out.pitchEnv = ExtractEnv(ins->PitchEnv);
                    for (int n = 0; n < 120; ++n) out.keyboard[n] = ins->Keyboard[n];
                }
            }
        }
    }

    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (snapRev >= m_instrumentCache.revision) {
            m_instrumentCache.revision = snapRev;
            m_instrumentCache.requestedIdx = reqIdx;
            m_instrumentCache.data = out;
        }
    }
    return out;
}

TreeViewData ModuleDoc::GetTreeSnapshot() const {
    const uint64_t rev = m_docRevision.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (m_treeCache.revision == rev) return m_treeCache.data;
    }

    TreeViewData out;
    uint64_t snapRev = rev;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        snapRev = m_docRevision.load(std::memory_order_acquire);
        if (m_snd) {
            out.valid = true;
            out.title = m_snd->GetTitle();
            out.formatLabel = FormatLabelFromSnd(m_snd.get());
            out.displayFileName = m_filePath.empty() ? ("Untitled." + out.formatLabel) : fs::path(m_filePath).filename().string();

            int nPats = std::min<int>(static_cast<int>(m_snd->Patterns.Size()), 256);
            for (int p = 0; p < nPats; ++p) {
                if (!m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(p))) continue;
                out.patterns.push_back({p, static_cast<int>(m_snd->Patterns[p].GetNumRows()), m_snd->Patterns[p].GetName()});
            }
            int nSmp = static_cast<int>(m_snd->GetNumSamples());
            out.samples.reserve(nSmp);
            for (int s = 1; s <= nSmp; ++s) {
                out.samples.push_back(CleanCString(m_snd->m_szNames[s].buf, sizeof(m_snd->m_szNames[s].buf)));
            }
            int nIns = static_cast<int>(m_snd->GetNumInstruments());
            out.instruments.reserve(nIns);
            for (int i = 1; i <= nIns; ++i) {
                out.instruments.push_back(m_snd->Instruments[i] ? CleanCString(m_snd->Instruments[i]->name.buf, sizeof(m_snd->Instruments[i]->name.buf)) : "");
            }
            out.plugins = InspectPluginSlotsFromSnd(m_snd.get());
        }
    }

    {
        std::lock_guard<std::mutex> clk(m_uiCacheMutex);
        if (snapRev >= m_treeCache.revision) {
            m_treeCache.revision = snapRev;
            m_treeCache.data = out;
        }
    }
    return out;
}

double ModuleDoc::EstimateDurationSeconds() const {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return 0.0;
    auto lens = m_snd->GetLength(OpenMPT::eNoAdjust);
    return lens.empty() ? 0.0 : lens.back().duration;
}

void ModuleDoc::EditCell(int pattern, int row, int chn, const PatternCellData& val) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return;
    auto& pat = m_snd->Patterns[pattern];
    if (row < 0 || row >= static_cast<int>(pat.GetNumRows()) || chn < 0 || chn >= static_cast<int>(m_snd->GetNumChannels())) return;

    auto* mc = pat.GetpModCommand(static_cast<OpenMPT::ROWINDEX>(row), static_cast<OpenMPT::CHANNELINDEX>(chn));
    PatternCellDelta d;
    d.pattern = pattern; d.row = row; d.chn = chn;
    d.oldVal = {mc->note, mc->instr, static_cast<uint8_t>(mc->volcmd), mc->vol, static_cast<uint8_t>(mc->command), mc->param};
    d.newVal = val;

    mc->note = val.note;
    mc->instr = val.instr;
    mc->volcmd = static_cast<OpenMPT::VolumeCommand>(val.volCmd);
    mc->vol = val.vol;
    mc->command = static_cast<OpenMPT::EffectCommand>(val.cmd);
    mc->param = val.param;

    m_undoStack.push_back(PatternEditBatch{{d}});
    if (m_undoStack.size() > 512) m_undoStack.erase(m_undoStack.begin());
    m_redoStack.clear();
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::EditCellsBatch(const std::vector<PatternCellDelta>& deltas) {
    if (deltas.empty()) return;
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;

    PatternEditBatch batch;
    batch.edits.reserve(deltas.size());
    for (const auto& d : deltas) {
        if (!m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(d.pattern))) continue;
        auto& pat = m_snd->Patterns[d.pattern];
        if (d.row < 0 || d.row >= static_cast<int>(pat.GetNumRows()) ||
            d.chn < 0 || d.chn >= static_cast<int>(m_snd->GetNumChannels())) continue;
        auto* mc = pat.GetpModCommand(static_cast<OpenMPT::ROWINDEX>(d.row), static_cast<OpenMPT::CHANNELINDEX>(d.chn));
        PatternCellDelta rec = d;
        rec.oldVal = {mc->note, mc->instr, static_cast<uint8_t>(mc->volcmd), mc->vol, static_cast<uint8_t>(mc->command), mc->param};
        mc->note = d.newVal.note;
        mc->instr = d.newVal.instr;
        mc->volcmd = static_cast<OpenMPT::VolumeCommand>(d.newVal.volCmd);
        mc->vol = d.newVal.vol;
        mc->command = static_cast<OpenMPT::EffectCommand>(d.newVal.cmd);
        mc->param = d.newVal.param;
        batch.edits.push_back(rec);
    }
    if (!batch.edits.empty()) {
        m_undoStack.push_back(std::move(batch));
        if (m_undoStack.size() > 512) m_undoStack.erase(m_undoStack.begin());
        m_redoStack.clear();
        m_modified.store(true, std::memory_order_release);
        BumpRevisionLocked();
    }
}

PatternClipboard ModuleDoc::CopyBlock(int pattern, int r0, int c0, int r1, int c1) const {
    PatternClipboard clip;
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return clip;
    const auto& pat = m_snd->Patterns[pattern];
    int nRows = static_cast<int>(pat.GetNumRows());
    int nChns = static_cast<int>(m_snd->GetNumChannels());
    if (r0 > r1) std::swap(r0, r1);
    if (c0 > c1) std::swap(c0, c1);
    r0 = std::clamp(r0, 0, std::max(0, nRows - 1));
    r1 = std::clamp(r1, 0, std::max(0, nRows - 1));
    c0 = std::clamp(c0, 0, std::max(0, nChns - 1));
    c1 = std::clamp(c1, 0, std::max(0, nChns - 1));

    clip.numRows = r1 - r0 + 1;
    clip.numChns = c1 - c0 + 1;
    clip.cells.resize(static_cast<size_t>(clip.numRows) * clip.numChns);
    for (int r = 0; r < clip.numRows; ++r) {
        for (int c = 0; c < clip.numChns; ++c) {
            const auto* mc = pat.GetpModCommand(static_cast<OpenMPT::ROWINDEX>(r0 + r),
                                                static_cast<OpenMPT::CHANNELINDEX>(c0 + c));
            clip.cells[static_cast<size_t>(r) * clip.numChns + c] = {
                mc->note, mc->instr, static_cast<uint8_t>(mc->volcmd), mc->vol,
                static_cast<uint8_t>(mc->command), mc->param
            };
        }
    }
    return clip;
}

PatternClipboard ModuleDoc::CutBlock(int pattern, int r0, int c0, int r1, int c1) {
    PatternClipboard clip = CopyBlock(pattern, r0, c0, r1, c1);
    ClearBlock(pattern, r0, c0, r1, c1);
    return clip;
}

void ModuleDoc::PasteBlock(int pattern, int startRow, int startChn, const PatternClipboard& clip) {
    if (clip.empty()) return;
    std::vector<PatternCellDelta> deltas;
    deltas.reserve(clip.cells.size());
    for (int r = 0; r < clip.numRows; ++r) {
        for (int c = 0; c < clip.numChns; ++c) {
            PatternCellDelta d;
            d.pattern = pattern;
            d.row = startRow + r;
            d.chn = startChn + c;
            d.newVal = clip.cells[static_cast<size_t>(r) * clip.numChns + c];
            deltas.push_back(d);
        }
    }
    EditCellsBatch(deltas);
}

void ModuleDoc::ClearBlock(int pattern, int r0, int c0, int r1, int c1) {
    if (r0 > r1) std::swap(r0, r1);
    if (c0 > c1) std::swap(c0, c1);
    std::vector<PatternCellDelta> deltas;
    PatternCellData emptyCell{};
    for (int r = r0; r <= r1; ++r) {
        for (int c = c0; c <= c1; ++c) {
            PatternCellDelta d;
            d.pattern = pattern;
            d.row = r;
            d.chn = c;
            d.newVal = emptyCell;
            deltas.push_back(d);
        }
    }
    EditCellsBatch(deltas);
}

void ModuleDoc::TransposeBlock(int pattern, int r0, int c0, int r1, int c1, int semitones) {
    if (semitones == 0) return;
    if (r0 > r1) std::swap(r0, r1);
    if (c0 > c1) std::swap(c0, c1);
    std::vector<PatternCellDelta> deltas;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return;
        const auto& pat = m_snd->Patterns[pattern];
        int numRows = static_cast<int>(pat.GetNumRows());
        int numChn = static_cast<int>(m_snd->GetNumChannels());
        r0 = std::clamp(r0, 0, numRows - 1);
        r1 = std::clamp(r1, 0, numRows - 1);
        c0 = std::clamp(c0, 0, numChn - 1);
        c1 = std::clamp(c1, 0, numChn - 1);
        for (int r = r0; r <= r1; ++r) {
            for (int c = c0; c <= c1; ++c) {
                const auto* mc = pat.GetpModCommand(r, c);
                if (mc->note >= OpenMPT::NOTE_MIN && mc->note <= OpenMPT::NOTE_MAX) {
                    PatternCellDelta d;
                    d.pattern = pattern;
                    d.row = r;
                    d.chn = c;
                    d.newVal = {mc->note, mc->instr, static_cast<uint8_t>(mc->volcmd), mc->vol,
                                static_cast<uint8_t>(mc->command), mc->param};
                    int nn = std::clamp<int>(int(mc->note) + semitones, OpenMPT::NOTE_MIN, OpenMPT::NOTE_MAX);
                    d.newVal.note = static_cast<uint8_t>(nn);
                    deltas.push_back(d);
                }
            }
        }
    }
    if (!deltas.empty()) EditCellsBatch(deltas);
}

void ModuleDoc::InterpolateBlock(int pattern, int r0, int c0, int r1, int c1, bool doVol, bool doEffect) {
    if (r0 > r1) std::swap(r0, r1);
    if (c0 > c1) std::swap(c0, c1);
    if (r1 - r0 < 2) return;
    std::vector<PatternCellDelta> deltas;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return;
        const auto& pat = m_snd->Patterns[pattern];
        int numRows = static_cast<int>(pat.GetNumRows());
        int numChn = static_cast<int>(m_snd->GetNumChannels());
        r0 = std::clamp(r0, 0, numRows - 1);
        r1 = std::clamp(r1, 0, numRows - 1);
        c0 = std::clamp(c0, 0, numChn - 1);
        c1 = std::clamp(c1, 0, numChn - 1);
        for (int c = c0; c <= c1; ++c) {
            const auto* first = pat.GetpModCommand(r0, c);
            const auto* last  = pat.GetpModCommand(r1, c);
            bool interpV = doVol && (first->volcmd != OpenMPT::VOLCMD_NONE || last->volcmd != OpenMPT::VOLCMD_NONE);
            uint8_t vCmd = (first->volcmd != OpenMPT::VOLCMD_NONE) ? static_cast<uint8_t>(first->volcmd) : static_cast<uint8_t>(last->volcmd);
            int v0 = first->vol, v1 = last->vol;

            bool interpE = doEffect && (first->command != OpenMPT::CMD_NONE || last->command != OpenMPT::CMD_NONE);
            uint8_t eCmd = (first->command != OpenMPT::CMD_NONE) ? static_cast<uint8_t>(first->command) : static_cast<uint8_t>(last->command);
            int e0 = first->param, e1 = last->param;

            if (!interpV && !interpE) continue;
            for (int r = r0 + 1; r < r1; ++r) {
                float t = float(r - r0) / float(r1 - r0);
                const auto* mc = pat.GetpModCommand(r, c);
                PatternCellDelta d;
                d.pattern = pattern;
                d.row = r;
                d.chn = c;
                d.newVal = {mc->note, mc->instr, static_cast<uint8_t>(mc->volcmd), mc->vol,
                            static_cast<uint8_t>(mc->command), mc->param};
                if (interpV) {
                    d.newVal.volCmd = vCmd;
                    d.newVal.vol = static_cast<uint8_t>(std::clamp<int>(int(std::lround(v0 + t * (v1 - v0))), 0, 64));
                }
                if (interpE) {
                    d.newVal.cmd = eCmd;
                    d.newVal.param = static_cast<uint8_t>(std::clamp<int>(int(std::lround(e0 + t * (e1 - e0))), 0, 255));
                }
                deltas.push_back(d);
            }
        }
    }
    if (!deltas.empty()) EditCellsBatch(deltas);
}

void ModuleDoc::AmplifyBlock(int pattern, int r0, int c0, int r1, int c1, float scale) {
    if (r0 > r1) std::swap(r0, r1);
    if (c0 > c1) std::swap(c0, c1);
    std::vector<PatternCellDelta> deltas;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return;
        const auto& pat = m_snd->Patterns[pattern];
        int numRows = static_cast<int>(pat.GetNumRows());
        int numChn = static_cast<int>(m_snd->GetNumChannels());
        r0 = std::clamp(r0, 0, numRows - 1);
        r1 = std::clamp(r1, 0, numRows - 1);
        c0 = std::clamp(c0, 0, numChn - 1);
        c1 = std::clamp(c1, 0, numChn - 1);
        for (int r = r0; r <= r1; ++r) {
            for (int c = c0; c <= c1; ++c) {
                const auto* mc = pat.GetpModCommand(r, c);
                bool hasVol = (mc->volcmd == OpenMPT::VOLCMD_VOLUME);
                bool hasNote = (mc->note >= OpenMPT::NOTE_MIN && mc->note <= OpenMPT::NOTE_MAX);
                if (!hasVol && !hasNote) continue;
                int baseV = hasVol ? int(mc->vol) : 64;
                int newV = std::clamp<int>(int(std::lround(baseV * scale)), 0, 64);
                PatternCellDelta d;
                d.pattern = pattern;
                d.row = r;
                d.chn = c;
                d.newVal = {mc->note, mc->instr, static_cast<uint8_t>(OpenMPT::VOLCMD_VOLUME),
                            static_cast<uint8_t>(newV), static_cast<uint8_t>(mc->command), mc->param};
                deltas.push_back(d);
            }
        }
    }
    if (!deltas.empty()) EditCellsBatch(deltas);
}

void ModuleDoc::InsertRowInChannel(int pattern, int row, int chn) {
    std::vector<PatternCellDelta> deltas;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return;
        const auto& pat = m_snd->Patterns[pattern];
        int numRows = static_cast<int>(pat.GetNumRows());
        int numChn = static_cast<int>(m_snd->GetNumChannels());
        if (row < 0 || row >= numRows || chn < 0 || chn >= numChn) return;
        for (int r = numRows - 1; r > row; --r) {
            const auto* src = pat.GetpModCommand(r - 1, chn);
            PatternCellDelta d;
            d.pattern = pattern; d.row = r; d.chn = chn;
            d.newVal = {src->note, src->instr, static_cast<uint8_t>(src->volcmd), src->vol,
                        static_cast<uint8_t>(src->command), src->param};
            deltas.push_back(d);
        }
        PatternCellDelta blank;
        blank.pattern = pattern; blank.row = row; blank.chn = chn;
        deltas.push_back(blank);
    }
    if (!deltas.empty()) EditCellsBatch(deltas);
}

void ModuleDoc::DeleteRowInChannel(int pattern, int row, int chn) {
    std::vector<PatternCellDelta> deltas;
    {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return;
        const auto& pat = m_snd->Patterns[pattern];
        int numRows = static_cast<int>(pat.GetNumRows());
        int numChn = static_cast<int>(m_snd->GetNumChannels());
        if (row < 0 || row >= numRows || chn < 0 || chn >= numChn) return;
        for (int r = row; r < numRows - 1; ++r) {
            const auto* src = pat.GetpModCommand(r + 1, chn);
            PatternCellDelta d;
            d.pattern = pattern; d.row = r; d.chn = chn;
            d.newVal = {src->note, src->instr, static_cast<uint8_t>(src->volcmd), src->vol,
                        static_cast<uint8_t>(src->command), src->param};
            deltas.push_back(d);
        }
        PatternCellDelta blank;
        blank.pattern = pattern; blank.row = numRows - 1; blank.chn = chn;
        deltas.push_back(blank);
    }
    if (!deltas.empty()) EditCellsBatch(deltas);
}

int ModuleDoc::AddNewPattern(int rows) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return -1;
    OpenMPT::PATTERNINDEX idx = m_snd->Patterns.InsertAny(static_cast<OpenMPT::ROWINDEX>(std::clamp(rows, 1, 512)));
    if (idx == OpenMPT::PATTERNINDEX_INVALID) return -1;
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
    return static_cast<int>(idx);
}

int ModuleDoc::ClonePattern(int srcPattern) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(srcPattern))) return -1;
    const OpenMPT::ROWINDEX srcRows = m_snd->Patterns[srcPattern].GetNumRows();
    const std::string srcName = m_snd->Patterns[srcPattern].GetName();
    OpenMPT::PATTERNINDEX dstIdx = m_snd->Patterns.InsertAny(srcRows);
    if (dstIdx == OpenMPT::PATTERNINDEX_INVALID) return -1;
    // Re-fetch both references AFTER InsertAny() because InsertAny() can reallocate the Patterns vector!
    const auto& src = m_snd->Patterns[srcPattern];
    auto& dst = m_snd->Patterns[dstIdx];
    for (OpenMPT::ROWINDEX r = 0; r < srcRows; ++r) {
        for (OpenMPT::CHANNELINDEX c = 0; c < m_snd->GetNumChannels(); ++c) {
            *dst.GetpModCommand(r, c) = *src.GetpModCommand(r, c);
        }
    }
    if (!srcName.empty()) dst.SetName(srcName + " (Copy)");
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
    return static_cast<int>(dstIdx);
}

void ModuleDoc::ResizePattern(int pattern, int newRows) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return;
    m_snd->Patterns[pattern].Resize(static_cast<OpenMPT::ROWINDEX>(std::clamp(newRows, 1, 512)));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::RenamePattern(int pattern, const std::string& name) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || !m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(pattern))) return;
    m_snd->Patterns[pattern].SetName(name);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

bool ModuleDoc::IsValidPattern(int pattern) const {
    if (pattern < 0) return false;
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return static_cast<size_t>(pattern) < m_metaCache.validPatternMask.size() &&
           m_metaCache.validPatternMask[static_cast<size_t>(pattern)] != 0;
}

bool ModuleDoc::CanUndo() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.canUndo;
}

bool ModuleDoc::CanRedo() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.canRedo;
}

void ModuleDoc::Undo() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (m_undoStack.empty() || !m_snd) return;
    auto batch = std::move(m_undoStack.back());
    m_undoStack.pop_back();
    for (auto it = batch.edits.rbegin(); it != batch.edits.rend(); ++it) {
        const auto& u = *it;
        if (m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(u.pattern))) {
            auto& pat = m_snd->Patterns[u.pattern];
            if (u.row < static_cast<int>(pat.GetNumRows()) && u.chn < static_cast<int>(m_snd->GetNumChannels())) {
                auto* mc = pat.GetpModCommand(u.row, u.chn);
                mc->note = u.oldVal.note;
                mc->instr = u.oldVal.instr;
                mc->volcmd = static_cast<OpenMPT::VolumeCommand>(u.oldVal.volCmd);
                mc->vol = u.oldVal.vol;
                mc->command = static_cast<OpenMPT::EffectCommand>(u.oldVal.cmd);
                mc->param = u.oldVal.param;
            }
        }
    }
    m_redoStack.push_back(std::move(batch));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::Redo() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (m_redoStack.empty() || !m_snd) return;
    auto batch = std::move(m_redoStack.back());
    m_redoStack.pop_back();
    for (const auto& u : batch.edits) {
        if (m_snd->Patterns.IsValidPat(static_cast<OpenMPT::PATTERNINDEX>(u.pattern))) {
            auto& pat = m_snd->Patterns[u.pattern];
            if (u.row < static_cast<int>(pat.GetNumRows()) && u.chn < static_cast<int>(m_snd->GetNumChannels())) {
                auto* mc = pat.GetpModCommand(u.row, u.chn);
                mc->note = u.newVal.note;
                mc->instr = u.newVal.instr;
                mc->volcmd = static_cast<OpenMPT::VolumeCommand>(u.newVal.volCmd);
                mc->vol = u.newVal.vol;
                mc->command = static_cast<OpenMPT::EffectCommand>(u.newVal.cmd);
                mc->param = u.newVal.param;
            }
        }
    }
    m_undoStack.push_back(std::move(batch));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

int ModuleDoc::AppendOrder(int pattern) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return 0;
    auto len = m_snd->Order().GetLengthTailTrimmed();
    m_snd->Order().insert(len, 1, static_cast<OpenMPT::PATTERNINDEX>(pattern));
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
    return static_cast<int>(len);
}

bool ModuleDoc::InsertOrder(int pos, int pattern) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return false;
    int len = static_cast<int>(m_snd->Order().GetLengthTailTrimmed());
    pos = std::clamp(pos, 0, len);
    m_snd->Order().insert(static_cast<OpenMPT::ORDERINDEX>(pos), 1, static_cast<OpenMPT::PATTERNINDEX>(pattern));
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
    return true;
}

bool ModuleDoc::DeleteOrder(int pos) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return false;
    int len = static_cast<int>(m_snd->Order().GetLengthTailTrimmed());
    if (len <= 1 || pos < 0 || pos >= len) return false;
    m_snd->Order().Remove(static_cast<OpenMPT::ORDERINDEX>(pos), static_cast<OpenMPT::ORDERINDEX>(pos));
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
    return true;
}

bool ModuleDoc::MoveOrder(int pos, int delta) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return false;
    int len = static_cast<int>(m_snd->Order().GetLengthTailTrimmed());
    int dst = pos + delta;
    if (pos < 0 || pos >= len || dst < 0 || dst >= len) return false;
    auto tmp = m_snd->Order()[pos];
    m_snd->Order()[pos] = m_snd->Order()[dst];
    m_snd->Order()[dst] = tmp;
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
    return true;
}

void ModuleDoc::ToggleChannelMute(int chn) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || chn < 0 || chn >= static_cast<int>(m_snd->GetNumChannels())) return;
    m_snd->ChnSettings[chn].dwFlags.flip(OpenMPT::CHN_MUTE);
    BumpRevisionLocked();
}

void ModuleDoc::SoloChannel(int chn) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || chn < 0 || chn >= static_cast<int>(m_snd->GetNumChannels())) return;
    int numChn = static_cast<int>(m_snd->GetNumChannels());
    bool anyOtherUnmuted = false;
    for (int c = 0; c < numChn; ++c) {
        if (c != chn && !m_snd->ChnSettings[c].dwFlags[OpenMPT::CHN_MUTE]) anyOtherUnmuted = true;
    }
    for (int c = 0; c < numChn; ++c) {
        m_snd->ChnSettings[c].dwFlags.set(OpenMPT::CHN_MUTE, anyOtherUnmuted ? (c != chn) : false);
    }
    BumpRevisionLocked();
}

void ModuleDoc::UnmuteAllChannels() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    for (OpenMPT::CHANNELINDEX c = 0; c < m_snd->GetNumChannels(); ++c) {
        m_snd->ChnSettings[c].dwFlags.reset(OpenMPT::CHN_MUTE);
    }
    BumpRevisionLocked();
}

void ModuleDoc::SetChannelMute(int chn, bool muted) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || chn < 0 || chn >= static_cast<int>(m_snd->GetNumChannels())) return;
    m_snd->ChnSettings[chn].dwFlags.set(OpenMPT::CHN_MUTE, muted);
    BumpRevisionLocked();
}

void ModuleDoc::SetChannelSurround(int chn, bool surround) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || chn < 0 || chn >= static_cast<int>(m_snd->GetNumChannels())) return;
    m_snd->ChnSettings[chn].dwFlags.set(OpenMPT::CHN_SURROUND, surround);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetChannelName(int chn, const std::string& name) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || chn < 0 || chn >= static_cast<int>(m_snd->GetNumChannels())) return;
    m_snd->ChnSettings[chn].szName = name;
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetChannelVolume(int chn, int vol) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || chn < 0 || chn >= static_cast<int>(m_snd->GetNumChannels())) return;
    m_snd->ChnSettings[chn].nVolume = static_cast<uint16_t>(std::clamp(vol, 0, 64));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetChannelPanning(int chn, int pan) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || chn < 0 || chn >= static_cast<int>(m_snd->GetNumChannels())) return;
    m_snd->ChnSettings[chn].nPan = static_cast<uint16_t>(std::clamp(pan, 0, 256));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetChannelMixPlugin(int chn, int plugSlot) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || chn < 0 || chn >= static_cast<int>(m_snd->GetNumChannels())) return;
    m_snd->ChnSettings[chn].nMixPlugin = static_cast<OpenMPT::PLUGINDEX>(std::clamp(plugSlot, 0, static_cast<int>(OpenMPT::MAX_MIXPLUGINS)));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetDefaultTempo(double bpm) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->Order().SetDefaultTempo(OpenMPT::TEMPO(std::clamp(bpm, 32.0, 512.0)));
    m_snd->m_PlayState.m_nMusicTempo = m_snd->Order().GetDefaultTempo();
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
}

void ModuleDoc::SetDefaultSpeed(int speed) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    int s = std::clamp(speed, 1, 255);
    m_snd->Order().SetDefaultSpeed(s);
    m_snd->m_PlayState.m_nMusicSpeed = s;
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
}

void ModuleDoc::SetGlobalVolume(int vol) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->m_nDefaultGlobalVolume = static_cast<uint32_t>(std::clamp(vol, 0, 256));
    m_snd->m_PlayState.m_nGlobalVolume = m_snd->m_nDefaultGlobalVolume;
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
}

void ModuleDoc::SetSamplePreAmp(int val) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->m_nSamplePreAmp = static_cast<uint32_t>(std::clamp(val, 16, 128));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetVstiVolume(int val) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->m_nVSTiVolume = static_cast<uint32_t>(std::clamp(val, 0, 128));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetRowsPerBeatMeasure(int rpb, int rpm) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return;
    m_snd->m_nDefaultRowsPerBeat = static_cast<OpenMPT::ROWINDEX>(std::clamp(rpb, 1, 64));
    m_snd->m_nDefaultRowsPerMeasure = static_cast<OpenMPT::ROWINDEX>(std::clamp(rpm, 1, 256));
    m_modified.store(true, std::memory_order_release);
    PublishTelemetryLocked();
    BumpRevisionLocked();
}

bool ModuleDoc::ApplySampleOp(int sampleIdx, SampleOp op) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) return false;
    auto& smp = m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx));
    if (!smp.HasSampleData() || smp.nLength == 0) return false;

    size_t chns = smp.uFlags[OpenMPT::CHN_STEREO] ? 2 : 1;
    size_t total = smp.nLength * chns;
    bool is16 = smp.uFlags[OpenMPT::CHN_16BIT];

    if (op == SampleOp::Reverse) {
        for (size_t i = 0; i < smp.nLength / 2; ++i) {
            size_t j = smp.nLength - 1 - i;
            for (size_t c = 0; c < chns; ++c) {
                if (is16) std::swap(smp.sample16()[i * chns + c], smp.sample16()[j * chns + c]);
                else std::swap(smp.sample8()[i * chns + c], smp.sample8()[j * chns + c]);
            }
        }
    } else if (op == SampleOp::Invert) {
        for (size_t i = 0; i < total; ++i) {
            if (is16) smp.sample16()[i] = static_cast<int16_t>(std::clamp(-int(smp.sample16()[i]), -32768, 32767));
            else smp.sample8()[i] = static_cast<int8_t>(std::clamp(-int(smp.sample8()[i]), -128, 127));
        }
    } else if (op == SampleOp::Silence) {
        if (is16) std::memset(smp.sample16(), 0, total * sizeof(int16_t));
        else std::memset(smp.sample8(), 0, total * sizeof(int8_t));
    } else if (op == SampleOp::Normalize || op == SampleOp::AmplifyUp || op == SampleOp::AmplifyDown) {
        double gain = (op == SampleOp::AmplifyUp) ? 1.25 : 0.75;
        if (op == SampleOp::Normalize) {
            int peak = 1;
            for (size_t i = 0; i < total; ++i) {
                int v = is16 ? std::abs(int(smp.sample16()[i])) : std::abs(int(smp.sample8()[i]));
                if (v > peak) peak = v;
            }
            gain = (is16 ? 32760.0 : 127.0) / double(peak);
        }
        for (size_t i = 0; i < total; ++i) {
            if (is16) smp.sample16()[i] = static_cast<int16_t>(std::clamp(int(std::lround(smp.sample16()[i] * gain)), -32768, 32767));
            else smp.sample8()[i] = static_cast<int8_t>(std::clamp(int(std::lround(smp.sample8()[i] * gain)), -128, 127));
        }
    } else if (op == SampleOp::DcOffset) {
        for (size_t c = 0; c < chns; ++c) {
            double sum = 0.0;
            for (size_t i = 0; i < smp.nLength; ++i) {
                sum += is16 ? double(smp.sample16()[i * chns + c]) : double(smp.sample8()[i * chns + c]);
            }
            double avg = sum / double(smp.nLength);
            for (size_t i = 0; i < smp.nLength; ++i) {
                if (is16) smp.sample16()[i * chns + c] = static_cast<int16_t>(std::clamp(int(std::lround(smp.sample16()[i * chns + c] - avg)), -32768, 32767));
                else smp.sample8()[i * chns + c] = static_cast<int8_t>(std::clamp(int(std::lround(smp.sample8()[i * chns + c] - avg)), -128, 127));
            }
        }
    } else if (op == SampleOp::Trim) {
        size_t start = 0, end = smp.nLength;
        auto isQuiet = [&](size_t idx) {
            for (size_t c = 0; c < chns; ++c) {
                int v = is16 ? std::abs(int(smp.sample16()[idx * chns + c])) : std::abs(int(smp.sample8()[idx * chns + c]));
                if (v > (is16 ? 64 : 1)) return false;
            }
            return true;
        };
        while (start + 1 < end && isQuiet(start)) ++start;
        while (end > start + 1 && isQuiet(end - 1)) --end;
        if (start > 0 || end < smp.nLength) {
            size_t newLen = end - start;
            if (is16) std::memmove(smp.sample16(), smp.sample16() + start * chns, newLen * chns * sizeof(int16_t));
            else std::memmove(smp.sample8(), smp.sample8() + start * chns, newLen * chns * sizeof(int8_t));
            smp.nLength = static_cast<OpenMPT::SmpLength>(newLen);
            smp.SanitizeLoops();
        }
    }

    smp.PrecomputeLoops(*m_snd, false);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return true;
}

void ModuleDoc::SetSampleName(int sampleIdx, const std::string& name) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) return;
    m_snd->m_szNames[sampleIdx] = name;
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetSampleDefVol(int sampleIdx, int vol64) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) return;
    m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx)).nVolume = static_cast<uint16_t>(std::clamp(vol64, 0, 64) * 4);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetSampleGlobalVol(int sampleIdx, int vol64) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) return;
    m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx)).nGlobalVol = static_cast<uint16_t>(std::clamp(vol64, 0, 64));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetSamplePanning(int sampleIdx, int pan256) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) return;
    auto& smp = m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx));
    smp.nPan = static_cast<uint16_t>(std::clamp(pan256, 0, 256));
    smp.uFlags.set(OpenMPT::CHN_PANNING, true);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetSampleSetPan(int sampleIdx, bool enabled) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) return;
    m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx)).uFlags.set(OpenMPT::CHN_PANNING, enabled);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetSampleC5Speed(int sampleIdx, uint32_t hz) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) return;
    m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx)).nC5Speed = std::clamp<uint32_t>(hz, 1000, 192000);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetSampleLoopMode(int sampleIdx, int mode) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) return;
    auto& smp = m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx));
    smp.uFlags.set(OpenMPT::CHN_LOOP, mode > 0);
    smp.uFlags.set(OpenMPT::CHN_PINGPONGLOOP, mode == 2);
    if (mode > 0 && smp.nLoopEnd <= smp.nLoopStart && smp.nLength > 0) {
        smp.nLoopStart = 0;
        smp.nLoopEnd = smp.nLength;
    }
    smp.SanitizeLoops();
    smp.PrecomputeLoops(*m_snd, false);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetSampleLoopPoints(int sampleIdx, uint32_t loopStart, uint32_t loopEnd) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) return;
    auto& smp = m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx));
    if (smp.nLength == 0) return;
    uint32_t ls = std::min<uint32_t>(loopStart, smp.nLength - 1);
    uint32_t le = std::clamp<uint32_t>(loopEnd, ls + 1, smp.nLength);
    smp.nLoopStart = ls;
    smp.nLoopEnd = le;
    smp.SanitizeLoops();
    smp.PrecomputeLoops(*m_snd, false);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

bool ModuleDoc::LoadSampleFromFile(int sampleIdx, const std::string& path, std::string& outError) {
    outError.clear();
    OpenMPT::mpt::PathString mptPath = OpenMPT::mpt::PathString::FromUTF8(path);
    mpt::IO::InputFile inputFile(mptPath, true);
    if (!inputFile.IsValid()) {
        outError = "Could not open sample file: " + path;
        return false;
    }
    OpenMPT::FileReader fr = OpenMPT::GetFileReader(inputFile);
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1) {
        outError = "Invalid sample slot.";
        return false;
    }
    if (sampleIdx > static_cast<int>(m_snd->GetNumSamples())) {
        m_snd->m_nSamples = static_cast<OpenMPT::SAMPLEINDEX>(std::min<int>(sampleIdx, OpenMPT::MAX_SAMPLES - 1));
    }
    if (!m_snd->ReadSampleFromFile(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx), fr, false, true)) {
        outError = "Unsupported or invalid sample format: " + fs::path(path).filename().string();
        return false;
    }
    if (m_snd->m_szNames[sampleIdx].empty()) {
        m_snd->m_szNames[sampleIdx] = fs::path(path).stem().string();
    }
    m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx)).PrecomputeLoops(*m_snd, false);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return true;
}

bool ModuleDoc::SaveSampleToWav(int sampleIdx, const std::string& path, std::string& outError) const {
    outError.clear();
    if (AppPaths::IsInsideAppDir(path)) {
        outError = "Cannot save inside read-only AppImage directory.";
        return false;
    }
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || sampleIdx < 1 || sampleIdx > static_cast<int>(m_snd->GetNumSamples())) {
        outError = "Invalid sample slot.";
        return false;
    }
    if (!m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx)).HasSampleData()) {
        outError = "Sample slot is empty.";
        return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        outError = "Could not open output file for writing.";
        return false;
    }
    if (!m_snd->SaveWAVSample(static_cast<OpenMPT::SAMPLEINDEX>(sampleIdx), out) || !out.good()) {
        outError = "Failed to encode WAV sample.";
        return false;
    }
    return true;
}

int ModuleDoc::AddNewSample() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return -1;
    int next = static_cast<int>(m_snd->GetNumSamples()) + 1;
    if (next >= static_cast<int>(OpenMPT::MAX_SAMPLES)) return -1;
    m_snd->m_nSamples = static_cast<OpenMPT::SAMPLEINDEX>(next);
    auto& smp = m_snd->GetSample(static_cast<OpenMPT::SAMPLEINDEX>(next));
    smp.Initialize(m_snd->GetType());
    m_snd->m_szNames[next] = "Sample " + std::to_string(next);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return next;
}

bool ModuleDoc::CreateFirstInstrument() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return false;
    auto* ins = m_snd->AllocateInstrument(1, 1);
    if (!ins) return false;
    ins->name = "Instrument 1";
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return true;
}

int ModuleDoc::AddNewInstrument() {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return -1;
    int next = static_cast<int>(m_snd->GetNumInstruments()) + 1;
    if (next >= static_cast<int>(OpenMPT::MAX_INSTRUMENTS)) return -1;
    OpenMPT::SAMPLEINDEX defSmp = (m_snd->GetNumSamples() > 0) ? 1 : 0;
    auto* ins = m_snd->AllocateInstrument(static_cast<OpenMPT::INSTRUMENTINDEX>(next), defSmp);
    if (!ins) return -1;
    ins->name = "Instrument " + std::to_string(next);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return next;
}

void ModuleDoc::SetInstrumentName(int instIdx, const std::string& name) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    m_snd->Instruments[instIdx]->name = name;
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentMixPlugin(int instIdx, int plugSlot) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    auto* ins = m_snd->Instruments[instIdx];
    int clamped = std::clamp(plugSlot, 0, static_cast<int>(OpenMPT::MAX_MIXPLUGINS));
    ins->nMixPlug = static_cast<OpenMPT::PLUGINDEX>(clamped);
    // Auto-enable MIDI channel 1 when routing an instrument to a MIDI-capable synth plugin!
    if (clamped > 0 && ins->nMidiChannel == OpenMPT::MidiNoChannel) {
        auto* plug = m_snd->m_MixPlugins[clamped - 1].pMixPlugin;
        if (plug && plug->IsInstrument()) {
            ins->nMidiChannel = OpenMPT::MidiFirstChannel; // MIDI Ch 1
        }
    }
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentMidiChannel(int instIdx, int midiChn) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    m_snd->Instruments[instIdx]->nMidiChannel = static_cast<uint8_t>(std::clamp(midiChn, 0, 17));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentGlobalVol(int instIdx, int vol) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    m_snd->Instruments[instIdx]->nGlobalVol = static_cast<uint32_t>(std::clamp(vol, 0, 64));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentFadeOut(int instIdx, int fadeOut) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    m_snd->Instruments[instIdx]->nFadeOut = static_cast<uint32_t>(std::clamp(fadeOut, 0, 32767));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentNNA(int instIdx, int nna) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    m_snd->Instruments[instIdx]->nNNA = static_cast<OpenMPT::NewNoteAction>(std::clamp(nna, 0, 3));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentCutoff(int instIdx, int cutoff, bool enabled) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    m_snd->Instruments[instIdx]->SetCutoff(static_cast<uint8_t>(std::clamp(cutoff, 0, 127)), enabled);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentResonance(int instIdx, int reso, bool enabled) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    m_snd->Instruments[instIdx]->SetResonance(static_cast<uint8_t>(std::clamp(reso, 0, 127)), enabled);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentEnvFlag(int instIdx, int envTab, int flagKind, bool value) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    auto* ins = m_snd->Instruments[instIdx];
    auto& env = (envTab == 0) ? ins->VolEnv : (envTab == 1 ? ins->PanEnv : ins->PitchEnv);
    if (flagKind == 0) env.dwFlags.set(OpenMPT::ENV_ENABLED, value);
    else if (flagKind == 1) env.dwFlags.set(OpenMPT::ENV_LOOP, value);
    else if (flagKind == 2) env.dwFlags.set(OpenMPT::ENV_SUSTAIN, value);
    else if (flagKind == 3) env.dwFlags.set(OpenMPT::ENV_CARRY, value);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentEnvNode(int instIdx, int envTab, int nodeIdx, uint16_t tick, uint8_t value) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    auto* ins = m_snd->Instruments[instIdx];
    auto& env = (envTab == 0) ? ins->VolEnv : (envTab == 1 ? ins->PanEnv : ins->PitchEnv);
    if (nodeIdx < 0 || nodeIdx >= static_cast<int>(env.size())) return;
    env[nodeIdx].tick = tick;
    env[nodeIdx].value = std::clamp<uint8_t>(value, 0, 64);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

int ModuleDoc::AddInstrumentEnvNode(int instIdx, int envTab, uint16_t tick, uint8_t value) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return -1;
    auto* ins = m_snd->Instruments[instIdx];
    auto& env = (envTab == 0) ? ins->VolEnv : (envTab == 1 ? ins->PanEnv : ins->PitchEnv);
    if (env.size() >= OpenMPT::MAX_ENVPOINTS) return -1;

    uint8_t clampedVal = std::clamp<uint8_t>(value, 0, 64);
    if (env.empty()) {
        env.push_back(OpenMPT::EnvelopeNode(0, clampedVal));
        m_modified.store(true, std::memory_order_release);
        BumpRevisionLocked();
        return 0;
    }

    size_t insertPos = env.size();
    for (size_t i = 0; i < env.size(); ++i) {
        if (tick < env[i].tick) {
            insertPos = i;
            break;
        }
        if (tick == env[i].tick) {
            tick = static_cast<uint16_t>(std::min<uint32_t>(2000, uint32_t(tick) + 1));
        }
    }
    if (insertPos == 0) {
        insertPos = 1;
        tick = std::max<uint16_t>(1, tick);
    }
    env.insert(env.begin() + static_cast<std::ptrdiff_t>(insertPos), OpenMPT::EnvelopeNode(tick, clampedVal));
    env.Sanitize();
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return static_cast<int>(insertPos);
}

bool ModuleDoc::DeleteInstrumentEnvNode(int instIdx, int envTab, int nodeIdx) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return false;
    auto* ins = m_snd->Instruments[instIdx];
    auto& env = (envTab == 0) ? ins->VolEnv : (envTab == 1 ? ins->PanEnv : ins->PitchEnv);
    if (nodeIdx <= 0 || nodeIdx >= static_cast<int>(env.size()) || env.size() <= 2) return false;
    env.erase(env.begin() + nodeIdx);
    env.Sanitize();
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return true;
}

void ModuleDoc::SetInstrumentNoteSample(int instIdx, int noteIndex, uint16_t sampleIdx) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    if (noteIndex < 0 || noteIndex >= 120) return;
    uint16_t clamped = static_cast<uint16_t>(std::clamp<int>(sampleIdx, 0, static_cast<int>(m_snd->GetNumSamples())));
    m_snd->Instruments[instIdx]->Keyboard[noteIndex] = clamped;
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetInstrumentAllNoteSample(int instIdx, uint16_t sampleIdx) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || instIdx < 1 || instIdx > static_cast<int>(m_snd->GetNumInstruments()) || !m_snd->Instruments[instIdx]) return;
    uint16_t clamped = static_cast<uint16_t>(std::clamp<int>(sampleIdx, 0, static_cast<int>(m_snd->GetNumSamples())));
    for (int n = 0; n < 120; ++n) m_snd->Instruments[instIdx]->Keyboard[n] = clamped;
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::RefreshPluginWarningsLocked() {
    m_winPluginWarnings.clear();
    if (!m_snd) return;
    for (int i = 0; i < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++i) {
        const auto& plug = m_snd->m_MixPlugins[i];
        if (!plug.IsValidPlugin()) continue;
        std::string name = CleanCString(plug.Info.szName.buf, sizeof(plug.Info.szName.buf));
        std::string lib = CleanCString(plug.Info.szLibraryName.buf, sizeof(plug.Info.szLibraryName.buf));
        bool isBuiltIn = (plug.pMixPlugin != nullptr);
        if (!isBuiltIn) {
            std::string lower = lib;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            std::string msg = "FX" + std::to_string(i + 1) + ": " + (name.empty() ? lib : name);
            if (lower.find(".dll") != std::string::npos || plug.Info.dwPluginId1 == 0x56737450 || !lib.empty()) {
                msg += " (Windows-only VST/DMO plugin skipped cleanly on Linux)";
                m_winPluginWarnings.push_back(msg);
            }
        }
    }
}

bool ModuleDoc::HasUnsupportedWindowsPlugins() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return !m_metaCache.winPluginWarnings.empty();
}

std::vector<std::string> ModuleDoc::WindowsPluginWarnings() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.winPluginWarnings;
}

std::vector<ModulePluginSlot> ModuleDoc::InspectPluginSlots() const {
    RefreshMetadataCacheIfNeeded();
    std::lock_guard<std::mutex> clk(m_uiCacheMutex);
    return m_metaCache.pluginSlots;
}

int ModuleDoc::FindFreePluginSlot() const {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd) return 0;
    for (int i = 0; i < std::min<int>(kMaxPluginSlots, static_cast<int>(OpenMPT::MAX_MIXPLUGINS)); ++i) {
        if (!m_snd->m_MixPlugins[i].IsValidPlugin()) return i + 1;
    }
    return 0;
}

PluginSlotDetail ModuleDoc::GetPluginSlotDetail(int slotIdx) const {
    PluginSlotDetail d;
    d.slotIndex = slotIdx;
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return d;

    const auto& plug = m_snd->m_MixPlugins[slotIdx - 1];
    d.occupied = plug.IsValidPlugin();
    if (!d.occupied) return d;

    d.name = CleanCString(plug.Info.szName.buf, sizeof(plug.Info.szName.buf));
    d.libraryName = CleanCString(plug.Info.szLibraryName.buf, sizeof(plug.Info.szLibraryName.buf));
    d.bypassed = plug.IsBypassed();
    d.masterEffect = plug.IsMasterEffect();
    d.dryRatio = std::clamp(plug.fDryRatio, 0.0f, 1.0f);
    d.gain = static_cast<int>(plug.GetGain() == 0 ? 10 : plug.GetGain());
    d.mixMode = static_cast<int>(plug.GetMixMode());
    d.outputPlugin = plug.IsOutputToMaster() ? 0 : (static_cast<int>(plug.GetOutputPlugin()) + 1);

    if (plug.pMixPlugin != nullptr) {
        d.active = true;
        d.isInstrument = plug.pMixPlugin->IsInstrument();
        d.latencySamples = plug.pMixPlugin->GetLatency();
        d.currentProgram = plug.pMixPlugin->GetCurrentProgram();
        try {
            if (auto* nat = AsNativeMixPlugin(plug.pMixPlugin)) {
                d.format = nat->NativeFormat();
                d.vendor = nat->PluginVendor();
                d.pluginId = nat->PluginId();
                d.pluginPath = nat->PluginPath();
                d.hasNativeGui = nat->HasNativeGui();
                d.nativeGuiOpen = nat->IsNativeGuiOpen();
                d.programs = nat->QueryPrograms();
                d.statusNote = std::string("Active (Native Linux ") + PluginHost::FormatName(d.format) + ")";
            } else {
                d.isBuiltIn = true;
                d.format = PluginInfo::BuiltInDsp;
                d.vendor = "OpenMPT Built-in DSP";
                d.statusNote = "Active (OpenMPT built-in DSP)";
            }
            d.params = QueryAnyPluginParameters(plug.pMixPlugin, plug);
        } catch (...) {
            d.params.clear();
        }
    } else {
        d.isWindowsOnly = true;
        d.format = PluginInfo::WindowsUnsupported;
        d.statusNote = "Skipped cleanly (Windows-only VST/DMO)";
    }

    for (int c = 0; c < static_cast<int>(m_snd->GetNumChannels()); ++c) {
        if (static_cast<int>(m_snd->ChnSettings[c].nMixPlugin) == slotIdx) {
            d.routedChannels.push_back(c + 1);
        }
    }
    for (int i = 1; i <= static_cast<int>(m_snd->GetNumInstruments()); ++i) {
        if (m_snd->Instruments[i] && static_cast<int>(m_snd->Instruments[i]->nMixPlug) == slotIdx) {
            d.routedInstruments.push_back(i);
        }
    }
    return d;
}

bool ModuleDoc::LoadNativePluginIntoSlot(int slotIdx, const PluginInfo& info, std::string& outError) {
    outError.clear();
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) {
        outError = "Invalid plugin slot index.";
        return false;
    }
    auto& slot = m_snd->m_MixPlugins[slotIdx - 1];
    try {
        slot.Destroy();
    } catch (...) {
        slot.pMixPlugin = nullptr;
    }
    slot.Info = {};
    slot.fDryRatio = 0.0f;
    slot.Info.gain = 10;

    try {
        if (!InstantiateNativePlugin(info, slot, *m_snd, outError)) {
            slot.Info = {};
            SyncPluginFlagsLocked();
            BumpRevisionLocked();
            return false;
        }
        if (slot.pMixPlugin) {
            slot.pMixPlugin->SaveAllParameters();
            slot.pMixPlugin->NotifySongPlaying(m_playing.load() && !m_paused.load());
        }
    } catch (const std::exception& e) {
        try { slot.Destroy(); } catch (...) { slot.pMixPlugin = nullptr; }
        slot.Info = {};
        SyncPluginFlagsLocked();
        BumpRevisionLocked();
        outError = std::string("Plugin threw exception during load: ") + e.what();
        return false;
    } catch (...) {
        try { slot.Destroy(); } catch (...) { slot.pMixPlugin = nullptr; }
        slot.Info = {};
        SyncPluginFlagsLocked();
        BumpRevisionLocked();
        outError = "Plugin threw an unknown exception during load.";
        return false;
    }
    m_snd->SetMixLevels(m_snd->GetMixLevels());
    RefreshPluginWarningsLocked();
    SyncPluginFlagsLocked();
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return true;
}

bool ModuleDoc::LoadBuiltInPluginIntoSlot(int slotIdx, const BuiltInDspInfo& dsp, std::string& outError) {
    outError.clear();
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) {
        outError = "Invalid plugin slot index.";
        return false;
    }
    auto& slot = m_snd->m_MixPlugins[slotIdx - 1];
    try {
        slot.Destroy();
    } catch (...) {
        slot.pMixPlugin = nullptr;
    }
    slot.Info = {};
    slot.fDryRatio = 0.0f;
    slot.Info.dwPluginId1 = static_cast<int32_t>(dsp.pluginId1);
    slot.Info.dwPluginId2 = static_cast<int32_t>(dsp.pluginId2);
    slot.Info.szName = dsp.name;
    slot.Info.szLibraryName = dsp.libraryName;
    slot.Info.gain = 10;

    try {
        if (!OpenMPT::CreateMixPluginProc(slot, *m_snd) || !slot.pMixPlugin) {
            slot.Info = {};
            SyncPluginFlagsLocked();
            BumpRevisionLocked();
            outError = std::string("Failed to instantiate built-in DSP: ") + dsp.name;
            return false;
        }
        slot.pMixPlugin->Resume();
        slot.pMixPlugin->SaveAllParameters();
    } catch (const std::exception& e) {
        try { slot.Destroy(); } catch (...) { slot.pMixPlugin = nullptr; }
        slot.Info = {};
        SyncPluginFlagsLocked();
        BumpRevisionLocked();
        outError = std::string("Built-in DSP threw exception during load: ") + e.what();
        return false;
    } catch (...) {
        try { slot.Destroy(); } catch (...) { slot.pMixPlugin = nullptr; }
        slot.Info = {};
        SyncPluginFlagsLocked();
        BumpRevisionLocked();
        outError = "Built-in DSP threw an unknown exception during load.";
        return false;
    }
    m_snd->SetMixLevels(m_snd->GetMixLevels());
    RefreshPluginWarningsLocked();
    SyncPluginFlagsLocked();
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return true;
}

int ModuleDoc::AssignPluginToNewInstrument(int slotIdx) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return -1;
    if (m_snd->GetModSpecifications().instrumentsMax == 0) return -1;
    const auto& slot = m_snd->m_MixPlugins[slotIdx - 1];
    if (!slot.IsValidPlugin()) return -1;

    int next = static_cast<int>(m_snd->GetNumInstruments()) + 1;
    if (next >= static_cast<int>(OpenMPT::MAX_INSTRUMENTS)) return -1;
    auto* ins = m_snd->AllocateInstrument(static_cast<OpenMPT::INSTRUMENTINDEX>(next), 0);
    if (!ins) return -1;

    std::string pname = CleanCString(slot.Info.szName.buf, sizeof(slot.Info.szName.buf));
    if (pname.empty()) pname = "FX" + std::to_string(slotIdx) + " Plugin";
    ins->name = pname;
    ins->nMixPlug = static_cast<OpenMPT::PLUGINDEX>(slotIdx);
    ins->nMidiChannel = OpenMPT::MidiFirstChannel; // MIDI Ch 1
    for (int n = 0; n < 120; ++n) ins->Keyboard[n] = 0;

    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return next;
}

void ModuleDoc::ClearPluginSlot(int slotIdx) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    if (m_previewPluginSlot == slotIdx) {
        m_previewPluginSlot = 0;
        m_previewPluginFrames = 0;
    }
    auto& slot = m_snd->m_MixPlugins[slotIdx - 1];
    try {
        slot.Destroy();
    } catch (...) {
        slot.pMixPlugin = nullptr;
    }
    slot.Info = {};
    slot.fDryRatio = 0.0f;
    // Clear any channel/instrument references pointing to this cleared slot
    for (int c = 0; c < static_cast<int>(m_snd->GetNumChannels()); ++c) {
        if (static_cast<int>(m_snd->ChnSettings[c].nMixPlugin) == slotIdx) {
            m_snd->ChnSettings[c].nMixPlugin = 0;
        }
    }
    for (int i = 1; i <= static_cast<int>(m_snd->GetNumInstruments()); ++i) {
        if (m_snd->Instruments[i] && static_cast<int>(m_snd->Instruments[i]->nMixPlug) == slotIdx) {
            m_snd->Instruments[i]->nMixPlug = 0;
        }
    }
    // Redirect any other plugin slots whose output was chained into this cleared slot back to Master
    for (int p = 0; p < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++p) {
        auto& other = m_snd->m_MixPlugins[p];
        if (other.IsValidPlugin() && !other.IsOutputToMaster() &&
            static_cast<int>(other.GetOutputPlugin()) + 1 == slotIdx) {
            other.SetOutputToMaster();
        }
    }
    RefreshPluginWarningsLocked();
    SyncPluginFlagsLocked();
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

bool ModuleDoc::SetPluginParameter(int slotIdx, uint32_t paramIdx, float normalizedVal) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return false;
    auto& slot = m_snd->m_MixPlugins[slotIdx - 1];
    if (!slot.pMixPlugin) return false;
    float clamped = std::clamp(normalizedVal, 0.0f, 1.0f);
    if (auto* nat = AsNativeMixPlugin(slot.pMixPlugin)) {
        if (!nat->SetNormalizedParameter(paramIdx, clamped)) return false;
    } else {
        if (paramIdx >= slot.pMixPlugin->GetNumParameters()) return false;
        slot.pMixPlugin->SetParameter(paramIdx, clamped);
    }
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
    return true;
}

bool ModuleDoc::ResetPluginParameter(int slotIdx, uint32_t paramIdx) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return false;
    auto& slot = m_snd->m_MixPlugins[slotIdx - 1];
    if (!slot.pMixPlugin) return false;
    bool ok = ResetAnyPluginParameter(slot.pMixPlugin, slot, paramIdx);
    if (ok) {
        m_modified.store(true, std::memory_order_release);
        BumpRevisionLocked();
    }
    return ok;
}

void ModuleDoc::SetPluginBypass(int slotIdx, bool bypassed) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    m_snd->m_MixPlugins[slotIdx - 1].SetBypass(bypassed);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetPluginDryRatio(int slotIdx, float dryRatio) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    auto& slot = m_snd->m_MixPlugins[slotIdx - 1];
    float d = std::clamp(dryRatio, 0.0f, 1.0f);
    if (slot.pMixPlugin) slot.pMixPlugin->SetDryRatio(d);
    else slot.fDryRatio = d;
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetPluginGain(int slotIdx, int gain) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    m_snd->m_MixPlugins[slotIdx - 1].SetGain(static_cast<uint8_t>(std::clamp(gain, 1, 127)));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetPluginMixMode(int slotIdx, int mixMode) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    m_snd->m_MixPlugins[slotIdx - 1].SetMixMode(static_cast<OpenMPT::PluginMixMode>(std::clamp(mixMode, 0, 6)));
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetPluginMasterEffect(int slotIdx, bool master) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    m_snd->m_MixPlugins[slotIdx - 1].SetMasterEffect(master);
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetPluginOutputPlugin(int slotIdx, int targetSlot) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    auto& slot = m_snd->m_MixPlugins[slotIdx - 1];
    // Prevent routing cycles: only allow forwarding to a higher slot index or Master (0)
    if (targetSlot <= slotIdx || targetSlot > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) {
        slot.SetOutputToMaster();
    } else {
        slot.SetOutputPlugin(static_cast<OpenMPT::PLUGINDEX>(targetSlot - 1));
    }
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

void ModuleDoc::SetPluginName(int slotIdx, const std::string& name) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    m_snd->m_MixPlugins[slotIdx - 1].Info.szName = name;
    m_modified.store(true, std::memory_order_release);
    BumpRevisionLocked();
}

bool ModuleDoc::OpenPluginNativeGui(int slotIdx) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return false;
    auto& slot = m_snd->m_MixPlugins[slotIdx - 1];
    if (auto* nat = AsNativeMixPlugin(slot.pMixPlugin)) {
        char title[96];
        std::snprintf(title, sizeof(title), "FX%02d: %s - Kobaltrak", slotIdx, nat->PluginName().c_str());
        bool ok = false;
        try {
            ok = nat->OpenNativeGui(title);
        } catch (...) {
            ok = false;
        }
        SyncPluginFlagsLocked();
        BumpRevisionLocked();
        return ok;
    }
    return false;
}

void ModuleDoc::ClosePluginNativeGui(int slotIdx) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    if (auto* nat = AsNativeMixPlugin(m_snd->m_MixPlugins[slotIdx - 1].pMixPlugin)) {
        try {
            nat->CloseNativeGui();
        } catch (...) {
        }
        SyncPluginFlagsLocked();
        BumpRevisionLocked();
    }
}

bool ModuleDoc::HasOpenPluginNativeGui() const {
    // Lock-free atomic read: ZERO m_mutex acquisition!
    return m_hasOpenNativeGui.load(std::memory_order_acquire);
}

void ModuleDoc::IdlePlugins() {
    // Fast-path return with ZERO m_mutex lock when no native plugins are loaded
    if (!m_hasNativePlugins.load(std::memory_order_acquire)) return;

    // Copy main-thread native plugin pointers under m_nativeListMutex (NEVER locks m_mutex!)
    std::vector<INativeMixPlugin*> natives;
    {
        std::lock_guard<std::mutex> nlk(m_nativeListMutex);
        natives = m_nativePluginsMainThread;
    }
    bool anyOpen = false;
    for (auto* nat : natives) {
        if (nat) {
            try {
                nat->PumpNativeGui();
                if (nat->IsNativeGuiOpen()) anyOpen = true;
            } catch (...) {
            }
        }
    }
    bool prevOpen = m_hasOpenNativeGui.exchange(anyOpen, std::memory_order_acq_rel);
    if (prevOpen != anyOpen) {
        m_docRevision.fetch_add(1, std::memory_order_release);
    }
}

void ModuleDoc::PreviewPluginNote(int slotIdx, int midiNote, int velocity, bool noteOn) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    auto* plug = m_snd->m_MixPlugins[slotIdx - 1].pMixPlugin;
    if (!plug) return;
    uint8_t n = static_cast<uint8_t>(std::clamp(midiNote, 0, 127));
    uint8_t v = static_cast<uint8_t>(std::clamp(velocity, 0, 127));
    uint8_t st = noteOn ? 0x90 : 0x80;
    if (auto* nat = AsNativeMixPlugin(plug)) {
        nat->SendRawMidi(st, n, noteOn ? v : 0);
    } else {
        std::byte raw[3] = {std::byte(st), std::byte(n), std::byte(noteOn ? v : 0)};
        plug->MidiSend(mpt::const_byte_span(raw, 3));
    }
    m_previewPluginSlot = slotIdx;
    m_previewPluginFrames = std::max(m_sampleRate * 2, 48000);
}

void ModuleDoc::StopPluginNotes(int slotIdx) {
    std::lock_guard<std::recursive_mutex> lk(m_mutex);
    if (!m_snd || slotIdx < 1 || slotIdx > static_cast<int>(OpenMPT::MAX_MIXPLUGINS)) return;
    if (auto* plug = m_snd->m_MixPlugins[slotIdx - 1].pMixPlugin) {
        plug->HardAllNotesOff();
    }
}

std::unique_ptr<OpenMPT::CSoundFile> ModuleDoc::CloneForExport(double& outEstDuration, std::string& outError) const {
    std::string diskPath;
    std::vector<char> memBytes;
    bool useDisk = false;

    // Zero-lock fast path when unmodified and backed by a file on disk: ZERO m_mutex acquisition!
    if (IsLoaded() && !m_modified.load(std::memory_order_acquire)) {
        std::string cachedPath = FilePath();
        if (!cachedPath.empty()) {
            diskPath = std::move(cachedPath);
            outEstDuration = GetSnapshot().totalSeconds;
            useDisk = true;
        }
    }

    // Otherwise hold m_mutex ONLY long enough to copy the path or serialize in-memory.
    // Disk I/O, decompression, and renderSnd->Create() run completely OUTSIDE m_mutex!
    if (!useDisk) {
        std::lock_guard<std::recursive_mutex> lk(m_mutex);
        if (!m_snd || !m_loaded) {
            outError = "No module loaded.";
            return nullptr;
        }
        outEstDuration = m_cachedDuration;
        if (!m_filePath.empty() && !m_modified.load(std::memory_order_acquire)) {
            diskPath = m_filePath;
            useDisk = true;
        } else {
            // Sync live plugin parameter chunks before serializing in-memory copy
            for (int i = 0; i < static_cast<int>(OpenMPT::MAX_MIXPLUGINS); ++i) {
                if (m_snd->m_MixPlugins[i].pMixPlugin) {
                    m_snd->m_MixPlugins[i].pMixPlugin->SaveAllParameters();
                }
            }
            MemoryOutBuf memBuf;
            std::ostream ss(&memBuf);
            bool saved = false;
            if (m_snd->GetType() & OpenMPT::MOD_TYPE_XM) saved = m_snd->SaveXM(ss, false);
            else if (m_snd->GetType() & OpenMPT::MOD_TYPE_S3M) saved = m_snd->SaveS3M(ss);
            else if (m_snd->GetType() & OpenMPT::MOD_TYPE_MOD) saved = m_snd->SaveMod(ss);
            else saved = m_snd->SaveIT(ss, OpenMPT::mpt::PathString(), false);
            if (!saved || !ss.good()) {
                outError = "Failed to snapshot in-memory module for export.";
                return nullptr;
            }
            memBytes = memBuf.Data();
        }
    }

    auto renderSnd = std::make_unique<OpenMPT::CSoundFile>();
    if (useDisk) {
        mpt::IO::InputFile inputFile(OpenMPT::mpt::PathString::FromUTF8(diskPath), true);
        if (!inputFile.IsValid() || !renderSnd->Create(OpenMPT::GetFileReader(inputFile), OpenMPT::CSoundFile::loadCompleteModule)) {
            outError = "Failed to reload module for offline export.";
            return nullptr;
        }
    } else {
        OpenMPT::FileReader fr(mpt::as_span(reinterpret_cast<const std::byte*>(memBytes.data()), memBytes.size()));
        if (!renderSnd->Create(fr, OpenMPT::CSoundFile::loadCompleteModule)) {
            outError = "Failed to initialize offline export renderer.";
            return nullptr;
        }
    }
    return renderSnd;
}

// Streaming chunked export: renders directly into WAV/FLAC/OGG/Opus encoders in 4096-frame
// blocks with ZERO full-song RAM allocation and full EOS flushing on all codecs.
bool ModuleDoc::ExportAudio(const std::string& outPath, const ExportOptions& opts, std::string& outError,
                            std::atomic<float>* progressOut, std::atomic<bool>* cancelFlag) const {
    outError.clear();
    if (progressOut) progressOut->store(0.0f);
    if (AppPaths::IsInsideAppDir(outPath)) {
        outError = "Cannot export inside read-only AppImage directory.";
        return false;
    }

    double estDuration = 0.0;
    std::unique_ptr<OpenMPT::CSoundFile> renderSnd = CloneForExport(estDuration, outError);
    if (!renderSnd) return false;

    const int sr = std::clamp(opts.sampleRate, 8000, 192000);
    const size_t maxFrames = static_cast<size_t>(sr) * 60 * 20; // 20-min safety cap
    const size_t chunkFrames = 4096;
    const size_t estTotalFrames = std::max<size_t>(
        static_cast<size_t>(sr),
        static_cast<size_t>(std::max(1.0, estDuration) * double(sr) * double(std::max(0, opts.loopCount) + 1))
    );

    std::vector<float> chunk(chunkFrames * 2);
    OpenMPT::DithersOpenMPT exportDithers(OpenMPT::mpt::global_prng(), OpenMPT::DithersOpenMPT::DefaultDither, 2);

    // Optional streaming Pass 1 for normalization: peak scan only (zero PCM accumulation!)
    float normGain = 1.0f;
    if (opts.normalize) {
        ConfigureRenderSoundFile(*renderSnd, sr, opts.interpolationFilter, opts.loopCount);
        float peak = 0.0001f;
        size_t scanned = 0;
        while (scanned < maxFrames) {
            if (cancelFlag && cancelFlag->load()) {
                outError = "Export cancelled.";
                return false;
            }
            mpt::audio_span_interleaved<float> span(chunk.data(), 2, chunkFrames);
            OpenMPT::AudioTargetBuffer<mpt::audio_span_interleaved<float>> target(span, exportDithers);
            auto got = renderSnd->Read(chunkFrames, target);
            if (got == 0) break;
            for (size_t i = 0; i < got * 2; ++i) {
                peak = std::max(peak, std::fabs(chunk[i]));
            }
            scanned += got;
            if (progressOut) {
                progressOut->store(std::clamp(0.45f * float(scanned) / float(estTotalFrames), 0.0f, 0.45f));
            }
        }
        normGain = 0.98f / peak;
    }

    ConfigureRenderSoundFile(*renderSnd, sr, opts.interpolationFilter, opts.loopCount);
    const float progBase = opts.normalize ? 0.45f : 0.0f;
    const float progSpan = 1.0f - progBase;

    auto renderNextChunk = [&](size_t& totalWritten, size_t& outGot) -> bool {
        if (cancelFlag && cancelFlag->load()) {
            outError = "Export cancelled.";
            return false;
        }
        if (totalWritten >= maxFrames) {
            outGot = 0;
            return true;
        }
        size_t want = std::min(chunkFrames, maxFrames - totalWritten);
        mpt::audio_span_interleaved<float> span(chunk.data(), 2, want);
        OpenMPT::AudioTargetBuffer<mpt::audio_span_interleaved<float>> target(span, exportDithers);
        outGot = renderSnd->Read(want, target);
        if (outGot > 0 && opts.normalize) {
            for (size_t i = 0; i < outGot * 2; ++i) {
                chunk[i] = std::clamp(chunk[i] * normGain, -1.0f, 1.0f);
            }
        }
        totalWritten += outGot;
        if (progressOut) {
            progressOut->store(std::clamp(progBase + progSpan * float(totalWritten) / float(estTotalFrames), 0.0f, 0.99f));
        }
        return true;
    };

    // --- WAV (streaming with header size back-patch at end) ---
    if (opts.format == ExportFormat::WAV_16 || opts.format == ExportFormat::WAV_24 || opts.format == ExportFormat::WAV_32F) {
        std::ofstream f(outPath, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) { outError = "Could not open WAV file for writing."; return false; }

        uint16_t audioFmt = (opts.format == ExportFormat::WAV_32F) ? 3 : 1;
        uint16_t bps = (opts.format == ExportFormat::WAV_16) ? 16 : (opts.format == ExportFormat::WAV_24 ? 24 : 32);
        uint16_t blockAlign = static_cast<uint16_t>(2 * (bps / 8));

        // Write 44-byte placeholder header
        f.write("RIFF", 4);
        WriteLE32(f, 36);
        f.write("WAVEfmt ", 8);
        WriteLE32(f, 16);
        WriteLE16(f, audioFmt);
        WriteLE16(f, 2);
        WriteLE32(f, static_cast<uint32_t>(sr));
        WriteLE32(f, static_cast<uint32_t>(sr) * blockAlign);
        WriteLE16(f, blockAlign);
        WriteLE16(f, bps);
        f.write("data", 4);
        WriteLE32(f, 0);

        std::vector<int16_t> out16;
        std::vector<uint8_t> out24;
        size_t totalFrames = 0;
        bool ok = true;

        while (true) {
            size_t got = 0;
            if (!renderNextChunk(totalFrames, got)) { ok = false; break; }
            if (got == 0) break;

            if (opts.format == ExportFormat::WAV_32F) {
                f.write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(got * 2 * sizeof(float)));
            } else if (opts.format == ExportFormat::WAV_16) {
                out16.resize(got * 2);
                for (size_t i = 0; i < got * 2; ++i) {
                    out16[i] = static_cast<int16_t>(std::clamp(int(std::lround(chunk[i] * 32767.0f)), -32768, 32767));
                }
                f.write(reinterpret_cast<const char*>(out16.data()), static_cast<std::streamsize>(out16.size() * sizeof(int16_t)));
            } else {
                out24.resize(got * 2 * 3);
                for (size_t i = 0; i < got * 2; ++i) {
                    int32_t v = std::clamp(int32_t(std::lround(chunk[i] * 8388607.0f)), -8388608, 8388607);
                    out24[i * 3 + 0] = uint8_t(v & 0xFF);
                    out24[i * 3 + 1] = uint8_t((v >> 8) & 0xFF);
                    out24[i * 3 + 2] = uint8_t((v >> 16) & 0xFF);
                }
                f.write(reinterpret_cast<const char*>(out24.data()), static_cast<std::streamsize>(out24.size()));
            }
            if (!f.good()) { outError = "Disk write error while exporting WAV."; ok = false; break; }
        }

        if (!ok) {
            f.close();
            std::error_code ec;
            fs::remove(outPath, ec);
            return false;
        }
        if (totalFrames == 0) {
            size_t sil = static_cast<size_t>(sr / 10);
            std::vector<char> zeros(sil * blockAlign, 0);
            f.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
            totalFrames = sil;
        }
        uint32_t dataBytes = static_cast<uint32_t>(std::min<uint64_t>(uint64_t(totalFrames) * blockAlign, 0xFFFFFF00ULL));
        f.seekp(4, std::ios::beg);
        WriteLE32(f, 36 + dataBytes);
        f.seekp(40, std::ios::beg);
        WriteLE32(f, dataBytes);
        f.flush();
        if (progressOut) progressOut->store(1.0f);
        return f.good();
    }

    // --- FLAC (streaming) ---
    if (opts.format == ExportFormat::FLAC_16) {
        FLAC__StreamEncoder* enc = FLAC__stream_encoder_new();
        if (!enc) { outError = "FLAC encoder allocation failed."; return false; }
        FLAC__stream_encoder_set_channels(enc, 2);
        FLAC__stream_encoder_set_bits_per_sample(enc, 16);
        FLAC__stream_encoder_set_sample_rate(enc, static_cast<uint32_t>(sr));
        FLAC__stream_encoder_set_compression_level(enc, 5);

        if (FLAC__stream_encoder_init_file(enc, outPath.c_str(), nullptr, nullptr) != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
            FLAC__stream_encoder_delete(enc);
            outError = "Failed to initialize FLAC output file.";
            return false;
        }

        std::vector<FLAC__int32> flacBuf(chunkFrames * 2);
        size_t totalFrames = 0;
        bool ok = true;
        while (ok) {
            size_t got = 0;
            if (!renderNextChunk(totalFrames, got)) { ok = false; break; }
            if (got == 0) break;
            for (size_t i = 0; i < got * 2; ++i) {
                flacBuf[i] = static_cast<FLAC__int32>(std::clamp(int(std::lround(chunk[i] * 32767.0f)), -32768, 32767));
            }
            if (!FLAC__stream_encoder_process_interleaved(enc, flacBuf.data(), static_cast<uint32_t>(got))) {
                outError = "FLAC encoding error.";
                ok = false;
                break;
            }
        }
        if (ok && totalFrames == 0) {
            std::vector<FLAC__int32> sil(static_cast<size_t>(sr / 10) * 2, 0);
            FLAC__stream_encoder_process_interleaved(enc, sil.data(), static_cast<uint32_t>(sr / 10));
        }
        FLAC__stream_encoder_finish(enc);
        FLAC__stream_encoder_delete(enc);
        if (!ok) {
            std::error_code ec;
            fs::remove(outPath, ec);
            return false;
        }
        if (progressOut) progressOut->store(1.0f);
        return true;
    }

    // --- OGG Vorbis (streaming with COMPLETE EOS drain until ogg_page_eos) ---
    if (opts.format == ExportFormat::OGG_VORBIS) {
        std::ofstream f(outPath, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) { outError = "Could not open OGG file for writing."; return false; }

        vorbis_info vi;
        vorbis_info_init(&vi);
        float quality = std::clamp(float(opts.bitrateKbps) / 320.0f, 0.2f, 0.9f);
        if (vorbis_encode_init_vbr(&vi, 2, sr, quality) != 0) {
            vorbis_info_clear(&vi);
            outError = "Vorbis encoder init failed.";
            return false;
        }
        vorbis_comment vc;
        vorbis_comment_init(&vc);
        vorbis_comment_add_tag(&vc, "ENCODER", "Kobaltrak");

        vorbis_dsp_state vd;
        vorbis_block vb;
        vorbis_analysis_init(&vd, &vi);
        vorbis_block_init(&vd, &vb);

        ogg_stream_state os;
        ogg_stream_init(&os, 0x4B4F4241);
        ogg_packet hdr, hdrComm, hdrCode;
        vorbis_analysis_headerout(&vd, &vc, &hdr, &hdrComm, &hdrCode);
        ogg_stream_packetin(&os, &hdr);
        ogg_stream_packetin(&os, &hdrComm);
        ogg_stream_packetin(&os, &hdrCode);

        ogg_page og;
        while (ogg_stream_flush(&os, &og)) {
            f.write(reinterpret_cast<const char*>(og.header), og.header_len);
            f.write(reinterpret_cast<const char*>(og.body), og.body_len);
        }

        size_t totalFrames = 0;
        bool eos = false;
        bool sentEof = false;
        bool ok = true;

        while (!eos && ok) {
            if (!sentEof) {
                size_t got = 0;
                if (!renderNextChunk(totalFrames, got)) { ok = false; break; }
                if (got > 0) {
                    float** buf = vorbis_analysis_buffer(&vd, static_cast<int>(got));
                    for (size_t i = 0; i < got; ++i) {
                        buf[0][i] = chunk[i * 2];
                        buf[1][i] = chunk[i * 2 + 1];
                    }
                    vorbis_analysis_wrote(&vd, static_cast<int>(got));
                } else {
                    if (totalFrames == 0) {
                        int sil = std::max(512, sr / 10);
                        float** buf = vorbis_analysis_buffer(&vd, sil);
                        std::memset(buf[0], 0, static_cast<size_t>(sil) * sizeof(float));
                        std::memset(buf[1], 0, static_cast<size_t>(sil) * sizeof(float));
                        vorbis_analysis_wrote(&vd, sil);
                    }
                    vorbis_analysis_wrote(&vd, 0);
                    sentEof = true;
                }
            }

            while (vorbis_analysis_blockout(&vd, &vb) == 1) {
                vorbis_analysis(&vb, nullptr);
                vorbis_bitrate_addblock(&vb);
                ogg_packet op;
                while (vorbis_bitrate_flushpacket(&vd, &op)) {
                    ogg_stream_packetin(&os, &op);
                    while (!eos && ogg_stream_pageout(&os, &og)) {
                        f.write(reinterpret_cast<const char*>(og.header), og.header_len);
                        f.write(reinterpret_cast<const char*>(og.body), og.body_len);
                        if (ogg_page_eos(&og)) eos = true;
                    }
                }
            }
            if (sentEof && !eos) {
                while (ogg_stream_flush(&os, &og)) {
                    f.write(reinterpret_cast<const char*>(og.header), og.header_len);
                    f.write(reinterpret_cast<const char*>(og.body), og.body_len);
                    if (ogg_page_eos(&og)) eos = true;
                }
                eos = true;
            }
        }

        ogg_stream_clear(&os);
        vorbis_block_clear(&vb);
        vorbis_dsp_clear(&vd);
        vorbis_comment_clear(&vc);
        vorbis_info_clear(&vi);
        f.flush();

        if (!ok || !f.good()) {
            f.close();
            std::error_code ec;
            fs::remove(outPath, ec);
            if (outError.empty()) outError = "OGG Vorbis write error.";
            return false;
        }
        if (progressOut) progressOut->store(1.0f);
        return true;
    }

    // --- Opus (streaming) ---
    if (opts.format == ExportFormat::OPUS) {
        OggOpusComments* comments = ope_comments_create();
        ope_comments_add(comments, "ENCODER", "Kobaltrak");
        int err = 0;
        OggOpusEnc* enc = ope_encoder_create_file(outPath.c_str(), comments, sr, 2, 0, &err);
        ope_comments_destroy(comments);
        if (!enc || err != OPE_OK) {
            outError = "Failed to initialize Opus encoder.";
            return false;
        }
        ope_encoder_ctl(enc, OPUS_SET_BITRATE(std::clamp(opts.bitrateKbps, 32, 510) * 1000));

        size_t totalFrames = 0;
        bool ok = true;
        while (ok) {
            size_t got = 0;
            if (!renderNextChunk(totalFrames, got)) { ok = false; break; }
            if (got == 0) break;
            if (ope_encoder_write_float(enc, chunk.data(), static_cast<int>(got)) != OPE_OK) {
                outError = "Opus encoding error.";
                ok = false;
                break;
            }
        }
        if (ok && totalFrames == 0) {
            std::vector<float> sil(static_cast<size_t>(sr / 10) * 2, 0.0f);
            ope_encoder_write_float(enc, sil.data(), sr / 10);
        }
        ope_encoder_drain(enc);
        ope_encoder_destroy(enc);

        if (!ok) {
            std::error_code ec;
            fs::remove(outPath, ec);
            return false;
        }
        if (progressOut) progressOut->store(1.0f);
        return true;
    }

    outError = "Unknown export format.";
    return false;
}

bool ModuleDoc::StartAsyncExport(const std::string& outPath, const ExportOptions& opts) {
    if (m_exporting.load()) return false;
    if (m_exportThread.joinable()) m_exportThread.join();

    m_exportCancel.store(false);
    m_exportProgress.store(0.0f);
    m_exportSucceeded.store(false);
    {
        std::lock_guard<std::mutex> lk(m_exportMsgMutex);
        m_exportStatusMsg = "Exporting...";
    }
    m_exporting.store(true);

    m_exportThread = std::thread([this, outPath, opts]() {
        std::string err;
        bool ok = ExportAudio(outPath, opts, err, &m_exportProgress, &m_exportCancel);
        m_exportSucceeded.store(ok);
        {
            std::lock_guard<std::mutex> lk(m_exportMsgMutex);
            if (ok) m_exportStatusMsg = "Exported to " + outPath;
            else m_exportStatusMsg = err.empty() ? "Export failed." : err;
        }
        m_exporting.store(false);
    });
    return true;
}

void ModuleDoc::CancelAsyncExport() {
    m_exportCancel.store(true);
}

std::string ModuleDoc::ExportStatusMessage() const {
    std::lock_guard<std::mutex> lk(m_exportMsgMutex);
    return m_exportStatusMsg;
}

void ModuleDoc::ClearExportStatus() {
    std::lock_guard<std::mutex> lk(m_exportMsgMutex);
    m_exportStatusMsg.clear();
}

void ModuleDoc::FormatNote(uint8_t note, char out[4]) {
    static const char* kNotes[12] = {"C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"};
    if (note == OpenMPT::NOTE_NONE) { std::memcpy(out, "...", 4); return; }
    if (note == OpenMPT::NOTE_KEYOFF) { std::memcpy(out, "===", 4); return; }
    if (note == OpenMPT::NOTE_NOTECUT) { std::memcpy(out, "^^^", 4); return; }
    if (note == OpenMPT::NOTE_FADE) { std::memcpy(out, "~~~", 4); return; }
    if (note >= OpenMPT::NOTE_MIN && note <= OpenMPT::NOTE_MAX) {
        int n = note - OpenMPT::NOTE_MIN;
        int semi = n % 12;
        int oct = n / 12;
        out[0] = kNotes[semi][0];
        out[1] = kNotes[semi][1];
        out[2] = static_cast<char>('0' + std::clamp(oct, 0, 9));
        out[3] = '\0';
        return;
    }
    std::memcpy(out, "???", 4);
}

void ModuleDoc::FormatInstr(uint8_t instr, char out[3]) {
    if (instr == 0) {
        std::memcpy(out, "..", 3);
    } else {
        std::snprintf(out, 3, "%02u", unsigned(instr % 100));
    }
}

void ModuleDoc::FormatVol(uint8_t volCmd, uint8_t vol, char out[4]) {
    if (volCmd == OpenMPT::VOLCMD_NONE) {
        std::memcpy(out, "...", 4);
        return;
    }
    char ch = 'v';
    switch (volCmd) {
        case OpenMPT::VOLCMD_VOLUME:        ch = 'v'; break;
        case OpenMPT::VOLCMD_PANNING:       ch = 'p'; break;
        case OpenMPT::VOLCMD_VOLSLIDEUP:    ch = 'c'; break;
        case OpenMPT::VOLCMD_VOLSLIDEDOWN:  ch = 'd'; break;
        case OpenMPT::VOLCMD_FINEVOLUP:     ch = 'a'; break;
        case OpenMPT::VOLCMD_FINEVOLDOWN:   ch = 'b'; break;
        case OpenMPT::VOLCMD_VIBRATOSPEED:  ch = 'u'; break;
        case OpenMPT::VOLCMD_VIBRATODEPTH:  ch = 'h'; break;
        case OpenMPT::VOLCMD_PANSLIDELEFT:  ch = 'l'; break;
        case OpenMPT::VOLCMD_PANSLIDERIGHT: ch = 'r'; break;
        case OpenMPT::VOLCMD_TONEPORTAMENTO:ch = 'g'; break;
        case OpenMPT::VOLCMD_PORTAUP:       ch = 'f'; break;
        case OpenMPT::VOLCMD_PORTADOWN:     ch = 'e'; break;
        case OpenMPT::VOLCMD_OFFSET:        ch = 'o'; break;
        default:                            ch = '?'; break;
    }
    std::snprintf(out, 4, "%c%02u", ch, unsigned(vol % 100));
}

void ModuleDoc::FormatEffect(uint8_t cmd, uint8_t param, bool isXMMod, char outCmd[2], char outParam[3]) {
    if (cmd == OpenMPT::CMD_NONE) {
        outCmd[0] = '.'; outCmd[1] = '\0';
        outParam[0] = '.'; outParam[1] = '.'; outParam[2] = '\0';
        return;
    }
    char c = '.';
    if (isXMMod) {
        switch (cmd) {
            case OpenMPT::CMD_ARPEGGIO:        c = '0'; break;
            case OpenMPT::CMD_PORTAMENTOUP:    c = '1'; break;
            case OpenMPT::CMD_PORTAMENTODOWN:  c = '2'; break;
            case OpenMPT::CMD_TONEPORTAMENTO:  c = '3'; break;
            case OpenMPT::CMD_VIBRATO:         c = '4'; break;
            case OpenMPT::CMD_TONEPORTAVOL:    c = '5'; break;
            case OpenMPT::CMD_VIBRATOVOL:      c = '6'; break;
            case OpenMPT::CMD_TREMOLO:         c = '7'; break;
            case OpenMPT::CMD_PANNING8:        c = '8'; break;
            case OpenMPT::CMD_OFFSET:          c = '9'; break;
            case OpenMPT::CMD_VOLUMESLIDE:     c = 'A'; break;
            case OpenMPT::CMD_POSITIONJUMP:    c = 'B'; break;
            case OpenMPT::CMD_VOLUME:          c = 'C'; break;
            case OpenMPT::CMD_PATTERNBREAK:    c = 'D'; break;
            case OpenMPT::CMD_MODCMDEX:        c = 'E'; break;
            case OpenMPT::CMD_SPEED:
            case OpenMPT::CMD_TEMPO:           c = 'F'; break;
            case OpenMPT::CMD_GLOBALVOLUME:    c = 'G'; break;
            case OpenMPT::CMD_GLOBALVOLSLIDE:  c = 'H'; break;
            case OpenMPT::CMD_KEYOFF:          c = 'K'; break;
            case OpenMPT::CMD_SETENVPOSITION:  c = 'L'; break;
            case OpenMPT::CMD_PANNINGSLIDE:    c = 'P'; break;
            case OpenMPT::CMD_RETRIG:          c = 'R'; break;
            case OpenMPT::CMD_TREMOR:          c = 'T'; break;
            default:                           c = '?'; break;
        }
    } else {
        switch (cmd) {
            case OpenMPT::CMD_SPEED:           c = 'A'; break;
            case OpenMPT::CMD_POSITIONJUMP:    c = 'B'; break;
            case OpenMPT::CMD_PATTERNBREAK:    c = 'C'; break;
            case OpenMPT::CMD_VOLUMESLIDE:     c = 'D'; break;
            case OpenMPT::CMD_PORTAMENTODOWN:  c = 'E'; break;
            case OpenMPT::CMD_PORTAMENTOUP:    c = 'F'; break;
            case OpenMPT::CMD_TONEPORTAMENTO:  c = 'G'; break;
            case OpenMPT::CMD_VIBRATO:         c = 'H'; break;
            case OpenMPT::CMD_TREMOR:          c = 'I'; break;
            case OpenMPT::CMD_ARPEGGIO:        c = 'J'; break;
            case OpenMPT::CMD_VIBRATOVOL:      c = 'K'; break;
            case OpenMPT::CMD_TONEPORTAVOL:    c = 'L'; break;
            case OpenMPT::CMD_CHANNELVOLUME:   c = 'M'; break;
            case OpenMPT::CMD_CHANNELVOLSLIDE: c = 'N'; break;
            case OpenMPT::CMD_OFFSET:          c = 'O'; break;
            case OpenMPT::CMD_PANNINGSLIDE:    c = 'P'; break;
            case OpenMPT::CMD_RETRIG:          c = 'Q'; break;
            case OpenMPT::CMD_TREMOLO:         c = 'R'; break;
            case OpenMPT::CMD_S3MCMDEX:        c = 'S'; break;
            case OpenMPT::CMD_TEMPO:           c = 'T'; break;
            case OpenMPT::CMD_FINEVIBRATO:     c = 'U'; break;
            case OpenMPT::CMD_GLOBALVOLUME:    c = 'V'; break;
            case OpenMPT::CMD_GLOBALVOLSLIDE:  c = 'W'; break;
            case OpenMPT::CMD_PANNING8:        c = 'X'; break;
            case OpenMPT::CMD_PANBRELLO:       c = 'Y'; break;
            case OpenMPT::CMD_MIDI:            c = 'Z'; break;
            case OpenMPT::CMD_SMOOTHMIDI:      c = '\\'; break;
            case OpenMPT::CMD_DELAYCUT:        c = ':'; break;
            case OpenMPT::CMD_FINETUNE:        c = '+'; break;
            default:                           c = '?'; break;
        }
    }
    outCmd[0] = c; outCmd[1] = '\0';
    std::snprintf(outParam, 3, "%02X", unsigned(param));
}

uint8_t ModuleDoc::ParseVolCmdChar(char ch) {
    switch (std::tolower(static_cast<unsigned char>(ch))) {
        case 'v': return OpenMPT::VOLCMD_VOLUME;
        case 'p': return OpenMPT::VOLCMD_PANNING;
        case 'c': return OpenMPT::VOLCMD_VOLSLIDEUP;
        case 'd': return OpenMPT::VOLCMD_VOLSLIDEDOWN;
        case 'a': return OpenMPT::VOLCMD_FINEVOLUP;
        case 'b': return OpenMPT::VOLCMD_FINEVOLDOWN;
        case 'u': return OpenMPT::VOLCMD_VIBRATOSPEED;
        case 'h': return OpenMPT::VOLCMD_VIBRATODEPTH;
        case 'l': return OpenMPT::VOLCMD_PANSLIDELEFT;
        case 'r': return OpenMPT::VOLCMD_PANSLIDERIGHT;
        case 'g': return OpenMPT::VOLCMD_TONEPORTAMENTO;
        case 'f': return OpenMPT::VOLCMD_PORTAUP;
        case 'e': return OpenMPT::VOLCMD_PORTADOWN;
        case 'o': return OpenMPT::VOLCMD_OFFSET;
        default:  return OpenMPT::VOLCMD_NONE;
    }
}

uint8_t ModuleDoc::ParseEffectChar(char ch, bool isXMMod) {
    char c = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    if (isXMMod) {
        switch (c) {
            case '0': return OpenMPT::CMD_ARPEGGIO;
            case '1': return OpenMPT::CMD_PORTAMENTOUP;
            case '2': return OpenMPT::CMD_PORTAMENTODOWN;
            case '3': return OpenMPT::CMD_TONEPORTAMENTO;
            case '4': return OpenMPT::CMD_VIBRATO;
            case '5': return OpenMPT::CMD_TONEPORTAVOL;
            case '6': return OpenMPT::CMD_VIBRATOVOL;
            case '7': return OpenMPT::CMD_TREMOLO;
            case '8': return OpenMPT::CMD_PANNING8;
            case '9': return OpenMPT::CMD_OFFSET;
            case 'A': return OpenMPT::CMD_VOLUMESLIDE;
            case 'B': return OpenMPT::CMD_POSITIONJUMP;
            case 'C': return OpenMPT::CMD_VOLUME;
            case 'D': return OpenMPT::CMD_PATTERNBREAK;
            case 'E': return OpenMPT::CMD_MODCMDEX;
            case 'F': return OpenMPT::CMD_SPEED;
            case 'G': return OpenMPT::CMD_GLOBALVOLUME;
            case 'H': return OpenMPT::CMD_GLOBALVOLSLIDE;
            case 'K': return OpenMPT::CMD_KEYOFF;
            case 'L': return OpenMPT::CMD_SETENVPOSITION;
            case 'P': return OpenMPT::CMD_PANNINGSLIDE;
            case 'R': return OpenMPT::CMD_RETRIG;
            case 'T': return OpenMPT::CMD_TREMOR;
            default:  return OpenMPT::CMD_NONE;
        }
    }
    switch (c) {
        case 'A': return OpenMPT::CMD_SPEED;
        case 'B': return OpenMPT::CMD_POSITIONJUMP;
        case 'C': return OpenMPT::CMD_PATTERNBREAK;
        case 'D': return OpenMPT::CMD_VOLUMESLIDE;
        case 'E': return OpenMPT::CMD_PORTAMENTODOWN;
        case 'F': return OpenMPT::CMD_PORTAMENTOUP;
        case 'G': return OpenMPT::CMD_TONEPORTAMENTO;
        case 'H': return OpenMPT::CMD_VIBRATO;
        case 'I': return OpenMPT::CMD_TREMOR;
        case 'J': return OpenMPT::CMD_ARPEGGIO;
        case 'K': return OpenMPT::CMD_VIBRATOVOL;
        case 'L': return OpenMPT::CMD_TONEPORTAVOL;
        case 'M': return OpenMPT::CMD_CHANNELVOLUME;
        case 'N': return OpenMPT::CMD_CHANNELVOLSLIDE;
        case 'O': return OpenMPT::CMD_OFFSET;
        case 'P': return OpenMPT::CMD_PANNINGSLIDE;
        case 'Q': return OpenMPT::CMD_RETRIG;
        case 'R': return OpenMPT::CMD_TREMOLO;
        case 'S': return OpenMPT::CMD_S3MCMDEX;
        case 'T': return OpenMPT::CMD_TEMPO;
        case 'U': return OpenMPT::CMD_FINEVIBRATO;
        case 'V': return OpenMPT::CMD_GLOBALVOLUME;
        case 'W': return OpenMPT::CMD_GLOBALVOLSLIDE;
        case 'X': return OpenMPT::CMD_PANNING8;
        case 'Y': return OpenMPT::CMD_PANBRELLO;
        case 'Z': return OpenMPT::CMD_MIDI;
        default:  return OpenMPT::CMD_NONE;
    }
}

uint8_t ModuleDoc::ResolveXmModEffectF(uint8_t cmd, uint8_t param) {
    if (cmd == OpenMPT::CMD_SPEED || cmd == OpenMPT::CMD_TEMPO) {
        return static_cast<uint8_t>((param < 0x20) ? OpenMPT::CMD_SPEED : OpenMPT::CMD_TEMPO);
    }
    return cmd;
}

std::string ModuleDoc::DescribeVolCmd(uint8_t volCmd, uint8_t vol) {
    if (volCmd == OpenMPT::VOLCMD_NONE) return {};
    char buf[96];
    switch (volCmd) {
        case OpenMPT::VOLCMD_VOLUME:        std::snprintf(buf, sizeof(buf), "Set Volume %u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_PANNING:       std::snprintf(buf, sizeof(buf), "Set Panning %u (0=L, 32=C, 64=R)", unsigned(vol)); break;
        case OpenMPT::VOLCMD_VOLSLIDEUP:    std::snprintf(buf, sizeof(buf), "Volume Slide Up +%u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_VOLSLIDEDOWN:  std::snprintf(buf, sizeof(buf), "Volume Slide Down -%u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_FINEVOLUP:     std::snprintf(buf, sizeof(buf), "Fine Volume Up +%u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_FINEVOLDOWN:   std::snprintf(buf, sizeof(buf), "Fine Volume Down -%u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_VIBRATOSPEED:  std::snprintf(buf, sizeof(buf), "Vibrato Speed %u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_VIBRATODEPTH:  std::snprintf(buf, sizeof(buf), "Vibrato Depth %u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_PANSLIDELEFT:  std::snprintf(buf, sizeof(buf), "Pan Slide Left %u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_PANSLIDERIGHT: std::snprintf(buf, sizeof(buf), "Pan Slide Right %u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_TONEPORTAMENTO:std::snprintf(buf, sizeof(buf), "Tone Portamento %u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_PORTAUP:       std::snprintf(buf, sizeof(buf), "Portamento Up %u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_PORTADOWN:     std::snprintf(buf, sizeof(buf), "Portamento Down %u", unsigned(vol)); break;
        case OpenMPT::VOLCMD_OFFSET:        std::snprintf(buf, sizeof(buf), "Sample Offset %u", unsigned(vol)); break;
        default:                            std::snprintf(buf, sizeof(buf), "Vol Cmd %u", unsigned(vol)); break;
    }
    return buf;
}

std::string ModuleDoc::DescribeEffect(uint8_t cmd, uint8_t param, bool isXMMod) {
    if (cmd == OpenMPT::CMD_NONE) return {};
    char cBuf[2], pBuf[3];
    FormatEffect(cmd, param, isXMMod, cBuf, pBuf);
    unsigned hi = (param >> 4) & 0x0F;
    unsigned lo = param & 0x0F;
    char desc[128];
    switch (cmd) {
        case OpenMPT::CMD_SPEED:           std::snprintf(desc, sizeof(desc), "Set Speed (%u ticks/row)", unsigned(param)); break;
        case OpenMPT::CMD_TEMPO:
            if (param < 0x10)              std::snprintf(desc, sizeof(desc), "Tempo Slide Down (-%u BPM)", unsigned(param));
            else if (param < 0x20)         std::snprintf(desc, sizeof(desc), "Tempo Slide Up (+%u BPM)", unsigned(param - 0x10));
            else                           std::snprintf(desc, sizeof(desc), "Set Tempo (%u BPM)", unsigned(param));
            break;
        case OpenMPT::CMD_POSITIONJUMP:    std::snprintf(desc, sizeof(desc), "Jump to Order %u", unsigned(param)); break;
        case OpenMPT::CMD_PATTERNBREAK:    std::snprintf(desc, sizeof(desc), "Pattern Break to Row %u", unsigned(param)); break;
        case OpenMPT::CMD_VOLUME:          std::snprintf(desc, sizeof(desc), "Set Channel Volume %u", unsigned(param)); break;
        case OpenMPT::CMD_VOLUMESLIDE:
            if (param == 0)                std::snprintf(desc, sizeof(desc), "Volume Slide (continue)");
            else if (hi == 0xF && lo > 0)  std::snprintf(desc, sizeof(desc), "Fine Volume Down (-%u)", lo);
            else if (lo == 0xF && hi > 0)  std::snprintf(desc, sizeof(desc), "Fine Volume Up (+%u)", hi);
            else if (hi > 0)               std::snprintf(desc, sizeof(desc), "Volume Slide Up (+%u)", hi);
            else                           std::snprintf(desc, sizeof(desc), "Volume Slide Down (-%u)", lo);
            break;
        case OpenMPT::CMD_PORTAMENTOUP:    std::snprintf(desc, sizeof(desc), "Pitch Slide Up (%02X)", unsigned(param)); break;
        case OpenMPT::CMD_PORTAMENTODOWN:  std::snprintf(desc, sizeof(desc), "Pitch Slide Down (%02X)", unsigned(param)); break;
        case OpenMPT::CMD_TONEPORTAMENTO:  std::snprintf(desc, sizeof(desc), "Tone Portamento (glide %02X)", unsigned(param)); break;
        case OpenMPT::CMD_VIBRATO:         std::snprintf(desc, sizeof(desc), "Vibrato (speed %u, depth %u)", hi, lo); break;
        case OpenMPT::CMD_FINEVIBRATO:     std::snprintf(desc, sizeof(desc), "Fine Vibrato (speed %u, depth %u)", hi, lo); break;
        case OpenMPT::CMD_TREMOR:          std::snprintf(desc, sizeof(desc), "Tremor (on %u, off %u)", hi, lo); break;
        case OpenMPT::CMD_ARPEGGIO:        std::snprintf(desc, sizeof(desc), "Arpeggio (+%u, +%u semitones)", hi, lo); break;
        case OpenMPT::CMD_VIBRATOVOL:      std::snprintf(desc, sizeof(desc), "Vibrato + Vol Slide (%02X)", unsigned(param)); break;
        case OpenMPT::CMD_TONEPORTAVOL:    std::snprintf(desc, sizeof(desc), "Tone Porta + Vol Slide (%02X)", unsigned(param)); break;
        case OpenMPT::CMD_CHANNELVOLUME:   std::snprintf(desc, sizeof(desc), "Set Channel Volume %u", unsigned(param)); break;
        case OpenMPT::CMD_CHANNELVOLSLIDE: std::snprintf(desc, sizeof(desc), "Channel Volume Slide (%02X)", unsigned(param)); break;
        case OpenMPT::CMD_OFFSET:          std::snprintf(desc, sizeof(desc), "Sample Offset (%u * 256 smp)", unsigned(param)); break;
        case OpenMPT::CMD_PANNINGSLIDE:    std::snprintf(desc, sizeof(desc), "Panning Slide (%02X)", unsigned(param)); break;
        case OpenMPT::CMD_RETRIG:          std::snprintf(desc, sizeof(desc), "Retrigger Note (vol %u, every %u ticks)", hi, lo); break;
        case OpenMPT::CMD_TREMOLO:         std::snprintf(desc, sizeof(desc), "Tremolo (speed %u, depth %u)", hi, lo); break;
        case OpenMPT::CMD_GLOBALVOLUME:    std::snprintf(desc, sizeof(desc), "Set Global Volume %u", unsigned(param)); break;
        case OpenMPT::CMD_GLOBALVOLSLIDE:  std::snprintf(desc, sizeof(desc), "Global Volume Slide (%02X)", unsigned(param)); break;
        case OpenMPT::CMD_PANNING8:        std::snprintf(desc, sizeof(desc), "Set Panning (%u/255)", unsigned(param)); break;
        case OpenMPT::CMD_PANBRELLO:       std::snprintf(desc, sizeof(desc), "Panbrello (speed %u, depth %u)", hi, lo); break;
        case OpenMPT::CMD_KEYOFF:          std::snprintf(desc, sizeof(desc), "Key Off after %u ticks", unsigned(param)); break;
        case OpenMPT::CMD_SETENVPOSITION:  std::snprintf(desc, sizeof(desc), "Set Envelope Position (tick %u)", unsigned(param)); break;
        case OpenMPT::CMD_MIDI:            std::snprintf(desc, sizeof(desc), "MIDI Macro / Filter Cutoff (%02X)", unsigned(param)); break;
        case OpenMPT::CMD_SMOOTHMIDI:      std::snprintf(desc, sizeof(desc), "Smooth MIDI Macro (%02X)", unsigned(param)); break;
        case OpenMPT::CMD_DELAYCUT:        std::snprintf(desc, sizeof(desc), "Note Delay %u / Cut %u ticks", hi, lo); break;
        case OpenMPT::CMD_S3MCMDEX:
            switch (hi) {
                case 0x7: std::snprintf(desc, sizeof(desc), "Instrument Control (S7%X)", lo); break;
                case 0x8: std::snprintf(desc, sizeof(desc), "Set Coarse Panning (%u/15)", lo); break;
                case 0x9:
                    if (lo == 1) std::snprintf(desc, sizeof(desc), "Surround Sound On");
                    else if (lo == 0) std::snprintf(desc, sizeof(desc), "Surround Sound Off");
                    else std::snprintf(desc, sizeof(desc), "Sound Control (S9%X)", lo);
                    break;
                case 0xB:
                    if (lo == 0) std::snprintf(desc, sizeof(desc), "Set Pattern Loop Start");
                    else std::snprintf(desc, sizeof(desc), "Loop Pattern %u times", lo);
                    break;
                case 0xC: std::snprintf(desc, sizeof(desc), "Note Cut after %u ticks", lo); break;
                case 0xD: std::snprintf(desc, sizeof(desc), "Note Delay %u ticks", lo); break;
                case 0xE: std::snprintf(desc, sizeof(desc), "Pattern Delay %u rows", lo); break;
                default:  std::snprintf(desc, sizeof(desc), "Extended S3M/IT Effect (S%02X)", unsigned(param)); break;
            }
            break;
        case OpenMPT::CMD_MODCMDEX:
            switch (hi) {
                case 0x1: std::snprintf(desc, sizeof(desc), "Fine Porta Up (%u)", lo); break;
                case 0x2: std::snprintf(desc, sizeof(desc), "Fine Porta Down (%u)", lo); break;
                case 0x8: std::snprintf(desc, sizeof(desc), "Set Coarse Panning (%u/15)", lo); break;
                case 0x9: std::snprintf(desc, sizeof(desc), "Retrigger Note every %u ticks", lo); break;
                case 0xA: std::snprintf(desc, sizeof(desc), "Fine Volume Up (+%u)", lo); break;
                case 0xB: std::snprintf(desc, sizeof(desc), "Fine Volume Down (-%u)", lo); break;
                case 0xC: std::snprintf(desc, sizeof(desc), "Note Cut after %u ticks", lo); break;
                case 0xD: std::snprintf(desc, sizeof(desc), "Note Delay %u ticks", lo); break;
                case 0xE: std::snprintf(desc, sizeof(desc), "Pattern Delay %u rows", lo); break;
                default:  std::snprintf(desc, sizeof(desc), "Extended MOD/XM Effect (E%02X)", unsigned(param)); break;
            }
            break;
        default: std::snprintf(desc, sizeof(desc), "Effect %s%s", cBuf, pBuf); break;
    }
    return std::string(cBuf) + pBuf + ": " + desc;
}

} // namespace kobaltrak
