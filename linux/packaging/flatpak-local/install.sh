#!/bin/sh
# 非官方的 Linux 移植，與上游無關。
#
# 在主機上執行：不做 flatpak 擴充，直接把外掛放進 flatpak 版 Fcitx5 自己的資料目錄（做法同 fcitx5-vanguard）。
#
#   install.sh build      在 mint-dev 容器裡編外掛（資料目錄的路徑編進外掛），不動 Fcitx5
#   install.sh install    放進 Fcitx5 的資料目錄並登記；之後要重新啟動 Fcitx5，再把「善解注音（非官方移植）」加進輸入法清單
#   install.sh uninstall  全部移除
#
# 原理：flatpak 版 Fcitx5 看不到主機的 /usr，但讀得到自己的資料目錄 ~/.var/app/org.fcitx.Fcitx5/data，
# fcitx5 會從 <資料目錄>/fcitx5/addon、inputmethod 讀登記檔，登記檔的 Library 可以寫絕對路徑。
# 外掛在 Ubuntu 24.04（fcitx5 5.1.7）上編，需要 GLIBC 2.39；flatpak 的 runtime 是 2.42（docs/linux-port-plan.md 4.2）。
set -e
LINUX="$(cd "$(dirname "$0")/../.." && pwd)"
APP=org.fcitx.Fcitx5
DATA="$HOME/.var/app/$APP/data"
PREFIX="$DATA/fcitx5-shanjie"          # 資料目錄的路徑會編進外掛，所以位置固定
OUT="$LINUX/build/flatpak-local"
CONTAINER="${SHANJIE_CONTAINER:-mint-dev}"
DESKTOP_FILE="$HOME/.local/share/applications/org.fcitx.Fcitx5.Addon.Shanjie.Settings.desktop"

case "$1" in
  build)
    [ -f "$LINUX/build/stage/lib/libcore.a" ] || { echo "先在容器裡跑 linux/scripts/stage.sh" >&2; exit 1; }
    rm -rf "$OUT"
    distrobox enter "$CONTAINER" -- sh -c "set -e
      cmake -S '$LINUX/addon' -B '$OUT/build' -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX='$PREFIX' \
        -DSHANJIE_DEFAULT_DATADIR='$PREFIX/share/fcitx5-shanjie' >/dev/null
      cmake --build '$OUT/build' | tail -1
      strip --strip-unneeded '$OUT/build/shanjie.so'"
    echo "已編好：$OUT/build/shanjie.so"
    ;;
  install)
    [ -f "$OUT/build/shanjie.so" ] || { echo "先跑 $0 build" >&2; exit 1; }
    rm -rf "$PREFIX"
    mkdir -p "$PREFIX/lib/fcitx5" "$PREFIX/share" "$DATA/fcitx5/addon" "$DATA/fcitx5/inputmethod"
    cp "$OUT/build/shanjie.so" "$PREFIX/lib/fcitx5/"
    cp -r "$LINUX/build/stage/share/fcitx5-shanjie" "$PREFIX/share/"
    sed "s|^Library=.*|Library=$PREFIX/lib/fcitx5/shanjie|" "$LINUX/addon/data/shanjie-addon.conf" > "$DATA/fcitx5/addon/shanjie.conf"
    cp "$LINUX/addon/data/shanjie-im.conf" "$DATA/fcitx5/inputmethod/shanjie.conf"
    # 設定程式在沙盒外面用主機的 python3 與 GTK 4 執行，經 session bus 連到沙盒裡的 fcitx5。
    # 用 /usr/bin/python3：PATH 上第一個 python3 不一定有 PyGObject。
    mkdir -p "$PREFIX/bin" "$HOME/.local/share/applications"
    cp "$LINUX/settings/fcitx5-shanjie-settings" "$PREFIX/bin/"
    sed "s|^Exec=.*|Exec=/usr/bin/python3 $PREFIX/bin/fcitx5-shanjie-settings|" \
      "$LINUX/settings/org.fcitx.Fcitx5.Addon.Shanjie.Settings.desktop" > "$DESKTOP_FILE"
    echo "已安裝到 $PREFIX（$(du -sh "$PREFIX" | cut -f1)）"
    echo "設定程式：應用程式選單裡的「善解注音設定（非官方移植）」，或 Fcitx5 設定裡輸入法旁的齒輪。"
    echo "接著重新啟動 Fcitx5，再到 Fcitx5 設定把「善解注音（非官方移植）」加進輸入法清單。"
    ;;
  uninstall)
    rm -rf "$PREFIX"
    rm -f "$DATA/fcitx5/addon/shanjie.conf" "$DATA/fcitx5/inputmethod/shanjie.conf" "$DESKTOP_FILE"
    echo "已移除。如果已經加進輸入法清單，請到 Fcitx5 設定移掉，再重新啟動 Fcitx5。"
    ;;
  *)
    sed -n '4,8p' "$0"; exit 2
    ;;
esac
