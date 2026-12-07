> 非官方的 Linux 移植，與上游作者無關；問題請回報到這個 fork，不要去問上游。

# Linux 移植計畫：把核心接到 Fcitx5

這份文件寫：核心的 C 介面怎麼對應到 Fcitx5，哪些東西從另一個專案（fcitx5-vanguard）重用，以及每一步怎麼驗證。不寫時間估計。

可行性與實測結果在 [`linux-port-feasibility.md`](linux-port-feasibility.md)。

## 前提與決定

- 新程式碼都放在 `linux/`，不改上游的檔案。
- 預設行為跟上游 Windows 版一樣：微軟注音按鍵習慣（`set_key_scheme(1)`），語意校正開啟。
- 開發環境：
  - Fcitx5 外掛在 distrobox `mint-dev`（Ubuntu 24.04，fcitx5 5.1.7）裡編。
  - 實際使用的是 flatpak 版 `org.fcitx.Fcitx5`（5.1.25）。
  - `libcore.a` 也在同一個容器裡編（容器內另裝 Rust），不跨環境。

## 1. 核心介面怎麼對應到 Fcitx5

### 1.1 按鍵：`keyEvent` 轉成 `ShanjieKey`

- 放開事件、單獨的修飾鍵：不處理。
- **按著 Alt、Super、Meta 或 Hyper**：直接放行，不呼叫核心。
  - 這跟 Windows 版一樣（`windows/tip/src/keys.rs:69`）。
  - 核心把 OPTION 和 COMMAND 當成 macOS 的意思處理，例如 rule 1o 和 Command+Backspace 會忘記詞。如果把 Alt 對成 OPTION，Alt+F 這類選單鍵會壞掉。
- `modifiers` 只組三個位元：Shift（bit0）、Ctrl（bit1）、CapsLock（bit4）。用白名單組，NumLock 自然不會被帶進去。vanguard 遇過 NumLock 開著時每個鍵都讀錯的問題。
- 鍵種：

  | Fcitx5 keysym | `kind` |
  |---|---|
  | 可列印字元 0x21–0x7E | 1 CHAR |
  | `space` | 2 |
  | `Return`、`KP_Enter` | 3 |
  | `BackSpace` | 4 |
  | `Delete` | 5 |
  | `Escape` | 6 |
  | `Left` `Right` `Up` `Down` | 7–10 |
  | `Home` `End` | 11–12 |
  | `Tab`、`ISO_Left_Tab` | 13 |
  | `Page_Up` `Page_Down` | 14–15 |
  | 其他 | 放行 |

- CHAR 的 `ch` 要給「不按 Shift 時的鍵帽」：
  - 大寫字母轉小寫。
  - Shift 後的符號用美式鍵盤表轉回去，例如 `!` 轉成 `1`、`<` 轉成 `,`。
  - 不用 keycode，因為 DBus 測試送的 keycode 是 0。
  - 已知限制：只在美式配置下成立。

- 輸出怎麼用：

  | 核心回傳 | 外掛做什麼 |
  |---|---|
  | 0 且 `handled==1` | `filterAndAccept()`，再照輸出重畫 |
  | 0 且 `handled==0` | 有 `commit` 就先送出，然後重畫，再放行這個鍵 |
  | 4（核心已自己重設） | 清掉 preedit 和候選窗，放行 |
  | 其他非 0 | 放行 |

### 1.2 組字（preedit）

- `preedit` 轉成 `fcitx::Text`。
- 游標：核心給 UTF-16 位置，Fcitx5 要 UTF-8 位元組位置，要換算。
- `active_span_utf16_*` 這一段用 Highlight 格式，其餘用 Underline。
- 客戶端支援 Preedit 就用 `setClientPreedit`，否則用 `setPreedit`。這跟 vanguard 一樣。

### 1.3 候選窗

核心自己分頁，每次輸出只給一頁。

| 輸出欄位 | Fcitx5 |
|---|---|
| `candidates[0..count]` | `CommonCandidateList` 的子類別，每頁 `count` 個 |
| `candidate_selected >= 0` | 候選窗：標籤 1–9，`setGlobalCursorIndex` |
| `candidate_selected == -1` 且 `count > 0` | 聯想列：只在第一格標 Tab（`shanjie.h:118`），不設游標 |
| `candidate_first > 0` | `hasPrev` |
| `first + count < total` | `hasNext` |
| `candidate_vertical == 1` 或 `2` | `CandidateLayoutHint::Vertical` |
| 滑鼠點選 | `shanjie_engine_pick(index)` |
| 介面上的上一頁、下一頁 | `prev()`、`next()` 只呼叫 `dispatcher.schedule`；排進去的 lambda 在主執行緒呼叫 `shanjie_engine_page(±1)`，再重畫擁有者 IC。不能在 Fcitx5 還在用那份清單時就把它換掉（vanguard 用定時器做同一件事） |

### 1.4 送字（commit）

- 只要 `commit` 不是空的，就呼叫 `ic->commitString()`。
- 每個回傳 `ShanjieOutput` 的呼叫，都先複製需要的欄位，再立刻 `shanjie_output_free`。
- 不把任何輸入內容寫進 log，這是 header 的規定。

### 1.5 重設與焦點

只有一個引擎，外掛記住目前的**擁有者**：最後一個送鍵進來的輸入情境（IC），用 `TrackableObjectReference` 存。

| 事件 | 做法 |
|---|---|
| 切換輸入法（`InputContextSwitchInputMethod`） | 只有事件的 IC 是擁有者才處理：`shanjie_engine_reset` mode 0，送出畫面上的字 |
| 失去焦點 | 只有擁有者才處理：mode 1，清掉、不送出（理由見下） |
| `reset` | 只有擁有者才處理：mode 1，跟 vanguard 一樣 |
| 按鍵來自另一個 IC | 換擁有者：先 mode 1，對語意校正的槽呼叫 `discard`（§1.7），再處理這個鍵。跟 Windows 換 owner 一樣（`windows/host/src/engine.rs:1706`） |

前三種事件不檢查擁有者的話，別的 IC 的事件會用 mode 0 把字送進錯的 IC，或把擁有者的組字清掉。

失去焦點時用 mode 1，依據是 vanguard 遇過重複送字：推測是 Fcitx5 自己會把客戶端的組字送出去。**這點沒有驗證過**，要在第 4 步手動試用時，分別在 Wayland 和 XIM 的程式各測一次。

### 1.6 引擎載入

- 在背景執行緒依序做：
  1. `shanjie_engine_new_packs`（packs 29：ACG、IT、迷因、美妝）
  2. `shanjie_engine_load_lm`
  3. `shanjie_engine_load_tinylm`
  4. `shanjie_engine_load_colloquial`
  5. 一連串設定
  6. 暖機：照 `windows/host/src/engine.rs:1214` 的 `WARM_KEYS` 送一段按鍵，丟掉期間產生的 job，最後 reset mode 1（`warm_with`）
- 順序和檔名照 `windows/host/src/engine.rs:1174`。
- 執行緒的依據：`shanjie.h:9-11` 明列可以在別的執行緒做的只有 `new*` 和 `load_*`；setter 和暖機不在裡面。能在載入執行緒做，靠的是同一條規則的前提：**同一時間只有一條執行緒碰這個 handle**。Windows 也是在載入執行緒呼叫 setter。
- 交接：載入執行緒做完後，用 `dispatcher.schedule` 把 handle 交給主執行緒；交出後載入執行緒就不再碰它。
- 載入完成前，所有鍵都放行。
- 載入途中外掛被卸載：解構時 join 載入執行緒；引擎已經載好但還沒交出的話，就地 `shanjie_engine_free`，不漏放。
- 設定值照上游 Windows 版的預設（`windows/proto/src/settings.rs:176`）。下表「核心預設」欄有值的項目，跟核心自己的預設不同：

| setter | 值 | 核心預設 |
|---|---|---|
| `key_scheme` | 1 | 0 |
| `demote` | 1 | |
| `rerank` / `rerank_level` | 1 / 1 | 0 / |
| `prediction` | 1 | |
| `pred_async` | 1 | 0 |
| `candidate_vertical` | 1 | 0 |
| `vertical_expand` | 1 | 0 |
| `fuzzy` | 0 | |
| `tone3` | 1 | |
| `abbreviation` | 0 | |
| `punct_layout` / `half_punct` | 0 / 0 | |
| `english` | 1 | 0 |
| `english_reversal_guard` / `english_key_order` | 1 / 1 | |
| `english_overwrite` | 0 | 1 |
| `set_ascii` / `set_learning` | 0 / 0 | |
| packs | 29 | 0 |
| 標點表 | Windows 版那張（`windows/host/src/engine.rs:727`） | 內建 |

詞包 mask 是 29（ACG、IT、迷因、美妝），跟 Windows 一樣。醫療包和經典台詞包的檔案跟 macOS 一樣隨套件帶上，但預設關閉；第 6 步的設定頁才能把它們打開。

### 1.7 語意校正（rerank）

每種背景工作各用一條常駐的工作執行緒，加一組由同一把 mutex 保護的狀態，照 Windows 的 `Slots`（`windows/host/src/rerank.rs:20-80`）。下面用語意校正說明；聯想列用同一套，見 §1.7.1。

| 欄位 | 意思 |
|---|---|
| `token` | 目前想要的 job 的編號（u64） |
| `queued` | 等著跑的 job |
| `running` | 工作執行緒正在跑的那份的編號，沒有就是空 |
| `done` | 跑完、還沒套用的 job |

| 操作 | 誰呼叫 | 做什麼 |
|---|---|---|
| `put(job)` | 主執行緒，key 或 pick 之後 `rerank_take` 拿到 job 時 | free `queued` 和 `done` 裡的舊 job，`token` 加一，放進 `queued`，喚醒工作執行緒。正在跑的那份從此不需要了 |
| `start` | 工作執行緒 | 取出 `queued`，`running = token` |
| `finish(t, job)` | 工作執行緒，`shanjie_rerank_run` 回來後 | `running` 清空；`t == token` 才放進 `done` 並 `dispatcher.schedule`（空 lambda），否則自己 free；notify 條件變數 |
| `discard` | 主執行緒，換擁有者或換引擎（第 6 步的 `new_shared`）時 | free `queued` 和 `done`，`token` 加一 |
| `in_flight` | 主執行緒 | `queued` 不是空的，或 `running == token` |

- **lambda 不帶 job**：`EventDispatcher::schedule` 收的是 `std::function`，必須可以複製，所以 job 一律放在槽裡。lambda 在主執行緒取出 `done`：擁有者的 IC 已經不在了就只 free；還在就 `rerank_apply`，回 0 重畫擁有者 IC，回 5 不做事，最後 free。
- **舊 job 靠 `token` 擋，不靠 `rerank_apply`**：`shanjie.h` 沒有保證 apply 會拒絕另一個引擎做出來的 job，所以換引擎或換擁有者時一定要 `discard`。同一個引擎上舊組字的 job，apply 會回 5（`shanjie.h:647-652`）。
- **Enter 之前**（候選窗沒開時）：只有 `in_flight` 才等，在條件變數上最多等 100 ms，等到 `done` 有東西就當場套用，再把 Enter 交給核心。沒有 job 在跑就完全不等。這跟 Windows 的 `ENTER_WAIT` 一樣（`windows/host/src/engine.rs:266`、`1635`、`1693`）。
- `rerank_run` 不借用引擎（`shanjie.h:642-645`），所以 `queued` 裡的 job 晚一點才跑也沒有記憶體上的風險，最多只是結果過期。
- **結束順序**：
  1. 設停止旗標，喚醒工作執行緒；它手上如果有 job，自己 free；join
  2. `dispatcher.detach()`
  3. free `queued` 和 `done` 裡剩下的 job
  4. `shanjie_engine_free`
- `EventDispatcher` 的 API 照 fcitx5 5.1.7 的 `fcitx-utils/eventdispatcher.h`：`attach` 和 `detach` 必須在主執行緒呼叫，`schedule` 可以在任何執行緒呼叫。
### 1.7.1 聯想列（背景計算）

跟 macOS、Windows 一樣用 `set_pred_async(1)`：
- macOS：偏好鍵 `predictionAsync`，沒有這個鍵就算開（`docs/spec/macos-shell.md:555`、`macos/Sources/ShanjieKit/Shell.swift:1640-1670`）。
- Windows：固定開，有自己的預測執行緒和 `PRED` 槽（`windows/host/src/engine.rs:809`、`docs/spec/windows-tip.md:162`）。
- 上游 `docs/spec/prediction.md:393` 寫「Windows 預設不開」，跟 Windows 的程式不一致。這裡以程式為準。

做法：
- 用同一個槽的型別再開一份 `pred` 槽，加一條自己的工作執行緒，跟 Windows 一樣。
- 函式換成 `shanjie_engine_pred_take`、`shanjie_pred_run`、`shanjie_engine_pred_apply`、`shanjie_pred_free`。
- 主執行緒在三個地方呼叫 `pred_take`：`key` 之後、`pick` 之後、`rerank_apply` 回 0 之後（同 `windows-tip.md:789`）。
- `pred_apply` 回 0 就重畫，回 5 不做事。核心欠著的列被某個鍵自己算掉時，也是回 5（`shanjie.h:676-681`）。
- 換擁有者、換引擎時，兩個槽都要 `discard`；結束時兩條執行緒都要 join。
- Enter 前只等語意校正那份 job，不等聯想列。Windows 的 `ENTER_WAIT` 只看 `RR`，而且核心送出時會自己把欠著的列清掉。

### 1.8 先不做

- 左側上下文（SurroundingText 傳給 `set_left_context`）
- 選字學習（`learning_open`）
- 單按 Shift 切換英數
- 設定程式：見第 6 步

## 2. 從 fcitx5-vanguard 重用什麼

| 來源 | 處理 |
|---|---|
| `addon/CMakeLists.txt` | 改寫：靜態連結 `libcore.a`，加 `pthread dl m`。不需要私有 libdir、rpath |
| `addon/data/*.conf` | 改名後重用 |
| `addon/src/vanguard.cpp` 的骨架：`InputMethodEngineV2`、`updateUI`、候選清單類別、延後翻頁、`deactivate` 的區分 | 保留結構。按鍵轉換、輸出處理、執行緒都重寫 |
| `tests/run.sh`、`run-flatpak.sh`、`profile` | 改路徑和名稱後重用 |
| `tests/dbus_typing_test.py` 的 Client、啟動、停止 | 重用 |
| `tests/dbus_typing_test.py` 的測試案例 | 重寫 |
| `packaging/flatpak-local/install.sh` | 重用，用來在本機手動試用 |
| `packaging/flatpak/*.yaml`、`.github/workflows/build.yml` | 第 7 步改寫 |
| `settings/` | 第 6 步讀懂後改寫 |
| `shim/` | 不用。那是 Swift 主佇列的實驗，跟 Rust 無關 |

## 3. 步驟與驗證

### 第 4 步：最小可用版

```
linux/
  addon/CMakeLists.txt
  addon/src/shanjie.cpp
  addon/data/shanjie-addon.conf
  addon/data/shanjie-im.conf
  scripts/stage.sh          # 編 libcore.a 和 shanjie-eval，產生 .sjlx、.sjpi，整理資料目錄
  tests/run.sh
  tests/run-flatpak.sh
  tests/profile
  tests/dbus_typing_test.py
  packaging/flatpak-local/install.sh
  README.md
```

| # | 做什麼 | 怎麼驗證 |
|---|---|---|
| 4.1 | 在 mint-dev 裝 Rust，用 `stage.sh` 編 `libcore.a` | 寫一支小 C 程式連結它：建引擎、送 `su3cl3`、按 Enter，`commit` 是預期的字 |
| 4.2 | 編外掛 | `objdump -T` 列出需要的最高 GLIBC 版本，跟 flatpak runtime 的 glibc 比對 |
| 4.3 | 在 mint-dev 的私有 DBus 跑 Fcitx5 | log 裡外掛有載入；記下背景載入加暖機的時間；DBus 測試全部通過（見下面清單） |
| 4.4 | 在 flatpak 5.1.25 的沙盒跑同一套測試 | `run-flatpak.sh` 換掉 HOME，不碰真正的設定 |
| 4.5 | 手動試用 | 用 `flatpak-local install` 裝好，請使用者重開 Fcitx5（Deck 上 `CanRestart` 是 false），在 Kate 和終端機打字，Wayland 和 XIM 的程式各測一次失去焦點 |

DBus 測試的項目：

- 載入完成：一直送鍵，直到 preedit 出現注音
- `su3cl3` 讓 preedit 出現中文，Enter 後 `CommitString` 剛好一次
- Down 或 Space 打開候選窗，標籤是數字，按數字鍵選字
- `SelectCandidate`、`NextPage`、`PrevPage`
- 組字是空的時候，Enter 沒有被處理
- Esc 清掉組字
- `Reset` 不送字
- 第二個 IC 打字時，第一個 IC 的組字被清掉、沒有送出
- 非擁有者 IC 的 FocusOut、`Reset`，不影響擁有者的組字
- Alt+字母 被放行
- FocusOut 不會重複送字
- 切換輸入法時剛好送一次
- NumLock 開著也能打字
- 語意校正：用 `cli` 或核心測試先找出一句已知會被重排的句子，打完後等，確認收到第二次 preedit，而且跟 n-gram 的結果不同
- Fcitx5 一秒後還活著

### 第 5 步：量記憶體

1. 用 flatpak 沙盒的實例，等模型全部載入，再送一段固定的按鍵暖機。
2. 讀 fcitx5 行程的 `/proc/<pid>/status`，記下 `VmRSS`、`VmHWM`、`RssAnon`、`RssFile`。模型是 mmap，只有讀到的頁才算進 RSS，所以這幾個值分開記。
3. 用同一套流程量一次沒有這個外掛的 Fcitx5，當作對照。
4. 跑三輪，取最大值，跟上游公布數字的量法一致。
5. 結果記進 `linux-port-feasibility.md`。

### 第 6 步：設定程式（最小可用版之後）

- 外掛用 `FCITX_CONFIGURATION` 列出 1.6 的設定，fcitx5-configtool 就能調整。
- 另做一支 GTK 4 加 Python 的設定程式，走 DBus 的 `Controller1.GetConfig` 和 `SetConfig`，模式照 vanguard。
- 設定改變時，只呼叫有變的 setter（`windows/host/src/engine.rs:822`）。換鍵盤配置或詞包時，用 `shanjie_engine_share` 加 `new_shared` 重建引擎。
- 驗證：DBus 測試呼叫 `SetConfig` 後行為跟著變；設定程式在 broadway 後端能把視窗建起來。

### 第 7 步：CI 建 flatpak，上傳 Actions artifact

- 新增 `.github/workflows/linux.yml`，上游的 workflow 不動。
- 流程：
  1. 抓模型
  2. 編核心
  3. 編外掛
  4. 跑 DBus 測試
  5. `flatpak-builder` 建擴充
  6. 裝起來確認外掛載得到，授權檔都在
  7. 上傳 artifact
- artifact 算是散布，所以要附上下一節的授權檔。
- push 之前先問使用者，並先讀過上游 `ci.yml`、`release.yml` 在 fork 上的觸發條件。

## 4. 散布時要附的授權

完整清單在 [`../LICENSES/data.md`](../LICENSES/data.md)。Linux 套件照 macOS App 的做法（`scripts/build-app.sh:277-461`），附上：

- `LICENSE`（Apache-2.0）
- `McBopomofo-MIT.txt`
- `data.md`（原樣）
- `name-suggestion-index-BSD-3-Clause.txt`
- `MOE-dict-revised-terms.txt` 和 `MOE-dict-concised-terms.txt`：教育部 CC BY-ND 3.0 臺灣的使用說明，要整份保留
- `colloquial-attribution.tsv`：YODAS 逐支影片、Tatoeba 逐句的署名
- `CC-BY-SA-4.0-attribution.txt`：用跟上游同一段文字產生，包含醫療包那一段。Linux 版另外加兩段：
  - 靜態連結的 Rust 標準函式庫（MIT 或 Apache-2.0）
  - 非官方聲明

## 5. 還沒驗證的

- 失去焦點時，Fcitx5 會不會替外掛送出組字（4.5 測）
- 在 5.1.7 編的外掛，flatpak 5.1.25 載不載得起來（4.4 測）。vanguard 在 5.1.23 上可以。
- 背景載入要多久（4.3 量）
