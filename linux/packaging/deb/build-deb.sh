#!/bin/sh
# 非官方的 Linux 移植，與上游無關。
#
# 做 deb（做法照 fcitx5-vanguard 的 packaging/deb/build-deb.sh）。在 Ubuntu 24.04 這類有 fcitx5 開發檔的環境執行。
# 前提：linux/scripts/stage.sh 已經產生 linux/build/stage。
# 產物：linux/build/dist/fcitx5-shanjie_<版本>-1_<架構>.deb
#   SHANJIE_MAINTAINER   deb 的 Maintainer 欄（預設用 GitHub 的 noreply 位址，不放私人信箱）
set -e
LINUX="$(cd "$(dirname "$0")/../.." && pwd)"
STAGE="$LINUX/build/stage"
[ -f "$STAGE/lib/libcore.a" ] || { echo "先跑 linux/scripts/stage.sh" >&2; exit 1; }
VERSION="$(sed -n 's/^project(fcitx5-shanjie VERSION \([0-9.]*\).*/\1/p' "$LINUX/addon/CMakeLists.txt")"
[ -n "$VERSION" ] || { echo "讀不到 linux/addon/CMakeLists.txt 的版本號" >&2; exit 1; }
REVISION=1
ARCH="$(dpkg --print-architecture)"
DIST="$LINUX/build/dist"
WORK="$DIST/deb"
PKG="$WORK/debian/fcitx5-shanjie"
DEB="$DIST/fcitx5-shanjie_${VERSION}-${REVISION}_${ARCH}.deb"
MAINTAINER="${SHANJIE_MAINTAINER:-YSzEthan <YSzEthan@users.noreply.github.com>}"

rm -rf "$WORK" "$DEB"
mkdir -p "$PKG/DEBIAN"
cmake -S "$LINUX/addon" -B "$WORK/build" -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_BUILD_TYPE=Release \
  -DSHANJIE_STAGE="$STAGE" -DSHANJIE_RELEASE_BUILD=ON >/dev/null
cmake --build "$WORK/build" >/dev/null
DESTDIR="$PKG" cmake --install "$WORK/build" --strip >/dev/null

DOC="$PKG/usr/share/doc/fcitx5-shanjie"
mkdir -p "$DOC"
sed "s|@LICENSES@|/usr/share/fcitx5-shanjie/LICENSES|" "$LINUX/packaging/deb/copyright.in" > "$DOC/copyright"

# 相依套件由 dpkg-shlibdeps 從外掛實際連到的系統函式庫算出來；核心是靜態連結進去的，不另外列。
cat > "$WORK/debian/control" <<CTL
Source: fcitx5-shanjie

Package: fcitx5-shanjie
Architecture: $ARCH
CTL
SHLIBS="$(cd "$WORK" && dpkg-shlibdeps -O $(find debian/fcitx5-shanjie/usr/lib -name '*.so' -printf '-e%p ') \
  2>"$WORK/shlibdeps.log" | sed -n 's/^shlibs:Depends=//p')"
[ -n "$SHLIBS" ] || { cat "$WORK/shlibdeps.log" >&2; exit 1; }

# 設定程式要 GTK 4.10 以上（Gtk.AlertDialog）。
cat > "$PKG/DEBIAN/control" <<CTL
Package: fcitx5-shanjie
Version: ${VERSION}-${REVISION}
Architecture: $ARCH
Maintainer: $MAINTAINER
Installed-Size: $(du -sk "$PKG/usr" | cut -f1)
Depends: fcitx5 (>= 5.1), $SHLIBS, python3, python3-gi, gir1.2-gtk-4.0 (>= 4.10)
Section: utils
Priority: optional
Homepage: https://github.com/YSzEthan/Bopomola-ys
Description: BopoMola for Fcitx5 (unofficial Linux port)
 A Bopomofo (Zhuyin) input method for Fcitx5, built on the core of
 BopoMola (善解輸入法). This is an unofficial port, unrelated to the
 upstream author; report problems to the fork named in Homepage.
 .
 The lexicon and language models are included; their licenses and
 attributions are in /usr/share/fcitx5-shanjie/LICENSES.
CTL
(cd "$PKG" && find usr -type f -exec md5sum {} + > DEBIAN/md5sums)
find "$PKG" -type d -exec chmod 755 {} +
find "$PKG/usr" -type f -exec chmod 644 {} +
chmod 755 "$PKG/usr/bin/fcitx5-shanjie-settings"

dpkg-deb --root-owner-group -Zxz --build "$PKG" "$DEB" >/dev/null
echo "deb：$DEB（$(du -h "$DEB" | cut -f1)）"
dpkg-deb --info "$DEB" | sed -n '/Package:/,$p'
