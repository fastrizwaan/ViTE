#!/usr/bin/env bash
# Builds the ViTE AppImage from the Flatpak build's /app tree and the parts of
# the installed GNOME runtime (and Mesa) that ViTE uses.
#
# usage: build-appimage.sh APP_TREE OUTPUT.AppImage
#   APP_TREE  the Flatpak's /app (flatpak-builder's build-dir/files)
#
# Needs: python3; flatpak with org.gnome.Platform and org.freedesktop.Platform.GL.default
# installed for this architecture; curl, sha256sum. Downloads (checked by
# sha256) go to $DL, the AppDir is made in $WORK.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
APP_TREE=$(realpath "${1:?usage: build-appimage.sh APP_TREE OUTPUT.AppImage}")
OUT=$(realpath -m "${2:?usage: build-appimage.sh APP_TREE OUTPUT.AppImage}")
APP_ID=io.github.fastrizwaan.ViTE
MANIFEST=$REPO/flatpak/$APP_ID.yaml
ARCH=${ARCH:-$(uname -m)}
WORK=${WORK:-$(mktemp -d)}
DL=${DL:-$WORK/downloads}
APPDIR=$WORK/AppDir

case $ARCH in
    x86_64)
        LDSO=ld-linux-x86-64.so.2
        TOOL_SHA=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
        RUNTIME_SHA=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d ;;
    aarch64)
        LDSO=ld-linux-aarch64.so.1
        TOOL_SHA=f0837e7448a0c1e4e650a93bb3e85802546e60654ef287576f46c71c126a9158
        RUNTIME_SHA=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 ;;
    *) echo "Unsupported architecture: $ARCH" >&2; exit 1 ;;
esac
TRIPLET=$ARCH-linux-gnu

fetch() {  # url sha256 file
    local url=$1 sha=$2 file=$DL/$3
    mkdir -p "$DL"
    if ! echo "$sha  $file" | sha256sum -c --status 2>/dev/null; then
        echo "Downloading $url" >&2
        curl -sSLf --retry 3 -o "$file.part" "$url"
        echo "$sha  $file.part" | sha256sum -c --status || { echo "Checksum mismatch: $url" >&2; exit 1; }
        mv "$file.part" "$file"
    fi
    echo "$file"
}

location() {
    flatpak info --show-location "$1" 2>/dev/null || { echo "$1 is not installed" >&2; exit 1; }
}

GNOME=$(sed -n "s/^runtime-version: *'\([^']*\)'.*/\1/p" "$MANIFEST")
RT=$(location "org.gnome.Platform/$ARCH/$GNOME")/files
# Mesa's branch is the freedesktop version the GNOME runtime is based on.
GL_BRANCH=$(flatpak info -m "org.gnome.Platform/$ARCH/$GNOME" |
    awk '/^\[/ { on = ($0 == "[Extension org.freedesktop.Platform.Timezones]") }
         on && /^version *=/ { sub(/^version *= */, ""); print; exit }')
GL=$(location "org.freedesktop.Platform.GL.default/$ARCH/$GL_BRANCH")/files
RTLIB=$RT/lib/$TRIPLET

echo "Assembling $APPDIR from GNOME $GNOME and Mesa $GL_BRANCH"
rm -rf "$APPDIR"
mkdir -p "$APPDIR/lib" "$APPDIR/share" "$APPDIR/gio-modules"
cp -a "$APP_TREE/share/." "$APPDIR/share/"
rm -rf "$APPDIR/share/app-info" "$APPDIR/share/runtime"

# The program, and what is loaded by name while it runs
install -Dm755 "$APP_TREE/bin/vite" "$APPDIR/lib/vite.bin"
mkdir -p "$APPDIR/lib/gtk-4.0" "$APPDIR/lib/dri" "$APPDIR/lib/gbm"
cp -aL "$RTLIB/gtk-4.0/." "$APPDIR/lib/gtk-4.0/"
cp -aL "$RTLIB/gconv" "$APPDIR/lib/gconv"
cp -aL "$GL/lib/gbm/." "$APPDIR/lib/gbm/"
cp -aL "$GL/lib/libEGL_mesa.so.0" "$APPDIR/lib/"
install -Dm755 "$(readlink -f "$RTLIB/$LDSO")" "$APPDIR/lib/$LDSO"
for lib in libEGL.so.1 libGL.so.1 libGLESv2.so.2; do cp -L "$RTLIB/$lib" "$APPDIR/lib/"; done

python3 "$HERE/drop-rpath.py" "$APPDIR/lib"

# Every library those need, found with the runtime's own loader
mapfile -t objects < <(find "$APPDIR/lib" -type f \( -name '*.so*' -o -name vite.bin \) ! -name "$LDSO" ! -path '*/gconv/*')
for object in "${objects[@]}"; do
    "$RTLIB/$LDSO" --inhibit-cache --library-path "$APP_TREE/lib:$GL/lib:$RTLIB:$RT/lib" --list "$object"
done > "$WORK/libs.txt"
if grep 'not found' "$WORK/libs.txt"; then echo "Libraries are missing" >&2; exit 1; fi
# A library of the computer that builds this would not match the others.
if sed -n 's/^.* => \(\/[^ ]*\) (.*/\1/p' "$WORK/libs.txt" | sort -u |
    grep -vF -e "$APPDIR/" -e "$APP_TREE/" -e "$RT/" -e "$GL/"; then
    echo "These libraries are not from the runtime" >&2; exit 1
fi
sed -n 's/^[[:space:]]*\([^ /]*\) => \(\/[^ ]*\) (.*/\1 \2/p' "$WORK/libs.txt" | sort -u |
while read -r name path; do
    case $path in "$APPDIR"/*) continue ;; esac
    [ -e "$APPDIR/lib/$name" ] || cp -L "$path" "$APPDIR/lib/$name"
done
python3 "$HERE/drop-rpath.py" "$APPDIR/lib"

# Data: settings schemas, icons, keyboard layouts and Mesa's configuration
mkdir -p "$APPDIR/share/glib-2.0" "$APPDIR/share/X11" "$APPDIR/share/icons" "$APPDIR/share/glvnd"
cp -aL "$RT/share/glib-2.0/schemas" "$APPDIR/share/glib-2.0/"
cp -aL "$RT/share/X11/xkb" "$RT/share/X11/locale" "$APPDIR/share/X11/"
cp -a "$RT/share/icons/Adwaita" "$APPDIR/share/icons/"
rm -rf "$APPDIR/share/icons/Adwaita/cursors"
cp -n "$RT/share/icons/hicolor/index.theme" "$APPDIR/share/icons/hicolor/"
cp -aL "$GL/share/drirc.d" "$APPDIR/share/"
cp -aL "$GL/share/glvnd/egl_vendor.d" "$APPDIR/share/glvnd/" 2>/dev/null ||
    cp -aL "$GL/glvnd/egl_vendor.d" "$APPDIR/share/glvnd/"

# The AppImage's own files
sed "s|@LDSO@|$LDSO|g" "$HERE/AppRun" > "$APPDIR/AppRun"
install -m755 "$HERE/host-exec" "$HERE/host-shell" "$APPDIR/"
chmod 755 "$APPDIR/AppRun"
cp "$APPDIR/share/applications/$APP_ID.desktop" "$APPDIR/"
cp "$APPDIR/share/icons/hicolor/scalable/apps/$APP_ID.svg" "$APPDIR/"
ln -s "$APP_ID.svg" "$APPDIR/.DirIcon"
mkdir -p "$APPDIR/usr/share/metainfo"
cp "$APPDIR/share/metainfo/$APP_ID.metainfo.xml" "$APPDIR/usr/share/metainfo/$APP_ID.appdata.xml"

TOOL=$(fetch "https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-$ARCH.AppImage" "$TOOL_SHA" "appimagetool-$ARCH.AppImage")
RUNTIME=$(fetch "https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-$ARCH" "$RUNTIME_SHA" "runtime-$ARCH")
chmod +x "$TOOL"
du -sh "$APPDIR"
ARCH=$ARCH "$TOOL" --appimage-extract-and-run --no-appstream --comp zstd \
    --runtime-file "$RUNTIME" "$APPDIR" "$OUT"
ls -l "$OUT"
