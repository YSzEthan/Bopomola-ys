# Linux 版：Fcitx5 外掛

這份寫的是現在的行為。

範圍：核心（`core`）在 x86_64 Linux 上的建置與連結、Fcitx5 輸入法外掛（`linux/addon`）、設定程式（`linux/settings`）、更新檢查、deb 與 flatpak 擴充的打包（`linux/packaging`）、測試（`linux/tests`）與 CI（`.github/workflows/linux.yml`）。按鍵規則見 `docs/spec/keys-and-composition.md`，核心的 C 介面見 `docs/spec/c-abi.md`，隱私規則見 `docs/spec/privacy.md`。

外殼行為逐條對照 macOS 或 Windows 的實作，括號裡的檔案:行號是上游出處。

## 1. 組成與現況

### 1.1 組成

| 路徑 | 內容 |
|---|---|
| `linux/scripts/stage.sh` | 編 `libcore.a`、產生 `.sjlx`／`.sjpi`、複製詞庫與模型、產生授權檔，輸出到 `linux/build/stage` |
| `linux/addon/` | Fcitx5 外掛 `shanjie.so`（C++20，`InputMethodEngineV3`）。`src/shanjie.cpp` 是外掛本體，`src/update.*` 是更新檢查 |
| `linux/addon/data/` | 外掛與輸入法的登記檔 |
| `linux/settings/` | 設定程式 `fcitx5-shanjie-settings`（Python、GTK 4）與選單捷徑 |
| `linux/packaging/deb/` | `build-deb.sh`、`copyright.in` |
| `linux/packaging/flatpak/` | flatpak 擴充的 manifest |
| `linux/packaging/flatpak-local/` | 開發用：裝到本機 flatpak 版 Fcitx5 的腳本 |
| `linux/tests/` | DBus 整合測試 `dbus_test.py`，執行腳本 `run.sh`（系統 Fcitx5）、`run-flatpak.sh`（flatpak 版 Fcitx5）；`smoke.c` 不經 Fcitx5 直接連 `libcore.a` |

### 1.2 現況

- 版本 0.1.1（`linux/addon/CMakeLists.txt` 的 `project()`）。核心對齊上游 `3dc3cfd`。
- 只有 x86_64。
- 自動測試的 Fcitx5：5.1.7（Ubuntu 24.04）與 flathub `org.fcitx.Fcitx5` 5.1.25。
- 實機：SteamOS（KDE Plasma Wayland，flatpak）、Linux Mint（deb）。

## 2. 核心在 Linux

- 核心不改。`core/Cargo.toml` 沒有外部相依；用到 `target_os` 的只有 `mmap.rs`、`learn_store.rs`、`tinylm.rs`，Linux 走它們的 Unix 分支。
- `stage.sh` 用 `cargo build --release -p core` 編 `libcore.a`，外掛靜態連結它，再連 `pthread`、`dl`、`m`。連結時 `--exclude-libs,ALL`：只匯出 Fcitx5 要的進入點，核心的 Rust 符號不外露。
- 模型：照上游的 `scripts/fetch-models.sh` 從上游 Release 下載，用 `data/*.sha256` 核對。不重新訓練。
- 資料目錄：建置時寫死的預設路徑（deb 是 `/usr/share/fcitx5-shanjie`，flatpak 是擴充內的 `share/fcitx5-shanjie`）；環境變數 `FCITX5_SHANJIE_DATADIR` 可以改，只給測試用。
- 核心測試：`cargo test --release -p core` 在 x86_64 Linux 上 1,274 通過、0 失敗、20 忽略（v1.1.0，`1c0149d`）。
- 記憶體：沒量。

## 3. Fcitx5 外掛

### 3.1 按鍵

- 放開事件、單獨的修飾鍵：不處理。
- 按著 Alt、Super、Meta、Hyper，或 AltGr（ISO_Level3_Shift）：放行，不呼叫核心（Windows `windows/tip/src/keys.rs:69`）。
- `modifiers` 只組 Shift（bit0）、Ctrl（bit1）、CapsLock（bit4）（`keys.rs:72`）。
- 送進核心的鍵：

| keysym | kind | 條件 |
|---|---|---|
| 可列印字元 0x21–0x7E | 1 CHAR | — |
| `space` | 2 | — |
| `Return`、`KP_Enter` | 3 | — |
| `BackSpace` / `Delete` / `Escape` | 4 / 5 / 6 | — |
| `Left` `Right` `Up` `Down` | 7–10 | — |
| `Home` / `End` | 11 / 12 | — |
| `Tab`、`ISO_Left_Tab` | 13 | — |
| `Page_Up` / `Page_Down` | 14 / 15 | 上一次輸出 `candidate_vertical == 1`、`candidate_selected >= 0`，而且沒有修飾鍵（含 CapsLock，不含 NumLock）（`windows-tip.md` §3.6、`Shell.swift:2173`） |

- 上表以外的鍵：組字中先 reset mode 0 送出再放行（`Shell.swift:2176-2182`）；沒有組字就放行。
- CHAR 的 `ch`：字母轉小寫；Shift 後的符號用美式鍵盤表轉回原本的鍵（`` ~!@# `` → `` `12 ``…）。反引號與 `Ctrl+Shift+符號` 的全形鍵也走這條。
- 候選窗開著時 Ctrl+Backspace：送 BACKSPACE 加 COMMAND，忘記這個詞（照 macOS 的 ⌘⌫，`shanjie.h:502-516`）。
- 密碼欄（`PasswordOrSensitive`）：組字照常，不顯示聯想列與英文斷開提示。只帶 `Password` 的欄位，Fcitx5 預設改用鍵盤輸入法（`AllowInputMethodForPassword` 預設關），外掛收不到鍵。

### 3.2 輸出

| 核心回傳 | 外掛 |
|---|---|
| 0，`handled == 1` | `filterAndAccept`；有 commit 先送出，再畫 |
| 0，`handled == 0`，commit 不是空的 | 送出 commit，清畫面，放行 |
| 0，`handled == 0`，commit 是空的 | 畫面不變，放行（`Shell.swift:2644`） |
| `key`、`pick`、`page` 回非 0 | reset mode 1，清 preedit 與候選窗，兩個背景槽 `discard`，放行（macOS `fail()`，`Shell.swift:2769`） |
| 背景工作 `take`、`apply` 回非 0（不是 5） | 清畫面，兩個槽 `discard` |

- 每個 `ShanjieOutput` 先複製需要的欄位，再 `shanjie_output_free`。
- 送出一律經 `commitText()`（§3.11 的自動空格在這裡套用）。

### 3.3 組字

- 游標：UTF-16 位置換成 UTF-8 位元組位置。
- 整段底線；高亮優先用英文段（`english_run_*`），沒有才用 `active_span_*`（Windows `doc.rs:157-163`）。
- 每次都送 `updatePreedit`，不去重。
- 客戶端支援 Preedit 用 `setClientPreedit`，否則 `setPreedit`。
- 英文段開著、沒有候選字時，aux 區顯示「空白：英文斷開」（`Shell.swift:2701`）。

### 3.4 候選窗

| 輸出 | Fcitx5 |
|---|---|
| `candidates[0..count]` | `CommonCandidateList` 子類別，每頁 `count` 個 |
| `candidate_selected >= 0` | 候選窗：標籤 1–9，`setGlobalCursorIndex` |
| `candidate_selected == -1`、`count > 0` | 聯想列：第一格標 ⇥，其他不標號，不設游標（`CandidateCells.swift:214-219`） |
| `candidate_vertical` 1 或 2 | `CandidateLayoutHint::Vertical` |
| `candidate_first > 0`／`first + count < total` | `hasPrev`／`hasNext` |
| 面板的上一頁、下一頁 | 主執行緒呼叫 `shanjie_engine_page(±1)` 再重畫（Windows `engine.rs:1928-2004`） |
| 滑鼠點選 | 只有擁有者能點；聯想列在等新結果時不送；`shanjie_engine_pick(index)` |

- `set_vertical_expand(0)`：Fcitx5 的候選面板畫不出 3×9 網格。

### 3.5 擁有者與組字結束

只有一個引擎。外掛用 `TrackableObjectReference` 記住擁有者 IC（最後送鍵進來的那個）。組字結束時，畫面上的字留在文件裡（macOS `Shell.swift:2332-2353`）。

失去焦點時，Fcitx5 自己送出客戶端組字再 reset（fcitx5 5.1.7 `instance.cpp:1037-1051`）；客戶端帶 `ClientUnfocusCommit` 時改由客戶端送；組字放在面板上時兩者都不送。

| 事件 | 做法 |
|---|---|
| 擁有者失去焦點，客戶端組字有字 | mode 1 只清引擎，字由 Fcitx5 或客戶端送出。看 `clientPreedit()` 是否為空，不看 Preedit 旗標（可被 Ctrl+Alt+P 切換） |
| 擁有者失去焦點，客戶端組字是空的 | mode 0 自己送出 |
| 點組字區（`InvokeAction`） | mode 0 送出一次並 `filter`。不用 Fcitx5 預設做法（會送兩次，`inputmethodengine.cpp:46-53`） |
| 擁有者切換輸入法 | mode 0 自己送出 |
| 擁有者收到客戶端 `reset` | mode 0（macOS `commitComposition`） |
| 換擁有者，舊 IC 已沒有焦點 | mode 1，清兩個槽，再處理這個鍵 |
| 換擁有者，舊 IC 還有焦點 | mode 0 送給舊 IC |
| 密碼欄 | 一律 mode 1；preedit 帶 `TextFormatFlag::DontCommit` |

### 3.6 引擎載入

在背景執行緒依序做，任何一步失敗就算載入失敗：

1. `shanjie_engine_new_packs`（依設定的詞包）；失敗就不帶詞包再試一次。
2. `load_lm` → `load_tinylm` → `load_colloquial`。
3. `set_pred_async(1)`。
4. 下表的 setter。
5. `set_ascii(0)`、`set_learning(0)`。
6. `set_punctuation`，Windows 的標點表（`engine.rs:736-747`）。
7. 暖機：送 `WARM_KEYS` 14 個鍵（`engine.rs:1214`），最後 reset mode 1；只有最後的 reset 失敗才重載一次、不暖機（`engine.rs:1244-1292`）。

| setter | 值 |
|---|---|
| key_scheme | 1（微軟注音，固定） |
| profile | 1（書面，固定，§3.7） |
| punct_layout／half_punct | 0／0（固定） |
| vertical_expand | 0 |
| 其他 | 依設定（§4） |

- 載入完成前所有鍵放行。載入加暖機實測約 3.9 秒。
- 交接：載入執行緒把 handle 放進有鎖的槽，`dispatcher.schedule` 一個不帶東西的 lambda；主執行緒在 lambda 裡取出。
- 卸載時：join 載入執行緒（載入不能中途取消），`detach`，槽裡沒取走的引擎 `engine_free`。
- 換鍵盤排列或詞包：`share` 加 `new_shared` 在背景重建（約 820 ms），組字結束才換上。重建途中設定又改了：排列或詞包有變就再建一次，其他設定直接補送。

### 3.7 聊天／書面

固定書面（`set_profile(1)`），不給設定。KDE Wayland 上 Fcitx5 拿不到前景程式名稱：Wayland 前端所有程式共用一個 IC、`program` 是空的；ibus 前端的 `program` 是 DBus 連線編號。照上游「取不到程式就用 formal」（`Shell.swift:640-652`、`windows/host/src/profile.rs:155-175`）。

### 3.8 背景工作：語意校正與聯想列

各一條常駐工作執行緒（Windows `windows/host/src/rerank.rs:20-80`、`pred.rs`），共用同一種槽：

| 欄位 | 意思 |
|---|---|
| `token` | 目前想要的 job 編號 |
| `queued` | 等著跑的 job |
| `running` | 正在跑的編號 |
| `done` | 跑完、還沒套用的 job |

- take 的時機：語意校正在 `key`、`pick` 之後；聯想列在 `key`、`pick`、`rerank_apply` 回 0 之後（`shanjie.h:663`）。
- 套用在主執行緒，先語意校正、再聯想列；回 0 重畫，回 5 不做事，其他非 0 走 §3.2。舊 job 靠 `token` 與 `discard` 擋掉。
- Enter（候選窗沒開時）：`done` 有語意校正結果就當場套用；還在跑就最多等 100 ms（Windows `engine.rs:1621-1666`、macOS `Shell.swift:1608-1630`）。不等聯想列。
- 卸載順序：更新檢查收尾（§5）→ 取消計時器 → join 載入執行緒 → 停止旗標、喚醒並 join 兩條工作執行緒 → `dispatcher.detach()` → free 槽裡的 job 與引擎。

### 3.9 聯想列等 100 ms

- 按鍵的輸出不帶聯想列（`shanjie.h:663-666`），外掛保留舊的聯想列。條件：輸出沒有候選、不是候選窗、沒有英文提示、不是密碼欄、`pred_pending == 1`、原本有被動聯想列（`macos-shell.md` §14.3、Windows `poll.rs:22`、`:176-199`）。
- 等的時候點舊聯想列不送；超過 100 ms 沒有新結果就收起來，組字留著。計時器精確度 1 ms。
- 組字結束、換擁有者、核心回錯、換引擎時取消計時器。

### 3.10 選字學習與前文

出處：`docs/spec/learning.md` §2.2、§3.1、§9.2、§10、§11；`privacy.md` §5.1；Windows `engine.rs:971-987`、`leftctx.rs:95-167`。

- 開檔：引擎開始使用時在主執行緒 `learning_open` → `set_learning(0)` → 執行排隊的清除。第一次載入完成與換上新引擎時各一次。還沒換上的引擎不開檔。
- 位置：Fcitx5 資料目錄的 `fcitx5/shanjie/learning`（flatpak 版在 `~/.var/app/org.fcitx.Fcitx5/data/fcitx5/shanjie/learning`）。開檔失敗只記在記憶體。
- 閘門：每次 `key`、`pick` 之前 `set_learning`，設定開著而且不是密碼欄才是 1；組字結束、換擁有者、核心回錯時設 0。設定關掉只停止學新的，已學的照用。
- 前文：只在可能開始組字的鍵之前送，來源是 `surroundingText()`。
  - 密碼欄送 NULL；外掛送出字之後、客戶端還沒回報新的前文時也送 NULL（Fcitx5 不會自己更新，`inputcontext.cpp:416-424`）。
  - 從游標往前最多 256 字元，斷在最後一個換行、NUL 或 U+FFFC 之後，控制字元換成空白，最多 64 個 scalar。
  - 不存檔、不記 log。
- 清除與狀態：sub-config `fcitx://config/addon/shanjie/learning`（`Controller1` 的 `GetConfig`／`SetConfig`）。讀：`OpenOk`、`WriteFailed`、`LastClearRc`；寫 `Clear=True` 呼叫 `learning_clear`，引擎還沒載好就排隊。

### 3.11 中英文之間自動加空格

出處：`docs/spec/english-mixed.md` §9；Windows `windows/tip/src/cjk_spacing.rs`。

- 設定預設關。送出時在漢字與 `A-Za-z0-9` 相鄰處插空白，開頭跟上一個字比（`apply_str`）。密碼欄不插。
- 上一個字記在記憶體：
  - 送出之後：送出文字的最後一個字。
  - 放行的鍵：照 `passthrough_next_kind`。
  - 換擁有者、失去焦點、客戶端 Reset、點組字區、核心回錯：「未知」。
  - 開始組字時有新鮮的前文，就改用前文的最後一個字。
- 失去焦點時 Fcitx5 自己送出的組字不經過外掛，不插空白。

## 4. 設定

存在 Fcitx5 的 `conf/shanjie.conf`。Fcitx5 自己的設定視窗與 `fcitx5-shanjie-settings` 改的是同一份（`Controller1` 的 `fcitx://config/inputmethod/shanjie`），改了立刻生效。

| 分頁 | 區塊 | 選項（預設） |
|---|---|---|
| 一般 | 鍵盤 | 鍵盤排列（標準） |
| 選字 | 選字 | 即時預測（開）、可省略韻母（關）、中英混打（開）、快打時鍵序顛倒不當英文（開）、依按鍵順序判斷英文（開）、重複按鍵視為英文（關）、中英文之間自動加空格（關）、避免把敏感字詞排在前面（開）、語意校正（開）、語意校正強度（標準） |
| 選字 | 選字記憶 | 選字學習（開）；狀態與「清除選字記憶…」 |
| 選字 | 詞包 | 動漫與遊戲（開）、經典台詞（關）、IT 與 AI（開）、美妝與保養（開）、網路與實況（開）、醫學與藥品（關） |
| 選字 | 模糊輸入 | ㄣ／ㄥ、ㄓ／ㄗ、ㄔ／ㄘ、ㄕ／ㄙ、鄰鍵打錯、單一注音打錯（全關）；容許口語讀音與三聲變調（開） |
| 外觀 | 候選窗 | 候選窗直排（關） |
| 關於 | 更新 | 自動檢查更新（開）、有新版本時通知我（開）；版本、上次檢查、「立即檢查」 |

- 共 28 項。預設值照 Windows；醫學詞包照 macOS 預設關；候選窗預設橫排。
- 不給設定：按鍵習慣（固定微軟注音）、標點排列與部分符號半形（只在 Mac 按鍵習慣有作用）、聊天／書面（§3.7）。
- 設定程式的命令列：`--list`、`--set KEY=VALUE`、`--check`（每個選項都在某一頁）、`--learning`、`--clear-learning`。
- 設定程式要 PyGObject 與 GTK 4.10 以上。flatpak 沙盒裡沒有，flatpak 版用主機的 python3 執行擴充裡的程式。

## 5. 更新檢查

照 `docs/spec/install-and-update.md` §3 的時機與規則，只做到檢查與通知；不下載、不安裝，由使用者用 apt 或 flatpak 更新。程式：`linux/addon/src/update.cpp`（網路與純函式）、`shanjie.cpp` 的 `Updater`。

| 項目 | macOS（§3） | Linux |
|---|---|---|
| 讀什麼 | 有 EdDSA 簽章的 `appcast.xml` | GitHub `releases/latest` 的 `tag_name`（`linux-vX.Y.Z`），不驗簽章 |
| 誰會查 | release／test 組建 | CMake `SHANJIE_RELEASE_BUILD`（deb、flatpak 打開）；原始碼編的是「開發版」，不查 |
| 時機 | 啟動 60 秒後，之後每小時看一次 | 外掛載入 60 秒後，之後每小時看一次 |
| 每日限制 | `shouldCheck` | 同：關著不查；沒查過、滿 24 小時、上次在未來才查；開始就記時間 |
| 立即檢查 | 不受開關影響 | 同（sub-config `fcitx://config/addon/shanjie/update` 寫 `CheckNow`） |
| 結果 | 已是最新／有新版本 X／檢查失敗 | 同；失敗不清已知版本；記下結果的版本不是目前版本就丟掉結果 |
| 通知 | 背景檢查查到、兩個開關都開；同一個識別碼取代 | 背景檢查查到、兩個開關都開；經 Fcitx5 notifications 模組；不取代、不收回 |
| 按通知 | 開善解更新 | `xdg-open` 開 Release 頁 |
| 安裝 | 善解更新（Sparkle） | 使用者自己用 apt／flatpak |

- 網路：背景執行緒用 libcurl（7.85 以上），連線逾時 5 秒、整體 10 秒、`CURLOPT_NOSIGNAL`、回應上限 1 MB、轉址只收 https；卸載時 progress callback 中止，最多等約 1 秒。
- 狀態存在 `conf/shanjie-update.conf`（`By`、`LastCheck`、`Result`、`Available`）。
- 通知不留 id：notifications 模組在通知服務重啟後會重發 id，留著的可能指到別的外掛的通知（fcitx5 5.1.7 `notifications.cpp:68-73`、`:171`）。一天最多查一次，所以同一版每天最多一則。
- 外掛是 OnDemand：沒切到善解、也沒開設定程式時不會載入，也就不連網。
- 測試用 `SHANJIE_UPDATE_TEST_URL`：只收 `http://127.0.0.1:` 或 `http://127.0.0.1/` 開頭；設了之後開發版也查，間隔改成 1 秒。跟 macOS 不同：macOS 在 `CI` 有設時拒絕測試清單，Linux 的 CI 要跑第 22 項，所以改成只收本機網址。

## 6. 隱私

對照 `docs/spec/privacy.md`：

- 日誌：只記靜態字串與回傳碼。不記組字、候選、按鍵、前文、程式名稱；更新檢查不記版本、網址或錯誤內容。
- 連網：只有更新檢查（§5）。User-Agent 只寫 `fcitx5-shanjie`，不帶使用者內容；GitHub 看得到 IP。預設開，設定可關；開發版不連網。
- 密碼欄：不學、不送前文、不顯示聯想列與英文提示、不插空白、組字結束一律 mode 1 並帶 `DontCommit`。
- 前文：不存檔、不記 log。

## 7. 打包、CI 與發版

### 7.1 deb

- `linux/packaging/deb/build-deb.sh`：`cmake -DCMAKE_INSTALL_PREFIX=/usr -DSHANJIE_RELEASE_BUILD=ON`，`--strip` 安裝，`dpkg-shlibdeps` 產生相依，`dpkg-deb -Zxz`。
- 相依：`fcitx5 (>= 5.1)`、shlibs（含 `libcurl4t64`）、`python3`、`python3-gi`、`gir1.2-gtk-4.0 (>= 4.10)`。
- 輸出 `fcitx5-shanjie_<版本>-1_amd64.deb`。

### 7.2 flatpak 擴充

- `org.fcitx.Fcitx5.Addon.Shanjie`，擴充點 `org.fcitx.Fcitx5.Addon`，裝在 `/app/addons/Shanjie`。
- `org.kde.Sdk//6.11`（跟 flathub 的 Fcitx5 一致），`build-extension: true`。
- KDE SDK 沒有 Rust：核心用 `stage.sh` 先編好的 `libcore.a`。
- 輸出 `fcitx5-shanjie-<版本>-x86_64.flatpak`。

### 7.3 授權檔

照 macOS App（`scripts/build-app.sh`）附上 `LICENSE`、`McBopomofo-MIT.txt`、`data.md`、`name-suggestion-index-BSD-3-Clause.txt`、兩份 MOE 使用說明、`colloquial-attribution.tsv`、`CC-BY-SA-4.0-attribution.txt`。

- `CC-BY-SA-4.0-attribution.txt` 由 `stage.sh` 從 `scripts/build-app.sh` 原樣抽出，與 macOS App 的逐位元組相同；Linux 版在最後加一段（靜態連結的 Rust 標準函式庫，MIT OR Apache-2.0）。抽不出來或內容不完整就失敗。
- 不附 `Sparkle-MIT.txt`（沒用 Sparkle）。
- 醫學詞包照 macOS 附上（含 `medical-protect.tsv`），預設關。
- deb 的 `copyright` 由 `copyright.in` 產生，指向上面這些檔。

### 7.4 CI（`.github/workflows/linux.yml`）

- 觸發：push、`linux-v*` tag、手動。
- 每次：Ubuntu 24.04 裝 Fcitx5 開發檔、GTK 4、libcurl 開發檔；Rust 1.97.1（同上游 `ci.yml`）；`fetch-models.sh`；`stage.sh`；`run.sh` 全部；第 14、16、22 項另跑 ASan、TSan。
- 打包：改到 `linux/packaging/`、`linux/scripts/stage.sh`、`linux/addon/CMakeLists.txt` 或這個 workflow，或手動、或 tag 時：
  1. 做 deb，`apt-get install` 裝起來，`SHANJIE_INSTALLED=1 run.sh 1 2 9 17 19 22`。
  2. `flatpak-builder` 建擴充，裝進 flatpak 版 Fcitx5，`SHANJIE_FLATPAK_EXTENSION=1 run-flatpak.sh 1 2 9 17 19 22`。
- 失敗時印出 fcitx5 的 log。

### 7.5 發版

- 版本號只寫在 `linux/addon/CMakeLists.txt` 的 `project()`；裝出去的登記檔在建置時補上 `Version=`。
- 推 `linux-v<版本>` tag：tag 要等於 `linux-v` 加 CMake 版本，不一致就失敗；通過後把 deb 與 flatpak 放上 GitHub Release。
- tag 不用 `v` 開頭：`v*` 會觸發上游 `release.yml`。

### 7.6 命名

- 對使用者顯示：善解輸入法／BopoMola。
- 程式碼裡保留 `shanjie`（同上游的 `shanjie.h`、Rust 套件、`SHANJIE_` 環境變數）：外掛 ID `shanjie`、套件 `fcitx5-shanjie`、flatpak ID `org.fcitx.Fcitx5.Addon.Shanjie`、設定檔與選字記憶的路徑。

## 8. 驗證方式

### 8.1 DBus 整合測試（`linux/tests/dbus_test.py`）

`run.sh` 用 `env -i` 清環境、`dbus-run-session` 開私有 DBus，HOME 與 XDG 目錄指到沙盒，起一個真的 fcitx5，扮演 DBus 客戶端送鍵。`run-flatpak.sh` 用同一套測試跑 flatpak 版 Fcitx5（換掉 HOME、關掉 wayland／x11 socket）。

| # | 項目 |
|---|---|
| 1 | 載入完成 |
| 2 | `su3cl3` + Enter 送出剛好一次；空組字時 Enter 放行 |
| 3 | 候選窗：Down 打開、數字選字、`SelectCandidate`、`NextPage`／`PrevPage` |
| 4 | PageDown 只有直排候選窗開著才吃；NumLock 不影響 |
| 5 | Esc 清組字；客戶端 Reset 送出剛好一次 |
| 6 | FocusOut：Preedit × ClientUnfocusCommit 四種組合，送出次數剛好；切換輸入法 |
| 7 | 換擁有者 |
| 8 | Alt 放行；NumLock 下照常打字；F5 先送出再放行 |
| 9 | 密碼欄 |
| 10 | 語意校正（背景算）；Enter 最多等 100 ms |
| 11 | 聯想列 |
| 12 | 英文段的提示 |
| 14 | 卸載：載入途中、背景工作在跑時（預設不跑，CI 在 ASan／TSan 下跑） |
| 15 | 點組字區；打字途中切換 Preedit 後失去焦點 |
| 16 | 設定：讀寫、立即生效、組字中換詞包、存檔後重啟；設定程式的命令列與視窗自我測試（GTK broadway 後端） |
| 17 | 選字學習：學、密碼欄與關掉時不學、忘記、換引擎與重啟後還在、清除、開不了檔 |
| 18 | 聯想列等 100 ms |
| 19 | 前文 |
| 20 | 中英文之間自動加空格 |
| 21 | 反引號與 `Ctrl+Shift+符號` 打全形 |
| 22 | 更新檢查：本機的假 Release 伺服器與私有 DBus 上的假通知服務；有新版、已是最新、tag 不對、伺服器錯誤、開關、請求卡住時卸載、拒絕非本機的測試網址 |

- 編號 13 空著（原本測聊天／書面，現在固定書面）。
- 結果：188/188，Fcitx5 5.1.7 與 flatpak 5.1.25；第 14、16、22 項在 ASan、TSan 下沒有報告；打包後安裝再測 69/69。
- 其他測試一律先把「自動檢查更新」關掉，CI 不連 GitHub。

### 8.2 其他

- 選字結果：核心沒改，不跑評測。
- 實機：SteamOS（KDE Plasma Wayland，flatpak）、Linux Mint（deb）。

## 9. 已知限制與範圍外

### 9.1 跟 macOS／Windows 的差異

| 項目 | macOS／Windows | Linux |
|---|---|---|
| 聊天／書面 | 依程式切換 | 固定書面（§3.7） |
| 選字學習 | 認不出程式不學 | 只擋密碼欄（Linux 認不出程式，照上游規則會完全不學） |
| 中英自動空格 | 排除終端機、Vim、密碼管理器 | 開了就全域生效（預設關） |
| 前文 | 終端機只送最後兩個漢字 | 沒有特別處理 |
| 按鍵習慣 | 可選 | 固定微軟注音 |
| Shift 單按切換 | 有 | 用 Fcitx5 內建切換輸入法 |
| 直排 3×9 | Windows 有 | 無（Fcitx5 面板畫不出網格） |
| 瀏覽器第一個音節不顯示預測 | 有 | 無（拿不到程式名稱） |
| `ch` | 實體鍵位 | keysym，只在美式配置下相同 |
| 不要備份選字記憶 | 有 | 無（Linux 沒有統一的備份排除旗標） |
| 更新 | 下載、驗證、安裝 | 只通知 |

### 9.2 還沒驗證

1. X11、GNOME 與其他桌面環境。
2. 前文在哪些程式有作用；終端機是否提供 surrounding text。
3. flatpak 沙盒裡按通知能不能開瀏覽器。
4. 記憶體用量。
5. 核心回非 0 碼的處理路徑：核心沒有可以穩定觸發錯誤的輸入，只靠程式碼審查。
6. ARM、舊版 glibc。
