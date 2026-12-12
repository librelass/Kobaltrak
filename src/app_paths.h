#pragma once

#include <string>
#include <vector>

namespace kobaltrak {

struct AppConfig {
    std::string audioBackend = "PipeWire"; // "PipeWire", "JACK", "ALSA"
    std::string audioDevice = "Default";
    int sampleRate = 48000;
    int bufferFrames = 256;
    int interpolationFilter = 8; // OpenMPT cubic/sinc default
    int stereoSeparation = 100;  // 0..200
    std::string midiBackend = "ALSA Sequencer"; // "ALSA Sequencer", "PipeWire MIDI", "JACK MIDI"
    std::string midiInputPort = "None";
    bool showTreeView = true;
    bool showMainToolbar = true;
    bool followSong = true;
    bool loopSong = true;
    int editStep = 1;
    int baseOctave = 4;
    float treeWidth = 236.0f;
    std::vector<std::string> recentFiles;
};

class AppPaths {
public:
    static void Init(const char* argv0);

    // Writable XDG user directories (never inside $APPDIR!)
    static std::string ConfigDir();   // ~/.config/kobaltrak
    static std::string DataDir();     // ~/.local/share/kobaltrak
    static std::string CacheDir();    // ~/.cache/kobaltrak
    static std::string ConfigFile();  // ~/.config/kobaltrak/kobaltrak.cfg

    // Read-only bundled resource directories
    static std::string ResourceDir();
    static std::string FontPath();         // GoogleSansFlex.ttf
    static std::string FontLicensePath();  // OFL.txt
    static std::string LicensePath();      // LICENSE
    static std::string ExampleSongsDir();  // ExampleSongs/
    static std::string IconPath();         // org.kobaltrak.Kobaltrak.png

    static bool IsInsideAppDir(const std::string& path);

    static AppConfig LoadConfig();
    static void SaveConfig(const AppConfig& cfg);
};

} // namespace kobaltrak
