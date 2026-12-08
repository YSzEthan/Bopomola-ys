// 非官方的 Linux 移植，與上游無關。
//
// 查更新（docs/spec/linux-fcitx5.md §5）：只讀 GitHub 上最新的 Release，不下載、不安裝。
// 這裡只放不碰 Fcitx5 的部分；計時、存檔與通知在 shanjie.cpp 的 Updater。
#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace shanjie_update {

// releases/latest 的 JSON 裡 tag_name 是 linux-vX.Y.Z 時回傳 "X.Y.Z"；其餘（別的 tag、格式不對）回傳空。
std::optional<std::string> versionFromRelease(std::string_view json);

// a、b 都是 X.Y.Z；a 比 b 新才是 true。格式不對一律 false。
bool newer(std::string_view a, std::string_view b);

// 官方 install-and-update.md §3.2 的 shouldCheck：時間是 Unix 秒，lastCheck 沒有值是 nullopt。
bool shouldCheck(bool enabled, std::optional<int64_t> lastCheck, int64_t now);

// 測試用網址只收 http://127.0.0.1: 或 http://127.0.0.1/ 開頭的。
bool isLocalTestUrl(std::string_view url);

// 讀網址，回傳版本；失敗（連不上、逾時、不是 200、格式不對、stop 被設）回傳空。在背景執行緒呼叫。
std::optional<std::string> fetchLatest(const std::string &url, const std::atomic<bool> &stop);

}  // namespace shanjie_update
