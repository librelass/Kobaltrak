#!/usr/bin/env bash
set -euo pipefail

APP_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
THIRD_PARTY="$APP_ROOT/third_party"
PATCHES_DIR="$APP_ROOT/patches"
TOOLS_DIR="$APP_ROOT/.tools"

# Pinned upstream sources (tag + exact 40-char commit SHA)
OPENMPT_URL="https://github.com/OpenMPT/openmpt.git"
OPENMPT_TAG="OpenMPT-1.32.12.00"
OPENMPT_SHA="8bc4cd9c5df60c85c0075af553421179efce464f"

SDL2_URL="https://github.com/libsdl-org/SDL.git"
SDL2_TAG="release-2.32.4"
SDL2_SHA="2359383fc187386204c3bb22de89655a494cd128"

IMGUI_URL="https://github.com/ocornut/imgui.git"
IMGUI_TAG="v1.91.8"
IMGUI_SHA="dbb5eeaadffb6a3ba6a60de1290312e5802dba5a"

FREETYPE_URL="https://gitlab.freedesktop.org/freetype/freetype.git"
FREETYPE_TAG="VER-2-13-3"
FREETYPE_SHA="42608f77f20749dd6ddc9e0536788eaad70ea4b5"

CLAP_URL="https://github.com/free-audio/clap.git"
CLAP_TAG="1.2.11"
CLAP_SHA="e0657772aac32bb40ab383d9bc2e342ee77aab6a"

# Pinned portable toolchain & AppImage packaging tools
ZIG_VERSION="0.14.0"
ZIG_URL="https://ziglang.org/download/${ZIG_VERSION}/zig-linux-x86_64-${ZIG_VERSION}.tar.xz"
ZIG_SHA256="473ec26806133cf4d1918caf1a410f8403a13d979726a9045b421b685031a982"
APPIMAGETOOL_URL="https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage"
RUNTIME_URL="https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-x86_64"

OFFLINE_CACHE="${KOBALTRAK_OFFLINE_CACHE:-}"
DO_DEPS=1
DO_TOOLS=1
FORCE_REPATCH=0

usage() {
    cat << 'EOF'
Usage: scripts/bootstrap.sh [OPTIONS]

Fetches pinned upstream dependencies into third_party/, applies Kobaltrak's
patches from patches/, and installs Zig 0.14.0 + AppImage tooling into .tools/.

Options:
  --offline-cache <dir>  Populate third_party/ (cloning pristine pinned commits)
                         and .tools/ from a local cache directory instead of
                         downloading from the internet.
                         Can also be set via KOBALTRAK_OFFLINE_CACHE.
  --deps-only            Only fetch and patch third_party/ dependencies.
  --tools-only           Only install .tools/ (Zig, appimagetool, runtime).
  --force-repatch        Reset patched third_party/ repos to upstream HEAD
                         before re-applying patches.
  -h, --help             Show this help text.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --offline-cache)
            OFFLINE_CACHE="${2:?--offline-cache requires a directory argument}"
            shift 2
            ;;
        --deps-only)
            DO_TOOLS=0
            shift
            ;;
        --tools-only)
            DO_DEPS=0
            shift
            ;;
        --force-repatch)
            FORCE_REPATCH=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

verify_sha() {
    local repo="$1"
    local expected="$2"
    local actual
    actual="$(git -C "$repo" rev-parse HEAD)"
    if [[ "$actual" != "$expected" ]]; then
        echo "ERROR: $repo HEAD mismatch!" >&2
        echo "  expected: $expected" >&2
        echo "  actual:   $actual" >&2
        exit 1
    fi
}

fetch_repo() {
    local name="$1"
    local url="$2"
    local tag="$3"
    local sha="$4"
    local dest="$THIRD_PARTY/$name"

    if [[ -d "$dest/.git" ]]; then
        verify_sha "$dest" "$sha"
        echo "[bootstrap] third_party/$name already at pinned commit $sha"
        return 0
    fi

    rm -rf "$dest"
    if [[ -n "$OFFLINE_CACHE" ]]; then
        local src="$OFFLINE_CACHE/third_party/$name"
        if [[ ! -d "$src/.git" ]]; then
            echo "ERROR: Offline cache missing git repo: $src" >&2
            exit 1
        fi
        echo "[bootstrap] Cloning pristine $name ($tag) from offline cache..."
        git -c advice.detachedHead=false clone --quiet "$src" "$dest"
        git -C "$dest" -c advice.detachedHead=false checkout --quiet --detach "$sha"
    else
        echo "[bootstrap] Cloning $name ($tag) from $url..."
        git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$tag" "$url" "$dest"
    fi

    verify_sha "$dest" "$sha"
    echo "[bootstrap] Verified third_party/$name @ $sha"
}

apply_patch() {
    local name="$1"
    local patch_file="$PATCHES_DIR/$2"
    local dest="$THIRD_PARTY/$name"

    if [[ ! -f "$patch_file" ]]; then
        echo "ERROR: Missing patch file: $patch_file" >&2
        exit 1
    fi

    if [[ "$FORCE_REPATCH" -eq 1 ]]; then
        echo "[bootstrap] Resetting third_party/$name before re-patching..."
        git -C "$dest" checkout --quiet -- .
    fi

    if git -C "$dest" apply --reverse --check "$patch_file" >/dev/null 2>&1; then
        echo "[bootstrap] Patch $2 already applied to third_party/$name"
    elif git -C "$dest" apply --check "$patch_file" >/dev/null 2>&1; then
        git -C "$dest" apply "$patch_file"
        echo "[bootstrap] Applied $2 to third_party/$name"
    else
        echo "ERROR: Patch $2 cannot be cleanly applied to third_party/$name!" >&2
        echo "       Re-run with --force-repatch to reset local changes." >&2
        exit 1
    fi
}

install_tools() {
    mkdir -p "$TOOLS_DIR"

    # 1. Zig 0.14.0 (portable C/C++20 compiler targeting glibc 2.31 + strict SSE2)
    if [[ -x "$TOOLS_DIR/zig/zig" ]] && [[ "$("$TOOLS_DIR/zig/zig" version)" == "$ZIG_VERSION" ]]; then
        echo "[bootstrap] .tools/zig already at $ZIG_VERSION"
    elif [[ -n "$OFFLINE_CACHE" ]]; then
        if [[ ! -x "$OFFLINE_CACHE/.tools/zig/zig" ]]; then
            echo "ERROR: Offline cache missing .tools/zig/zig" >&2
            exit 1
        fi
        echo "[bootstrap] Copying Zig $ZIG_VERSION from offline cache..."
        rm -rf "$TOOLS_DIR/zig"
        cp -a "$OFFLINE_CACHE/.tools/zig" "$TOOLS_DIR/zig"
    else
        echo "[bootstrap] Downloading Zig $ZIG_VERSION..."
        local tmp_tar
        tmp_tar="$(mktemp "${TMPDIR:-/tmp}/zig-${ZIG_VERSION}.XXXXXX.tar.xz")"
        trap 'rm -f "$tmp_tar"' RETURN
        curl -fL --retry 3 -o "$tmp_tar" "$ZIG_URL"
        local actual_sha
        actual_sha="$(sha256sum "$tmp_tar" | awk '{print $1}')"
        if [[ "$actual_sha" != "$ZIG_SHA256" ]]; then
            echo "ERROR: Zig tarball SHA-256 mismatch!" >&2
            echo "  expected: $ZIG_SHA256" >&2
            echo "  actual:   $actual_sha" >&2
            exit 1
        fi
        rm -rf "$TOOLS_DIR/zig"
        mkdir -p "$TOOLS_DIR/zig"
        tar -xJf "$tmp_tar" -C "$TOOLS_DIR/zig" --strip-components=1
        rm -f "$tmp_tar"
        trap - RETURN
    fi

    local zig_ver
    zig_ver="$("$TOOLS_DIR/zig/zig" version)"
    if [[ "$zig_ver" != "$ZIG_VERSION" ]]; then
        echo "ERROR: Expected Zig $ZIG_VERSION, got $zig_ver" >&2
        exit 1
    fi
    echo "[bootstrap] Verified Zig $zig_ver"

    # 2. appimagetool-x86_64.AppImage
    if [[ -x "$TOOLS_DIR/appimagetool-x86_64.AppImage" ]]; then
        echo "[bootstrap] .tools/appimagetool-x86_64.AppImage already present"
    elif [[ -n "$OFFLINE_CACHE" ]]; then
        cp -a "$OFFLINE_CACHE/.tools/appimagetool-x86_64.AppImage" "$TOOLS_DIR/appimagetool-x86_64.AppImage"
        chmod 755 "$TOOLS_DIR/appimagetool-x86_64.AppImage"
        echo "[bootstrap] Copied appimagetool-x86_64.AppImage from offline cache"
    else
        echo "[bootstrap] Downloading appimagetool-x86_64.AppImage..."
        curl -fL --retry 3 -o "$TOOLS_DIR/appimagetool-x86_64.AppImage" "$APPIMAGETOOL_URL"
        chmod 755 "$TOOLS_DIR/appimagetool-x86_64.AppImage"
    fi

    # 3. Type-2 AppImage static runtime (FUSE3-compatible)
    if [[ -f "$TOOLS_DIR/runtime-x86_64" ]]; then
        echo "[bootstrap] .tools/runtime-x86_64 already present"
    elif [[ -n "$OFFLINE_CACHE" ]]; then
        cp -a "$OFFLINE_CACHE/.tools/runtime-x86_64" "$TOOLS_DIR/runtime-x86_64"
        chmod 755 "$TOOLS_DIR/runtime-x86_64"
        echo "[bootstrap] Copied runtime-x86_64 from offline cache"
    else
        echo "[bootstrap] Downloading runtime-x86_64..."
        curl -fL --retry 3 -o "$TOOLS_DIR/runtime-x86_64" "$RUNTIME_URL"
        chmod 755 "$TOOLS_DIR/runtime-x86_64"
    fi
}

if [[ "$DO_DEPS" -eq 1 ]]; then
    mkdir -p "$THIRD_PARTY"
    fetch_repo "openmpt"  "$OPENMPT_URL"  "$OPENMPT_TAG"  "$OPENMPT_SHA"
    fetch_repo "SDL2"     "$SDL2_URL"     "$SDL2_TAG"     "$SDL2_SHA"
    fetch_repo "imgui"    "$IMGUI_URL"    "$IMGUI_TAG"    "$IMGUI_SHA"
    fetch_repo "freetype" "$FREETYPE_URL" "$FREETYPE_TAG" "$FREETYPE_SHA"
    fetch_repo "clap"     "$CLAP_URL"     "$CLAP_TAG"     "$CLAP_SHA"

    apply_patch "openmpt" "openmpt.patch"
    apply_patch "imgui"   "imgui.patch"
    apply_patch "SDL2"    "sdl2.patch"

    # Provide generated libogg platform types header (untracked in upstream OpenMPT)
    cp "$PATCHES_DIR/ogg_config_types.h" "$THIRD_PARTY/openmpt/include/ogg/include/ogg/config_types.h"
    echo "[bootstrap] Installed ogg_config_types.h"
fi

if [[ "$DO_TOOLS" -eq 1 ]]; then
    install_tools
fi

echo "[bootstrap] Done. Run 'make' or 'make appimage' to build Kobaltrak."
