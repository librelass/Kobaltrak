#include "app_paths.h"
#include "audio_engine.h"
#include "font_manager.h"
#include "midi_io.h"
#include "module_doc.h"
#include "plugin_host.h"
#include "plugin_instances.h"
#include "theme.h"
#include "ui_app.h"
#include "ui_dialogs.h"

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_opengl3.h"

#include <SDL.h>
#include <SDL_opengl.h>

#include <vorbis/vorbisfile.h>
#include <opusfile.h>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

// Dynamically resolved GL functions via SDL_GL_GetProcAddress (zero DT_NEEDED on libGL.so.1!)
using PFN_glViewport = void (APIENTRY *)(GLint, GLint, GLsizei, GLsizei);
using PFN_glClearColor = void (APIENTRY *)(GLfloat, GLfloat, GLfloat, GLfloat);
using PFN_glClear = void (APIENTRY *)(GLbitfield);
using PFN_glFinish = void (APIENTRY *)(void);
using PFN_glPixelStorei = void (APIENTRY *)(GLenum, GLint);
using PFN_glReadPixels = void (APIENTRY *)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);

PFN_glViewport fn_glViewport = nullptr;
PFN_glClearColor fn_glClearColor = nullptr;
PFN_glClear fn_glClear = nullptr;
PFN_glFinish fn_glFinish = nullptr;
PFN_glPixelStorei fn_glPixelStorei = nullptr;
PFN_glReadPixels fn_glReadPixels = nullptr;

void ResolveGlProcs() {
    fn_glViewport = reinterpret_cast<PFN_glViewport>(SDL_GL_GetProcAddress("glViewport"));
    fn_glClearColor = reinterpret_cast<PFN_glClearColor>(SDL_GL_GetProcAddress("glClearColor"));
    fn_glClear = reinterpret_cast<PFN_glClear>(SDL_GL_GetProcAddress("glClear"));
    fn_glFinish = reinterpret_cast<PFN_glFinish>(SDL_GL_GetProcAddress("glFinish"));
    fn_glPixelStorei = reinterpret_cast<PFN_glPixelStorei>(SDL_GL_GetProcAddress("glPixelStorei"));
    fn_glReadPixels = reinterpret_cast<PFN_glReadPixels>(SDL_GL_GetProcAddress("glReadPixels"));
}

void ApplyWindowIcon(SDL_Window* window) {
    std::string iconPath = kobaltrak::AppPaths::IconPath();
    int w = 0, h = 0, ch = 0;
    unsigned char* rgba = stbi_load(iconPath.c_str(), &w, &h, &ch, 4);
    if (!rgba || w <= 0 || h <= 0) return;

    SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormatFrom(
        rgba, w, h, 32, w * 4, SDL_PIXELFORMAT_RGBA32
    );
    if (surf) {
        SDL_SetWindowIcon(window, surf);
        SDL_FreeSurface(surf);
    }
    stbi_image_free(rgba);
}

bool SaveFramebufferPng(const std::string& outPath, int w, int h) {
    if (w <= 0 || h <= 0 || !fn_glPixelStorei || !fn_glReadPixels) return false;
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
    fn_glPixelStorei(GL_PACK_ALIGNMENT, 1);
    fn_glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    std::vector<uint8_t> flipped(pixels.size());
    size_t rowBytes = static_cast<size_t>(w) * 4;
    for (int y = 0; y < h; ++y) {
        std::memcpy(flipped.data() + static_cast<size_t>(y) * rowBytes,
                    pixels.data() + static_cast<size_t>(h - 1 - y) * rowBytes,
                    rowBytes);
    }
    fs::path p(outPath);
    if (p.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
    }
    return stbi_write_png(outPath.c_str(), w, h, 4, flipped.data(), w * 4) != 0;
}

bool VerifyOggVorbisDecode(const std::string& path, size_t& decodedFramesOut) {
    decodedFramesOut = 0;
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    OggVorbis_File vf;
    if (ov_open_callbacks(fp, &vf, nullptr, 0, OV_CALLBACKS_DEFAULT) != 0) {
        std::fclose(fp);
        return false;
    }
    char pcm[4096];
    int section = 0;
    long bytes = 0;
    while ((bytes = ov_read(&vf, pcm, sizeof(pcm), 0, 2, 1, &section)) > 0) {
        decodedFramesOut += static_cast<size_t>(bytes) / 4;
    }
    ov_clear(&vf);
    return (bytes == 0) && (decodedFramesOut > 0);
}

bool VerifyOpusDecode(const std::string& path, size_t& decodedFramesOut) {
    decodedFramesOut = 0;
    int err = 0;
    OggOpusFile* of = op_open_file(path.c_str(), &err);
    if (!of || err != 0) return false;
    float buf[4096 * 2];
    int got = 0;
    while ((got = op_read_float_stereo(of, buf, 4096 * 2)) > 0) {
        decodedFramesOut += static_cast<size_t>(got);
    }
    op_free(of);
    return (got == 0) && (decodedFramesOut > 0);
}

int RunSelfTests(const std::string& outDir, bool fullSuite) {
    kobaltrak::InitX11HostSafety();
    auto examples = kobaltrak::DialogsUI::ListBundledExamples();
    if (examples.empty()) {
        std::cerr << "[TEST] FAIL: No bundled ExampleSongs found in " << kobaltrak::AppPaths::ExampleSongsDir() << "\n";
        return 1;
    }
    std::cout << "[TEST] Found " << examples.size() << " bundled ExampleSongs in "
              << kobaltrak::AppPaths::ExampleSongsDir() << "\n";

    kobaltrak::ModuleDoc doc;
    int passed = 0;
    for (const auto& ex : examples) {
        std::string err;
        if (!doc.LoadFromFile(ex.fullPath, err)) {
            std::cerr << "[TEST] FAIL load: " << ex.filename << " -> " << err << "\n";
            return 2;
        }
        doc.PlayFromStart();
        std::vector<float> buf(24000 * 2, 0.0f);
        float peak = 0.0f;
        for (int sec = 0; sec < 6 && peak <= 0.0001f; ++sec) {
            doc.RenderAudio(buf.data(), 24000, 48000);
            for (float v : buf) peak = std::max(peak, std::fabs(v));
        }
        doc.Stop();
        if (peak <= 0.0f && !doc.HasUnsupportedWindowsPlugins()) {
            std::cerr << "[TEST] FAIL silent render: " << ex.filename << "\n";
            return 3;
        }
        std::cout << "[TEST] OK song: \"" << ex.filename << "\" | title=\"" << doc.InternalTitle()
                  << "\" | fmt=" << doc.FormatLabel() << " | peak=" << peak
                  << (doc.HasUnsupportedWindowsPlugins() ? " (has skipped Windows plugin)" : "") << "\n";
        ++passed;
    }
    std::cout << "[TEST] All " << passed << "/" << examples.size() << " ExampleSongs loaded and rendered cleanly.\n";

    if (outDir.empty() && !fullSuite) return 0;

    std::string dir = outDir.empty() ? "/tmp/kobaltrak_selftests" : outDir;
    std::error_code ec;
    fs::create_directories(dir, ec);

    // Pick a short crisp module for export codec verification (or create a fast 2-second test module)
    doc.NewModule("mptm");
    doc.SetInternalTitle("Kobaltrak Codec Test");
    doc.ResizePattern(0, 16);
    doc.EditCell(0, 0, 0, {61, 1, 1, 64, 0, 0}); // C-5 vol 64
    doc.EditCell(0, 4, 0, {65, 1, 1, 56, 0, 0}); // E-5
    doc.EditCell(0, 8, 0, {68, 1, 1, 48, 0, 0}); // G-5
    doc.EditCell(0, 12, 0, {73, 1, 1, 64, 0, 0}); // C-6

    // 1. Streaming Export tests: WAV 16, FLAC 16, OGG Vorbis (with full Vorbis decode check!), Opus (with full Opus decode check!)
    {
        std::string err;
        kobaltrak::ExportOptions eo;
        eo.sampleRate = 48000;
        eo.loopCount = 0;

        eo.format = kobaltrak::ExportFormat::WAV_16;
        std::string wavPath = (fs::path(dir) / "test.wav").string();
        if (!doc.ExportAudio(wavPath, eo, err) || fs::file_size(wavPath, ec) < 4096) {
            std::cerr << "[TEST] FAIL WAV export: " << err << "\n";
            return 4;
        }
        std::cout << "[TEST] OK WAV_16 export (" << fs::file_size(wavPath, ec) << " bytes)\n";

        if (fullSuite) {
            eo.format = kobaltrak::ExportFormat::FLAC_16;
            std::string flacPath = (fs::path(dir) / "test.flac").string();
            if (!doc.ExportAudio(flacPath, eo, err) || fs::file_size(flacPath, ec) < 512) {
                std::cerr << "[TEST] FAIL FLAC export: " << err << "\n";
                return 5;
            }
            std::cout << "[TEST] OK FLAC_16 export (" << fs::file_size(flacPath, ec) << " bytes)\n";

            eo.format = kobaltrak::ExportFormat::OGG_VORBIS;
            eo.bitrateKbps = 192;
            std::string oggPath = (fs::path(dir) / "test.ogg").string();
            size_t oggFrames = 0;
            if (!doc.ExportAudio(oggPath, eo, err) || !VerifyOggVorbisDecode(oggPath, oggFrames)) {
                std::cerr << "[TEST] FAIL OGG Vorbis export/decode: " << err << " (frames=" << oggFrames << ")\n";
                return 6;
            }
            std::cout << "[TEST] OK OGG Vorbis export & decode (" << fs::file_size(oggPath, ec)
                      << " bytes, " << oggFrames << " decoded frames)\n";

            eo.format = kobaltrak::ExportFormat::OPUS;
            eo.bitrateKbps = 128;
            std::string opusPath = (fs::path(dir) / "test.opus").string();
            size_t opusFrames = 0;
            if (!doc.ExportAudio(opusPath, eo, err) || !VerifyOpusDecode(opusPath, opusFrames)) {
                std::cerr << "[TEST] FAIL Opus export/decode: " << err << " (frames=" << opusFrames << ")\n";
                return 7;
            }
            std::cout << "[TEST] OK Opus export & decode (" << fs::file_size(opusPath, ec)
                      << " bytes, " << opusFrames << " decoded frames)\n";
        }
    }

    if (!fullSuite) return 0;

    // 2. Save -> Reload round-trip across all 5 tracker formats (.mptm, .it, .xm, .s3m, .mod)
    const char* formats[] = {"mptm", "it", "xm", "s3m", "mod"};
    for (const char* fmt : formats) {
        kobaltrak::ModuleDoc saver;
        saver.NewModule(fmt);
        saver.SetInternalTitle(std::string("RoundTrip ") + fmt);
        saver.EditCell(0, 0, 0, {61, 1, 0, 0, 0, 0});
        std::string outPath = (fs::path(dir) / (std::string("roundtrip.") + fmt)).string();
        std::string err;
        if (!saver.SaveToFile(outPath, false, err)) {
            std::cerr << "[TEST] FAIL save ." << fmt << ": " << err << "\n";
            return 8;
        }
        kobaltrak::ModuleDoc loader;
        if (!loader.LoadFromFile(outPath, err)) {
            std::cerr << "[TEST] FAIL reload ." << fmt << ": " << err << "\n";
            return 9;
        }
        int patIdx = 0;
        auto pv = loader.GetPatternSnapshot(patIdx);
        if (!pv.valid || pv.cells.empty() || pv.cells[0].note != 61) {
            std::cerr << "[TEST] FAIL round-trip note mismatch for ." << fmt << "\n";
            return 10;
        }
        std::cout << "[TEST] OK save/reload round-trip ." << fmt << " (title=\"" << loader.InternalTitle() << "\")\n";
    }

    // 3. Pattern Edit, Block Copy/Paste & Undo/Redo verification
    {
        kobaltrak::ModuleDoc ed;
        ed.NewModule("mptm");
        ed.EditCell(0, 0, 0, {61, 1, 1, 64, 0, 0});
        ed.EditCell(0, 1, 0, {65, 1, 1, 48, 0, 0});
        auto clip = ed.CopyBlock(0, 0, 0, 1, 0);
        ed.PasteBlock(0, 4, 1, clip);

        int p = 0;
        auto pv1 = ed.GetPatternSnapshot(p);
        if (pv1.cells[4 * pv1.numChannels + 1].note != 61 || pv1.cells[5 * pv1.numChannels + 1].note != 65) {
            std::cerr << "[TEST] FAIL pattern Copy/Paste mismatch\n";
            return 11;
        }
        ed.Undo(); // undoes entire PasteBlock atomically!
        auto pv2 = ed.GetPatternSnapshot(p);
        if (pv2.cells[4 * pv2.numChannels + 1].note != 0 || pv2.cells[5 * pv2.numChannels + 1].note != 0) {
            std::cerr << "[TEST] FAIL atomic Paste Undo\n";
            return 12;
        }
        ed.Redo();
        auto pv3 = ed.GetPatternSnapshot(p);
        if (pv3.cells[4 * pv3.numChannels + 1].note != 61 || pv3.cells[5 * pv3.numChannels + 1].note != 65) {
            std::cerr << "[TEST] FAIL atomic Paste Redo\n";
            return 13;
        }
        std::cout << "[TEST] OK Pattern Edit + Copy/Paste + atomic Undo/Redo verified.\n";
    }

    // 4. XM/MOD Effect F (Speed < 0x20 vs Tempo >= 0x20), Sample WAV save/load & Envelope edit verification
    {
        uint8_t fSpeed = kobaltrak::ModuleDoc::ResolveXmModEffectF(kobaltrak::ModuleDoc::ParseEffectChar('F', true), 0x06);
        uint8_t fTempo = kobaltrak::ModuleDoc::ResolveXmModEffectF(kobaltrak::ModuleDoc::ParseEffectChar('F', true), 0x80);
        if (fSpeed == 0 || fTempo == 0 || fSpeed == fTempo) {
            std::cerr << "[TEST] FAIL XM/MOD Effect F Speed/Tempo split check\n";
            return 14;
        }

        kobaltrak::ModuleDoc smpDoc;
        smpDoc.NewModule("mptm");
        std::string smpWav = (fs::path(dir) / "sample_rt.wav").string();
        std::string err;
        if (!smpDoc.SaveSampleToWav(1, smpWav, err) || !smpDoc.LoadSampleFromFile(1, smpWav, err)) {
            std::cerr << "[TEST] FAIL sample WAV save/load round-trip: " << err << "\n";
            return 15;
        }
        smpDoc.SetSamplePanning(1, 192);
        smpDoc.SetSampleLoopPoints(1, 16, 128);
        auto sv = smpDoc.GetSampleSnapshot(1, 128, 1.0f);
        if (sv.panning != 192 || sv.loopStart != 16 || sv.loopEnd != 128) {
            std::cerr << "[TEST] FAIL sample panning/loop point edit check\n";
            return 16;
        }

        smpDoc.CreateFirstInstrument();
        int idx = smpDoc.AddInstrumentEnvNode(1, 0, 24, 48);
        int idx2 = smpDoc.AddInstrumentEnvNode(1, 0, 48, 16);
        smpDoc.SetInstrumentNoteSample(1, 60, 1);
        auto iv = smpDoc.GetInstrumentSnapshot(1);
        if (idx < 0 || idx2 < 0 || iv.volEnv.nodes.size() < 2 || iv.keyboard[60] != 1) {
            std::cerr << "[TEST] FAIL instrument envelope/note-map edit check\n";
            return 17;
        }
        std::cout << "[TEST] OK XM/MOD Effect F, Sample WAV round-trip, loop/panning, and Instrument envelope/map verified.\n";
    }

    // 5. Pattern Workflow Tools (Transpose, Interpolate, Amplify, Clone) & Built-in DSP Plugin Parameter UI Test
    {
        kobaltrak::ModuleDoc pdoc;
        pdoc.NewModule("mptm");
        pdoc.EditCell(0, 0, 0, {61, 1, 1, 16, 0, 0});
        pdoc.EditCell(0, 4, 0, {65, 1, 1, 64, 0, 0});
        pdoc.TransposeBlock(0, 0, 0, 4, 0, 12);
        pdoc.InterpolateBlock(0, 0, 0, 4, 0, true, false);
        int pi = 0;
        auto pv = pdoc.GetPatternSnapshot(pi);
        if (pv.cells[0].note != 73 || pv.cells[2 * pv.numChannels].vol != 40) {
            std::cerr << "[TEST] FAIL Transpose/Interpolate check\n";
            return 18;
        }
        int cloned = pdoc.ClonePattern(0);
        if (cloned <= 0 || !pdoc.IsValidPattern(cloned)) {
            std::cerr << "[TEST] FAIL ClonePattern check\n";
            return 19;
        }

        // Load Built-in OpenMPT DMO Chorus into FX01, tweak parameter, route Ch 1 -> FX01, save & reload!
        std::string err;
        const auto& dsps = kobaltrak::PluginHost::BuiltInDspCatalog();
        if (dsps.empty() || !pdoc.LoadBuiltInPluginIntoSlot(1, dsps[0], err)) {
            std::cerr << "[TEST] FAIL built-in DSP load: " << err << "\n";
            return 20;
        }
        pdoc.SetChannelMixPlugin(0, 1);
        pdoc.SetPluginParameter(1, 0, 0.85f);
        auto det = pdoc.GetPluginSlotDetail(1);
        if (!det.active || det.params.size() < 5 || std::fabs(det.params[0].normalizedValue - 0.85f) > 0.02f) {
            std::cerr << "[TEST] FAIL built-in DSP parameter check\n";
            return 21;
        }
        std::string dspSave = (fs::path(dir) / "dsp_roundtrip.mptm").string();
        if (!pdoc.SaveToFile(dspSave, false, err)) {
            std::cerr << "[TEST] FAIL DSP mptm save: " << err << "\n";
            return 22;
        }
        kobaltrak::ModuleDoc pdocReload;
        if (!pdocReload.LoadFromFile(dspSave, err)) {
            std::cerr << "[TEST] FAIL DSP mptm reload: " << err << "\n";
            return 23;
        }
        auto det2 = pdocReload.GetPluginSlotDetail(1);
        if (!det2.active || det2.params.empty() || std::fabs(det2.params[0].normalizedValue - 0.85f) > 0.02f) {
            std::cerr << "[TEST] FAIL DSP parameter persistence after reload\n";
            return 24;
        }
        std::cout << "[TEST] OK Pattern Transpose/Interpolate/Clone & Built-in DSP hosting + parameter persistence verified.\n";
    }

    // 5b. Real-Time Audio Contention Stress Test & Cache Invalidation Verification
    {
        std::string stressSong;
        for (const auto& ex : examples) {
            if (ex.filename.find("Flourishing Magic") != std::string::npos) {
                stressSong = ex.fullPath;
                break;
            }
        }
        if (stressSong.empty() && !examples.empty()) stressSong = examples.front().fullPath;

        kobaltrak::ModuleDoc rtDoc;
        std::string err;
        if (stressSong.empty() || !rtDoc.LoadFromFile(stressSong, err)) {
            std::cerr << "[TEST] FAIL RT stress load: " << err << "\n";
            return 41;
        }

        // Prime UI snapshot caches once on load (mirrors UI frame 1 before pressing Play)
        int pat0 = rtDoc.FirstValidPattern();
        (void)rtDoc.GetTreeSnapshot();
        (void)rtDoc.GetPatternSnapshot(pat0);
        (void)rtDoc.GetGeneralSnapshot();
        (void)rtDoc.GetSampleSnapshot(1, 512, 1.0f);
        (void)rtDoc.GetInstrumentSnapshot(1);
        (void)rtDoc.InspectPluginSlots();
        (void)rtDoc.DisplayFileName();
        (void)rtDoc.InternalTitle();

        rtDoc.PlayFromStart();
        rtDoc.ResetAudioDropoutCount();

        std::atomic<bool> stopAudio{false};
        std::atomic<uint64_t> audioCallbacks{0};
        std::atomic<float> audioPeak{0.0f};

        std::thread audioThread([&]() {
            std::vector<float> buf(256 * 2, 0.0f);
            auto nextTick = std::chrono::steady_clock::now();
            while (!stopAudio.load(std::memory_order_acquire)) {
                rtDoc.RenderAudio(buf.data(), 256, 48000);
                audioCallbacks.fetch_add(1, std::memory_order_relaxed);
                float pk = 0.0f;
                for (float v : buf) pk = std::max(pk, std::fabs(v));
                float prev = audioPeak.load(std::memory_order_relaxed);
                if (pk > prev) audioPeak.store(pk, std::memory_order_relaxed);
                nextTick += std::chrono::milliseconds(5);
                std::this_thread::sleep_until(nextTick);
            }
        });

        // Hammer ALL UI read paths at 120+ Hz for ~1.2 seconds while audio thread runs every 5 ms
        auto stressStart = std::chrono::steady_clock::now();
        uint64_t uiIters = 0;
        while (std::chrono::steady_clock::now() - stressStart < std::chrono::milliseconds(1200)) {
            auto snap = rtDoc.GetSnapshot();
            int pQuery = pat0;
            (void)rtDoc.GetTreeSnapshot();
            (void)rtDoc.GetPatternSnapshot(pQuery);
            (void)rtDoc.GetGeneralSnapshot();
            (void)rtDoc.GetSampleSnapshot(1, 512, 1.0f);
            (void)rtDoc.GetInstrumentSnapshot(1);
            (void)rtDoc.InspectPluginSlots();
            (void)rtDoc.DisplayFileName();
            (void)rtDoc.InternalTitle();
            (void)rtDoc.HasOpenPluginNativeGui();
            (void)rtDoc.IsValidPattern(snap.currentPattern);
            rtDoc.IdlePlugins();
            ++uiIters;
            std::this_thread::sleep_for(std::chrono::milliseconds(6));
        }

        const uint64_t uiHammerDropouts = rtDoc.AudioDropoutCount();
        if (uiHammerDropouts != 0 || audioCallbacks.load() < 180 || uiIters < 120 || audioPeak.load() <= 0.0001f) {
            stopAudio.store(true, std::memory_order_release);
            audioThread.join();
            std::cerr << "[TEST] FAIL RT UI-hammer stress: dropouts=" << uiHammerDropouts
                      << " callbacks=" << audioCallbacks.load()
                      << " uiIters=" << uiIters
                      << " peak=" << audioPeak.load() << "\n";
            return 42;
        }

        // StartAsyncExport (WAV) while simulated audio thread is running!
        std::string rtWav = (fs::path(dir) / "rt_async_export.wav").string();
        kobaltrak::ExportOptions rtEo;
        rtEo.format = kobaltrak::ExportFormat::WAV_16;
        rtEo.sampleRate = 48000;
        rtEo.loopCount = 0;
        if (!rtDoc.StartAsyncExport(rtWav, rtEo)) {
            stopAudio.store(true, std::memory_order_release);
            audioThread.join();
            std::cerr << "[TEST] FAIL StartAsyncExport during playback\n";
            return 43;
        }
        auto expDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (rtDoc.IsExporting() && std::chrono::steady_clock::now() < expDeadline) {
            (void)rtDoc.GetSnapshot();
            (void)rtDoc.ExportProgress();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const uint64_t afterExportDropouts = rtDoc.AudioDropoutCount();
        if (rtDoc.IsExporting() || !rtDoc.ExportLastSucceeded() || fs::file_size(rtWav, ec) < 4096 || afterExportDropouts != 0) {
            rtDoc.CancelAsyncExport();
            stopAudio.store(true, std::memory_order_release);
            audioThread.join();
            std::cerr << "[TEST] FAIL RT async export: stillExporting=" << rtDoc.IsExporting()
                      << " ok=" << rtDoc.ExportLastSucceeded()
                      << " dropouts=" << afterExportDropouts
                      << " msg=" << rtDoc.ExportStatusMessage() << "\n";
            return 44;
        }

        // SaveToFile while simulated audio thread is running (disk I/O completely outside m_mutex)
        std::string rtSavePath = (fs::path(dir) / "rt_live_save.mptm").string();
        auto saveT0 = std::chrono::steady_clock::now();
        bool saveOk = rtDoc.SaveToFile(rtSavePath, false, err);
        auto saveMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - saveT0).count();
        const uint64_t afterSaveDropouts = rtDoc.AudioDropoutCount();

        stopAudio.store(true, std::memory_order_release);
        audioThread.join();
        rtDoc.Stop();

        if (!saveOk || fs::file_size(rtSavePath, ec) < 4096) {
            std::cerr << "[TEST] FAIL RT live SaveToFile: " << err << "\n";
            return 45;
        }
        if (afterSaveDropouts > 1) {
            std::cerr << "[TEST] FAIL RT live SaveToFile excessive dropouts=" << afterSaveDropouts << "\n";
            return 46;
        }

        // Cache invalidation correctness verification (every mutator must be visible on the very next call!)
        int pChk = 0;
        auto pvBefore = rtDoc.GetPatternSnapshot(pChk);
        const uint8_t origNote = pvBefore.cells[0].note;
        const uint8_t newNote = (origNote == 61) ? 65 : 61;
        rtDoc.EditCell(pChk, 0, 0, {newNote, 1, 1, 64, 0, 0});
        auto pvAfterEdit = rtDoc.GetPatternSnapshot(pChk);
        if (pvAfterEdit.cells[0].note != newNote) {
            std::cerr << "[TEST] FAIL cache invalidation after EditCell\n";
            return 47;
        }

        rtDoc.SetSampleName(1, "CacheInvalidatedSmp");
        auto svAfter = rtDoc.GetSampleSnapshot(1, 512, 1.0f);
        auto tvAfterSmp = rtDoc.GetTreeSnapshot();
        if (svAfter.name != "CacheInvalidatedSmp" || tvAfterSmp.samples.empty() || tvAfterSmp.samples[0] != "CacheInvalidatedSmp") {
            std::cerr << "[TEST] FAIL cache invalidation after SetSampleName\n";
            return 48;
        }

        rtDoc.SetInternalTitle("CacheInvalidatedTitle");
        auto gvAfterTitle = rtDoc.GetGeneralSnapshot();
        auto tvAfterTitle = rtDoc.GetTreeSnapshot();
        if (rtDoc.InternalTitle() != "CacheInvalidatedTitle" || gvAfterTitle.title != "CacheInvalidatedTitle" || tvAfterTitle.title != "CacheInvalidatedTitle") {
            std::cerr << "[TEST] FAIL cache invalidation after SetInternalTitle\n";
            return 49;
        }

        bool muteBefore = gvAfterTitle.channels[0].muted;
        rtDoc.ToggleChannelMute(0);
        auto pvAfterMute = rtDoc.GetPatternSnapshot(pChk);
        auto gvAfterMute = rtDoc.GetGeneralSnapshot();
        if (pvAfterMute.channelMuted[0] == muteBefore || gvAfterMute.channels[0].muted == muteBefore) {
            std::cerr << "[TEST] FAIL cache invalidation after ToggleChannelMute\n";
            return 50;
        }

        rtDoc.Undo();
        auto pvAfterUndo = rtDoc.GetPatternSnapshot(pChk);
        if (pvAfterUndo.cells[0].note != origNote) {
            std::cerr << "[TEST] FAIL cache invalidation after Undo\n";
            return 51;
        }
        rtDoc.Redo();
        auto pvAfterRedo = rtDoc.GetPatternSnapshot(pChk);
        if (pvAfterRedo.cells[0].note != newNote) {
            std::cerr << "[TEST] FAIL cache invalidation after Redo\n";
            return 52;
        }

        std::cout << "[TEST] OK RT contention stress (callbacks=" << audioCallbacks.load()
                  << ", uiIters=" << uiIters
                  << ", uiDropouts=" << uiHammerDropouts
                  << ", exportDropouts=" << afterExportDropouts
                  << ", saveDropouts=" << afterSaveDropouts
                  << ", saveMs=" << saveMs
                  << ") & cache invalidation verified.\n";
    }

    // 6. Optional Native CLAP / LV2 / VST3 Plugin Hosting End-to-End Test (when KOBALTRAK_TEST_PLUGINS_DIR is set)
    if (const char* testPlugDir = std::getenv("KOBALTRAK_TEST_PLUGINS_DIR"); testPlugDir && testPlugDir[0]) {
        kobaltrak::PluginHost testHost;
        kobaltrak::PluginHost::SetGlobalInstance(&testHost);
        auto found = testHost.ScanDirectorySync(testPlugDir);
        bool testedClap = false, testedLv2 = false, testedVst3 = false;

        for (const auto& pi : found) {
            kobaltrak::ModuleDoc ndoc;
            ndoc.NewModule("mptm");
            ndoc.ResizePattern(0, 16);
            std::string err;
            if (!ndoc.LoadNativePluginIntoSlot(1, pi, err)) {
                std::cerr << "[TEST] FAIL native plugin load (" << kobaltrak::PluginHost::FormatName(pi.format)
                          << " " << pi.name << "): " << err << "\n";
                return 25;
            }
            auto det = ndoc.GetPluginSlotDetail(1);
            if (!det.active || det.params.empty()) {
                std::cerr << "[TEST] FAIL native plugin detail/params missing for " << pi.name << "\n";
                return 26;
            }

            // Test parameter set + readback
            if (!ndoc.SetPluginParameter(1, 0, 0.75f)) {
                std::cerr << "[TEST] FAIL SetPluginParameter for " << pi.name << "\n";
                return 27;
            }
            auto detAfter = ndoc.GetPluginSlotDetail(1);
            if (std::fabs(detAfter.params[0].normalizedValue - 0.75f) > 0.05f) {
                std::cerr << "[TEST] FAIL parameter readback for " << pi.name
                          << " got=" << detAfter.params[0].normalizedValue << "\n";
                return 28;
            }

            // Route instrument to plugin synth and play notes!
            ndoc.CreateFirstInstrument();
            ndoc.SetInstrumentAllNoteSample(1, 0); // Pure synth plugin (zero sample fallback!)
            ndoc.SetInstrumentMixPlugin(1, 1);
            ndoc.SetInstrumentMidiChannel(1, 1);
            ndoc.EditCell(0, 0, 0, {61, 1, 1, 64, 0, 0}); // C-5 -> MIDI note 60
            ndoc.PlayFromStart();
            std::vector<float> audioBuf(16384 * 2, 0.0f);
            ndoc.RenderAudio(audioBuf.data(), 16384, 48000);
            ndoc.Stop();
            float peak = 0.0f;
            for (float v : audioBuf) peak = std::max(peak, std::fabs(v));
            if (peak <= 0.01f) {
                std::cerr << "[TEST] FAIL native plugin synth produced silence: "
                          << kobaltrak::PluginHost::FormatName(pi.format) << " " << pi.name << " (peak=" << peak << ")\n";
                return 29;
            }

            // Save .mptm -> reload -> verify native plugin auto-reloaded and parameter state persisted!
            std::string rtPath = (fs::path(dir) / (std::string("native_") + kobaltrak::PluginHost::FormatName(pi.format) + ".mptm")).string();
            if (!ndoc.SaveToFile(rtPath, false, err)) {
                std::cerr << "[TEST] FAIL native plugin save: " << err << "\n";
                return 30;
            }
            kobaltrak::ModuleDoc nReload;
            if (!nReload.LoadFromFile(rtPath, err)) {
                std::cerr << "[TEST] FAIL native plugin reload: " << err << "\n";
                return 31;
            }
            auto detReload = nReload.GetPluginSlotDetail(1);
            if (!detReload.active || detReload.params.empty() ||
                std::fabs(detReload.params[0].normalizedValue - 0.75f) > 0.05f) {
                std::cerr << "[TEST] FAIL native plugin state restore for " << pi.name
                          << " active=" << detReload.active << "\n";
                return 32;
            }

            // Offline WAV export with hosted native plugin active!
            kobaltrak::ExportOptions eo;
            eo.format = kobaltrak::ExportFormat::WAV_16;
            eo.sampleRate = 48000;
            eo.loopCount = 0;
            std::string wavOut = (fs::path(dir) / (std::string("native_") + kobaltrak::PluginHost::FormatName(pi.format) + ".wav")).string();
            if (!nReload.ExportAudio(wavOut, eo, err) || fs::file_size(wavOut, ec) < 4096) {
                std::cerr << "[TEST] FAIL native plugin WAV export: " << err << "\n";
                return 33;
            }

            std::cout << "[TEST] OK Native " << kobaltrak::PluginHost::FormatName(pi.format)
                      << " hosting (" << pi.name << "): synth peak=" << peak
                      << ", param=" << detReload.params[0].displayValue
                      << ", save/reload + WAV export verified.\n";

            if (pi.format == kobaltrak::PluginInfo::CLAP) testedClap = true;
            if (pi.format == kobaltrak::PluginInfo::LV2) testedLv2 = true;
            if (pi.format == kobaltrak::PluginInfo::VST3) testedVst3 = true;
        }
        kobaltrak::PluginHost::SetGlobalInstance(nullptr);
        if (!testedClap || !testedLv2 || !testedVst3) {
            std::cerr << "[TEST] FAIL missing native test plugins in " << testPlugDir
                      << " (clap=" << testedClap << " lv2=" << testedLv2 << " vst3=" << testedVst3 << ")\n";
            return 34;
        }
    }

    // 7. Optional Focused VST3 Recursive Scan + 48-byte Event ABI + IRunLoop Verification (when KOBALTRAK_TEST_VST3_DIR is set)
    if (const char* vst3Dir = std::getenv("KOBALTRAK_TEST_VST3_DIR"); vst3Dir && vst3Dir[0]) {
        kobaltrak::PluginHost vst3Host;
        kobaltrak::PluginHost::SetGlobalInstance(&vst3Host);
        auto found = vst3Host.ScanDirectorySync(vst3Dir);
        bool foundVst3 = false;
        for (const auto& pi : found) {
            if (pi.format != kobaltrak::PluginInfo::VST3) continue;
            foundVst3 = true;

            kobaltrak::ModuleDoc vdoc;
            vdoc.NewModule("mptm");
            vdoc.ResizePattern(0, 16);
            std::string err;
            if (!vdoc.LoadNativePluginIntoSlot(1, pi, err)) {
                std::cerr << "[TEST] FAIL VST3 ABI test load: " << err << "\n";
                kobaltrak::PluginHost::SetGlobalInstance(nullptr);
                return 35;
            }
            // Send NoteOn C-5 (MIDI 60, vel 110) and render audio -> verifies 48-byte Event ABI & stack guard!
            vdoc.PreviewPluginNote(1, 60, 110, true);
            std::vector<float> buf(4096 * 2, 0.0f);
            vdoc.RenderAudio(buf.data(), 4096, 48000);
            float peak = 0.0f;
            for (float v : buf) peak = std::max(peak, std::fabs(v));
            if (peak <= 0.05f) {
                std::cerr << "[TEST] FAIL VST3 ABI Event delivery/guard check (peak=" << peak << ")\n";
                kobaltrak::PluginHost::SetGlobalInstance(nullptr);
                return 36;
            }

            // Verify IPlugView + Steinberg::Linux::IRunLoop (FD poll + timer callbacks)
            auto det = vdoc.GetPluginSlotDetail(1);
            if (!det.hasNativeGui) {
                std::cerr << "[TEST] FAIL VST3 test plugin reported hasNativeGui=false\n";
                kobaltrak::PluginHost::SetGlobalInstance(nullptr);
                return 37;
            }
            if (!vdoc.OpenPluginNativeGui(1)) {
                std::cerr << "[TEST] FAIL OpenPluginNativeGui failed for VST3 IRunLoop test\n";
                kobaltrak::PluginHost::SetGlobalInstance(nullptr);
                return 38;
            }
            for (int tick = 0; tick < 20; ++tick) {
                vdoc.IdlePlugins();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            auto detAfterGui = vdoc.GetPluginSlotDetail(1);
            vdoc.ClosePluginNativeGui(1);
            // Convention for ABI test plugin: param 0 = Event ABI OK (1.0), param 1 = IRunLoop FD+Timer OK (1.0)
            if (detAfterGui.params.size() < 2 ||
                detAfterGui.params[0].normalizedValue < 0.99f ||
                detAfterGui.params[1].normalizedValue < 0.99f) {
                std::cerr << "[TEST] FAIL VST3 ABI/IRunLoop status params: p0="
                          << (detAfterGui.params.size() > 0 ? detAfterGui.params[0].normalizedValue : -1.0f)
                          << " p1="
                          << (detAfterGui.params.size() > 1 ? detAfterGui.params[1].normalizedValue : -1.0f)
                          << "\n";
                kobaltrak::PluginHost::SetGlobalInstance(nullptr);
                return 39;
            }
            std::cout << "[TEST] OK VST3 recursive scan + 48-byte Event ABI guard + IRunLoop FD & Timer verified ("
                      << pi.name << ", peak=" << peak << ").\n";
        }
        kobaltrak::PluginHost::SetGlobalInstance(nullptr);
        if (!foundVst3) {
            std::cerr << "[TEST] FAIL recursive VST3 scan did not discover any plugin in " << vst3Dir << "\n";
            return 40;
        }
    }

    std::cout << "[TEST] ALL SELF-TESTS PASSED.\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    // Ignore SIGPIPE so plugin helper IPC/socket disconnects or subprocess probes never kill the host
    std::signal(SIGPIPE, SIG_IGN);
    std::set_terminate([]() {
        if (auto eptr = std::current_exception()) {
            try {
                std::rethrow_exception(eptr);
            } catch (const std::exception& e) {
                std::cerr << "Kobaltrak: fatal unhandled exception: " << e.what() << "\n";
            } catch (...) {
                std::cerr << "Kobaltrak: fatal unhandled unknown exception.\n";
            }
        } else {
            std::cerr << "Kobaltrak: std::terminate called without active exception.\n";
        }
        std::cerr.flush();
        std::abort();
    });

    kobaltrak::AppPaths::Init(argc > 0 ? argv[0] : "kobaltrak");

    std::string screenshotPath;
    std::string openFilePath;
    std::string openDialogName;
    bool verifyExamples = false;
    bool runFullTests = false;
    std::string testOutDir;
    int initialTab = 1;
    int initW = 1360, initH = 840;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--probe-clap" && i + 1 < argc) {
            // Isolated out-of-process CLAP probe (never initializes SDL/GL/audio)
            return kobaltrak::PluginHost::RunSubprocessClapProbe(argv[++i]);
        } else if (arg == "--probe-vst3" && i + 1 < argc) {
            // Isolated out-of-process VST3 probe (never initializes SDL/GL/audio)
            return kobaltrak::PluginHost::RunSubprocessVst3Probe(argv[++i]);
        } else if (arg == "--probe-lv2" && i + 1 < argc) {
            // Isolated out-of-process LV2 probe (never initializes SDL/GL/audio)
            return kobaltrak::PluginHost::RunSubprocessLv2Probe(argv[++i]);
        } else if (arg == "--probe-audio" && i + 1 < argc) {
            // Isolated out-of-process SDL audio device enumeration (never glitches active playback)
            return kobaltrak::AudioEngine::RunSubprocessAudioProbe(argv[++i]);
        } else if (arg == "--screenshot" && i + 1 < argc) {
            screenshotPath = argv[++i];
        } else if (arg == "--size" && i + 1 < argc) {
            int w = 0, h = 0;
            if (std::sscanf(argv[++i], "%dx%d", &w, &h) == 2 && w >= 400 && h >= 300) {
                initW = w; initH = h;
            }
        } else if (arg == "--tab" && i + 1 < argc) {
            std::string t = argv[++i];
            if (t == "general") initialTab = 0;
            else if (t == "patterns") initialTab = 1;
            else if (t == "samples") initialTab = 2;
            else if (t == "instruments") initialTab = 3;
            else if (t == "comments") initialTab = 4;
            else if (t == "plugins") initialTab = 5;
            else if (t == "about") openDialogName = "about";
        } else if (arg == "--dialog" && i + 1 < argc) {
            openDialogName = argv[++i];
        } else if (arg == "--verify-examples") {
            verifyExamples = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') testOutDir = argv[++i];
        } else if (arg == "--run-tests") {
            runFullTests = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') testOutDir = argv[++i];
        } else if (arg == "--version") {
            std::cout << "Kobaltrak 1.32.12.00 (Native Linux x86-64 fork of OpenMPT 1.32.12.00, BSD 3-Clause)\n";
            return 0;
        } else if (!arg.empty() && arg[0] != '-') {
            openFilePath = arg;
        }
    }

    if (runFullTests) return RunSelfTests(testOutDir, true);
    if (verifyExamples) return RunSelfTests(testOutDir, false);

    // Prefer native Wayland when WAYLAND_DISPLAY is present unless user explicitly set SDL_VIDEODRIVER
    if (!std::getenv("SDL_VIDEODRIVER")) {
        const char* wl = std::getenv("WAYLAND_DISPLAY");
        if (wl && wl[0] != '\0') SDL_SetHint(SDL_HINT_VIDEODRIVER, "wayland,x11");
        else SDL_SetHint(SDL_HINT_VIDEODRIVER, "x11,wayland");
    }
    SDL_SetHint(SDL_HINT_VIDEO_WAYLAND_ALLOW_LIBDECOR, "1");
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");

    // Initialize Xlib thread safety and a non-fatal X11 error handler BEFORE SDL_Init
    // so plugins opening X11/XWayland connections never abort the host via _XDefaultError.
    kobaltrak::InitX11HostSafety();

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::cerr << "Kobaltrak: SDL_Init failed: " << SDL_GetError() << "\n";
        return 1;
    }

    const char* videoDriver = SDL_GetCurrentVideoDriver();
    std::string displayDriverStr = videoDriver ? videoDriver : "unknown";

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 16);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

    Uint32 winFlags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (!screenshotPath.empty()) {
        winFlags |= SDL_WINDOW_SKIP_TASKBAR;
    }

    SDL_Window* window = SDL_CreateWindow(
        "Kobaltrak",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        initW, initH,
        winFlags
    );
    if (!window) {
        std::cerr << "Kobaltrak: SDL_CreateWindow failed: " << SDL_GetError() << "\n";
        SDL_Quit();
        return 1;
    }
    ApplyWindowIcon(window);

    SDL_GLContext glCtx = SDL_GL_CreateContext(window);
    if (!glCtx) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        glCtx = SDL_GL_CreateContext(window);
    }
    if (!glCtx) {
        std::cerr << "Kobaltrak: SDL_GL_CreateContext failed: " << SDL_GetError() << "\n";
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    SDL_GL_MakeCurrent(window, glCtx);
    ResolveGlProcs();
    SDL_GL_SetSwapInterval(screenshotPath.empty() ? 1 : 0);
    // Keep non-fatal X11 error handling active even on Wayland or after SDL2 GLX/X11 init.
    kobaltrak::InstallNonFatalX11ErrorHandler();

    int winW = initW, winH = initH, drawW = initW, drawH = initH;
    SDL_GetWindowSize(window, &winW, &winH);
    SDL_GL_GetDrawableSize(window, &drawW, &drawH);
    float dpiScale = (winW > 0) ? (static_cast<float>(drawW) / static_cast<float>(winW)) : 1.0f;
    dpiScale = std::clamp(dpiScale, 1.0f, 3.0f);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    static std::string iniPath = kobaltrak::AppPaths::ConfigDir() + "/imgui.ini";
    io.IniFilename = iniPath.c_str();

    kobaltrak::theme::ApplyCatppuccinMochaBlue();

    kobaltrak::FontSet fonts;
    if (!kobaltrak::FontManager::LoadBundledGoogleSansFlex(dpiScale, fonts)) {
        std::cerr << "Kobaltrak WARNING: Failed to load bundled GoogleSansFlex.ttf at "
                  << kobaltrak::AppPaths::FontPath() << "\n";
    }

    ImGui_ImplSDL2_InitForOpenGL(window, glCtx);
    ImGui_ImplOpenGL3_Init("#version 130");

    // Initialize Kobaltrak subsystems (zero blocking in-process plugin dlopen at startup!)
    // Declare PluginHost BEFORE ModuleDoc so all live plugin instances are destroyed before PluginHost!
    kobaltrak::AppConfig cfg = kobaltrak::AppPaths::LoadConfig();
    kobaltrak::PluginHost plugins;
    kobaltrak::PluginHost::SetGlobalInstance(&plugins);
    plugins.LoadCache();
    if (screenshotPath.empty()) {
        plugins.StartAsyncScan();
    }
    kobaltrak::ModuleDoc doc;
    kobaltrak::AudioEngine audio;
    kobaltrak::MidiIO midi;
    const Uint32 midiWakeEvent = SDL_RegisterEvents(1);
    midi.SetWakeupCallback([midiWakeEvent]() {
        if (midiWakeEvent != static_cast<Uint32>(-1)) {
            SDL_Event ue{};
            ue.type = midiWakeEvent;
            SDL_PushEvent(&ue);
        }
    });

    kobaltrak::AudioSettings audioSettings{cfg.audioBackend, cfg.audioDevice, cfg.sampleRate, cfg.bufferFrames};
    audio.Start(audioSettings, [&doc](float* buf, int frames, int sr) {
        doc.RenderAudio(buf, frames, sr);
    });
    doc.SetMixerOptions(audio.CurrentSettings().sampleRate, cfg.interpolationFilter, cfg.stereoSeparation);

    if (!cfg.midiInputPort.empty() && cfg.midiInputPort != "None") {
        midi.OpenInput(cfg.midiBackend, cfg.midiInputPort);
    }

    kobaltrak::KobaltrakUI ui(doc, audio, midi, plugins, cfg, fonts, displayDriverStr, dpiScale);
    try {
        ui.LoadInitialModule(openFilePath);
    } catch (const std::exception& e) {
        std::cerr << "Kobaltrak: failed to load initial module: " << e.what() << "\n";
    } catch (...) {
        std::cerr << "Kobaltrak: failed to load initial module (unknown exception).\n";
    }
    ui.SetInitialTab(initialTab);
    if (!openDialogName.empty()) ui.OpenDialogByName(openDialogName);

    std::string lastWinTitle;
    bool running = true;
    int frameCount = 0;
    Uint64 lastActivityTicks = SDL_GetTicks64();

    while (running) {
        SDL_Event ev;
        bool hadEvent = false;
        while (SDL_PollEvent(&ev)) {
            hadEvent = true;
            ImGui_ImplSDL2_ProcessEvent(&ev);
            if (ev.type == SDL_QUIT) {
                ui.RequestClose();
            } else if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE &&
                       ev.window.windowID == SDL_GetWindowID(window)) {
                ui.RequestClose();
            } else if (ev.type == SDL_DROPFILE && ev.drop.file) {
                ui.RequestOpenModule(ev.drop.file);
                SDL_free(ev.drop.file);
            }
        }
        if (hadEvent) lastActivityTicks = SDL_GetTicks64();

        // Idle/minimized CPU hygiene with sub-millisecond event-driven MIDI wakeups
        if (screenshotPath.empty()) {
            Uint32 flags = SDL_GetWindowFlags(window);
            bool minimized = (flags & SDL_WINDOW_MINIMIZED) != 0;
            bool activePlayback = doc.GetSnapshot().playing || doc.IsExporting() || plugins.IsScanning();
            bool hasOpenPluginGui = doc.HasOpenPluginNativeGui();
            if (minimized) {
                if (hasOpenPluginGui) {
                    doc.IdlePlugins();
                    SDL_WaitEventTimeout(nullptr, 8);
                } else {
                    SDL_WaitEventTimeout(nullptr, 100);
                }
                continue;
            }
            if (!hadEvent && !activePlayback && (SDL_GetTicks64() - lastActivityTicks) > 400) {
                int sleepMs = (midi.IsOpen() && midi.IsJackBackend()) ? 2
                            : (hasOpenPluginGui ? 8 : 40);
                SDL_WaitEventTimeout(nullptr, sleepMs);
            }
        }

        SDL_GetWindowSize(window, &winW, &winH);
        SDL_GL_GetDrawableSize(window, &drawW, &drawH);

        // Live HiDPI scale change handling (e.g. moving window between 100% and 200% displays)
        if (winW > 0 && drawW > 0) {
            float newScale = std::clamp(static_cast<float>(drawW) / static_cast<float>(winW), 1.0f, 3.0f);
            if (std::fabs(newScale - dpiScale) > 0.05f) {
                dpiScale = newScale;
                ImGui_ImplOpenGL3_DestroyFontsTexture();
                kobaltrak::FontManager::LoadBundledGoogleSansFlex(dpiScale, fonts);
                ImGui_ImplOpenGL3_CreateFontsTexture();
                ui.SetDpiScale(dpiScale);
            }
        }

        std::string desiredTitle = ui.DesiredWindowTitle();
        if (desiredTitle != lastWinTitle) {
            SDL_SetWindowTitle(window, desiredTitle.c_str());
            lastWinTitle = desiredTitle;
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        try {
            if (!ui.DrawFrame(winW, winH)) {
                running = false;
            }
        } catch (const std::exception& e) {
            std::cerr << "Kobaltrak: caught exception in UI frame: " << e.what() << "\n";
        } catch (...) {
            std::cerr << "Kobaltrak: caught unknown exception in UI frame.\n";
        }

        ImGui::Render();
        if (fn_glViewport) fn_glViewport(0, 0, drawW, drawH);
        if (fn_glClearColor) fn_glClearColor(0x1e / 255.0f, 0x1e / 255.0f, 0x2e / 255.0f, 1.0f);
        if (fn_glClear) fn_glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        ++frameCount;
        if (!screenshotPath.empty() && frameCount >= 120) {
            if (fn_glFinish) fn_glFinish();
            bool ok = SaveFramebufferPng(screenshotPath, drawW, drawH);
            std::cout << "[SCREENSHOT] " << (ok ? "Saved " : "Failed ") << screenshotPath
                      << " (" << drawW << "x" << drawH << ", driver=" << displayDriverStr
                      << ", googleSansFlex=" << (fonts.loadedGoogleSansFlex ? "ok" : "fail")
                      << ", tnum=" << (fonts.tnumActive ? "on" : "off") << ")\n";
            running = false;
        }

        SDL_GL_SwapWindow(window);
    }

    audio.Stop();
    midi.Close();
    doc.Stop();
    kobaltrak::PluginHost::SetGlobalInstance(nullptr);
    kobaltrak::AppPaths::SaveConfig(cfg);

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();

    SDL_GL_DeleteContext(glCtx);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
