#include "app_paths.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>
#include <limits.h>

namespace fs = std::filesystem;

namespace kobaltrak {

namespace {
std::string g_exeDir;
std::string g_appDir;
std::string g_resourceDir;

std::string GetEnvOr(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    if (v && v[0] != '\0') return std::string(v);
    return fallback;
}

std::string HomeDir() {
    return GetEnvOr("HOME", "/tmp");
}

void EnsureDir(const std::string& p) {
    std::error_code ec;
    fs::create_directories(p, ec);
}
} // namespace

void AppPaths::Init(const char* argv0) {
    char buf[PATH_MAX] = {};
    ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len > 0) {
        buf[len] = '\0';
        g_exeDir = fs::path(buf).parent_path().string();
    } else if (argv0) {
        std::error_code ec;
        g_exeDir = fs::weakly_canonical(fs::path(argv0), ec).parent_path().string();
    }

    const char* appdir = std::getenv("APPDIR");
    if (appdir && appdir[0] != '\0') {
        g_appDir = appdir;
    }

    // Locate read-only bundled resources
    std::vector<std::string> candidates;
    if (!g_appDir.empty()) {
        candidates.push_back(g_appDir + "/usr/share/kobaltrak");
    }
    if (!g_exeDir.empty()) {
        candidates.push_back(g_exeDir + "/../share/kobaltrak");
        candidates.push_back(g_exeDir + "/assets");
        candidates.push_back(g_exeDir + "/../assets");
    }
    candidates.push_back("./assets");
    candidates.push_back("./app/assets");

    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::exists(fs::path(c) / "fonts" / "GoogleSansFlex.ttf", ec)) {
            g_resourceDir = fs::weakly_canonical(c, ec).string();
            break;
        }
    }
    if (g_resourceDir.empty()) {
        g_resourceDir = candidates.front();
    }

    // Ensure XDG user directories exist (never inside $APPDIR)
    EnsureDir(ConfigDir());
    EnsureDir(DataDir());
    EnsureDir(CacheDir());
}

std::string AppPaths::ConfigDir() {
    std::string base = GetEnvOr("XDG_CONFIG_HOME", HomeDir() + "/.config");
    return base + "/kobaltrak";
}

std::string AppPaths::DataDir() {
    std::string base = GetEnvOr("XDG_DATA_HOME", HomeDir() + "/.local/share");
    return base + "/kobaltrak";
}

std::string AppPaths::CacheDir() {
    std::string base = GetEnvOr("XDG_CACHE_HOME", HomeDir() + "/.cache");
    return base + "/kobaltrak";
}

std::string AppPaths::ConfigFile() {
    return ConfigDir() + "/kobaltrak.cfg";
}

std::string AppPaths::ResourceDir() {
    return g_resourceDir;
}

std::string AppPaths::FontPath() {
    return g_resourceDir + "/fonts/GoogleSansFlex.ttf";
}

std::string AppPaths::FontLicensePath() {
    return g_resourceDir + "/fonts/OFL.txt";
}

std::string AppPaths::LicensePath() {
    std::error_code ec;
    std::string p = g_resourceDir + "/LICENSE";
    if (fs::exists(p, ec)) return p;
    std::string p2 = fs::path(g_resourceDir).parent_path().string() + "/LICENSE";
    if (fs::exists(p2, ec)) return p2;
    return p;
}

std::string AppPaths::ExampleSongsDir() {
    return g_resourceDir + "/ExampleSongs";
}

std::string AppPaths::IconPath() {
    std::error_code ec;
    if (!g_appDir.empty()) {
        std::string p = g_appDir + "/org.kobaltrak.Kobaltrak.png";
        if (fs::exists(p, ec)) return p;
    }
    std::string p1 = g_resourceDir + "/icon/org.kobaltrak.Kobaltrak.png";
    if (fs::exists(p1, ec)) return p1;
    std::string p2 = fs::path(g_resourceDir).parent_path().string() + "/icons/hicolor/256x256/apps/org.kobaltrak.Kobaltrak.png";
    if (fs::exists(p2, ec)) return p2;
    return p1;
}

bool AppPaths::IsInsideAppDir(const std::string& path) {
    if (g_appDir.empty()) return false;
    return path.rfind(g_appDir, 0) == 0;
}

AppConfig AppPaths::LoadConfig() {
    AppConfig cfg;
    std::ifstream in(ConfigFile());
    if (!in.is_open()) return cfg;
    std::string line;
    while (std::getline(in, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (k == "audio_backend") cfg.audioBackend = v;
        else if (k == "audio_device") cfg.audioDevice = v;
        else if (k == "sample_rate") cfg.sampleRate = std::atoi(v.c_str());
        else if (k == "buffer_frames") cfg.bufferFrames = std::atoi(v.c_str());
        else if (k == "interpolation_filter") cfg.interpolationFilter = std::atoi(v.c_str());
        else if (k == "stereo_separation") cfg.stereoSeparation = std::atoi(v.c_str());
        else if (k == "midi_backend") cfg.midiBackend = v;
        else if (k == "midi_input_port") cfg.midiInputPort = v;
        else if (k == "show_tree_view") cfg.showTreeView = (v == "1");
        else if (k == "show_main_toolbar") cfg.showMainToolbar = (v == "1");
        else if (k == "follow_song") cfg.followSong = (v == "1");
        else if (k == "loop_song") cfg.loopSong = (v == "1");
        else if (k == "edit_step") cfg.editStep = std::atoi(v.c_str());
        else if (k == "base_octave") cfg.baseOctave = std::atoi(v.c_str());
        else if (k == "tree_width") cfg.treeWidth = static_cast<float>(std::atof(v.c_str()));
        else if (k == "recent") {
            if (!v.empty() && cfg.recentFiles.size() < 12) cfg.recentFiles.push_back(v);
        }
    }
    if (cfg.audioBackend.empty() || cfg.audioBackend == "PipeWire / PulseAudio" || cfg.audioBackend == "PulseAudio") {
        cfg.audioBackend = "PipeWire";
    }
    if (cfg.sampleRate < 8000 || cfg.sampleRate > 192000) cfg.sampleRate = 48000;
    if (cfg.bufferFrames < 64 || cfg.bufferFrames > 4096) cfg.bufferFrames = 256;
    return cfg;
}

void AppPaths::SaveConfig(const AppConfig& cfg) {
    std::string path = ConfigFile();
    if (IsInsideAppDir(path)) return; // Strict read-only AppDir guard
    EnsureDir(ConfigDir());
    std::ofstream out(path);
    if (!out.is_open()) return;
    out << "audio_backend=" << cfg.audioBackend << "\n";
    out << "audio_device=" << cfg.audioDevice << "\n";
    out << "sample_rate=" << cfg.sampleRate << "\n";
    out << "buffer_frames=" << cfg.bufferFrames << "\n";
    out << "interpolation_filter=" << cfg.interpolationFilter << "\n";
    out << "stereo_separation=" << cfg.stereoSeparation << "\n";
    out << "midi_backend=" << cfg.midiBackend << "\n";
    out << "midi_input_port=" << cfg.midiInputPort << "\n";
    out << "show_tree_view=" << (cfg.showTreeView ? 1 : 0) << "\n";
    out << "show_main_toolbar=" << (cfg.showMainToolbar ? 1 : 0) << "\n";
    out << "follow_song=" << (cfg.followSong ? 1 : 0) << "\n";
    out << "loop_song=" << (cfg.loopSong ? 1 : 0) << "\n";
    out << "edit_step=" << cfg.editStep << "\n";
    out << "base_octave=" << cfg.baseOctave << "\n";
    out << "tree_width=" << static_cast<int>(cfg.treeWidth) << "\n";
    for (const auto& r : cfg.recentFiles) {
        out << "recent=" << r << "\n";
    }
}

} // namespace kobaltrak
