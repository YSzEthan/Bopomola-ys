> 非官方的 Linux 移植，與上游作者無關；問題請回報到這個 fork，不要去問上游。
>
> 這份是開發紀錄。現在的行為以 [`docs/spec/linux-fcitx5.md`](spec/linux-fcitx5.md) 為準。

# Linux 移植計畫：把核心接到 Fcitx5

這份文件記錄核心的 C 介面怎麼對應到 Fcitx5，每一條行為都附上上游 macOS 或 Windows 外殼的出處（檔案:行號），也列出各步驟怎麼驗證。不寫時間估計。可行性與實測結果在 [`linux-port-feasibility.md`](linux-port-feasibility.md)。

## 0. 原則

- **外殼行為跟上游一致**：macOS 和 Windows 兩邊做法相同的，照做。兩邊不同的，選跟 Fcitx5 模型比較像的那一邊，並寫出理由。
  - Fcitx5 的組字跟 macOS 的 marked text 一樣，不在文件裡。
  - 按鍵、鍵盤、設定預設值跟 Windows 比較接近。
- 預設值照 Windows：`key_scheme` 1、語意校正開、聯想列在背景算。例外列在 §1.6。
- 新程式碼都放在 `linux/`，不改上游的檔案。
- 每一條行為都附上上游的出處（檔案:行號）。

## 1. 核心介面怎麼對應到 Fcitx5

### 1.1 按鍵

- 放開事件、單獨的修飾鍵：不處理。
- 按著 Alt、Super、Meta、Hyper，或 AltGr（ISO_Level3_Shift）時：放行，不呼叫核心。
  - 跟 Windows 一樣（`windows/tip/src/keys.rs:69`）。
  - macOS 會把 Option、Command 的位元送進核心，但 Linux 鍵盤的用法跟 Windows 一樣。
- `modifiers` 只組 Shift（bit0）、Ctrl（bit1）、CapsLock（bit4），跟 Windows 一樣（`keys.rs:72`）。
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
| `Page_Up` / `Page_Down` | 14 / 15 | **只有在上一次輸出 `candidate_vertical == 1`、`candidate_selected >= 0`，而且沒有按修飾鍵時才送**。這裡的修飾鍵包含 CapsLock，但不包含 NumLock（`windows-tip.md:208`、`Shell.swift:2173`） |

- 上表以外的鍵（F 鍵、小鍵盤數字等）：
  - 組字中先用 reset mode 0 送出，再放行。跟 macOS 一樣（`Shell.swift:2176-2182`），因為 Fcitx5 的組字不在文件裡。
  - 沒有組字就直接放行。
- CHAR 的 `ch`（不按 Shift 時的鍵帽）：
  - 字母轉小寫，Shift 後的符號用美式鍵盤表轉回原本的鍵。
  - 上游兩邊都用實體鍵位（Windows 用 VK 碼、macOS 用 keyCode）。用 keysym 只在美式配置下結果相同，列為已知限制。
  - 不用 keycode 的原因：DBus 測試送的 keycode 是 0。
- 密碼欄（`CapabilityFlag::PasswordOrSensitive`）：組字照常，不顯示聯想列和英文斷開提示，結束規則見 §1.5。只帶 `Password` 的欄位，Fcitx5 預設改用鍵盤輸入法，外掛收不到鍵（`instance.cpp:1626`，`AllowInputMethodForPassword` 預設關）；外掛的這條路徑只有 `Sensitive`，或使用者打開那個選項時才會走到。

### 1.2 輸出怎麼處理

| 核心回傳 | 外掛做什麼 | 依據 |
|---|---|---|
| 0，`handled == 1` | `filterAndAccept`，有 commit 先送出，再畫畫面 | 兩邊 |
| 0，`handled == 0`，commit 不是空的 | 先送出 commit，畫面清空，放行 | 兩邊 |
| 0，`handled == 0`，commit 是空的 | 什麼都不碰，放行 | macOS `Shell.swift:2644` |
| `key`、`pick`、`page` 回傳非 0 碼 | reset mode 1，清掉 preedit 和候選窗，兩個背景槽都 `discard`，放行這個鍵 | macOS `fail()`（`Shell.swift:2769`）。Windows 只清掉擁有者、不 reset（`engine.rs:1780-1791`），這裡照 macOS |
| 背景工作的 `take`、`apply` 回傳非 0 碼（不是 5） | 清掉畫面，兩個槽都 `discard`。這時沒有按鍵，所以沒有「放行」可言（`shanjie.h:16-18`）。碼是 4 時引擎已經自己 reset 過了 | 同上 |

- 每個回傳 `ShanjieOutput` 的呼叫，都先複製需要的欄位，再立刻 `shanjie_output_free`。
- log 裡不寫任何輸入內容。

### 1.3 組字（preedit）

- 游標：核心給的是 UTF-16 位置，Fcitx5 要 UTF-8 位元組位置，要換算。
- 格式：
  - 整段加底線。
  - 高亮範圍優先用英文段（`english_run_*`），沒有英文段才用 `active_span_*`，跟 Windows 一樣（`windows/tip/src/doc.rs:157-163`）。
- 每次都送 `updatePreedit`，不做 macOS 的去重（`Shell.swift:2680-2690` 是為了 marked text 會重設 App 狀態，Fcitx5 沒有這個問題，而且自己會略過重複的空組字，`inputcontext.cpp:457-461`）。原本照 macOS 去重；審查發現去重的鍵沒包含 Preedit 旗標，切換內嵌組字後會漏送，所以拿掉。
- 客戶端支援 Preedit 就用 `setClientPreedit`，不支援就用 `setPreedit`（vanguard 的寫法）。
- 提示：英文段開著、又沒有候選字時，在 aux 區顯示「空白：英文斷開」。兩邊上游都有（`windows-tip.md` §3.15、`Shell.swift:2701`）。

### 1.4 候選窗

| 輸出欄位 | Fcitx5 |
|---|---|
| `candidates[0..count]` | 自訂的 `CommonCandidateList` 子類別，每頁 `count` 個 |
| `candidate_selected >= 0` | 候選窗：標籤 1–9，`setGlobalCursorIndex` |
| `candidate_selected == -1` 且 `count > 0` | 聯想列：第一格標 ⇥，其他格不標號，不設游標（`shanjie.h:118`、`CandidateCells.swift:214-219`） |
| `candidate_vertical` 是 1 或 2 | `CandidateLayoutHint::Vertical` |
| `candidate_first > 0` / `first + count < total` | `hasPrev` / `hasNext` |
| 面板上的上一頁、下一頁 | `prev()`、`next()` 只呼叫 `dispatcher.schedule`；在主執行緒呼叫 `shanjie_engine_page(±1)` 再重畫，跟 Windows 一樣（`engine.rs:1928-2004`）。回 2 不做事，其他非 0 走 §1.2 |
| 滑鼠點選 | 只有擁有者能點；聯想列在等新結果時不送；呼叫 `shanjie_engine_pick(index)`；回 2 不做事，其他非 0 走 §1.2 |

- 不開 3×9 的展開網格：`set_vertical_expand` 設 0，跟 macOS 一樣。
  - Fcitx5 的候選面板畫不出網格。
  - Windows 設 1，因為它自己畫候選窗。

### 1.5 擁有者與組字結束

只有一個引擎。外掛用 `TrackableObjectReference` 記住目前的**擁有者 IC**，也就是最後一個送鍵進來的那個。

**目標跟上游一樣：組字結束時，畫面上的字留在文件裡。** macOS 用 mode 0 送出（`Shell.swift:2332-2353`）；Windows 的字本來就寫在文件裡，結束組字時留著（`windows-tip.md:173`）。在 Fcitx5 上要做到同樣的結果，得看是誰負責送字：

- **失去焦點時，Fcitx5 會自己把客戶端的組字送出去，然後 reset**，並要求輸入法不要再送一次（fcitx5 5.1.7 `fcitx/event.h:81-96`、`instance.cpp:1037-1051`。`event.h` 的註解提到 `[Output/DontCommitPreeditWhenUnfocus]`，但 5.1.7 的處理程式只看 `ClientUnfocusCommit`，沒讀這個設定）。這也解釋了 vanguard 遇過的重複送字。
- 客戶端帶有 `ClientUnfocusCommit` 時（`capabilityflags.h:29`），改由客戶端自己送。
- 組字如果放在面板上（`setPreedit`，客戶端不支援 Preedit），Fcitx5 不會送。

| 事件 | 做法 |
|---|---|
| 擁有者失去焦點（走 `deactivate`，`event.type()` 是 `InputContextFocusOut`；`instance.cpp:1054-1057`），客戶端組字裡有字 | mode 1 只清引擎狀態，字由 Fcitx5 或客戶端送出。判斷看 `clientPreedit()` 是不是空的，不看 Preedit 旗標：旗標在打字途中可以被 `TogglePreedit`（預設 Ctrl+Alt+P）切換 |
| 擁有者失去焦點，客戶端組字是空的（字在面板上） | mode 0，自己送出 |
| 點了組字區（`InvokeAction`） | mode 0 送出一次並 `filter`。不能用 Fcitx5 的預設做法：它先送客戶端組字、再呼叫 `reset()`，字會送兩次（`inputmethodengine.cpp:46-53`）。所以外掛繼承 `InputMethodEngineV3` |
| 擁有者切換輸入法（`deactivate` 的事件是 `InputContextSwitchInputMethod`） | mode 0，自己送出（vanguard 的測試已經驗證這條路徑不會重複送字） |
| 擁有者收到客戶端的 `reset`（其他事件類型） | mode 0，跟 macOS `commitComposition` 一樣。是否會重複送字由 DBus 測試驗證 |
| 換擁有者（別的 IC 送鍵進來） | 舊 IC 已經沒有焦點：mode 1，清空兩個背景槽，再處理這個鍵（失去焦點時字已經處理過，`windows-tip.md:173`）。**舊 IC 還有焦點**：mode 0 送給舊 IC。實作時 DBus 測試發現，沒有 display 的客戶端不屬於任何焦點群組，另一個 IC FocusIn 時舊 IC 不會失去焦點，原本的 mode 1 會把字丟掉 |
| 非擁有者的上述事件 | 不處理 |
| 密碼欄（`PasswordOrSensitive`） | 一律 mode 1；preedit 加上 `TextFormatFlag::DontCommit`（`textformatflags.h:23`），讓 Fcitx5 失去焦點時也不送 |

### 1.6 引擎載入

在背景執行緒依序做，任何一步失敗就算整個載入失敗：

1. `shanjie_engine_new_packs`，packs 用 29。失敗就改成不帶詞包再試一次。這是簡化過的做法；macOS 是先試不帶詞包，再一次拿掉一個詞包，逐一重試（`PackBuild.swift:168-200`）。
2. `load_lm` → `load_tinylm` → `load_colloquial`。
3. `set_pred_async(1)`。
4. 下表的 setter，依序呼叫。
5. `set_ascii(0)`、`set_learning(0)`。
6. `set_punctuation`，用 Windows 的標點表（`engine.rs:736-747`）。
7. 暖機：送 `WARM_KEYS` 那 14 個鍵（`engine.rs:1214`）。
   - 任何一個鍵回傳非 0，就停止送鍵。
   - take 出來的 job 直接 free，最後 reset mode 1。
   - 只有**最後的 reset 失敗**才算暖機失敗：free 掉引擎，重載一次，這次不暖機（`engine.rs:1244-1292`）。

| setter | 值 | 核心預設 | 依據 |
|---|---|---|---|
| demote | 1 | | 兩邊 |
| key_scheme | 1 | 0 | Windows |
| rerank / rerank_level | 1 / 1 | 0 / 1 | 兩邊 |
| prediction | 1 | | 兩邊 |
| candidate_vertical | 0（設定可改） | 0 | macOS（Windows 是 1）；使用者要求預設橫排 |
| vertical_expand | **0** | 0 | macOS（理由見 §1.4） |
| fuzzy / tone3 | 0 / 1 | | 兩邊 |
| abbreviation | 0 | | 兩邊 |
| punct_layout / half_punct | 0 / 0 | | 兩邊 |
| english / reversal_guard / key_order / overwrite | 1 / 1 / 1 / 0 | 0 / 1 / 1 / 1 | 兩邊 |
| set_profile | 1（書面），見 §1.7 | 0 | 上游取不到程式時的值 |

- 執行緒規則：`shanjie.h:9-11` 只說 `new*` 和 `load_*` 可以在別的執行緒做。setter 和暖機能在載入執行緒做，依據是同一條規則的前提「同一時間只有一條執行緒碰這個 handle」，Windows 也是這樣做。
- 交接：
  - 載入執行緒把 handle 放進一個有鎖保護的「載好的引擎」槽，再用 `dispatcher.schedule` 送一個不帶任何東西的 lambda 去通知。
  - 主執行緒在 lambda 裡從槽中取出 handle。
  - handle 不放在 lambda 裡：`detach` 之後那個 lambda 不會執行，放在裡面的 handle 就漏掉了。
- 載入完成前，所有鍵都放行。
- 外掛被卸載時（包括還在載入的時候）：
  1. join 載入執行緒。核心的載入不能中途取消，所以載入途中卸載會等到載入做完（約 4 秒）。
  2. `detach`。
  3. 如果槽裡還有沒取走的引擎，`engine_free`。
- macOS 第一次是在主執行緒同步載入。我們不這樣做，因為 Fcitx5 啟動時不能卡住。

### 1.7 聊天／書面情境

上游兩邊依前景程式自動挑（`Shell.swift:640-652`、`windows/host/src/profile.rs:155-175`）：聊天程式清單裡的用 chat（0），其他用 formal（1）。

Linux 做不到，2026-12-07 在 KDE Wayland（SteamOS）上用 `Controller1.DebugInfo` 查：

- Wayland 前端只有一個 IC，所有程式共用，`program` 是空的。
- 用 ibus 模組（`QT_IM_MODULE=ibus`）開 KWrite，ibus 前端的 `program` 是 DBus 連線編號（`:1.xxxxx`），不是程式名稱。
- 主機沒有 Fcitx5 自己的 GTK／Qt 輸入模組（系統目錄唯讀，裝不上）。flatpak 程式的執行環境也許有，沒試。

所以固定書面（`set_profile(1)`，在建引擎時跟其他 setter 一起送），跟上游「取不到程式就是 formal」一樣；不給設定。

### 1.8 背景工作：語意校正與聯想列

兩種工作共用同一個槽的型別，各有一條常駐的工作執行緒，跟 Windows 一樣（`windows/host/src/rerank.rs:20-80`、`pred.rs`）。

| 欄位 | 意思 |
|---|---|
| `token` | 目前想要的 job 編號 |
| `queued` | 等著跑的 job |
| `running` | 正在跑的那份的編號 |
| `done` | 跑完、還沒套用的 job |

| 操作 | 誰呼叫 | 做什麼 |
|---|---|---|
| `put` | 主執行緒 | free 掉 `queued` 和 `done`，`token` 加一，放進 `queued`，喚醒工作執行緒 |
| `start` | 工作執行緒 | 取出 `queued`，記下 `running = token` |
| `finish(t)` | 工作執行緒 | 清掉 `running`；`t == token` 就放進 `done` 並 `dispatcher.schedule`，否則自己 free；通知條件變數 |
| `discard` | 主執行緒（換擁有者、換引擎、任何非 0 碼） | free 掉 `queued` 和 `done`，`token` 加一 |
| `in_flight` | 主執行緒 | `queued` 不是空的，或 `running == token` |

- 什麼時候 take：
  - 語意校正：`key` 和 `pick` 之後。
  - 聯想列：`key`、`pick` 之後，以及 `rerank_apply` 回 0 之後。這是 `shanjie.h:663` 列出會排工作的三個時機，跟 Windows 一樣。
  - take 回非 0 碼就走 §1.2。
- 套用：`schedule` 排進去的 lambda 不帶 job（`std::function` 必須可以複製），在主執行緒從 `done` 取出：
  - 擁有者已經不在：只 free。
  - 先處理語意校正，再處理聯想列（Windows 的順序）。
  - 回 0 就重畫擁有者 IC；回 5 不做事；其他非 0 走 §1.2。
  - 最後 free。
- 舊的 job 靠 `token` 和 `discard` 擋掉，不靠 `apply`。header 沒保證 apply 會拒絕另一個引擎做出來的 job。
- Enter（候選窗沒開時）：順序是先換擁有者、設定 profile，再等待，最後才把 Enter 送進核心（`Shell.swift:2183`）。等待的規則：
  - `done` 已經有語意校正的結果：當場套用。
  - 不然，如果還在跑（`in_flight`）：在條件變數上最多等 100 ms，等到就套用。
  - 都沒有就不等。
  - 只等語意校正，不等聯想列。跟 Windows 一樣（`engine.rs:266、1621-1666、1693`），macOS 也是 100 ms（`Shell.swift:1608-1630`）。
- 結束順序：
  1. 設停止旗標，喚醒兩條工作執行緒；它們手上的 job 自己 free；join。
  2. `dispatcher.detach()`。
  3. free 掉所有槽裡剩下的 job。
  4. `engine_free`。
- `EventDispatcher`（fcitx5 5.1.7 的 `eventdispatcher.h`）：`attach` 和 `detach` 要在主執行緒呼叫，`schedule` 可以跨執行緒呼叫。

### 1.9 不做（上游有）

1. Shift 單按切換英數：用 Fcitx5 內建的左 Shift 切換輸入法。它會先送出組字，打英文也不經過善解。
2. 瀏覽器第一個音節不顯示預測：要知道程式名稱，Linux 拿不到（§1.7）。
3. 直排 3×9 展開：Fcitx5 的候選面板畫不出網格（§1.4）。
4. 用實體鍵位決定 `ch`。
5. 「不要備份選字記憶」：Linux 沒有統一的備份排除旗標。

### 1.10 選字學習與前文

出處：`docs/spec/learning.md` §2.2、§3.1、§9.2、§10、§11；`docs/spec/privacy.md` §5.1；`shanjie.h:463-578`；Windows `engine.rs:971-987`、`windows/tip/src/leftctx.rs:95-167`、`doc.rs:261`。

**開檔**

- 引擎開始使用時，在主執行緒呼叫 `install()`，依序做三件事：
  1. `learning_open`。
  2. `set_learning(0)`。
  3. 執行排隊中的清除。
- 呼叫時機：第一次載入完成，以及換上新引擎時，跟 Windows 的 `swap_engine_locked` 一樣。
- 還沒換上的引擎不開檔。這樣舊引擎繼續寫的東西不會被新引擎第一次的整檔重寫蓋掉，清除也只要處理正在用的引擎。
- 資料夾：Fcitx5 使用者資料目錄（`StandardPath` 的 `PkgData`）底下的 `shanjie/learning`，由核心自己建（0700）。flatpak 版的位置在 `~/.var/app/org.fcitx.Fcitx5/data/fcitx5/shanjie/learning`。
- 開檔失敗：記在記憶體裡，照常打字；設定程式顯示「無法存檔」。

**隱私閘門**

- 每次 `key`、`pick` 之前呼叫 `set_learning`。值是 1 的條件：設定「選字學習」開著，而且不是 `PasswordOrSensitive` 欄位。
- 組字結束、換擁有者、核心回錯時，呼叫 `set_learning(0)`。
- **跟上游不同**：上游在認不出 App 時不學。Linux 上 Fcitx5 一律認不出程式（§1.7），照擋就等於永遠不學，所以只擋密碼欄（使用者決定，2026-12-07）。
- 設定「選字學習」關掉時只停止學新的，已經學過的照樣用（`set_learning_read` 維持 1）。

**前文**

- 只在可能開始組字的鍵之前送：不在組字中、字元鍵、修飾鍵是 0 或只有 Shift（CapsLock 不算）。第 2 鍵以後不送。
- 來源是 `surroundingText()`，要客戶端有 `SurroundingText` 能力而且 `isValid()`。下面兩種情況送 NULL：
  - 密碼欄。
  - 前文過期：我們送出字之後，Fcitx5 不會自己更新（`inputcontext.cpp:416-424`），要等客戶端送來 `InputContextSurroundingTextUpdated` 才算新鮮。換輸入框也算新鮮。
- 取法：
  1. 從游標或選取範圍的起點往前取，單位是 Fcitx5 的字元，不是 UTF-16。
  2. 最多 256 個字元，被截斷時丟掉開頭的組合記號。
  3. 斷在最後一個換行、NUL 或 U+FFFC 之後。
  4. 控制字元換成空白。
  5. 最多 64 個 scalar。
- 前文不存檔，也不寫進 log。
- 終端機：上游對終端機只送最後兩個漢字，Linux 認不出終端機，所以沒有特別處理。終端機多半不提供 surrounding text，這一點沒驗證。

**忘記一個詞**

- 候選窗開著時按 Ctrl+Backspace，送 BACKSPACE 加 COMMAND（`shanjie.h:502-516`）。
- 照 macOS 的 ⌘⌫ 做。Windows 版沒有忘記鍵（`windows/host/src/startup.rs:203-204`）。

**清除與狀態**

- 外掛的 sub-config `fcitx://config/addon/shanjie/learning`，經 `Controller1` 的 `GetConfig`／`SetConfig` 讀寫。
  - 不另外開 DBus 物件：外掛是 `OnDemand`，這條路會順便把外掛載入（fcitx5 `dbusmodule.cpp:344`、`410-417`）。
- 讀取時有三個值：
  - `OpenOk`
  - `WriteFailed`（`learning_status` 的 bit0）
  - `LastClearRc`
- 寫入 `Clear=True` 時呼叫 `learning_clear`；引擎還沒載好就排隊，等 `install()` 時再清。
- 設定程式：「選字」頁的「選字記憶」區塊。
  - 「清除選字記憶…」會先確認。失敗時照實顯示回傳碼，不假裝成功。
  - 命令列有 `--learning`、`--clear-learning`。

**量測**

- 在 mint-dev 的 NVMe 家目錄上，用 learntime 試驗程式直接呼叫核心：第一次送出（整檔重寫加 fsync）花 2.24 ms，之後每次約 0.1 ms。
- 這是只有幾筆紀錄的小檔案；檔案很大時整檔重寫要多久，沒量。

### 1.11 中英文之間自動加空格

出處：`docs/spec/english-mixed.md` §9；Windows `windows/tip/src/cjk_spacing.rs`。

- 設定「中英文之間自動加空格」，預設關。
- 所有送出都走 `commitText()`。在漢字和 `A-Za-z0-9` 相鄰的地方插空白，開頭也跟上一個字比，照 `cjk_spacing.rs` 的 `apply_str`。密碼欄不插。
- 上一個字（`lastKind_`）照 Windows，記在記憶體：
  - 送出後：設成送出文字的最後一個字。
  - 放行的鍵：照 `passthrough_next_kind`（開著 CapsLock 一樣算）。英數字是 ASCII；空白和標點是「其他」；方向鍵等其他鍵是「未知」。
  - 下面這些情況設成「未知」：
    - 換擁有者
    - 失去焦點
    - 客戶端 Reset
    - 點組字區
    - 核心回錯
- 開始組字時讀到新鮮的前文，就用它的最後一個字（照 macOS）；前文是空的（行首、空欄位）就當成「其他」，不補空白。這樣滑鼠點到別處之後也對，前提是程式有回報前文。
- **跟上游不同**：上游不對終端機、Vim 編輯器、密碼管理器套用。Linux 認不出程式，所以開了之後所有程式都會套用，連終端機也是。
- 失去焦點時 Fcitx5 自己送出的組字不經過我們（`instance.cpp:1044-1047`），那一段不會插空白。

### 1.12 聯想列等 100 ms

出處：`docs/spec/macos-shell.md` §14.3；Windows `windows/tip/src/poll.rs:22`、`:176-199`。

- 按鍵的輸出一律不帶聯想列（`shanjie.h:663-666`），所以要在 `render` 自己保留舊的聯想列，不然每按一鍵就閃掉。
- 舊的聯想列照樣顯示的條件：
  - 輸出沒有候選；
  - 不是候選窗；
  - 沒有英文提示；
  - 不是密碼欄；
  - `pred_pending == 1`；
  - 原本有被動聯想列。
- 等的時候點舊的聯想列不送（原本的 `pick()` 就會擋）。
- 超過 100 ms 還沒有新結果：收起聯想列，組字留著。
- 計時器的精確度設 1 ms。設 0 會用 sd-event 的預設精確度，實測晚到 220 ms 才觸發。
- 組字結束、換擁有者、核心回錯、換引擎時，計時器取消。
- 測試用的環境變數 `SHANJIE_TEST_PRED_DELAY_MS` 會讓背景工作變慢，只給第 18 項測試用。
- 已知：送出後下一個字開始組字時呼叫 `set_left_context`，核心會在主執行緒上把欠著的聯想列算完（`shanjie.h` set_pred_async 的說明列了這個呼叫）。結果是對的，只是打很快時，這一次聯想列不是在背景算。

### 1.13 查更新

照官方 `docs/spec/install-and-update.md` §3 的「查更新、發通知、按了才更新」，但 Linux 版只做到通知：安裝由使用者自己用 apt 或 flatpak 做。程式：`linux/addon/src/update.cpp`（網路與純函式）、`shanjie.cpp` 的 `Updater`（計時、存檔、通知）。

- 讀什麼：`https://api.github.com/repos/YSzEthan/Bopomola-ys/releases/latest`，只看 `tag_name`。GitHub 自己排除草稿與預先發布；CI 只從 `linux-v*` tag 建 Release。tag 不是 `linux-vX.Y.Z` 算檢查失敗。
  - 跟官方不同：官方讀有 EdDSA 簽章的清單，因為它會下載並安裝。這裡不下載、不安裝，讀到的只是一個版本號，所以不驗簽章。
- 只有發版的建置會查：CMake 選項 `SHANJIE_RELEASE_BUILD`，`build-deb.sh` 與 flatpak manifest 打開。自己從原始碼編的不連網，設定程式顯示「開發版」（官方 §3.1 的 local 組建也不查）。
- 時機與規則（官方 §3.2）：
  - 外掛載入後 60 秒第一次，之後每小時看一次要不要查。外掛是 OnDemand：沒切到善解、也沒開設定程式（讀設定會載入外掛）時不會載入，也就不會連網。
  - 「自動檢查更新」關著不查；沒查過、距上次滿 24 小時、上次檢查在未來（時鐘被往回調），才查。開始檢查就記時間，不論結果都算入每日限制。
  - 「立即檢查」（設定程式的按鈕，sub-config `fcitx://config/addon/shanjie/update` 寫 `CheckNow`）不受開關影響；檢查中忽略。
- 網路在背景執行緒，用 libcurl：連線逾時 5 秒、整體 10 秒、`CURLOPT_NOSIGNAL`；卸載時由 progress callback 中止，最多等約 1 秒。結果經 dispatcher 交回主執行緒，所以 `Updater` 在 `dispatcher_.detach()` 之前解構。不呼叫 `curl_global_cleanup`（同一個程序裡可能有別人用 curl）。
- 結果（官方 §3.3）：已是最新、有新版本 X、檢查失敗。失敗不清掉已知的新版本；已是最新時清掉。存在 Fcitx5 的 `conf/shanjie-update.conf`；記下結果的版本不是目前版本時，丟掉結果、留著上次檢查的時間。
- 通知（官方 §3.8）：只有背景檢查查到新版本、兩個開關都開時，經 Fcitx5 的 notifications 模組發一則（登記檔的 OptionalDependencies）。
  - 按通知（`default` 動作，標「開啟下載頁」）用 `xdg-open` 開 Release 頁；回呼不捕捉任何東西（回呼存在 notifications 模組裡）。
  - 一天最多查一次，所以同一版每天最多一則。
  - 跟官方不同：不取代、不收回前一則。notifications 模組在通知服務重啟後會重發 id，留著的 id 可能指到別的外掛的通知（fcitx5 5.1.7 `notifications.cpp:68-73`、`:171`）。
  - 「立即檢查」查到新版本不發（使用者正看著設定程式）。
- 隱私：User-Agent 只寫 `fcitx5-shanjie`，不帶輸入內容或帳號；GitHub 看得到 IP。log 只記固定字串，不記版本、網址或錯誤內容。
- 測試用的 `SHANJIE_UPDATE_TEST_URL` 只收 `http://127.0.0.1:` 或 `http://127.0.0.1/` 開頭的網址，設了之後開發版也查，第一次與之後的間隔都改成 1 秒。跟官方不同：官方在設了 `CI` 時拒絕測試清單；這裡 CI 要跑第 22 項，所以改成只收本機網址。
- 其他測試一律把「自動檢查更新」關掉（`dbus_test.py` 先寫 `conf/shanjie.conf`），發版的外掛在 CI 上也不會連 GitHub。

## 2. 從 fcitx5-vanguard 重用的部分

| 來源 | 處理方式 |
|---|---|
| `addon/CMakeLists.txt` | 改寫：靜態連結 `libcore.a`，再加 `pthread dl m` |
| `addon/data/*.conf` | 改名後重用 |
| `vanguard.cpp` 的骨架（`InputMethodEngineV2`、`updateUI`、候選清單類別） | 留下結構，其他重寫 |
| `tests/run.sh`、`run-flatpak.sh`、`profile`，以及 DBus 測試的 Client、啟動和停止 | 重用 |
| 測試案例、`packaging/flatpak/*.yaml`、`build.yml`、`settings/` | 改寫（第 4、6、7 步） |
| `shim/` | 不用 |

## 3. 步驟與驗證

### 第 4 步：最小可用版

目錄：

- `linux/addon/`：`CMakeLists.txt`、`src/shanjie.cpp`、`data/*.conf`
- `linux/scripts/stage.sh`
- `linux/tests/`
- `linux/packaging/flatpak-local/`
- `linux/README.md`

| # | 做什麼 | 怎麼驗證 |
|---|---|---|
| 4.1 | 在 mint-dev 裝 Rust，用 `stage.sh` 編 `libcore.a`，產生 `.sjlx`、`.sjpi` | 寫一支小 C 程式：建引擎、送 `su3cl3` 加 Enter，看 commit 的字對不對 |
| 4.2 | 編外掛 | 用 `objdump -T` 查出最高的 GLIBC 版本，跟 flatpak runtime 比對 |
| 4.3 | 在 mint-dev 的私有 DBus 跑 Fcitx5 | log 裡看到外掛載入；記下載入加暖機花多久；下面的測試全部通過 |
| 4.4 | 用 flatpak 5.1.25 的沙盒跑同一套測試 | `run-flatpak.sh`，換掉 HOME |
| 4.5 | 手動試用 | 用 flatpak-local 安裝，請使用者重開 Fcitx5，在 Kate 和終端機打字；Wayland 和 XIM 的程式各測一次失去焦點；確認聊天程式的程式名稱 |

DBus 測試項目：

1. 一直送鍵，直到出現注音，代表載入完成。
2. `su3cl3` 加 Enter，`CommitString` 剛好一次；組字是空的時候按 Enter，鍵被放行。
3. Down 或 Space 打開候選窗、標籤是數字、按數字選字；`SelectCandidate`、`NextPage`、`PrevPage` 都能用。
4. PageDown 只在直排候選窗開著時才被吃掉，其他時候放行；開著 NumLock 時也是同樣結果。
5. Esc 清掉組字；客戶端 `Reset` 時剛好送出一次。
6. **FocusOut 依能力旗標分四種組合測**：有或沒有 `Preedit`，乘上有或沒有 `ClientUnfocusCommit`。每一種的 `CommitString` 總數都要剛好是「應該送出的次數」（0 或 1）。切換輸入法時剛好送出一次。
7. 換擁有者：兩個 IC 都沒有 display（不在焦點群組裡），第一個組字中第二個 FocusIn 並打字：第一個收到自己的字剛好一次，第二個照常打字送出，第一個不再收到別的字。
8. Alt+字母 被放行；開著 NumLock 也能打字；按 F5 時會先送出組字，再放行這個鍵。
9. 密碼欄：只帶 Password 時鍵被放行（Fcitx5 改用鍵盤）；帶 Sensitive 時照常組字、preedit 帶 DontCommit、沒有聯想列和英文提示、FocusOut 沒有送出任何字。
10. 語意校正：先用 `cli` 或核心測試找出一句會被重排的句子。(a) 打完之後等一下，會收到第二次 preedit，而且內容不同；(b) 打完立刻按 Enter：Enter 有在等，但不超過約 100 ms；工作在等待時間內跑完時，送出的是重排之後的句子。實測 Steam Deck 上這句（5 個字）校正一次要 96–104 ms、10 個字 188 ms，所以打完**立刻**按 Enter 通常送出的是 n-gram 的結果，這跟上游的 100 ms 上限一致，沒有改。
11. 聯想列：打完一個詞後收到聯想列，第一格標 ⇥。
12. 英文段開著、沒有候選字時，aux 區顯示「空白：英文斷開」。
13. （拿掉：聊天／書面固定書面，見 §1.7。）
14. 卸載測試：在載入途中、以及打字中有背景工作正在跑時，各結束 fcitx5 一次。用 ASan 和 TSan 各編一次外掛跑這兩個情境，不能有洩漏或資料競爭的報告。
15. 點組字區（`InvokeAction`）送出剛好一次；用 Ctrl+Alt+P 在組字途中關掉或打開內嵌組字後失去焦點，送出剛好一次（審查後加的回歸測試；修正前的外掛兩項都送兩次）。
16. 設定（見第 6 步）。
17. 選字學習（§1.10）。例子是 `ej/ g4`：沒學過是「公視」，選過一次「攻勢」之後第一名是「攻勢」（先用試驗程式直接呼叫核心確認過）。測試項目：
    - 關掉設定時不學、密碼欄不學。
    - 寫進 `learning.tsv`。
    - Ctrl+Backspace 忘記這個詞。
    - 換詞包、換上新引擎之後還記得。
    - 重啟之後還記得。
    - 用設定程式清除後回到「公視」，`LastClearRc` 是 0。
    - 學習路徑是一般檔案時 `OpenOk` 是 false，打字照常。
18. 聯想列等 100 ms（§1.12）。用 `SHANJIE_TEST_PRED_DELAY_MS` 讓背景工作變慢，測三件事：
    - 延遲 500 ms 時：新的聯想列還在算，舊的照樣顯示，點了不送；超過 100 ms 收起來，組字留著；新的算好時換上新的。
    - 延遲 30 ms 時：中間沒有閃掉。ASan／TSan 下會慢好幾倍，這一項只在一般建置檢查。
19. 前文（§1.10），前文用 `SetSurroundingText` 送：
    - 前文「敵軍發動」時 `ej/ g4` 是「攻勢」，沒有前文時是「公視」（先用試驗程式直接呼叫核心確認過）。
    - 送出後客戶端還沒回報新的前文時不用舊的。
    - 換行之後的字不算前文。
    - 密碼欄不用前文。
20. 中英文之間自動加空格（§1.11）：
    - 中文、英文、中文之間加空格。
    - 放行方向鍵之後不加。
    - 前文最後一個字是漢字時，英文前面加空格。
    - 密碼欄不加，關著時不加。
21. 上游 2026-12 加的全形鍵（同步上游 `3dc3cfd` 時加）：組字中按反引號再按 `1` 是「１」，`Ctrl+Shift+1` 是「！」。確認外掛把這兩種鍵交給核心。
22. 查更新（§1.13）：本機的假 Release 伺服器與私有 DBus 上的假通知服務，不連 GitHub。
    - 有新版本時發一則通知，同一天不再背景檢查、不再發。
    - 已是最新時清掉已知版本；tag 不對與伺服器錯誤是檢查失敗，失敗保留已知版本。
    - 「立即檢查」不受開關影響，查到新版本不發通知；「通知我」關著時只記結果。
    - 請求卡住時結束 Fcitx5，約 1 秒內結束；ASan／TSan 沒有報告。
    - 不是本機的測試網址不接受。

### 第 5 步：量記憶體

- 在 flatpak 沙盒裡，等模型全部載入並暖機。
- 記下 `VmRSS`、`VmHWM`、`RssAnon`、`RssFile`。
- 另外量一次沒裝這個外掛的情況做對照。
- 跑三輪取最大值，寫進 `linux-port-feasibility.md`。

### 第 6 步：設定程式

- 外掛宣告 `FCITX_CONFIGURATION`。
- 另做 GTK 4 加 Python 的設定程式，照 vanguard 的模式。
- 改設定時，只送有變動的 setter（`engine.rs:822`）。
- 換詞包或換鍵盤配置時，用 `share` 加 `new_shared` 重建引擎，等組字結束才換上。

實作結果：

- 24 個選項（`linux/addon/src/shanjie.cpp` 的 `ShanjieConfig`），預設值照 Windows，醫學詞包照 macOS 預設關，候選窗照 macOS 預設橫排（使用者要求）。存在 Fcitx5 的 `conf/shanjie.conf`；Fcitx5 自己的設定視窗與 `linux/settings/fcitx5-shanjie-settings` 改的是同一份。
- 設定程式的分頁照上游 macOS（`docs/spec/macos-shell.md` §9.3）：一般（鍵盤）、選字（選字、詞包、模糊輸入）、外觀（候選窗）、關於。上游的選字記憶與診斷頁對應的功能還沒做，所以沒有。
- 還沒實作或 Linux 上做不到的功能（Shift 單按切換、中英自動補空白、瀏覽器第一個音節、聊天／書面，固定書面，見 §1.7）不放進設定。按鍵習慣固定微軟注音（`key_scheme` 1）；只在 Mac 按鍵習慣有作用的標點排列與部分符號半形也固定（0、0），不放進設定。
- 建引擎的執行緒同一時間只有一條。建好時比對建的途中設定有沒有再變：排列或詞包變了就再建一次，其他設定直接補送。
- 驗證（第 4 步測試的第 16 項）：讀寫設定、關直排變橫排、組字中開醫學詞包（新引擎建好但組字結束才換上，組字不中斷）、存檔後重啟還在、設定程式的命令列與視窗自我測試（broadway 後端）。換詞包的重建實測約 820 ms（全新載入約 3.9 秒）。TSan、ASan 下沒有報告。
- 沒驗證：設定程式的版面。broadway 後端在沒有瀏覽器連上時不畫圖，截不到畫面，要靠手動看。

### 第 7 步：CI 與打包

做法照 fcitx5-vanguard 的 `build.yml`：產出 deb 與 flatpak 擴充，推版本 tag 時才放上 GitHub Release。

- `.github/workflows/linux.yml`：push 到 `linux-port`、推 `linux-v*` tag、或手動執行時跑。上游的 `ci.yml` 只在 push 到 main 與 PR 時跑、`release.yml` 只在 `v*` tag 時跑，所以這裡的 tag 用 `linux-v` 開頭，避開上游的發版流程。
- 每次都跑：
  1. 在 Ubuntu 24.04 裝 fcitx5 開發檔、GTK 4（含 `gtk4-broadwayd`）、python3-dbus；Rust 用上游 `ci.yml` 的同一版 1.97.1。
  2. 抓模型：照原樣用上游的 `scripts/fetch-models.sh`，只把它讀的 repo 換成上游 `Nanako0129/BopoMola`（fork 沒有那些 Release），下載後用 `data/*.sha256` 核對。
  3. `linux/scripts/stage.sh`，再跑 `linux/tests/run.sh` 的全部 DBus 測試；第 14、16 項另外用 ASan、TSan 各跑一次。
- 只在要打包時做（使用者決定不必每次都做，2026-12-08）：這次 push 改到 `linux/packaging/`、`linux/scripts/stage.sh`、`linux/addon/CMakeLists.txt` 或這個 workflow，或手動執行，或推 tag。
  1. `linux/packaging/deb/build-deb.sh` 做 deb，用 `apt-get install` 裝起來，`SHANJIE_INSTALLED=1 run.sh` 測裝在 `/usr` 的外掛。
  2. `flatpak-builder` 用 `linux/packaging/flatpak/org.fcitx.Fcitx5.Addon.Shanjie.yaml` 建擴充；SDK 版本跟著 flathub 上的 Fcitx5。KDE SDK 沒有 Rust，所以核心用前面 `stage.sh` 編好的 `libcore.a`。
  3. 把擴充裝進 flatpak 版 Fcitx5，`SHANJIE_FLATPAK_EXTENSION=1 run-flatpak.sh` 在沙盒裡跑測試。
- 推 `linux-v<版本>` tag：tag 要跟 `CMakeLists.txt` 的版本一致，不一致就失敗；做完把 deb 與 flatpak 放上 Release。
- 平常不上傳產物：產物裡有詞庫與模型，算散布。第一次發版之前要先確認出處標示（§4）。
- 版本號只寫在 `linux/addon/CMakeLists.txt`；裝出去的登記檔在建置時補上 `Version=`。
- deb 的 Maintainer 預設用 GitHub 的 noreply 位址，不放私人信箱（`SHANJIE_MAINTAINER` 可以改）。

### 命名（2026-12-08）

- 上游的產品名已經改成「善解輸入法」／BopoMola（README：「原名 `shanjie`」），但程式碼裡的名字沒改：C 介面 `shanjie.h` 與 `shanjie_` 開頭的函式、Rust 套件、`SHANJIE_` 環境變數、macOS 的 bundle ID 都還是 shanjie。
- 這裡照同樣的做法：
  - 對使用者顯示的名稱跟著改：輸入法清單、設定程式、選單捷徑、deb 說明、Release 標題，改成「善解輸入法（非官方移植）」／BopoMola。
  - 程式碼裡的名字保留 `shanjie`：外掛 ID、套件名 `fcitx5-shanjie`、flatpak ID `org.fcitx.Fcitx5.Addon.Shanjie`、設定檔與選字記憶的路徑。這樣已經裝 0.1.0 的人，設定與選字記憶照樣接得上。
- fork 的 repo 改名為 `YSzEthan/Bopomola-ys`；舊網址 GitHub 會轉過去，0.1.0 套件裡寫的舊網址也連得到。

## 4. 散布時要附的授權

照 macOS App 的做法（`scripts/build-app.sh:277-461`）附上：

- `LICENSE`
- `McBopomofo-MIT.txt`
- `data.md`（原樣）
- `name-suggestion-index-BSD-3-Clause.txt`
- 兩份 MOE 使用說明（要整份保留）
- `colloquial-attribution.tsv`
- `CC-BY-SA-4.0-attribution.txt`（含醫療詞包那一段）：`stage.sh` 從 `scripts/build-app.sh` 原樣抽出，跟 macOS App 的那一份逐位元組相同（2026-12-08 比對過），上游改了就跟著改。Linux 版在最後多加一段：
  - 非官方聲明
  - 靜態連結的 Rust 標準函式庫（MIT OR Apache-2.0）；核心沒有其他第三方 crate（`core/Cargo.toml` 沒有 dependencies）
- 不附 `Sparkle-MIT.txt`：那是 macOS 版自動更新框架的授權，Linux 版沒用到。
- 醫學詞包照 macOS 版附上、預設關。
- 出處清單使用者確認過（2026-12-08）。

## 5. 還沒驗證的事

1. 失去焦點時由 Fcitx5 送字（`event.h` 已寫明），但各前端（Wayland、XIM、GTK、Qt）實際表現是否一致，要在 4.5 手動測。
2. 用 fcitx5 5.1.7 編出來的外掛，能不能在 5.1.25 上載入（4.4 驗）。
3. 背景載入要花多久（4.3 量）。
4. Linux 聊天程式的 `program()` 名稱（4.5 驗）。
5. 核心回傳非 0 碼時的處理路徑：核心沒有可以穩定觸發錯誤的輸入，所以最小可用版**不做錯誤注入測試**，只靠程式碼審查。
6. 查更新（§1.13）：flatpak 沙盒裡按通知的「開啟下載頁」能不能開瀏覽器；KDE SDK 有沒有 curl 開發檔，由 CI 的 flatpak 建置確認。
