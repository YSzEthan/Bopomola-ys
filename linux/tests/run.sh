#!/bin/sh
# 非官方的 Linux 移植，與上游無關。
#
# 在 mint-dev 這類有 fcitx5 開發檔的環境裡：編外掛、裝到 linux/build/prefix，起一個真的 fcitx5，經 DBus 送鍵測試。
#   linux/tests/run.sh                 先跑 stage.sh 已經產生的 linux/build/stage；不重跑 stage
#   SHANJIE_SANITIZE=address|thread    用 ASan／TSan 編外掛（docs/spec/linux-fcitx5.md §8.1 第 14 項）
#   SHANJIE_FCITX5_CMD="flatpak run …" 換成 flatpak 的 fcitx5（run-flatpak.sh 用）
#   SHANJIE_INSTALLED=1                測裝在系統 /usr 的外掛（deb 裝好之後）：不編、不指定資料目錄，用外掛自己的預設
# 隔離：env -i 清環境，dbus-run-session 開私有 DBus，HOME 與 XDG 目錄都指到沙盒，不碰使用者正在用的 Fcitx5。
set -e
LINUX="$(cd "$(dirname "$0")/.." && pwd)"
cd "$LINUX"
STAGE="$LINUX/build/stage"
SYSTEM_ADDONS=/usr/lib/x86_64-linux-gnu/fcitx5
if [ -n "$SHANJIE_INSTALLED" ]; then
  [ -f "$SYSTEM_ADDONS/shanjie.so" ] || { echo "系統裡沒有 $SYSTEM_ADDONS/shanjie.so；先裝 deb" >&2; exit 1; }
  SHANJIE_SKIP_BUILD=1
else
  [ -f "$STAGE/lib/libcore.a" ] || { echo "先跑 linux/scripts/stage.sh" >&2; exit 1; }
fi

BUILD="$LINUX/build/addon${SHANJIE_SANITIZE:+-$SHANJIE_SANITIZE}"
PREFIX="$LINUX/build/prefix${SHANJIE_SANITIZE:+-$SHANJIE_SANITIZE}"
if [ -z "$SHANJIE_SKIP_BUILD" ]; then
  rm -rf "$PREFIX"
  cmake -S addon -B "$BUILD" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
    -DSHANJIE_STAGE="$STAGE" -DSHANJIE_SANITIZE="$SHANJIE_SANITIZE" >/dev/null
  cmake --build "$BUILD" 2>&1 | grep -E "error|warning" || true
  # 只裝外掛和兩個 conf；資料目錄不複製，用環境變數指到 stage（省 350 MB）。
  mkdir -p "$PREFIX/lib/fcitx5" "$PREFIX/share/fcitx5/addon" "$PREFIX/share/fcitx5/inputmethod"
  cp "$BUILD/shanjie.so" "$PREFIX/lib/fcitx5/"
  cp addon/data/shanjie-addon.conf "$PREFIX/share/fcitx5/addon/shanjie.conf"
  cp addon/data/shanjie-im.conf "$PREFIX/share/fcitx5/inputmethod/shanjie.conf"
fi

SANDBOX="${SHANJIE_TEST_WORKDIR:-$LINUX/build/sandbox}"
rm -rf "$SANDBOX"
mkdir -p "$SANDBOX/home/.config/fcitx5" "$SANDBOX/run"
chmod 700 "$SANDBOX/run"
cp tests/profile "$SANDBOX/home/.config/fcitx5/profile"

PRELOAD=
case "$SHANJIE_SANITIZE" in
  address) PRELOAD="$(cc -print-file-name=libasan.so)" ;;
  thread) PRELOAD="$(cc -print-file-name=libtsan.so)" ;;
esac

if [ -n "$SHANJIE_INSTALLED" ]; then
  ADDON_DIRS="$SYSTEM_ADDONS" DATA_DIRS=/usr/share DATADIR_ENV=
else
  ADDON_DIRS="$PREFIX/lib/fcitx5:$SYSTEM_ADDONS" DATA_DIRS="$PREFIX/share:/usr/share"
  DATADIR_ENV="${FCITX5_SHANJIE_DATADIR:-$STAGE/share/fcitx5-shanjie}"
fi
echo "fcitx5 $(fcitx5 --version 2>/dev/null)；外掛 ${ADDON_DIRS%%:*}/shanjie.so"
STATUS=0
env -i \
  PATH=/usr/bin:/bin \
  LANG=C.UTF-8 \
  HOME="$SANDBOX/home" \
  XDG_CONFIG_HOME="$SANDBOX/home/.config" \
  XDG_DATA_HOME="$SANDBOX/home/.local/share" \
  XDG_CACHE_HOME="$SANDBOX/home/.cache" \
  XDG_RUNTIME_DIR="$SANDBOX/run" \
  XDG_DATA_DIRS="$DATA_DIRS" \
  FCITX_ADDON_DIRS="$ADDON_DIRS" \
  ${DATADIR_ENV:+FCITX5_SHANJIE_DATADIR="$DATADIR_ENV"} \
  FCITX5_LOG="$SANDBOX/fcitx5.log" \
  ${PRELOAD:+SHANJIE_PRELOAD="$PRELOAD"} \
  ${SHANJIE_SANITIZE:+ASAN_OPTIONS=detect_leaks=1:log_path=$SANDBOX/asan} \
  ${SHANJIE_SANITIZE:+TSAN_OPTIONS=log_path=$SANDBOX/tsan:second_deadlock_stack=1} \
  ${SHANJIE_FCITX5_CMD:+SHANJIE_FCITX5_CMD="$SHANJIE_FCITX5_CMD"} \
  dbus-run-session -- python3 "$LINUX/tests/dbus_test.py" "$@" || STATUS=1
if [ -n "$SHANJIE_SANITIZE" ]; then
  reports="$(ls "$SANDBOX"/asan.* "$SANDBOX"/tsan.* 2>/dev/null || true)"
  if [ -n "$reports" ]; then
    echo "##### $SHANJIE_SANITIZE 報告：$reports"
    STATUS=1
  else
    echo "##### $SHANJIE_SANITIZE：沒有報告"
  fi
fi
echo "fcitx5 log：$SANDBOX/fcitx5.log"
exit $STATUS
