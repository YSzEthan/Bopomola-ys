#!/bin/sh
# 非官方的 Linux 移植，與上游無關。
#
# 在主機上執行：用 flatpak 版 Fcitx5（org.fcitx.Fcitx5）的沙盒跑同一套 DBus 測試。
# 前提：在 mint-dev 裡跑過 linux/scripts/stage.sh 與 linux/tests/run.sh（產生 linux/build/prefix）。
#
# 不碰使用者正在用的 Fcitx5：
#   - 私有 DBus（dbus-run-session），不搶 org.fcitx.Fcitx5 名稱
#   - 關掉 wayland／x11 socket
#   - HOME 換成 linux/build/flatpak-test/home：flatpak 一律用 $HOME/.var/app/<app>，只有換 HOME 才隔離得了
#   - 外掛與資料目錄唯讀掛進沙盒，登記檔的 Library 寫絕對路徑；不寫進真正的 ~/.var/app
#
#   SHANJIE_FLATPAK_EXTENSION=1  改測已經裝好的 flatpak 擴充（org.fcitx.Fcitx5.Addon.Shanjie）：不掛外掛、不寫登記檔，
#                                外掛與資料目錄都用擴充裡的（CI 裝好擴充之後用）
set -e
LINUX="$(cd "$(dirname "$0")/.." && pwd)"
APP=org.fcitx.Fcitx5
PREFIX="$LINUX/build/prefix"
DATADIR="$LINUX/build/stage/share/fcitx5-shanjie"
if [ -n "$SHANJIE_FLATPAK_EXTENSION" ]; then
  flatpak info org.fcitx.Fcitx5.Addon.Shanjie >/dev/null 2>&1 || { echo "沒有裝 org.fcitx.Fcitx5.Addon.Shanjie" >&2; exit 1; }
else
  [ -e "$PREFIX/lib/fcitx5/shanjie.so" ] || { echo "先在 mint-dev 裡跑 linux/tests/run.sh" >&2; exit 1; }
fi

T="$LINUX/build/flatpak-test"
rm -rf "$T"
FAKE_HOME="$T/home"
CONF="$FAKE_HOME/.var/app/$APP/config"
DATA="$FAKE_HOME/.var/app/$APP/data"
mkdir -p "$CONF/fcitx5" "$DATA/fcitx5/addon" "$DATA/fcitx5/inputmethod"
cp "$LINUX/tests/profile" "$CONF/fcitx5/profile"
if [ -z "$SHANJIE_FLATPAK_EXTENSION" ]; then
  sed "s|^Library=.*|Library=$PREFIX/lib/fcitx5/shanjie|" "$LINUX/addon/data/shanjie-addon.conf" > "$DATA/fcitx5/addon/shanjie.conf"
  cp "$LINUX/addon/data/shanjie-im.conf" "$DATA/fcitx5/inputmethod/shanjie.conf"
  MOUNTS="--filesystem=$PREFIX:ro --filesystem=$DATADIR:ro --env=FCITX5_SHANJIE_DATADIR=$DATADIR"
fi

export FCITX5_LOG="$T/fcitx5.log"
export XDG_CONFIG_HOME="$CONF"  # 測試程式用來找沙盒裡的 conf/shanjie.conf
export XDG_DATA_HOME="$DATA"    # 與選字記憶檔
# 較舊的 flatpak（例如 Ubuntu 24.04 的 1.14）不認得 inherit-wayland-socket，加了會直接拒絕執行；認得才加。
NOSOCKETS="--nosocket=wayland --nosocket=x11 --nosocket=fallback-x11"
if flatpak run --nosocket=inherit-wayland-socket --command=true $APP >/dev/null 2>&1; then
  NOSOCKETS="$NOSOCKETS --nosocket=inherit-wayland-socket"
fi
export SHANJIE_FCITX5_CMD="env HOME=$FAKE_HOME flatpak run $NOSOCKETS $MOUNTS --command=fcitx5 $APP"
unset DISPLAY WAYLAND_DISPLAY
echo "受測：flatpak $APP $(flatpak list --app --columns=application,version | awk -v a=$APP '$1==a{print $2}')，外掛 $([ -n "$SHANJIE_FLATPAK_EXTENSION" ] && echo "擴充 org.fcitx.Fcitx5.Addon.Shanjie" || echo "$PREFIX/lib/fcitx5/shanjie.so")"
STATUS=0
dbus-run-session -- /usr/bin/python3 "$LINUX/tests/dbus_test.py" "$@" || STATUS=1
echo "fcitx5 log：$FCITX5_LOG"
exit $STATUS
