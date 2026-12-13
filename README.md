<p align="center">
  <img src="assets/icon/org.kobaltrak.Kobaltrak.png" alt="Kobaltrak icon" width="96" height="96">
</p>

<h1 align="center">Kobaltrak</h1>

<p align="center">
  Native x86-64 Linux music tracker built in C++20 on top of the <strong>OpenMPT 1.32.12.00</strong> <code>soundlib</code> engine, distributed as a self-contained Type-2 <code>.AppImage</code> under the <strong>BSD 3-Clause License</strong>.
</p>

![Kobaltrak pattern editor playing Flourishing Magic on Linux](Kobaltrak.png)

## Download

Grab the latest portable x86-64 AppImage from [GitHub Releases](https://github.com/librelass/Kobaltrak/releases/latest):

```bash
chmod +x Kobaltrak-x86_64.AppImage
./Kobaltrak-x86_64.AppImage
```

If FUSE is unavailable on your system, run it with `--appimage-extract-and-run`:

```bash
./Kobaltrak-x86_64.AppImage --appimage-extract-and-run
```

## Features

- **Native Linux C++20 Desktop Application**: Built with SDL2, OpenGL, Dear ImGui, and FreeType; zero Wine, zero Windows DLLs, and zero browser runtime.
- **OpenMPT 1.32.12.00 Soundlib Fidelity**: Full `.mptm`, `.it`, `.xm`, `.s3m`, and `.mod` loading, editing, saving, OPL3 FM synthesis, built-in DSP/DMO effects, and resampling.
- **Native Linux Audio & MIDI**: PipeWire, JACK, and ALSA audio output with dynamic per-backend device selection; ALSA Sequencer, PipeWire MIDI, and JACK MIDI input.
- **Lock-Free Real-Time Audio Path**: Seqlock transport telemetry, revision-cached UI snapshots, and non-blocking Save/Export keep the audio callback glitch-free during editing and disk I/O.
- **Streaming Multi-Format Export**: Background non-blocking streaming export to WAV (16/24-bit PCM, 32-bit float), FLAC, OGG Vorbis, and Opus with progress bar and cancellation.
- **Pattern, Sample, Instrument, General & Comments Editors**: Full 9-subcolumn tracker keyboard entry, rectangular selection, Cut/Copy/Paste, atomic Undo/Redo, Order List management, waveform DSP tools, and interactive envelope editing.
- **Native Linux CLAP, LV2 & VST3 Plugin Hosting**: Real-time audio & MIDI synth/effect hosting for CLAP, LV2, VST3 (with `Steinberg::Linux::IRunLoop` support), and OpenMPT's 12 built-in DSP processors with embedded & popout Parameter Editors, routing controls, mini audition keyboard, native X11 GUI embedding, state persistence, and isolated out-of-process scanning.
- **Catppuccin Mocha Blue & Bundled Google Sans Flex**: System-independent dark UI with genuine OpenType variable-font weights (`wght`), tabular numerals (`tnum`), and fixed-width cell alignment in the pattern grid.
- **Portable Universal x86-64 AppImage**: Compiled via Zig targeting `x86_64-linux-gnu.2.31` with strict SSE2 baseline (`-mcpu=x86_64`, zero AVX/AVX2) and minimal core glibc `DT_NEEDED`, packaged with a FUSE3-compatible Type-2 runtime and XDG config/data/cache paths (`~/.config/kobaltrak`, `~/.local/share/kobaltrak`, `~/.cache/kobaltrak`).

## System Requirements

- **OS**: Linux x86-64 with `glibc >= 2.31` (Ubuntu 20.04+, Debian 11+, Fedora 32+, Arch Linux, etc.)
- **Display**: Wayland or X11 with OpenGL 3.0+
- **Audio**: PipeWire, JACK, or ALSA (PulseAudio is intentionally not used)

## Building from Source

### 1. Install build headers

Kobaltrak compiles its own portable Zig `0.14.0` toolchain and links core libraries statically, while SDL2 dynamically loads Linux display and audio libraries via `dlopen` at runtime. Only the development headers and CMake/Ninja are required at build time.

**Debian / Ubuntu:**
```bash
sudo apt-get install -y cmake ninja-build pkg-config xz-utils binutils \
  libx11-dev libxext-dev libxrandr-dev libxrender-dev libxcursor-dev libxi-dev \
  libxfixes-dev libxss-dev libwayland-dev libwayland-bin wayland-protocols \
  libxkbcommon-dev libegl-dev libgl-dev libglx-dev libpipewire-0.3-dev \
  libasound2-dev libjack-jackd2-dev desktop-file-utils appstream
```

**Fedora:**
```bash
sudo dnf install -y cmake ninja-build pkgconf-pkg-config xz binutils \
  libX11-devel libXext-devel libXrandr-devel libXrender-devel libXcursor-devel \
  libXi-devel libXfixes-devel libXScrnSaver-devel wayland-devel wayland-protocols-devel \
  libxkbcommon-devel mesa-libEGL-devel mesa-libGL-devel pipewire-devel alsa-lib-devel \
  pipewire-jack-audio-connection-kit-devel desktop-file-utils appstream
```

**Arch Linux:**
```bash
sudo pacman -S --needed cmake ninja pkgconf xz binutils \
  libx11 libxext libxrandr libxrender libxcursor libxi libxfixes libxss \
  wayland wayland-protocols libxkbcommon mesa pipewire alsa-lib jack2 \
  desktop-file-utils appstream
```

### 2. Bootstrap dependencies & toolchain

Fetches exact pinned upstream commits (`OpenMPT-1.32.12.00`, `SDL2 2.32.4`, `Dear ImGui v1.91.8`, `FreeType 2.13.3`, `CLAP 1.2.11`), applies Kobaltrak's patches from `patches/`, and installs Zig `0.14.0` + AppImage packaging tools into `.tools/`:

```bash
bash scripts/bootstrap.sh
```

### 3. Build & package the AppImage

```bash
make appimage
```

This produces `Kobaltrak-x86_64.AppImage` in the repository root.

### 4. Run full automated verification

Verifies ELF `DT_NEEDED`, `glibc <= 2.31`, zero `GLIBCXX`/`CXXABI`, strict SSE2 baseline, exact bundled license inventory, desktop/AppStream metadata, and executes Kobaltrak's full self-test suite (all 17 bundled `ExampleSongs`, WAV/FLAC/OGG/Opus export & decode, 5-format save/reload, DSP plugin hosting, and real-time audio-thread contention stress testing):

```bash
make verify
```

## Repository Structure

```text
├── CMakeLists.txt           # C++20 build graph (soundlib, codecs, SDL2, ImGui, FreeType)
├── Makefile                 # Top-level bootstrap / build / appimage / verify targets
├── cmake/                   # Zig glibc-2.31 / SSE2 cross-toolchain configuration
├── patches/                 # Minimal patches applied cleanly over pinned upstream commits
├── scripts/
│   ├── bootstrap.sh         # Idempotent dependency, patch & toolchain bootstrapper
│   ├── package_appimage.sh  # Type-2 AppImage packager & metadata validator
│   ├── verify_appimage.sh   # ELF, GLIBC, SSE2, license & self-test verifier
│   └── zig-{cc,cxx,ar,ranlib}
├── src/                     # Kobaltrak C++20 application source
├── assets/                  # Bundled ExampleSongs, Google Sans Flex font, icons, licenses
├── third_party/             # Vendored headers (libdecor, stb) + bootstrapped upstreams
└── .github/workflows/       # GitHub Actions CI & tag-triggered release workflow
```

## Licensing & Attribution

Kobaltrak is licensed under the **BSD 3-Clause License** (see [LICENSE](LICENSE)). It builds upon **OpenMPT 1.32.12.00** (`soundlib`) and preserves all upstream copyright notices and bundled `assets/ExampleSongs/` unchanged. Kobaltrak is an independent project and is not affiliated with or endorsed by the upstream OpenMPT project.

The bundled **Google Sans Flex** font is licensed under the **SIL Open Font License 1.1** (see [assets/fonts/OFL.txt](assets/fonts/OFL.txt)). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for the full attribution summary; individual license texts for every compiled and bundled third-party component are included in `usr/share/kobaltrak/Licenses/` inside the AppImage.

UI colors use the **[Catppuccin Mocha](https://github.com/catppuccin/catppuccin)** palette (Blue accent) by the Catppuccin community, licensed under the **MIT License**.
