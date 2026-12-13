#!/usr/bin/env bash
set -euo pipefail

APP_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$APP_ROOT/build"
APPDIR="$APP_ROOT/AppDir"
OUT_APPIMAGE="$APP_ROOT/Kobaltrak-x86_64.AppImage"

if [ ! -x "$BUILD_DIR/kobaltrak" ]; then
    echo "ERROR: $BUILD_DIR/kobaltrak not found. Build first!"
    exit 1
fi

rm -rf "$APPDIR"
mkdir -p \
    "$APPDIR/usr/bin" \
    "$APPDIR/usr/lib" \
    "$APPDIR/usr/share/applications" \
    "$APPDIR/usr/share/metainfo" \
    "$APPDIR/usr/share/icons/hicolor/256x256/apps" \
    "$APPDIR/usr/share/icons/hicolor/scalable/apps" \
    "$APPDIR/usr/share/kobaltrak/fonts" \
    "$APPDIR/usr/share/kobaltrak/Licenses"

# 1. Binary (stripped)
cp "$BUILD_DIR/kobaltrak" "$APPDIR/usr/bin/kobaltrak"
strip --strip-unneeded "$APPDIR/usr/bin/kobaltrak" || true
chmod 755 "$APPDIR/usr/bin/kobaltrak"

# 2. Bundled Google Sans Flex font + OFL.txt
cp "$APP_ROOT/assets/fonts/GoogleSansFlex.ttf" "$APPDIR/usr/share/kobaltrak/fonts/GoogleSansFlex.ttf"
cp "$APP_ROOT/assets/fonts/OFL.txt" "$APPDIR/usr/share/kobaltrak/fonts/OFL.txt"

# 3. Byte-for-byte unchanged OpenMPT 1.32.12.00 ExampleSongs + Samples
cp -a "$APP_ROOT/assets/ExampleSongs" "$APPDIR/usr/share/kobaltrak/ExampleSongs"

# 4. Licenses (BSD 3-Clause + OpenMPT + Google Sans Flex OFL 1.1 + ONLY actually compiled/bundled third-party deps)
cp "$APP_ROOT/LICENSE" "$APPDIR/usr/share/kobaltrak/LICENSE"
cp "$APP_ROOT/THIRD_PARTY_NOTICES.md" "$APPDIR/usr/share/kobaltrak/THIRD_PARTY_NOTICES.md"

UPSTREAM_LIC="$APP_ROOT/assets/licenses"
OUT_LIC="$APPDIR/usr/share/kobaltrak/Licenses"

for lic in \
    License.mpt.BSD-3-Clause.txt \
    License.mpt.BSL-1.0.txt \
    License.FLAC.txt \
    License.ogg.txt \
    License.Vorbis.txt \
    License.Opus.txt \
    License.Opusfile.txt \
    License.Opusenc.txt \
    License.Opusenc.Authors.txt \
    License.zlib.txt; do
    cp "$UPSTREAM_LIC/$lic" "$OUT_LIC/$lic"
done

cp "$APP_ROOT/third_party/SDL2/LICENSE.txt"        "$OUT_LIC/License.SDL2.txt"
cp "$APP_ROOT/third_party/imgui/LICENSE.txt"       "$OUT_LIC/License.DearImGui.txt"
cp "$APP_ROOT/third_party/freetype/LICENSE.TXT"    "$OUT_LIC/License.FreeType.txt"
cp "$APP_ROOT/third_party/freetype/docs/FTL.TXT"   "$OUT_LIC/License.FreeType-FTL.txt"
cp "$APP_ROOT/third_party/clap/LICENSE"            "$OUT_LIC/License.CLAP.txt"
cp "$APP_ROOT/assets/fonts/OFL.txt"                "$OUT_LIC/License.GoogleSansFlex-OFL.txt"

cat > "$OUT_LIC/License.minimp3.txt" << 'EOF'
minimp3 — Minimalistic MP3 decoder
https://github.com/lieff/minimp3
Licensed under CC0 1.0 Universal (Public Domain Dedication).
To the extent possible under law, the author(s) have dedicated all copyright and
related and neighboring rights to this software to the public domain worldwide.
EOF

cat > "$OUT_LIC/License.stb.txt" << 'EOF'
stb_image.h / stb_image_write.h — Sean Barrett & contributors
https://github.com/nothings/stb
Dual-licensed under the MIT License or Public Domain (Unlicense).
EOF

cat > "$OUT_LIC/License.libdecor.txt" << 'EOF'
libdecor — Client-side decorations library for Wayland clients
https://gitlab.freedesktop.org/libdecor/libdecor
MIT License (header definitions used by SDL2; dynamically loaded via dlopen at runtime when present on the host system).
EOF

# 5. Desktop entry, icons, and AppStream metadata (org.kobaltrak.Kobaltrak)
cp "$APP_ROOT/assets/icon/org.kobaltrak.Kobaltrak.png" "$APPDIR/org.kobaltrak.Kobaltrak.png"
cp "$APP_ROOT/assets/icon/org.kobaltrak.Kobaltrak.png" "$APPDIR/.DirIcon"
cp "$APP_ROOT/assets/icon/org.kobaltrak.Kobaltrak.png" "$APPDIR/usr/share/icons/hicolor/256x256/apps/org.kobaltrak.Kobaltrak.png"
cp "$APP_ROOT/assets/icon/org.kobaltrak.Kobaltrak.svg" "$APPDIR/usr/share/icons/hicolor/scalable/apps/org.kobaltrak.Kobaltrak.svg"

cat > "$APPDIR/org.kobaltrak.Kobaltrak.desktop" << 'DESKEOF'
[Desktop Entry]
Type=Application
Name=Kobaltrak
GenericName=Music Tracker
Comment=Native Linux x86-64 music tracker forked from OpenMPT 1.32.12.00
Exec=kobaltrak %F
Icon=org.kobaltrak.Kobaltrak
Terminal=false
Categories=AudioVideo;Audio;Music;Sequencer;
MimeType=audio/x-mod;audio/x-it;audio/x-xm;audio/x-s3m;
StartupWMClass=kobaltrak
DESKEOF
cp "$APPDIR/org.kobaltrak.Kobaltrak.desktop" "$APPDIR/usr/share/applications/org.kobaltrak.Kobaltrak.desktop"

RELEASE_DATE="$(date -u +%Y-%m-%d)"
cat > "$APPDIR/usr/share/metainfo/org.kobaltrak.Kobaltrak.appdata.xml" << XMLEOF
<?xml version="1.0" encoding="UTF-8"?>
<component type="desktop-application">
  <id>org.kobaltrak.Kobaltrak</id>
  <name>Kobaltrak</name>
  <summary>Native Linux music tracker built with OpenMPT 1.32.12.00</summary>
  <developer id="org.kobaltrak">
    <name>Kobaltrak Contributors</name>
  </developer>
  <metadata_license>CC0-1.0</metadata_license>
  <project_license>BSD-3-Clause</project_license>
  <url type="homepage">https://github.com/librelass/Kobaltrak</url>
  <url type="bugtracker">https://github.com/librelass/Kobaltrak/issues</url>
  <description>
    <p>Kobaltrak is a native x86-64 Linux music tracker built with OpenMPT 1.32.12.00 soundlib under the BSD 3-Clause License. It supports PipeWire, JACK, and ALSA audio output, ALSA Sequencer, PipeWire MIDI, and JACK MIDI input, native Linux CLAP, LV2, and VST3 plugin hosting with parameter editors, and streaming WAV, FLAC, OGG Vorbis, and Opus export.</p>
  </description>
  <launchable type="desktop-id">org.kobaltrak.Kobaltrak.desktop</launchable>
  <provides>
    <binary>kobaltrak</binary>
    <mediatype>audio/x-mod</mediatype>
    <mediatype>audio/x-it</mediatype>
    <mediatype>audio/x-xm</mediatype>
    <mediatype>audio/x-s3m</mediatype>
  </provides>
  <content_rating type="oars-1.1"/>
  <releases>
    <release version="1.32.12.00" date="${RELEASE_DATE}">
      <description>
        <p>Native Linux x86-64 release based on OpenMPT 1.32.12.00 soundlib with streaming audio export, Catppuccin Mocha Blue interface, and bundled Google Sans Flex typography.</p>
      </description>
    </release>
  </releases>
</component>
XMLEOF

# Validate desktop file & AppStream metadata when tools are available
if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "$APPDIR/org.kobaltrak.Kobaltrak.desktop"
fi
if command -v appstreamcli >/dev/null 2>&1; then
    appstreamcli validate --no-net --explain "$APPDIR/usr/share/metainfo/org.kobaltrak.Kobaltrak.appdata.xml"
fi

# 6. AppRun (strictly read-only $APPDIR, never writes inside $APPDIR)
cat > "$APPDIR/AppRun" << 'RUNEOF'
#!/usr/bin/env bash
set -e
HERE="$(dirname "$(readlink -f "${0}")")"
export APPDIR="$HERE"
exec "$HERE/usr/bin/kobaltrak" "$@"
RUNEOF
chmod 755 "$APPDIR/AppRun"

# 7. Package Type-2 AppImage using modern FUSE3-compatible static runtime
rm -f "$OUT_APPIMAGE"
ARCH=x86_64 "$APP_ROOT/.tools/appimagetool-x86_64.AppImage" \
    --appimage-extract-and-run \
    --no-appstream \
    --runtime-file "$APP_ROOT/.tools/runtime-x86_64" \
    "$APPDIR" "$OUT_APPIMAGE"

chmod 755 "$OUT_APPIMAGE"
ls -lh "$OUT_APPIMAGE"
