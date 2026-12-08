> **非官方的 Linux 移植，與上游作者無關。** 這個目錄是 fork 自 [Nanako0129/BopoMola](https://github.com/Nanako0129/BopoMola)（Apache-2.0）之後另外加的 Fcitx5 外殼。問題請回報到這個 fork，不要去問上游。

# Fcitx5 外掛（實驗中）

把上游的核心（`core/`，經 `core/include/shanjie.h` 的 C 介面）接到 Fcitx5，做成注音輸入法。規格（現在的行為與每一條的上游出處）在 [`docs/spec/linux-fcitx5.md`](../docs/spec/linux-fcitx5.md)；開發紀錄在 [`docs/linux-port-plan.md`](../docs/linux-port-plan.md)。

可以打注音、選字、送出，語意校正與聯想列在背景算；有設定（Fcitx5 設定視窗裡輸入法旁的齒輪，或獨立的設定程式 `settings/fcitx5-shanjie-settings`）。有選字學習與前文、中英文之間自動加空格、聯想列等 100 ms（規格 §3.9–§3.11）。單按 Shift 切換等不做（規格 §9.1）。終端機裡看不到組字時，按 Fcitx5 內建的 Ctrl+Alt+P，組字就會改畫在候選窗上。

## 安裝

到 [Releases](https://github.com/YSzEthan/Bopomola-ys/releases) 下載 `linux-v` 開頭那一版的檔案。只有 x86_64。

**deb**（Debian、Ubuntu 24.04 以後、Linux Mint 22 以後；用系統的 Fcitx5 5.1 以上）

```sh
sudo apt install ./fcitx5-shanjie_<版本>-1_amd64.deb
```

**flatpak**（用 flathub 的 Fcitx5，`org.fcitx.Fcitx5`；例如 SteamOS）

```sh
flatpak install --user ./fcitx5-shanjie-<版本>-x86_64.flatpak
```

裝好後：

1. 重新啟動 Fcitx5。
2. 到 Fcitx5 設定把「善解輸入法（非官方移植）」加進輸入法清單。

**設定**

- 兩種都可以在 Fcitx5 設定視窗裡，按輸入法旁的齒輪改。
- deb 另外會在應用程式選單放「善解輸入法設定（非官方移植）」，就是 `fcitx5-shanjie-settings`。
- flatpak 版的設定程式裝在擴充裡，但沙盒裡沒有 GTK 4 的 Python 綁定，所以要用主機的 python3 執行。主機要有 PyGObject 與 GTK 4.10 以上。
  - 直接執行：

    ```sh
    /usr/bin/python3 "$(flatpak info --show-location org.fcitx.Fcitx5.Addon.Shanjie)/files/bin/fcitx5-shanjie-settings"
    ```

  - 想放進應用程式選單（擴充沒辦法自己放）：

    ```sh
    D="$(flatpak info --show-location org.fcitx.Fcitx5.Addon.Shanjie | sed 's|/[0-9a-f]*$|/active|')/files"
    sed "s|^Exec=.*|Exec=/usr/bin/python3 $D/bin/fcitx5-shanjie-settings|" \
      "$D/share/applications/org.fcitx.Fcitx5.Addon.Shanjie.Settings.desktop" \
      > ~/.local/share/applications/org.fcitx.Fcitx5.Addon.Shanjie.Settings.desktop
    ```

    用 `active` 這個路徑，更新擴充之後選單照樣指到新版。

**更新**

- 裝的版本每天最多連一次 GitHub，看有沒有新版本；有的話發一則系統通知，設定程式的「關於」頁也會顯示。GitHub 看得到你的 IP 與 User-Agent `fcitx5-shanjie`，不會送出輸入內容或帳號。
- 不會自己下載或安裝：照上面「安裝」的指令裝新版的檔案，再重新啟動 Fcitx5。
- 不想連網：在設定裡關掉「自動檢查更新」。自己從原始碼編的版本不檢查。

**移除**：`sudo apt remove fcitx5-shanjie`，或 `flatpak uninstall org.fcitx.Fcitx5.Addon.Shanjie`。

- 設定存在 Fcitx5 的 `conf/shanjie.conf`，選字記憶在 Fcitx5 資料目錄的 `fcitx5/shanjie/learning/`。兩者都不會跟著移除。
- flatpak 版的這兩個都在 `~/.var/app/org.fcitx.Fcitx5/` 底下。

## 目錄

| 路徑 | 內容 |
|---|---|
| `scripts/stage.sh` | 編核心（`libcore.a`）與 `shanjie-eval`，產生 `.sjlx`、`.sjpi`，整理資料目錄到 `build/stage/` |
| `addon/` | 外掛本體（`src/shanjie.cpp`）、CMake、兩份 Fcitx5 登記檔 |
| `settings/` | 設定程式（Python + GTK 4.10 以上），經 DBus 讀寫外掛的設定 |
| `tests/smoke.c` | 不經 Fcitx5，直接連 `libcore.a` 打 `su3cl3` + Enter |
| `tests/run.sh` | 起一個隔離的 fcitx5，經 DBus 送鍵測試（`dbus_test.py`） |
| `tests/run-flatpak.sh` | 同一套測試，改用主機上 flatpak 版的 Fcitx5 |
| `packaging/deb/` | 做 deb（`build-deb.sh`） |
| `packaging/flatpak/` | flatpak 版 Fcitx5 的擴充（`org.fcitx.Fcitx5.Addon.Shanjie`），由 CI 用 `flatpak-builder` 建 |
| `packaging/flatpak-local/` | 不做擴充，直接放進本機 flatpak 版 Fcitx5 的資料目錄（開發用） |

`build/` 是輸出，不進版控。

## 建置與測試

需要一個有 fcitx5 開發檔、cmake、C++20 編譯器與 Rust 的環境（測試時用的是 Ubuntu 24.04 容器，fcitx5 5.1.7）。模型要先用上游的 `scripts/fetch-models.sh` 下載到 `data/lm/`。

```sh
linux/scripts/stage.sh            # 核心與資料，約 350 MB
linux/tests/run.sh                # 編外掛並跑 DBus 測試
SHANJIE_SANITIZE=thread linux/tests/run.sh      # TSan 版；address 是 ASan
SHANJIE_SANITIZE=address linux/tests/run.sh 14  # 卸載測試
linux/tests/run-flatpak.sh        # 在主機上：flatpak 版 Fcitx5 的沙盒
```

測試都在私有 DBus 與換過的 HOME 裡跑，不會動到正在用的 Fcitx5。

## 版本與發版

- 版本號只寫在 `addon/CMakeLists.txt` 的 `project()`；裝出去的登記檔在建置時補上 `Version=`。
- CI（`.github/workflows/linux.yml`）每次 push 都跑測試；改到打包相關的檔、手動執行、或推 tag 時，另外做 deb 與 flatpak 擴充，裝起來再測一次。
- 發版：把版本號改好後推 `linux-v<版本>` 的 tag（例如 `linux-v0.1.0`），CI 做完會把 deb 與 flatpak 放上 GitHub Release。tag 不用 `v` 開頭：那會觸發上游給 macOS 與 Windows 發版的 `release.yml`。
- 附上的授權檔與出處標示見 `packaging/deb/copyright.in` 與規格 §7.3。

## 授權

外掛程式碼與上游同樣是 Apache-2.0。詞庫與模型各有授權（見 [`LICENSES/data.md`](../LICENSES/data.md)），`stage.sh` 會把需要附的授權檔放進 `share/fcitx5-shanjie/LICENSES/`。完整清單見規格 §7.3。
