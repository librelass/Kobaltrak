#!/usr/bin/env bash
set -euo pipefail

APP_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APPIMAGE="${1:-$APP_ROOT/Kobaltrak-x86_64.AppImage}"

if [[ ! -x "$APPIMAGE" ]]; then
    echo "ERROR: AppImage not found or not executable: $APPIMAGE" >&2
    exit 1
fi

# Resolve absolute path before cd-ing to temp dir
APPIMAGE="$(readlink -f "$APPIMAGE")"

WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/kobaltrak-verify.XXXXXX")"
trap 'rm -rf "$WORK_DIR"' EXIT

echo "[verify] Extracting $APPIMAGE..."
(cd "$WORK_DIR" && "$APPIMAGE" --appimage-extract >/dev/null)
ROOT="$WORK_DIR/squashfs-root"
BIN="$ROOT/usr/bin/kobaltrak"

if [[ ! -x "$BIN" ]]; then
    echo "FAIL: Missing binary $BIN" >&2
    exit 1
fi

# 1. Verify DT_NEEDED contains ONLY universal core glibc libraries
echo "[verify] Checking DT_NEEDED..."
ALLOWED_NEEDED="^(ld-linux-x86-64\.so\.2|libc\.so\.6|libdl\.so\.2|libm\.so\.6|libpthread\.so\.0)$"
NEEDED_LIBS="$(readelf -d "$BIN" | sed -n 's/.*(NEEDED).*Shared library: \[\(.*\)\]/\1/p')"
if [[ -z "$NEEDED_LIBS" ]]; then
    echo "FAIL: Could not read DT_NEEDED entries from $BIN" >&2
    exit 1
fi
while IFS= read -r lib; do
    if [[ ! "$lib" =~ $ALLOWED_NEEDED ]]; then
        echo "FAIL: Disallowed DT_NEEDED shared library: $lib" >&2
        exit 1
    fi
done <<< "$NEEDED_LIBS"
echo "[verify] OK DT_NEEDED: $(echo "$NEEDED_LIBS" | paste -sd ',' - | sed 's/,/, /g')"

# 2. Verify GLIBC symbol version ceiling (<= 2.31) and zero libstdc++ / CXXABI
echo "[verify] Checking GLIBC version ceiling (<= 2.31) and static C++ runtime..."
BAD_CXX="$(objdump -T "$BIN" | grep -E 'GLIBCXX|CXXABI' || true)"
if [[ -n "$BAD_CXX" ]]; then
    echo "FAIL: Dynamic libstdc++/CXXABI dependency detected:" >&2
    echo "$BAD_CXX" | head -n 10 >&2
    exit 1
fi

GLIBC_VERS="$(objdump -T "$BIN" | grep -oE 'GLIBC_[0-9]+\.[0-9]+(\.[0-9]+)?' | sort -Vu)"
MAX_GLIBC="$(echo "$GLIBC_VERS" | tail -n 1)"
while IFS= read -r ver; do
    [[ -z "$ver" ]] && continue
    vnum="${ver#GLIBC_}"
    major="${vnum%%.*}"
    rest="${vnum#*.}"
    minor="${rest%%.*}"
    if (( major > 2 || (major == 2 && minor > 31) )); then
        echo "FAIL: Found GLIBC symbol newer than 2.31: $ver" >&2
        exit 1
    fi
done <<< "$GLIBC_VERS"
echo "[verify] OK max GLIBC symbol: $MAX_GLIBC (zero GLIBCXX/CXXABI)"

# 3. Verify strict x86-64-v1 / SSE2 baseline (zero AVX, AVX2, AVX-512, FMA, SSE3+, BMI)
echo "[verify] Checking x86-64 SSE2 instruction baseline..."
BAD_ISA="$(objdump -d "$BIN" | awk -F'\t' 'NF>=3 {print $3}' | grep -E '(%ymm|%zmm|^(v[a-z0-9]+|movddup|movshdup|movsldup|addsubp[sd]|haddp[sd]|hsubp[sd]|lddqu|pshufb|phadd|phsub|pmaddubsw|palignr|pblend|round[ps][sd]|insertps|extractps|pmov[sz]x|dp[ps][sd]|mpsadbw|pcmp[ei]str|crc32|popcnt|lzcnt|andn|bextr|blsi|blsmsk|blsr|bzhi|mulx|pdep|pext|rorx|sarx|shlx|shrx)\b)' | head -n 10 || true)"
if [[ -n "$BAD_ISA" ]]; then
    echo "FAIL: Post-SSE2 instruction(s) found in binary:" >&2
    echo "$BAD_ISA" >&2
    exit 1
fi
echo "[verify] OK strict SSE2 baseline (zero AVX/AVX2/FMA/SSE3+/BMI)"

# 4. Verify bundled licenses (exact 19 expected files, zero extraneous licenses)
echo "[verify] Checking bundled Licenses/..."
LIC_DIR="$ROOT/usr/share/kobaltrak/Licenses"
EXPECTED_LICS=(
    License.CLAP.txt
    License.DearImGui.txt
    License.FLAC.txt
    License.FreeType-FTL.txt
    License.FreeType.txt
    License.GoogleSansFlex-OFL.txt
    License.libdecor.txt
    License.minimp3.txt
    License.mpt.BSD-3-Clause.txt
    License.mpt.BSL-1.0.txt
    License.ogg.txt
    License.Opus.txt
    License.Opusenc.Authors.txt
    License.Opusenc.txt
    License.Opusfile.txt
    License.SDL2.txt
    License.stb.txt
    License.Vorbis.txt
    License.zlib.txt
)
for lic in "${EXPECTED_LICS[@]}"; do
    if [[ ! -s "$LIC_DIR/$lic" ]]; then
        echo "FAIL: Missing or empty expected license: $lic" >&2
        exit 1
    fi
done
ACTUAL_COUNT="$(find "$LIC_DIR" -maxdepth 1 -type f | wc -l)"
if [[ "$ACTUAL_COUNT" -ne "${#EXPECTED_LICS[@]}" ]]; then
    echo "FAIL: Expected ${#EXPECTED_LICS[@]} license files, found $ACTUAL_COUNT:" >&2
    ls -1 "$LIC_DIR" >&2
    exit 1
fi
for forbidden in UnRAR lame mpg123 PortAudio RtAudio RtMidi; do
    if find "$LIC_DIR" -iname "*${forbidden}*" | grep -q .; then
        echo "FAIL: Forbidden unused license matching '$forbidden' found in $LIC_DIR" >&2
        exit 1
    fi
done
echo "[verify] OK bundled Licenses/ (${ACTUAL_COUNT} clean license files)"

# 5. Verify desktop entry & AppStream metadata inside extracted AppDir
if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "$ROOT/org.kobaltrak.Kobaltrak.desktop"
    echo "[verify] OK desktop entry validated"
fi
if command -v appstreamcli >/dev/null 2>&1; then
    appstreamcli validate --no-net --explain "$ROOT/usr/share/metainfo/org.kobaltrak.Kobaltrak.appdata.xml" >/dev/null
    echo "[verify] OK AppStream metadata validated"
fi

# 6. Execute AppImage self-tests (--version and --run-tests)
echo "[verify] Running AppImage --version..."
VERSION_OUT="$("$APPIMAGE" --appimage-extract-and-run --version)"
echo "  $VERSION_OUT"
if [[ "$VERSION_OUT" != *"Kobaltrak 1.32.12.00"* ]]; then
    echo "FAIL: Unexpected --version output: $VERSION_OUT" >&2
    exit 1
fi

echo "[verify] Running AppImage full self-test suite (--run-tests)..."
TEST_OUT_DIR="$WORK_DIR/selftest_out"
"$APPIMAGE" --appimage-extract-and-run --run-tests "$TEST_OUT_DIR"

echo "[verify] ALL CHECKS PASSED for $APPIMAGE"
