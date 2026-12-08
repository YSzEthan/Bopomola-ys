// 非官方的 Linux 移植，與上游無關。
#include "update.h"

#include <array>
#include <charconv>
#include <mutex>

#include <curl/curl.h>

namespace shanjie_update {
namespace {

constexpr size_t kMaxBody = 1 << 20;  // releases/latest 實際約 10 KB

std::optional<std::array<uint32_t, 3>> parse(std::string_view s) {
    std::array<uint32_t, 3> v{};
    const char *p = s.data(), *end = s.data() + s.size();
    for (size_t i = 0; i < v.size(); ++i) {
        if (i && (p == end || *p++ != '.')) return std::nullopt;
        auto [next, ec] = std::from_chars(p, end, v[i]);
        if (ec != std::errc() || next == p) return std::nullopt;
        p = next;
    }
    if (p != end) return std::nullopt;
    return v;
}

struct Transfer {
    std::string body;
    const std::atomic<bool> *stop;
};

size_t onData(char *data, size_t size, size_t n, void *user) {
    auto *t = static_cast<Transfer *>(user);
    if (t->body.size() + size * n > kMaxBody) return 0;  // 回傳不等於收到的量 → curl 中止
    t->body.append(data, size * n);
    return size * n;
}

// curl 閒著也大約每秒呼叫一次，所以卸載最多等約一秒。
int onProgress(void *user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<Transfer *>(user)->stop->load() ? 1 : 0;
}

}  // namespace

// 不用 std::regex：libstdc++ 的 regex 會隨比對長度遞迴，內容又來自網路。
std::optional<std::string> versionFromRelease(std::string_view json) {
    constexpr std::string_view key = "\"tag_name\"", prefix = "\"linux-v";
    size_t at = json.find(key);
    if (at == std::string_view::npos) return std::nullopt;
    at = json.find_first_not_of(" \t\r\n", at + key.size());
    if (at == std::string_view::npos || json[at] != ':') return std::nullopt;
    at = json.find_first_not_of(" \t\r\n", at + 1);
    if (at == std::string_view::npos || json.substr(at, prefix.size()) != prefix) return std::nullopt;
    at += prefix.size();
    size_t end = json.find('"', at);
    if (end == std::string_view::npos) return std::nullopt;
    std::string_view v = json.substr(at, end - at);
    if (!parse(v)) return std::nullopt;
    return std::string(v);
}

bool newer(std::string_view a, std::string_view b) {
    auto x = parse(a), y = parse(b);
    return x && y && *x > *y;
}

bool shouldCheck(bool enabled, std::optional<int64_t> lastCheck, int64_t now) {
    if (!enabled) return false;
    if (!lastCheck) return true;
    return *lastCheck > now || now - *lastCheck >= 24 * 60 * 60;
}

bool isLocalTestUrl(std::string_view url) {
    return url.starts_with("http://127.0.0.1:") || url.starts_with("http://127.0.0.1/");
}

std::optional<std::string> fetchLatest(const std::string &url, const std::atomic<bool> &stop) {
    static std::once_flag init;
    std::call_once(init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });  // 不 cleanup：同一個程序裡可能有別人用 curl
    CURL *curl = curl_easy_init();
    if (!curl) return std::nullopt;
    Transfer t{{}, &stop};
    curl_slist *headers = curl_slist_append(nullptr, "Accept: application/vnd.github+json");
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "fcitx5-shanjie");
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https,http");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);  // 多執行緒裡逾時不能靠 SIGALRM
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onData);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, onProgress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &t);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    long code = 0;
    bool ok = curl_easy_perform(curl) == CURLE_OK &&
              curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code) == CURLE_OK && code == 200;
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    if (!ok) return std::nullopt;
    return versionFromRelease(t.body);
}

}  // namespace shanjie_update
