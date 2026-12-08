> 非官方的 Linux 移植評估，與上游作者無關；問題請回報到這個 fork，不要去問上游。
>
> 這份是開發紀錄。現在的行為以 [`docs/spec/linux-fcitx5.md`](spec/linux-fcitx5.md) 為準。

# 可行性評估：上游核心在 Linux 上能不能用

日期：2026-12-07　環境：Steam Deck（x86_64 Linux），cargo 1.100.1

## 164e312 的結果

| 項目 | 結果 |
|---|---|
| `cargo build --release -p core` | 通過，31 秒，2 個警告（`learn_store.rs` 的 `AsRawFd`、`fcntl` 沒用到） |
| `cargo build --release -p cli` | 通過，13 秒 |
| `libcore.a` | 16 MB，`shanjie_engine_*` 符號都在 |
| 缺模型時的測試 | 268 個單元測試中 28 個失敗，全是找不到 `data/lm/*.sjlm`（`Io` 錯誤） |
| 補齊模型後的測試 | 1,274 通過、0 失敗、20 忽略 |

## v1.1.0 重跑（commit `1c0149d`，2026-12-07）

同一台 Steam Deck，cargo 1.100.1。模型用 `fetch-models.sh` 下載，8 個檔的 sha256 都通過。

| 項目 | 結果 |
|---|---|
| `cargo build --release -p core` | 通過，27 秒，同樣 2 個警告（`learn_store.rs` 的 `AsRawFd`、`fcntl`） |
| `libcore.a` | 16 MB（16,491,128 bytes）；`shanjie.h` 宣告的 53 個 `shanjie_*` 函式在 `nm` 裡都是 `T` 符號 |
| `cargo test --release -p core` | 46 個測試套件，1,274 通過、0 失敗、20 忽略 |
| 測試總時間 | 4,030 秒（約 67 分鐘）。164e312 那次記的是約 15 分鐘；兩次都沒有控制背景負載，差異原因沒查 |

20 個被忽略的測試的原因仍然沒查。

## 重現步驟

```sh
git clone https://github.com/Nanako0129/BopoMola.git src && cd src
git checkout 164e312
mkdir -p data/lm
GITHUB_REPOSITORY=Nanako0129/BopoMola bash scripts/fetch-models.sh   # 需要 gh 登入，約 270 MB，會驗 sha256
cargo build --release -p core
cargo test --release -p core        # 每個測試檔都要載入模型；兩次實測約 15 分鐘與 67 分鐘
```

模型不在 git 裡，是上游 release 的附件。

## 為什麼可行

- `core/Cargo.toml` 沒有外部依賴，只有 `cfg(windows)` 的 `windows-sys`。
- 語意模型是自己寫的推論程式（`core/src/tinylm.rs`），沒有綁 CoreML 等 Apple 框架。
- 用 `target_os` 的檔案只有 `mmap.rs`、`learn_store.rs`、`tinylm.rs`，在 Linux 上都正常。

## 沒驗證的

- fcitx5 外掛端。
- 實際執行時的記憶體。上游公布的是 v1.0.0 聊天 380 MB、書面 376 MB（macOS，M1，重放測試，取三輪最大值），沒有 Windows 或 Linux 數字。
- 20 個被忽略的測試的原因。
- ARM、舊版 glibc。

## 對照：記憶體

| 輸入法 | RSS | 來源 |
|---|---|---|
| 唯音 5.1.3（macOS） | 約 52 MB | 2026-12-07 在一台常駐 3 天的 Mac mini 上實測，單次取樣 |
| fcitx5-vanguard（Linux） | 約 63 MB | 獨立測試程式的 max RSS |
| 上游 v1.0.0（macOS） | 376–380 MB | 上游公布 |

三者測量方法不同，只能粗略比較。
