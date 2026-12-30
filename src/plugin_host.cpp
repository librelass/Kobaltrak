#include "plugin_host.h"
#include "app_paths.h"
#include "plugin_instances.h"
#include "plugin_abi/lv2_abi.h"
#include "plugin_abi/vst3_abi.h"

#include <clap/clap.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace kobaltrak {

namespace {

std::atomic<PluginHost*> g_pluginHost{nullptr};

std::string HomeDir() {
    const char* h = std::getenv("HOME");
    return (h && h[0]) ? std::string(h) : "/tmp";
}

std::string SelfExePath() {
    char buf[PATH_MAX] = {};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    return (n > 0) ? std::string(buf, static_cast<size_t>(n)) : std::string();
}

std::string SanitizeTab(std::string s) {
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
}

std::string BytesToHex16(const char bytes[16]) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out(32, '0');
    for (int i = 0; i < 16; ++i) {
        unsigned char b = static_cast<unsigned char>(bytes[i]);
        out[i * 2]     = kHex[(b >> 4) & 0xF];
        out[i * 2 + 1] = kHex[b & 0xF];
    }
    return out;
}

bool RunIsolatedChildProbe(const std::string& selfExe, const char* flag, const std::string& targetPath,
                           std::atomic<bool>& cancelFlag, std::string& outCaptured) {
    outCaptured.clear();
    int pipefd[2];
    if (pipe(pipefd) != 0) return false;
    pid_t pid = fork();
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execl(selfExe.c_str(), selfExe.c_str(), flag, targetPath.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    } else if (pid > 0) {
        close(pipefd[1]);
        fcntl(pipefd[0], F_SETFL, O_NONBLOCK);

        char buf[512];
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
        bool aborted = false;

        while (true) {
            if (cancelFlag.load(std::memory_order_acquire)) {
                aborted = true;
                break;
            }
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                aborted = true;
                break;
            }
            int remainMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            pollfd pfd{pipefd[0], POLLIN, 0};
            int pr = poll(&pfd, 1, std::min(remainMs, 50));
            if (pr > 0) {
                ssize_t r = read(pipefd[0], buf, sizeof(buf));
                if (r > 0) {
                    outCaptured.append(buf, static_cast<size_t>(r));
                    continue;
                }
                if (r == 0) break;
                if (errno != EAGAIN && errno != EWOULDBLOCK) break;
            } else if (pr < 0 && errno != EINTR) {
                break;
            }
        }
        close(pipefd[0]);

        if (aborted) kill(pid, SIGKILL);
        int status = 0;
        waitpid(pid, &status, 0);
        return (!aborted && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    close(pipefd[0]);
    close(pipefd[1]);
    return false;
}

constexpr uint32_t MakeMagicLE(const char s[4]) {
    return uint32_t(uint8_t(s[0])) | (uint32_t(uint8_t(s[1])) << 8) |
           (uint32_t(uint8_t(s[2])) << 16) | (uint32_t(uint8_t(s[3])) << 24);
}

} // namespace

PluginHost::PluginHost() = default;

PluginHost::~PluginHost() {
    if (g_pluginHost.load(std::memory_order_acquire) == this) {
        g_pluginHost.store(nullptr, std::memory_order_release);
    }
    CancelScan();
    if (m_worker.joinable()) m_worker.join();
}

void PluginHost::SetGlobalInstance(PluginHost* host) {
    g_pluginHost.store(host, std::memory_order_release);
}

PluginHost* PluginHost::GlobalInstance() {
    return g_pluginHost.load(std::memory_order_acquire);
}

void PluginHost::CancelScan() {
    m_cancel.store(true, std::memory_order_release);
}

const char* PluginHost::FormatName(PluginInfo::Format fmt) {
    switch (fmt) {
        case PluginInfo::CLAP: return "CLAP";
        case PluginInfo::LV2:  return "LV2";
        case PluginInfo::VST3: return "VST3";
        case PluginInfo::BuiltInDsp: return "DSP";
        case PluginInfo::WindowsUnsupported: return "WIN";
    }
    return "Unknown";
}

const std::vector<BuiltInDspInfo>& PluginHost::BuiltInDspCatalog() {
    // Exact OpenMPT 1.32.12.00 built-in DSP / DMO emulation IDs from PluginManager.cpp (kDmoMagic = 'DXMO' = 0x44584D4F)
    static const std::vector<BuiltInDspInfo> kList = {
        {"Chorus",               "Chorus",               "Modulation", 0x44584D4F, 0xEFE6629C},
        {"Compressor",           "Compressor",           "Dynamics",   0x44584D4F, 0xEF011F79},
        {"Distortion",           "Distortion",           "Drive",      0x44584D4F, 0xEF114C90},
        {"Echo",                 "Echo",                 "Delay",      0x44584D4F, 0xEF3E932C},
        {"Flanger",              "Flanger",              "Modulation", 0x44584D4F, 0xEFCA3D92},
        {"Gargle",               "Gargle",               "Modulation", 0x44584D4F, 0xDAFD8210},
        {"I3DL2Reverb",          "I3DL2Reverb",          "Reverb",     0x44584D4F, 0xEF985E71},
        {"ParamEq",              "ParamEq",              "EQ",         0x44584D4F, 0x120CED89},
        {"WavesReverb",          "WavesReverb",          "Reverb",     0x44584D4F, 0x87FC0268},
        {"DigiBooster Pro Echo", "DigiBooster Pro Echo", "Delay",      MakeMagicLE("DBM0"), MakeMagicLE("Echo")},
        {"LFO",                  "LFO",                  "Modulator",  MakeMagicLE("OMPT"), MakeMagicLE("LFO ")},
        {"SymMOD Echo",          "SymMOD Echo",          "Delay",      MakeMagicLE("SymM"), MakeMagicLE("Echo")},
    };
    return kList;
}

std::vector<PluginInfo> PluginHost::DiscoveredPlugins() const {
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_plugins;
}

void PluginHost::RegisterPlugins(const std::vector<PluginInfo>& extras) {
    std::lock_guard<std::mutex> lk(m_mutex);
    for (const auto& p : extras) {
        auto it = std::find_if(m_plugins.begin(), m_plugins.end(), [&](const PluginInfo& existing) {
            return existing.format == p.format && existing.id == p.id && existing.path == p.path;
        });
        if (it == m_plugins.end()) m_plugins.push_back(p);
    }
}

bool PluginHost::FindPluginByIdOrPath(PluginInfo::Format fmt, const std::string& id,
                                      const std::string& pathHint, PluginInfo& out) const {
    std::lock_guard<std::mutex> lk(m_mutex);
    for (const auto& p : m_plugins) {
        if (p.format == fmt && !id.empty() && p.id == id) {
            out = p;
            return true;
        }
    }
    for (const auto& p : m_plugins) {
        if (p.format == fmt && !pathHint.empty() && p.path == pathHint) {
            out = p;
            return true;
        }
    }
    return false;
}

void PluginHost::LoadCache() {
    std::string cacheFile = AppPaths::CacheDir() + "/plugins.cache";
    std::ifstream in(cacheFile);
    if (!in.is_open()) return;
    std::vector<PluginInfo> loaded;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ss(line);
        std::string fmtS, id, name, vendor, ver, path, instS;
        if (!std::getline(ss, fmtS, '\t')) continue;
        if (!std::getline(ss, id, '\t')) continue;
        if (!std::getline(ss, name, '\t')) continue;
        if (!std::getline(ss, vendor, '\t')) continue;
        if (!std::getline(ss, ver, '\t')) continue;
        if (!std::getline(ss, path, '\t')) continue;
        std::getline(ss, instS, '\t');
        PluginInfo pi;
        if (fmtS == "CLAP") pi.format = PluginInfo::CLAP;
        else if (fmtS == "LV2") pi.format = PluginInfo::LV2;
        else if (fmtS == "VST3") {
            // Discard legacy unprobed fallback VST3 entries from older cache files
            if (id.rfind("vst3://", 0) == 0) continue;
            pi.format = PluginInfo::VST3;
        } else continue;
        pi.id = id; pi.name = name; pi.vendor = vendor;
        pi.version = ver; pi.path = path;
        pi.isInstrument = (instS == "1");
        std::error_code ec;
        if (!fs::exists(pi.path, ec)) continue;
        loaded.push_back(std::move(pi));
    }
    std::lock_guard<std::mutex> lk(m_mutex);
    m_plugins = std::move(loaded);
}

void PluginHost::SaveCache(const std::vector<PluginInfo>& list) {
    std::string cacheFile = AppPaths::CacheDir() + "/plugins.cache";
    if (AppPaths::IsInsideAppDir(cacheFile)) return;
    std::ofstream out(cacheFile, std::ios::trunc);
    if (!out.is_open()) return;
    for (const auto& p : list) {
        out << FormatName(p.format) << '\t'
            << SanitizeTab(p.id) << '\t'
            << SanitizeTab(p.name) << '\t'
            << SanitizeTab(p.vendor) << '\t'
            << SanitizeTab(p.version) << '\t'
            << SanitizeTab(p.path) << '\t'
            << (p.isInstrument ? '1' : '0') << '\n';
    }
}

void PluginHost::StartAsyncScan() {
    if (m_scanning.exchange(true)) return;
    if (m_worker.joinable()) m_worker.join();
    m_cancel.store(false, std::memory_order_release);
    m_worker = std::thread(&PluginHost::ScanWorker, this);
}

std::vector<PluginInfo> PluginHost::ScanDirectorySync(const std::string& dir) {
    std::vector<PluginInfo> found;
    m_cancel.store(false, std::memory_order_release);
    ScanClapDirIsolated(dir, found);
    ScanLv2Dir(dir, found);
    ScanVst3DirIsolated(dir, found);
    RegisterPlugins(found);
    return found;
}

void PluginHost::ScanWorker() {
    struct ScanReset {
        std::atomic<bool>& flag;
        ~ScanReset() { flag.store(false, std::memory_order_release); }
    } resetGuard{m_scanning};

    try {
        std::vector<PluginInfo> found;
        std::string home = HomeDir();
        for (const auto& d : {home + "/.clap", std::string("/usr/lib/clap"), std::string("/usr/lib64/clap"), std::string("/usr/local/lib/clap")}) {
            if (m_cancel.load(std::memory_order_acquire)) break;
            ScanClapDirIsolated(d, found);
        }
        for (const auto& d : {home + "/.lv2", std::string("/usr/lib/lv2"), std::string("/usr/lib64/lv2"), std::string("/usr/local/lib/lv2")}) {
            if (m_cancel.load(std::memory_order_acquire)) break;
            ScanLv2Dir(d, found);
        }
        for (const auto& d : {home + "/.vst3", std::string("/usr/lib/vst3"), std::string("/usr/lib64/vst3"), std::string("/usr/local/lib/vst3")}) {
            if (m_cancel.load(std::memory_order_acquire)) break;
            ScanVst3DirIsolated(d, found);
        }
        if (!m_cancel.load(std::memory_order_acquire)) {
            SaveCache(found);
            std::lock_guard<std::mutex> lk(m_mutex);
            m_plugins = std::move(found);
        }
    } catch (...) {
        // Never allow background plugin scanning exceptions to terminate the app
    }
}

int PluginHost::RunSubprocessClapProbe(const std::string& path) {
    try {
        void* handle = dlopen(path.c_str(), RTLD_LAZY | RTLD_LOCAL);
        if (!handle) return 1;
        auto* entry = static_cast<const clap_plugin_entry_t*>(dlsym(handle, "clap_entry"));
        if (entry && entry->init && entry->get_factory && entry->init(path.c_str())) {
            auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
            if (factory && factory->get_plugin_count && factory->get_plugin_descriptor) {
                uint32_t cnt = std::min<uint32_t>(factory->get_plugin_count(factory), 4096u);
                for (uint32_t i = 0; i < cnt; ++i) {
                    const clap_plugin_descriptor_t* desc = factory->get_plugin_descriptor(factory, i);
                    if (!desc) continue;
                    bool isInst = false;
                    if (desc->features) {
                        for (const char* const* f = desc->features; *f; ++f) {
                            if (std::string(*f) == CLAP_PLUGIN_FEATURE_INSTRUMENT) isInst = true;
                        }
                    }
                    std::cout << "CLAP\t"
                              << SanitizeTab(desc->id ? desc->id : "") << '\t'
                              << SanitizeTab(desc->name ? desc->name : fs::path(path).stem().string()) << '\t'
                              << SanitizeTab(desc->vendor ? desc->vendor : "") << '\t'
                              << SanitizeTab(desc->version ? desc->version : "") << '\t'
                              << (isInst ? "1" : "0") << '\n';
                }
            }
            std::cout.flush();
            if (entry->deinit) entry->deinit();
        }
        dlclose(handle);
        return 0;
    } catch (...) {
        return 99;
    }
}

int PluginHost::RunSubprocessLv2Probe(const std::string& lv2SoPath) {
    try {
        void* handle = dlopen(lv2SoPath.c_str(), RTLD_LAZY | RTLD_LOCAL);
        if (!handle) return 1;
        auto fn = reinterpret_cast<LV2_Descriptor_Function>(dlsym(handle, "lv2_descriptor"));
        if (!fn) {
            dlclose(handle);
            return 2;
        }
        for (uint32_t idx = 0; idx < 4096u; ++idx) {
            const LV2_Descriptor* d = fn(idx);
            if (!d) break;
            if (d->URI && d->URI[0] && d->instantiate && d->connect_port && d->run) {
                std::cout << "LV2\t" << SanitizeTab(d->URI) << '\n';
            }
        }
        std::cout.flush();
        dlclose(handle);
        return 0;
    } catch (...) {
        return 99;
    }
}

int PluginHost::RunSubprocessVst3Probe(const std::string& vst3SoPath) {
    try {
        void* handle = dlopen(vst3SoPath.c_str(), RTLD_LAZY | RTLD_LOCAL);
        if (!handle) return 1;
        auto modEntry = reinterpret_cast<vst3::ModuleEntryFn>(dlsym(handle, "ModuleEntry"));
        auto modExit  = reinterpret_cast<vst3::ModuleExitFn>(dlsym(handle, "ModuleExit"));
        auto getFac   = reinterpret_cast<vst3::GetPluginFactoryFn>(dlsym(handle, "GetPluginFactory"));
        if (!getFac) {
            dlclose(handle);
            return 2;
        }
        if (modEntry && !modEntry(handle)) {
            dlclose(handle);
            return 3;
        }
        vst3::IPluginFactory* factory = getFac();
        if (factory) {
            vst3::IPluginFactory2* factory2 = nullptr;
            factory->queryInterface(vst3::kIPluginFactory2IID.bytes, reinterpret_cast<void**>(&factory2));

            vst3::PFactoryInfo finfo{};
            factory->getFactoryInfo(&finfo);
            std::string defaultVendor = finfo.vendor[0] ? std::string(finfo.vendor) : "VST3";

            int32_t cnt = std::clamp<int32_t>(factory->countClasses(), 0, 4096);
            for (int32_t i = 0; i < cnt; ++i) {
                if (factory2) {
                    vst3::PClassInfo2 ci2{};
                    if (factory2->getClassInfo2(i, &ci2) != vst3::kResultOk) continue;
                    if (std::strcmp(ci2.category, vst3::kAudioMediaClass) != 0) continue;
                    std::string sub = ci2.subCategories;
                    bool isInst = (sub.find("Instrument") != std::string::npos || sub.find("Synth") != std::string::npos);
                    std::cout << "VST3\t"
                              << BytesToHex16(ci2.cid) << '\t'
                              << SanitizeTab(ci2.name[0] ? ci2.name : fs::path(vst3SoPath).stem().string()) << '\t'
                              << SanitizeTab(ci2.vendor[0] ? ci2.vendor : defaultVendor) << '\t'
                              << SanitizeTab(ci2.version) << '\t'
                              << (isInst ? "1" : "0") << '\n';
                } else {
                    vst3::PClassInfo ci{};
                    if (factory->getClassInfo(i, &ci) != vst3::kResultOk) continue;
                    if (std::strcmp(ci.category, vst3::kAudioMediaClass) != 0) continue;
                    std::cout << "VST3\t"
                              << BytesToHex16(ci.cid) << '\t'
                              << SanitizeTab(ci.name[0] ? ci.name : fs::path(vst3SoPath).stem().string()) << '\t'
                              << SanitizeTab(defaultVendor) << '\t'
                              << "" << '\t'
                              << "0" << '\n';
                }
            }
            std::cout.flush();
            if (factory2) factory2->release();
            factory->release();
        }
        if (modExit) modExit();
        dlclose(handle);
        return 0;
    } catch (...) {
        return 99;
    }
}

void PluginHost::ScanClapDirIsolated(const std::string& dir, std::vector<PluginInfo>& out) {
    std::error_code ec;
    if (!fs::exists(dir, ec)) return;
    std::string selfExe = SelfExePath();
    if (selfExe.empty()) return;

    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        if (m_cancel.load(std::memory_order_acquire)) return;
        const auto& entry = *it;
        std::error_code entryEc;
        if (!entry.is_regular_file(entryEc) || entry.path().extension() != ".clap") continue;
        std::string clapPath = entry.path().string();

        std::string captured;
        if (RunIsolatedChildProbe(selfExe, "--probe-clap", clapPath, m_cancel, captured)) {
            std::istringstream ss(captured);
            std::string line;
            while (std::getline(ss, line)) {
                std::istringstream ls(line);
                std::string tag, id, name, vendor, ver, instS;
                if (!std::getline(ls, tag, '\t') || tag != "CLAP") continue;
                std::getline(ls, id, '\t');
                std::getline(ls, name, '\t');
                std::getline(ls, vendor, '\t');
                std::getline(ls, ver, '\t');
                std::getline(ls, instS, '\t');
                PluginInfo pi;
                pi.format = PluginInfo::CLAP;
                pi.id = id; pi.name = name; pi.vendor = vendor; pi.version = ver;
                pi.path = clapPath;
                pi.isInstrument = (instS == "1");
                out.push_back(std::move(pi));
            }
        }
    }
}

void PluginHost::ScanLv2Dir(const std::string& dir, std::vector<PluginInfo>& out) {
    std::error_code ec;
    if (!fs::exists(dir, ec)) return;
    std::string selfExe = SelfExePath();

    // Probe each unique LV2 .so binary at most once out-of-process so multi-plugin bundles stay fast
    // and broken/incompatible .so binaries never crash Kobaltrak in-process on Load.
    struct BinaryProbeResult {
        bool ok = false;
        std::unordered_set<std::string> exportedUris;
    };
    std::unordered_map<std::string, BinaryProbeResult> probedBinaries;

    fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    fs::directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        if (m_cancel.load(std::memory_order_acquire)) return;
        const auto& entry = *it;
        std::error_code entryEc;
        if (!entry.is_directory(entryEc) || entry.path().extension() != ".lv2") continue;
        auto parsed = ParseLv2Bundle(entry.path().string());
        for (const auto& desc : parsed) {
            if (m_cancel.load(std::memory_order_acquire)) return;
            if (desc.ports.empty() || desc.binaryPath.empty() || !fs::exists(desc.binaryPath, entryEc)) continue;

            bool featuresOk = true;
            for (const auto& feat : desc.requiredFeatures) {
                if (!IsSupportedLv2Feature(feat)) {
                    featuresOk = false;
                    break;
                }
            }
            if (!featuresOk) continue;

            if (!selfExe.empty()) {
                auto pit = probedBinaries.find(desc.binaryPath);
                if (pit == probedBinaries.end()) {
                    BinaryProbeResult res;
                    std::string captured;
                    if (RunIsolatedChildProbe(selfExe, "--probe-lv2", desc.binaryPath, m_cancel, captured)) {
                        res.ok = true;
                        std::istringstream ss(captured);
                        std::string line;
                        while (std::getline(ss, line)) {
                            if (line.rfind("LV2\t", 0) == 0 && line.size() > 4) {
                                res.exportedUris.insert(line.substr(4));
                            }
                        }
                    }
                    pit = probedBinaries.emplace(desc.binaryPath, std::move(res)).first;
                }
                if (!pit->second.ok || pit->second.exportedUris.count(desc.uri) == 0) {
                    continue;
                }
            }

            PluginInfo pi;
            pi.format = PluginInfo::LV2;
            pi.id = desc.uri;
            pi.name = desc.name;
            pi.vendor = desc.vendor;
            pi.path = desc.bundleDir;
            pi.isInstrument = desc.isInstrument;
            out.push_back(std::move(pi));
        }
    }
}

void PluginHost::ScanVst3DirIsolated(const std::string& dir, std::vector<PluginInfo>& out) {
    std::error_code ec;
    if (!fs::exists(dir, ec)) return;
    std::string selfExe = SelfExePath();
    if (selfExe.empty()) return;

    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        if (m_cancel.load(std::memory_order_acquire)) return;
        const auto& entry = *it;
        std::error_code entryEc;
        if (!entry.is_directory(entryEc) || entry.path().extension() != ".vst3") continue;
        it.disable_recursion_pending();
        fs::path linuxDir = entry.path() / "Contents" / "x86_64-linux";
        if (!fs::exists(linuxDir, entryEc)) continue;
        std::error_code soItEc;
        fs::directory_iterator soIt(linuxDir, fs::directory_options::skip_permission_denied, soItEc);
        fs::directory_iterator soEnd;
        for (; !soItEc && soIt != soEnd; soIt.increment(soItEc)) {
            if (m_cancel.load(std::memory_order_acquire)) return;
            std::error_code soEc;
            if (!soIt->is_regular_file(soEc) || soIt->path().extension() != ".so") continue;
            std::string soPath = soIt->path().string();
            std::string captured;
            if (RunIsolatedChildProbe(selfExe, "--probe-vst3", soPath, m_cancel, captured)) {
                bool addedAny = false;
                std::istringstream ss(captured);
                std::string line;
                while (std::getline(ss, line)) {
                    std::istringstream ls(line);
                    std::string tag, id, name, vendor, ver, instS;
                    if (!std::getline(ls, tag, '\t') || tag != "VST3") continue;
                    std::getline(ls, id, '\t');
                    std::getline(ls, name, '\t');
                    std::getline(ls, vendor, '\t');
                    std::getline(ls, ver, '\t');
                    std::getline(ls, instS, '\t');
                    PluginInfo pi;
                    pi.format = PluginInfo::VST3;
                    pi.id = id; pi.name = name; pi.vendor = vendor; pi.version = ver;
                    pi.path = soPath;
                    pi.isInstrument = (instS == "1");
                    out.push_back(std::move(pi));
                    addedAny = true;
                }
                if (addedAny) break;
            }
            // Do NOT add a fallback entry if the isolated child probe crashed, timed out, or returned
            // an error — otherwise clicking Load would run the failing binary directly in-process.
        }
    }
}

} // namespace kobaltrak
