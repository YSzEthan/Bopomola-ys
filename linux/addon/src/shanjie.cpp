// SPDX-License-Identifier: Apache-2.0
// 非官方的 Linux 移植，與上游無關；問題請回報到這個 fork。
//
// 把上游核心（core/include/shanjie.h 的 C 介面）接到 Fcitx5 的外殼。
// 每一條行為的依據寫在 docs/spec/linux-fcitx5.md（各節附上游 macOS／Windows 外殼的出處）。
// 規則：輸入內容（組字、候選、送出的字）一律不寫進 log（shanjie.h 開頭）。
#include <algorithm>
#include <atomic>
#include <charconv>
#include <memory>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <iterator>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-config/option.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/event.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/misc.h>
#include <fcitx-utils/standardpath.h>
#include <fcitx-utils/textformatflags.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <fcitx/text.h>
#include <fcitx/userinterface.h>
#include <notifications_public.h>

#include "shanjie.h"
#include "update.h"

namespace {

FCITX_DEFINE_LOG_CATEGORY(shanjie_log, "shanjie");
#define SJ_INFO() FCITX_LOGC(shanjie_log, Info)
#define SJ_DEBUG() FCITX_LOGC(shanjie_log, Debug)
#define SJ_ERROR() FCITX_LOGC(shanjie_log, Error)

constexpr uint32_t kChar = 1, kSpace = 2, kEnter = 3, kBackspace = 4, kDelete = 5, kEsc = 6, kLeft = 7, kRight = 8, kUp = 9,
                   kDown = 10, kHome = 11, kEnd = 12, kTab = 13, kPageUp = 14, kPageDown = 15;
constexpr uint32_t kModShift = 1u << 0, kModCtrl = 1u << 1, kModCommand = 1u << 3, kModCaps = 1u << 4;
constexpr auto kEnterWait = std::chrono::milliseconds(100);  // windows/host/src/engine.rs:266 ENTER_WAIT
constexpr const char *kEnglishHint = "空白：英文斷開";             // docs/spec/windows-tip.md §3.15
constexpr uint64_t kRowDwellUsec = 100000;  // 聯想列等新結果的上限（docs/spec/macos-shell.md §14.3、windows/tip/src/poll.rs:22）

// docs/spec/linux-fcitx5.md §3.6：上游 Windows 版的標點候選表（windows/host/src/engine.rs:736-747）。
constexpr const char *kPunctTable =
    "，\t〈\t《\t︿\t︽\n"
    "。\t．\t〉\t》\t﹀\t︾\t……\t⋯⋯\n"
    "：\t；\n"
    "「\t『\t《\t〔\t｛\t〈\t【\t〖\n"
    "」\t』\t》\t〕\t｝\t〉\t】\t〗\n"
    "、\t＼\t／\t——\n"
    "『\t「\t《\t〔\t｛\t〈\t【\t〖\n"
    "』\t」\t》\t〕\t｝\t〉\t】\t〗\n"
    "‘\t’\n"
    "“\t”\n"
    "～\t——\n";

constexpr const char *kConfFile = "conf/shanjie.conf";  // Fcitx5 使用者設定目錄底下

// 暖機按鍵（windows/host/src/engine.rs:1214 WARM_KEYS）。
constexpr ShanjieKey kWarmKeys[] = {{kChar, 'a', 0}, {kChar, 'u', 0}, {kChar, '/', 0}, {kChar, '6', 0}, {kChar, 'w', 0},
                                    {kChar, 'u', 0}, {kChar, '0', 0}, {kSpace, 0, 0},  {kChar, 'y', 0}, {kChar, 'l', 0},
                                    {kChar, '3', 0}, {kChar, 'g', 0}, {kChar, ';', 0}, {kChar, '4', 0}};

// ---- 核心輸出 ----

struct Out {
    bool handled = false;
    std::string commit, preedit;
    uint32_t cursor = 0;
    std::vector<std::string> candidates;
    int32_t selected = -1;
    uint32_t first = 0, total = 0, vertical = 0;
    uint32_t englishStart = 0, englishLen = 0, activeStart = 0, activeLen = 0;
};

// 複製需要的欄位後立刻釋放（shanjie.h：不保留 ShanjieOutput 指標）。
std::optional<Out> copyOut(ShanjieOutput *o) {
    if (!o) return std::nullopt;
    Out out;
    out.handled = o->handled != 0;
    out.commit = o->commit ? o->commit : "";
    out.preedit = o->preedit ? o->preedit : "";
    out.cursor = o->cursor_utf16;
    if (o->candidate_count > 0 && o->candidates) {
        for (uint32_t i = 0; i < o->candidate_count; i++) out.candidates.emplace_back(o->candidates[i]);
        out.first = o->candidate_first;
        out.total = o->candidate_total;
        out.vertical = o->candidate_vertical;
    }
    out.selected = o->candidate_selected;
    out.englishStart = o->english_run_utf16_start;
    out.englishLen = o->english_run_utf16_len;
    out.activeStart = o->active_span_utf16_start;
    out.activeLen = o->active_span_utf16_len;
    shanjie_output_free(o);
    return out;
}

// setter 一類的呼叫：只看回傳碼，快照直接丟掉。
template <typename F> int32_t snap(F &&call) {
    ShanjieOutput *o = nullptr;
    const int32_t rc = call(&o);
    shanjie_output_free(o);
    return rc;
}

// UTF-16 位置換成 UTF-8 位元組位置（游標與各段範圍；不切破代理對）。
size_t utf16ToByte(const std::string &s, uint32_t units) {
    size_t i = 0;
    uint32_t u = 0;
    while (i < s.size() && u < units) {
        const unsigned char c = s[i];
        const size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        u += len == 4 ? 2 : 1;
        i += len;
    }
    return std::min(i, s.size());
}

// ---- 背景工作的槽（docs/spec/linux-fcitx5.md §3.8；照 windows/host/src/rerank.rs 的 Slots） ----

struct RerankOps {
    using Job = ShanjieRerankJob;
    static int32_t run(Job *j) { return shanjie_rerank_run(j); }
    static void free(Job *j) { shanjie_rerank_free(j); }
};
// 只給測試用：讓聯想列的背景工作慢下來，才測得到「等 100 ms 收起」（linux/tests/dbus_test.py 第 18 項）。
int testPredDelayMs() {
    static const int ms = [] {
        const char *v = std::getenv("SHANJIE_TEST_PRED_DELAY_MS");
        return v ? std::atoi(v) : 0;
    }();
    return ms;
}

struct PredOps {
    using Job = ShanjiePredJob;
    static int32_t run(Job *j) {
        if (const int ms = testPredDelayMs(); ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        return shanjie_pred_run(j);
    }
    static void free(Job *j) { shanjie_pred_free(j); }
};

template <typename Ops> class Slots {
public:
    using Job = typename Ops::Job;

    // ready：工作跑完、放進 done 時呼叫（在工作執行緒上；只能用來 schedule）。
    template <typename F> void start(F ready) {
        thread_ = std::thread([this, ready] { loop(ready); });
    }

    // 主執行緒：放入新工作，之前的都不要了。
    void put(Job *job) {
        std::lock_guard lock(m_);
        dropLocked();
        queued_ = job;
        cv_.notify_all();
    }

    // 主執行緒：換擁有者、換引擎、核心出錯時清空。
    void discard() {
        std::lock_guard lock(m_);
        dropLocked();
        cv_.notify_all();
    }

    Job *takeDone() {
        std::lock_guard lock(m_);
        return std::exchange(done_, nullptr);
    }

    // Enter 之前（windows/host/src/engine.rs:1621-1666）：done 有就直接拿；還在跑就最多等 limit。
    Job *waitDone(std::chrono::milliseconds limit) {
        std::unique_lock lock(m_);
        const auto until = std::chrono::steady_clock::now() + limit;
        while (!done_ && inFlightLocked()) {
            if (cv_.wait_until(lock, until) == std::cv_status::timeout) break;
        }
        return std::exchange(done_, nullptr);
    }

    // 停止並 join；手上與槽裡的工作都釋放。
    void stop() {
        {
            std::lock_guard lock(m_);
            stopping_ = true;
            cv_.notify_all();
        }
        if (thread_.joinable()) thread_.join();
        std::lock_guard lock(m_);
        dropLocked();
    }

private:
    bool inFlightLocked() const { return queued_ || (running_ && *running_ == token_); }

    void dropLocked() {
        token_++;
        if (queued_) Ops::free(std::exchange(queued_, nullptr));
        if (done_) Ops::free(std::exchange(done_, nullptr));
    }

    template <typename F> void loop(F ready) {
        std::unique_lock lock(m_);
        for (;;) {
            cv_.wait(lock, [this] { return stopping_ || queued_; });
            if (stopping_) return;
            Job *job = std::exchange(queued_, nullptr);
            const uint64_t token = token_;
            running_ = token;
            lock.unlock();
            // 回傳碼不看：沒有結果的工作套用時會回 5，由 apply 判斷（shanjie.h rerank_run／pred_run）。
            Ops::run(job);
            lock.lock();
            running_.reset();
            if (!stopping_ && token == token_) {
                done_ = job;  // put／discard 換 token 時已經清掉舊的 done_
                ready();
            } else {
                Ops::free(job);
            }
            cv_.notify_all();
        }
    }

    std::mutex m_;
    std::condition_variable cv_;
    uint64_t token_ = 0;
    Job *queued_ = nullptr;
    std::optional<uint64_t> running_;
    Job *done_ = nullptr;
    bool stopping_ = false;
    std::thread thread_;
};

// ---- 設定（docs/spec/linux-fcitx5.md §4） ----
// 選項與預設值照上游 Windows 版（windows/proto/src/settings.rs），標籤照它的設定程式；醫學詞包照 macOS，預設關。
// 值存在 Fcitx5 的 conf/shanjie.conf；Fcitx5 設定視窗與獨立的設定程式（經 DBus 的 Controller1.SetConfig）改的是同一份。

// 列舉的畫面文字（存檔用的是 FCITX_CONFIG_ENUM_NAME 的英文名稱）。
#define SJ_LABELS(TYPE, ...)                                                                   \
    struct TYPE##Labels {                                                                      \
        bool skipDescription() const { return false; }                                         \
        bool skipSave() const { return false; }                                                \
        void dumpDescription(fcitx::RawConfig &config) const {                                 \
            static constexpr const char *labels[] = {__VA_ARGS__};                             \
            for (size_t i = 0; i < std::size(labels); i++) {                                   \
                config.setValueByPath("EnumI18n/" + std::to_string(i), labels[i]);             \
            }                                                                                  \
        }                                                                                      \
    }

enum class LayoutOpt { Standard, ETen };
FCITX_CONFIG_ENUM_NAME(LayoutOpt, "Standard", "ETen");
SJ_LABELS(LayoutOpt, "標準", "倚天");
enum class RerankOpt { Conservative, Standard, Aggressive };
FCITX_CONFIG_ENUM_NAME(RerankOpt, "Conservative", "Standard", "Aggressive");
SJ_LABELS(RerankOpt, "保守", "標準", "積極");

FCITX_CONFIGURATION(
    ShanjieConfig,
    fcitx::OptionWithAnnotation<LayoutOpt, LayoutOptLabels> layout{this, "Layout", "鍵盤排列", LayoutOpt::Standard};
    fcitx::Option<bool> prediction{this, "Prediction", "即時預測", true};
    fcitx::Option<bool> abbreviation{this, "Abbreviation", "可省略韻母", false};
    fcitx::Option<bool> english{this, "English", "中英混打", true};
    fcitx::Option<bool> englishKeyOrder{this, "EnglishKeyOrder", "依按鍵順序判斷英文", true};
    fcitx::Option<bool> englishReversalGuard{this, "EnglishReversalGuard", "快打時鍵序顛倒不當英文", true};
    fcitx::Option<bool> englishOverwrite{this, "EnglishOverwrite", "在同一組聲韻位置重複按鍵時視為英文輸入", false};
    fcitx::Option<bool> cjkSpacing{this, "CJKSpacing", "中英文之間自動加空格", false};
    fcitx::Option<bool> learning{this, "Learning", "選字學習", true};
    fcitx::Option<bool> demote{this, "Demote", "避免把敏感字詞排在前面", true};
    fcitx::Option<bool> rerank{this, "Rerank", "語意校正", true};
    fcitx::OptionWithAnnotation<RerankOpt, RerankOptLabels> rerankLevel{this, "RerankLevel", "語意校正強度",
                                                                        RerankOpt::Standard};
    fcitx::Option<bool> packAcg{this, "PackACG", "詞包：動漫與遊戲詞", true};
    fcitx::Option<bool> packQuotes{this, "PackQuotes", "詞包：經典台詞", false};
    fcitx::Option<bool> packIt{this, "PackIT", "詞包：IT 與 AI 詞", true};
    fcitx::Option<bool> packMeme{this, "PackMeme", "詞包：網路與實況用語", true};
    fcitx::Option<bool> packBeauty{this, "PackBeauty", "詞包：美妝與保養詞", true};
    fcitx::Option<bool> packMedical{this, "PackMedical", "詞包：醫學與藥品詞", false};
    fcitx::Option<bool> fuzzyEnEng{this, "FuzzyEnEng", "模糊輸入：ㄣ／ㄥ", false};
    fcitx::Option<bool> fuzzyZhZ{this, "FuzzyZhZ", "模糊輸入：ㄓ／ㄗ", false};
    fcitx::Option<bool> fuzzyChC{this, "FuzzyChC", "模糊輸入：ㄔ／ㄘ", false};
    fcitx::Option<bool> fuzzyShS{this, "FuzzyShS", "模糊輸入：ㄕ／ㄙ", false};
    fcitx::Option<bool> fuzzyAdjacent{this, "FuzzyAdjacent", "模糊輸入：鄰鍵打錯", false};
    fcitx::Option<bool> fuzzyOneSymbol{this, "FuzzyOneSymbol", "模糊輸入：單一注音打錯", false};
    fcitx::Option<bool> tone3{this, "Tone3", "容許常見口語讀音與三聲變調", true};
    fcitx::Option<bool> candidateVertical{this, "CandidateVertical", "候選窗直排", false};
    fcitx::Option<bool> updateAutoCheck{this, "UpdateAutoCheck", "自動檢查更新", true};
    fcitx::Option<bool> updateNotify{this, "UpdateNotify", "有新版本時通知我", true};);

// 查更新（docs/spec/linux-fcitx5.md §5，照官方 install-and-update.md §3）。
// 存檔：上次檢查與結果。設定程式經 fcitx://config/addon/shanjie/update 讀（UpdateState）。
FCITX_CONFIGURATION(
    UpdateStore,
    fcitx::Option<std::string> by{this, "By", "記下結果時的版本", ""};
    fcitx::Option<std::string> lastCheck{this, "LastCheck", "上次開始檢查（Unix 秒）", ""};
    fcitx::Option<std::string> result{this, "Result", "UpToDate、Available 或 Failed", ""};
    fcitx::Option<std::string> available{this, "Available", "較新的版本", ""};);

FCITX_CONFIGURATION(
    UpdateState,
    fcitx::Option<std::string> version{this, "Version", "目前版本", ""};
    fcitx::Option<bool> checks{this, "Checks", "這份建置會檢查更新（自己編的開發版不會）", false};
    fcitx::Option<std::string> lastCheck{this, "LastCheck", "上次開始檢查（Unix 秒）", ""};
    fcitx::Option<std::string> result{this, "Result", "UpToDate、Available 或 Failed", ""};
    fcitx::Option<std::string> available{this, "Available", "較新的版本", ""};
    fcitx::Option<bool> checking{this, "Checking", "檢查中", false};
    fcitx::Option<bool> checkNow{this, "CheckNow", "立即檢查", false};);

// 選字記憶的狀態與清除（設定程式經 Controller1 讀寫 fcitx://config/addon/shanjie/learning）。
// 用 sub-config 而不是自己的 DBus 物件：外掛是 OnDemand，這條路會順便把外掛載入（fcitx5 dbusmodule.cpp:344、410-417）。
FCITX_CONFIGURATION(
    LearningState,
    fcitx::Option<bool> openOk{this, "OpenOk", "選字記憶檔已開啟", false};
    fcitx::Option<bool> writeFailed{this, "WriteFailed", "上次寫入選字記憶失敗", false};
    fcitx::Option<int> lastClearRc{this, "LastClearRc", "上次清除的回傳碼（-1 是還沒清過或還在排隊）", -1};
    fcitx::Option<bool> clear{this, "Clear", "清除選字記憶", false};);

// 送進核心的值。layout 與 packs 只能在建引擎時給，改了要重建（shanjie.h new_packs、new_shared）。
struct Settings {
    uint32_t keyScheme, layout, punctLayout, halfPunct, profile, prediction, abbreviation, english, keyOrder,
        reversalGuard, overwrite, demote, rerank, rerankLevel, packs, fuzzy, tone3, vertical;

    bool sameEngine(const Settings &o) const { return layout == o.layout && packs == o.packs; }
};

Settings fromConfig(const ShanjieConfig &c) {
    Settings s{};
    // 按鍵習慣固定微軟注音（Windows 的預設）。標點排列與部分符號半形只在 Mac 按鍵習慣有作用，所以也固定、不給設定。
    s.keyScheme = 1;
    s.punctLayout = 0;
    s.halfPunct = 0;
    // 聊天／書面固定書面（1）：上游依前景程式自動挑，Linux 上 Fcitx5 拿不到程式名稱（Wayland 前端沒有，ibus 前端只有
    // DBus 連線編號，2026-12-07 在 KDE 上實測），跟上游「取不到程式就是書面」一樣（docs/spec/linux-fcitx5.md §3.7）。
    s.profile = 1;
    s.layout = static_cast<uint32_t>(*c.layout);
    s.prediction = *c.prediction;
    s.abbreviation = *c.abbreviation;
    s.english = *c.english;
    s.keyOrder = *c.englishKeyOrder;
    s.reversalGuard = *c.englishReversalGuard;
    s.overwrite = *c.englishOverwrite;
    s.demote = *c.demote;
    s.rerank = *c.rerank;
    s.rerankLevel = static_cast<uint32_t>(*c.rerankLevel);
    s.packs = (*c.packAcg ? SHANJIE_PACK_ACG : 0) | (*c.packQuotes ? SHANJIE_PACK_QUOTES : 0) |
              (*c.packIt ? SHANJIE_PACK_IT : 0) | (*c.packMeme ? SHANJIE_PACK_MEME : 0) |
              (*c.packBeauty ? SHANJIE_PACK_BEAUTY : 0) | (*c.packMedical ? SHANJIE_PACK_MEDICAL : 0);
    s.fuzzy = (*c.fuzzyEnEng ? 1u : 0) | (*c.fuzzyZhZ ? 2u : 0) | (*c.fuzzyChC ? 4u : 0) | (*c.fuzzyShS ? 8u : 0) |
              (*c.fuzzyAdjacent ? 16u : 0) | (*c.fuzzyOneSymbol ? 32u : 0);
    s.tone3 = *c.tone3;
    s.vertical = *c.candidateVertical;
    return s;
}

// 建好引擎後全部送一次、改設定時只送變了的（windows/host/src/engine.rs:806-875，順序同那裡）。
struct Setter {
    const char *name;
    uint32_t Settings::*field;
    int32_t (*fn)(ShanjieEngine *, uint32_t, ShanjieOutput **);
};
constexpr Setter kSetters[] = {
    {"set_demote", &Settings::demote, shanjie_engine_set_demote},
    {"set_profile", &Settings::profile, shanjie_engine_set_profile},
    {"set_key_scheme", &Settings::keyScheme, shanjie_engine_set_key_scheme},
    {"set_rerank", &Settings::rerank, shanjie_engine_set_rerank},
    {"set_rerank_level", &Settings::rerankLevel, shanjie_engine_set_rerank_level},
    {"set_prediction", &Settings::prediction, shanjie_engine_set_prediction},
    {"set_candidate_vertical", &Settings::vertical, shanjie_engine_set_candidate_vertical},
    {"set_fuzzy", &Settings::fuzzy, shanjie_engine_set_fuzzy},
    {"set_tone3", &Settings::tone3, shanjie_engine_set_tone3},
    {"set_abbreviation", &Settings::abbreviation, shanjie_engine_set_abbreviation},
    {"set_punct_layout", &Settings::punctLayout, shanjie_engine_set_punct_layout},
    {"set_half_punct", &Settings::halfPunct, shanjie_engine_set_half_punct},
    {"set_english", &Settings::english, shanjie_engine_set_english},
    {"set_english_reversal_guard", &Settings::reversalGuard, shanjie_engine_set_english_reversal_guard},
    {"set_english_key_order", &Settings::keyOrder, shanjie_engine_set_english_key_order},
    {"set_english_overwrite", &Settings::overwrite, shanjie_engine_set_english_overwrite},
};

bool check(const char *name, int32_t code) {
    if (code != 0) SJ_ERROR() << name << " failed, rc=" << code;
    return code == 0;
}

void applyChanged(ShanjieEngine *e, const Settings &old, const Settings &now) {
    for (const Setter &st : kSetters) {
        if (old.*st.field != now.*st.field) check(st.name, snap([&](auto o) { return st.fn(e, now.*st.field, o); }));
    }
}

// ---- 引擎載入（docs/spec/linux-fcitx5.md §3.6） ----

std::string dataDir() {
    const char *env = std::getenv("FCITX5_SHANJIE_DATADIR");
    return (env && *env) ? env : SHANJIE_DEFAULT_DATADIR;
}

// 全新載入：詞庫、詞包、三個模型。
ShanjieEngine *makeFull(const std::string &dir, const Settings &s) {
    const std::string lexicon = dir + "/lexicon", packs = dir + "/packs";
    ShanjieEngine *e = nullptr;
    int32_t rc = shanjie_engine_new_packs(lexicon.c_str(), s.layout, packs.c_str(), s.packs, &e);
    if (rc != 0) {
        // 簡化過的退讓：不帶詞包再試一次（macOS 是逐一拿掉一個詞包，PackBuild.swift:168-200）。
        SJ_ERROR() << "new_packs failed, rc=" << rc << "; retrying without packs (the pack settings stay on but load nothing)";
        rc = shanjie_engine_new_packs(lexicon.c_str(), s.layout, packs.c_str(), 0, &e);
        if (rc != 0) {
            SJ_ERROR() << "new_packs without packs failed, rc=" << rc;
            return nullptr;
        }
    }
    const std::string lm = dir + "/lm/bigram.sjlm", tiny = dir + "/lm/tinylm.sjtl", coll = dir + "/lm/colloquial.sjlm";
    if (check("load_lm", shanjie_engine_load_lm(e, lm.c_str())) &&
        check("load_tinylm", shanjie_engine_load_tinylm(e, tiny.c_str())) &&
        check("load_colloquial", shanjie_engine_load_colloquial(e, coll.c_str()))) {
        return e;
    }
    shanjie_engine_free(e);
    return nullptr;
}

// 換排列或詞包：沿用舊引擎載好的模型與常開詞庫，只建詞包那一層（shanjie.h new_shared，windows 同）。
ShanjieEngine *makeShared(const ShanjieShared *shared, const std::string &dir, const Settings &s) {
    const std::string packs = dir + "/packs";
    ShanjieEngine *e = nullptr;
    return check("new_shared", shanjie_engine_new_shared(shared, s.layout, packs.c_str(), s.packs, &e)) ? e : nullptr;
}

// 任何一步失敗就算整個載入失敗（windows/host/src/engine.rs:1186-1196、806-815）。
bool configure(ShanjieEngine *e, const Settings &s) {
    if (!check("set_pred_async", shanjie_engine_set_pred_async(e, 1)) ||
        !check("set_vertical_expand", snap([&](auto o) { return shanjie_engine_set_vertical_expand(e, 0, o); }))) {
        return false;
    }
    for (const Setter &st : kSetters) {
        if (!check(st.name, snap([&](auto o) { return st.fn(e, s.*st.field, o); }))) return false;
    }
    return check("set_ascii", snap([&](auto o) { return shanjie_engine_set_ascii(e, 0, o); })) &&
           check("set_learning", shanjie_engine_set_learning(e, 0)) &&
           check("set_punctuation", shanjie_engine_set_punctuation(e, kPunctTable));
}

// 暖機（windows/host/src/engine.rs:1244-1292）：某一鍵失敗就停；只有最後的 reset 失敗才算暖機失敗。
bool warm(ShanjieEngine *e) {
    for (const ShanjieKey &k : kWarmKeys) {
        ShanjieOutput *o = nullptr;
        const int32_t code = shanjie_engine_key(e, k, &o);
        shanjie_output_free(o);
        if (code != 0) break;
    }
    ShanjieRerankJob *rj = nullptr;
    if (shanjie_engine_rerank_take(e, &rj) == 0) shanjie_rerank_free(rj);
    ShanjiePredJob *pj = nullptr;
    if (shanjie_engine_pred_take(e, &pj) == 0) shanjie_pred_free(pj);
    return snap([&](auto o) { return shanjie_engine_reset(e, 1, o); }) == 0;
}

// 建、設定、暖機；暖機失敗就重建一次不暖機。
ShanjieEngine *buildEngine(const std::function<ShanjieEngine *()> &make, const Settings &s) {
    ShanjieEngine *e = make();
    if (!e) return nullptr;
    if (configure(e, s) && warm(e)) return e;
    SJ_ERROR() << "configure or warm-up failed; rebuilding without warm-up";
    shanjie_engine_free(e);
    e = make();
    if (e && !configure(e, s)) {
        shanjie_engine_free(e);
        e = nullptr;
    }
    return e;
}

// ---- 前文（docs/spec/linux-fcitx5.md §3.10；照 windows/tip/src/leftctx.rs:95-167） ----

std::vector<uint32_t> decodeUtf8(const std::string &s) {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < s.size();) {
        uint32_t c = 0;
        const auto next = fcitx::utf8::getNextChar(s.begin() + static_cast<std::ptrdiff_t>(i), s.end(), &c);
        if (!fcitx::utf8::isValidChar(c)) break;
        out.push_back(c);
        i = static_cast<size_t>(next - s.begin());
    }
    return out;
}

bool isCombining(uint32_t c) {
    return (c >= 0x300 && c <= 0x36F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) ||
           (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE20 && c <= 0xFE2F) || c == 0x3099 || c == 0x309A ||
           (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0100 && c <= 0xE01EF) || c == 0x200D;
}

// 游標（或選取範圍的起點）前面的文字：最多 256 個字元，被截斷時丟掉開頭的組合記號；斷在最後一個換行、NUL、
// U+FFFC 之後；控制字元換成空白；最多 64 個 scalar。單位是 Fcitx5 的字元（surroundingtext.h），不是 UTF-16。
std::string leftContextOf(const std::string &text, unsigned int end) {
    std::vector<uint32_t> cps = decodeUtf8(text);
    cps.resize(std::min<size_t>(cps.size(), end));
    size_t start = cps.size() > 256 ? cps.size() - 256 : 0;
    if (start > 0) {
        while (start < cps.size() && isCombining(cps[start])) start++;
    }
    for (size_t i = cps.size(); i > start; i--) {
        const uint32_t c = cps[i - 1];
        if (c == '\n' || c == '\r' || c == 0 || c == 0xFFFC || c == 0x2028 || c == 0x2029) {
            start = i;
            break;
        }
    }
    if (cps.size() - start > 64) start = cps.size() - 64;
    std::string out;
    for (size_t i = start; i < cps.size(); i++) {
        uint32_t c = cps[i];
        if (c < 0x20 || c == 0x7F || (c >= 0x80 && c <= 0x9F)) c = ' ';
        out += fcitx::utf8::UCS4ToUTF8(c);
    }
    return out;
}

// ---- 中英文之間自動加空格（docs/spec/english-mixed.md §9；照 windows/tip/src/cjk_spacing.rs） ----

enum class CharKind { Unknown, Han, Ascii, Other };

bool isHan(uint32_t c) {  // 同 core/src/learn.rs is_han、cjk_spacing.rs:20
    return (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) ||
           (c >= 0x20000 && c <= 0x2A6DF) || (c >= 0x2A700 && c <= 0x2EBEF) || (c >= 0x30000 && c <= 0x3134F) ||
           (c >= 0x2F800 && c <= 0x2FA1F) || c == 0x3007;
}

CharKind kindOf(uint32_t c) {
    if (c < 0x80) {
        return ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) ? CharKind::Ascii
                                                                                            : CharKind::Other;
    }
    return isHan(c) ? CharKind::Han : CharKind::Other;
}

bool isVariationSelector(uint32_t c) { return (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0100 && c <= 0xE01EF); }

// 文字裡漢字與 A-Za-z0-9 相鄰處、以及開頭與上一個字之間插空白（cjk_spacing.rs:63 apply_str）；回傳最後一個字的類別。
CharKind spaceOut(std::string &text, CharKind prev, bool insert) {
    std::string out;
    CharKind last = prev;
    for (uint32_t c : decodeUtf8(text)) {
        if (isVariationSelector(c)) {
            out += fcitx::utf8::UCS4ToUTF8(c);
            continue;
        }
        const CharKind k = kindOf(c);
        if (insert && ((last == CharKind::Han && k == CharKind::Ascii) || (last == CharKind::Ascii && k == CharKind::Han))) {
            out += ' ';
        }
        out += fcitx::utf8::UCS4ToUTF8(c);
        last = k;
    }
    if (insert) text = std::move(out);
    return last;
}

// ---- 按鍵（docs/spec/linux-fcitx5.md §3.1） ----

// Shift 後的符號換回美式鍵盤上不按 Shift 的鍵帽。已知限制：只在美式配置下成立。
uint32_t unshiftedKeycap(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + ('a' - 'A');
    static constexpr char kShifted[] = "~!@#$%^&*()_+{}|:\"<>?";
    static constexpr char kPlain[] = "`1234567890-=[]\\;',./";
    for (size_t i = 0; kShifted[i]; i++) {
        if (static_cast<uint32_t>(kShifted[i]) == c) return static_cast<uint32_t>(kPlain[i]);
    }
    return c;
}

enum class KeyClass { PassThrough, OutOfTable, Core };

struct Translated {
    KeyClass cls = KeyClass::PassThrough;
    ShanjieKey key{};
};

Translated translate(const fcitx::Key &key, bool windowOpen, bool pageKeysOpen) {
    const fcitx::KeyStates states = key.states();
    // Alt、Super、Meta、Hyper、AltGr（Mod5）：放行，不呼叫核心（windows/tip/src/keys.rs:69）。
    const fcitx::KeyStates blocked{fcitx::KeyState::Alt,    fcitx::KeyState::Super, fcitx::KeyState::Super2,
                                   fcitx::KeyState::Hyper,  fcitx::KeyState::Hyper2, fcitx::KeyState::Meta,
                                   fcitx::KeyState::Mod5};
    if (states & blocked) return {};
    // 只組 Shift、Ctrl、CapsLock 三位；NumLock 不帶（windows/tip/src/keys.rs:72）。
    uint32_t mods = 0;
    if (states.test(fcitx::KeyState::Shift)) mods |= kModShift;
    if (states.test(fcitx::KeyState::Ctrl)) mods |= kModCtrl;
    if (states.test(fcitx::KeyState::CapsLock)) mods |= kModCaps;

    auto core = [&](uint32_t kind, uint32_t ch = 0) {
        return Translated{KeyClass::Core, ShanjieKey{kind, ch, mods}};
    };
    const uint32_t sym = static_cast<uint32_t>(key.sym());
    switch (key.sym()) {
    case FcitxKey_space: return core(kSpace);
    case FcitxKey_Return:
    case FcitxKey_KP_Enter: return core(kEnter);
    case FcitxKey_BackSpace:
        // 候選窗開著時 Ctrl+Backspace：忘記這個詞（shanjie.h:502-516 要 COMMAND；照 macOS 的 ⌘⌫，Windows 版沒有這個鍵）。
        if (windowOpen && (mods & ~kModCaps) == kModCtrl) return Translated{KeyClass::Core, {kBackspace, 0, (mods & ~kModCtrl) | kModCommand}};
        return core(kBackspace);
    case FcitxKey_Delete: return core(kDelete);
    case FcitxKey_Escape: return core(kEsc);
    case FcitxKey_Left: return core(kLeft);
    case FcitxKey_Right: return core(kRight);
    case FcitxKey_Up: return core(kUp);
    case FcitxKey_Down: return core(kDown);
    case FcitxKey_Home: return core(kHome);
    case FcitxKey_End: return core(kEnd);
    case FcitxKey_Tab:
    case FcitxKey_ISO_Left_Tab: return core(kTab);
    case FcitxKey_Page_Up:
    case FcitxKey_Page_Down:
        // 只在直排候選窗開著、沒有修飾鍵（含 CapsLock、不含 NumLock）時送（docs/spec/windows-tip.md:208）。
        if (pageKeysOpen && mods == 0) return core(key.sym() == FcitxKey_Page_Up ? kPageUp : kPageDown);
        return {KeyClass::OutOfTable, {}};
    default: break;
    }
    if (sym >= 0x21 && sym <= 0x7E) return core(kChar, unshiftedKeycap(sym));
    return {KeyClass::OutOfTable, {}};
}

// 放行給 App 的鍵之後，游標前面那個字是什麼（windows/tip/src/cjk_spacing.rs passthrough_next_kind）。
CharKind passedKind(const Translated &t) {
    if (t.cls != KeyClass::Core || (t.key.modifiers & ~(kModShift | kModCaps)) != 0) return CharKind::Unknown;
    if (t.key.kind == kSpace) return CharKind::Other;
    if (t.key.kind != kChar) return CharKind::Unknown;
    const uint32_t c = t.key.ch;
    if (c >= 'a' && c <= 'z') return CharKind::Ascii;
    if (c >= '0' && c <= '9') return (t.key.modifiers & kModShift) ? CharKind::Other : CharKind::Ascii;
    return CharKind::Other;
}

// ---- 外掛 ----

constexpr const char *kUpdateFile = "conf/shanjie-update.conf";
constexpr const char *kLatestApi = "https://api.github.com/repos/YSzEthan/Bopomola-ys/releases/latest";
constexpr const char *kReleasePage = "https://github.com/YSzEthan/Bopomola-ys/releases/latest";

int64_t wallNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// 背景每小時看一次要不要查（一天最多一次），查到新版本時發一則通知。不下載、不安裝：Linux 上由使用者用 apt 或 flatpak 裝。
// 網路在背景執行緒；結果經 dispatcher 交回主執行緒，所以要在 dispatcher detach 之前解構（~ShanjieEngineAddon）。
class Updater {
public:
    Updater(fcitx::Instance *instance, fcitx::EventDispatcher &dispatcher, const ShanjieConfig &config)
        : instance_(instance), dispatcher_(dispatcher), config_(config) {
        fcitx::readAsIni(store_, kUpdateFile);
        if (*store_.by != SHANJIE_VERSION) {  // 別的版本記下的結果不代表這個版本；上次檢查的時間留著
            store_.result.setValue("");
            store_.available.setValue("");
        }
        uint64_t first = 60 * kSecond;
        if (const char *test = std::getenv("SHANJIE_UPDATE_TEST_URL"); test && *test) {
            if (shanjie_update::isLocalTestUrl(test)) {
                url_ = test;
                first = interval_ = kSecond;
            } else {
                SJ_ERROR() << "SHANJIE_UPDATE_TEST_URL ignored: only http://127.0.0.1 is accepted";
            }
        } else if (kReleaseBuild) {
            url_ = kLatestApi;
        }
        if (url_.empty()) return;
        // 載入後 60 秒第一次（避開引擎載入），之後每小時；一天一次的限制在 shouldCheck。
        timer_ = instance_->eventLoop().addTimeEvent(
            CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + first, kSecond,
            [this](fcitx::EventSourceTime *source, uint64_t) {
                tick();
                source->setNextInterval(interval_);
                source->setOneShot();
                return true;
            });
    }

    ~Updater() {
        timer_.reset();
        stop_ = true;
        if (worker_.joinable()) worker_.join();
    }

    void fill(UpdateState &state) const {
        state.version.setValue(SHANJIE_VERSION);
        state.checks.setValue(!url_.empty());
        state.lastCheck.setValue(*store_.lastCheck);
        state.result.setValue(*store_.result);
        state.available.setValue(*store_.available);
        state.checking.setValue(checking_);
        state.checkNow.setValue(false);
    }

    // 「立即檢查」：不受自動檢查開關影響；檢查中忽略。
    void checkNow() {
        if (!url_.empty() && !checking_) start(false);
    }

private:
    static constexpr uint64_t kSecond = 1000 * 1000;
#ifdef SHANJIE_RELEASE_BUILD
    static constexpr bool kReleaseBuild = true;
#else
    static constexpr bool kReleaseBuild = false;
#endif

    // auto 回傳型別：要在用到它的成員函式之前定義（xcbmodule.h:80 的寫法）。
    FCITX_ADDON_DEPENDENCY_LOADER(notifications, instance_->addonManager());

    void tick() {
        std::optional<int64_t> last;
        int64_t value = 0;
        auto &text = *store_.lastCheck;
        if (std::from_chars(text.data(), text.data() + text.size(), value).ec == std::errc() && value >= 0) last = value;
        if (!checking_ && shanjie_update::shouldCheck(*config_.updateAutoCheck, last, wallNow())) start(true);
    }

    void start(bool background) {
        checking_ = true;
        store_.lastCheck.setValue(std::to_string(wallNow()));  // 開始就算，不論結果都算入每日限制
        fcitx::safeSaveAsIni(store_, kUpdateFile);
        worker_ = std::thread([this, url = url_, background] {
            auto version = shanjie_update::fetchLatest(url, stop_);
            if (stop_) return;
            dispatcher_.schedule([this, version = std::move(version), background] { finish(version, background); });
        });
    }

    // 工作已經交回結果，join 不會等。
    void finish(const std::optional<std::string> &version, bool background) {
        checking_ = false;
        worker_.join();
        if (!version) {
            store_.result.setValue("Failed");  // 失敗不清掉已知的新版本
        } else if (shanjie_update::newer(*version, SHANJIE_VERSION)) {
            store_.result.setValue("Available");
            store_.available.setValue(*version);
        } else {
            store_.result.setValue("UpToDate");
            store_.available.setValue("");
        }
        store_.by.setValue(SHANJIE_VERSION);
        fcitx::safeSaveAsIni(store_, kUpdateFile);
        SJ_INFO() << "update check finished: " << *store_.result;  // 只記固定字串，不記版本與網址
        if (*store_.result != "Available" || !background || !*config_.updateAutoCheck || !*config_.updateNotify) return;
        auto *notifications = this->notifications();
        if (!notifications) return;
        // 不留通知 id 來取代或收回：notifications 模組在通知服務重啟後會重發 id，留著的可能指到別人的通知
        // （fcitx5 5.1.7 notifications.cpp:68-73、:171）。一天最多查一次，所以每天最多一則。
        // 回呼不捕捉任何東西：它存在 notifications 模組裡。
        notifications->call<fcitx::INotifications::sendNotification>(
            "善解輸入法", 0, "fcitx", "善解輸入法有新版本 " + *store_.available,
            "到 GitHub 的 Releases 下載：deb 用 apt 安裝，flatpak 用 flatpak install 安裝。",
            std::vector<std::string>{"default", "開啟下載頁"}, -1,
            [](const std::string &) { fcitx::startProcess({"xdg-open", kReleasePage}); }, nullptr);
    }

    fcitx::Instance *instance_;
    fcitx::EventDispatcher &dispatcher_;
    const ShanjieConfig &config_;
    UpdateStore store_;
    std::string url_;
    uint64_t interval_ = 3600 * kSecond;
    std::unique_ptr<fcitx::EventSourceTime> timer_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    bool checking_ = false;
};

class ShanjieEngineAddon;

class ShanjieCandidateWord final : public fcitx::CandidateWord {
public:
    ShanjieCandidateWord(ShanjieEngineAddon *addon, std::string text, uint32_t index)
        : fcitx::CandidateWord(fcitx::Text(std::move(text))), addon_(addon), index_(index) {}
    void select(fcitx::InputContext *ic) const override;

private:
    ShanjieEngineAddon *addon_;
    uint32_t index_;
};

class ShanjieCandidateList final : public fcitx::CommonCandidateList {
public:
    ShanjieCandidateList(ShanjieEngineAddon *addon, bool prev, bool next) : addon_(addon), prev_(prev), next_(next) {}
    bool hasPrev() const override { return prev_; }
    bool hasNext() const override { return next_; }
    void prev() override;
    void next() override;
    bool usedNextBefore() const override { return true; }

private:
    ShanjieEngineAddon *addon_;
    bool prev_, next_;
};

class ShanjieEngineAddon final : public fcitx::InputMethodEngineV3 {
public:
    explicit ShanjieEngineAddon(fcitx::Instance *instance) : instance_(instance) {
        dispatcher_.attach(&instance_->eventLoop());
        rerank_.start([this] { dispatcher_.schedule([this] { drainJobs(); }); });
        pred_.start([this] { dispatcher_.schedule([this] { drainJobs(); }); });
        fcitx::readAsIni(config_, kConfFile);
        settings_ = fromConfig(config_);
        // 我們自己送出之後，Fcitx5 不會更新 surrounding text（inputcontext.cpp:416-424）；等客戶端回報新的才算新鮮。
        surroundingWatch_ = instance_->watchEvent(
            fcitx::EventType::InputContextSurroundingTextUpdated, fcitx::EventWatcherPhase::Default,
            [this](fcitx::Event &event) {
                auto &e = static_cast<fcitx::InputContextEvent &>(event);
                if (e.inputContext() == owner_.get()) surroundingFresh_ = true;
            });
        startBuild(nullptr);
        updater_ = std::make_unique<Updater>(instance_, dispatcher_, config_);
    }

    ~ShanjieEngineAddon() override {
        updater_.reset();
        rowDwell_.reset();
        surroundingWatch_.reset();
        if (builder_.joinable()) builder_.join();
        rerank_.stop();
        pred_.stop();
        dispatcher_.detach();
        {
            std::lock_guard lock(loadedMutex_);
            if (loaded_) shanjie_engine_free(std::exchange(loaded_, nullptr));
        }
        if (pending_) shanjie_engine_free(std::exchange(pending_, nullptr));
        if (engine_) shanjie_engine_free(std::exchange(engine_, nullptr));
    }

    const fcitx::Configuration *getConfig() const override { return &config_; }

    void setConfig(const fcitx::RawConfig &raw) override {
        config_.load(raw, true);
        fcitx::safeSaveAsIni(config_, kConfFile);
        applySettings();
    }

    const fcitx::Configuration *getSubConfig(const std::string &path) const override {
        if (path == "update") {
            updater_->fill(updateState_);
            return &updateState_;
        }
        if (path != "learning") return nullptr;
        uint32_t flags = 0;
        if (engine_ && shanjie_engine_learning_status(engine_, &flags) != 0) flags = 0;
        learningState_.openOk.setValue(learningOpenOk_);
        learningState_.writeFailed.setValue((flags & 1) != 0);
        learningState_.lastClearRc.setValue(lastClearRc_);
        learningState_.clear.setValue(false);
        return &learningState_;
    }

    void setSubConfig(const std::string &path, const fcitx::RawConfig &raw) override {
        if (path == "update") {
            UpdateState request;
            request.load(raw, true);
            if (*request.checkNow) updater_->checkNow();
            return;
        }
        if (path != "learning") return;
        LearningState request;
        request.load(raw, true);
        if (!*request.clear) return;
        // 清除（docs/spec/learning.md §9.2）：只動正在用的引擎；還沒載好就排隊，換上時再清（install）。
        lastClearRc_ = -1;
        if (engine_) {
            clearLearning(engine_);
        } else {
            clearQueued_ = true;
        }
    }

    void reloadConfig() override {
        fcitx::readAsIni(config_, kConfFile);
        applySettings();
    }

    void activate(const fcitx::InputMethodEntry &, fcitx::InputContextEvent &event) override {
        if (!engine_) return;
        trySwap();
        claim(event.inputContext());
    }

    // 只有兩條路會走到這裡（fcitx5 instance.cpp）：失去焦點，與切換輸入法／輸入法群組。
    void deactivate(const fcitx::InputMethodEntry &, fcitx::InputContextEvent &event) override {
        auto *ic = event.inputContext();
        if (!engine_ || owner_.get() != ic) return;
        uint32_t mode = 0;
        if (isPassword(ic)) {
            mode = 1;
        } else if (event.type() == fcitx::EventType::InputContextFocusOut) {
            // 客戶端組字裡有字時，Fcitx5（或帶 ClientUnfocusCommit 的客戶端自己）已經送出，不能再送
            // （fcitx/event.h:81-96、instance.cpp:1037-1051）。看組字實際放在哪裡，不看 Preedit 旗標：
            // 旗標可以在打字途中被切換（InputContext::setEnablePreedit）。組字只在面板上時沒人會送，由我們送。
            if (!ic->inputPanel().clientPreedit().empty()) mode = 1;
        }
        endComposition(ic, mode);
        lastKind_ = CharKind::Unknown;  // Fcitx5 自己送出的組字不經過我們（instance.cpp:1044-1047）；回來時游標也可能換了地方
    }

    // 使用者點了組字區（InvokeAction）。預設做法會先送出客戶端組字、再呼叫 reset()，reset() 又用 mode 0
    // 送一次，字會重複（inputmethodengine.cpp defaultInvokeActionBehavior）。這裡只送一次。
    void invokeActionImpl(const fcitx::InputMethodEntry &, fcitx::InvokeActionEvent &event) override {
        auto *ic = event.inputContext();
        event.filter();
        if (!engine_ || owner_.get() != ic) return;
        endComposition(ic, isPassword(ic) ? 1 : 0);
        lastKind_ = CharKind::Unknown;  // 點了組字區：游標可能移走了
    }

    // 客戶端的 Reset（Fcitx5 只在有焦點時呼叫）：送出畫面上的字，同 macOS commitComposition。
    void reset(const fcitx::InputMethodEntry &, fcitx::InputContextEvent &event) override {
        auto *ic = event.inputContext();
        if (!engine_ || owner_.get() != ic) return;
        endComposition(ic, isPassword(ic) ? 1 : 0);
        lastKind_ = CharKind::Unknown;  // 客戶端 Reset 多半是游標被移走了
    }

    void keyEvent(const fcitx::InputMethodEntry &, fcitx::KeyEvent &keyEvent) override {
        if (!engine_) return;  // 載入完成前全部放行
        if (keyEvent.isRelease() || keyEvent.key().isModifier()) return;
        auto *ic = keyEvent.inputContext();
        trySwap();
        claim(ic);
        const Translated t = translate(keyEvent.rawKey(), lastSelected_ >= 0, lastVertical_ == 1 && lastSelected_ >= 0);
        if (t.cls == KeyClass::PassThrough) {
            lastKind_ = CharKind::Unknown;
            return;
        }
        if (t.cls == KeyClass::OutOfTable) {
            // 表外的鍵：組字中先送出，再放行（macOS Shell.swift:2176-2182）。
            if (composing_) endComposition(ic, isPassword(ic) ? 1 : 0);
            lastKind_ = CharKind::Unknown;
            return;
        }
        allowLearning(ic);
        // 可能開始組字的鍵之前帶入前文（shanjie.h:466-483）：第 2 鍵以後不送，核心會自己留著。
        if (!composing_ && t.key.kind == kChar && (t.key.modifiers & ~kModShift) == 0) sendLeftContext(ic);
        // Enter（候選窗沒開時）：先等這段組字的語意校正，最多 100 ms（Shell.swift:2183、engine.rs:1621-1666）。
        if (t.key.kind == kEnter && lastSelected_ < 0) {
            if (ShanjieRerankJob *job = rerank_.waitDone(kEnterWait)) applyRerank(ic, job);
        }
        ShanjieOutput *o = nullptr;
        const int32_t rc = shanjie_engine_key(engine_, t.key, &o);
        auto out = copyOut(o);
        if (rc != 0 || !out) {
            fail(ic, rc);
            return;
        }
        const bool handled = out->handled;
        render(ic, *out);
        takeJobs(ic, true);
        if (handled) {
            keyEvent.filterAndAccept();
        } else {
            lastKind_ = passedKind(t);  // 放行的鍵：送出（如果有）之後，App 自己打上這個鍵
        }
    }

    void pick(fcitx::InputContext *ic, uint32_t index) {
        if (!engine_ || owner_.get() != ic) return;
        // 聯想列還在等新結果時，點了不送（docs/spec/windows-tip.md §3.15、Shell.swift:2360-2372）。
        if (lastSelected_ < 0) {
            uint32_t pending = 0;
            if (shanjie_engine_pred_pending(engine_, &pending) == 0 && pending) return;
        }
        allowLearning(ic);
        ShanjieOutput *o = nullptr;
        const int32_t rc = shanjie_engine_pick(engine_, index, &o);
        auto out = copyOut(o);
        if (rc == 2) return;
        if (rc != 0 || !out) {
            fail(ic, rc);
            return;
        }
        render(ic, *out);
        takeJobs(ic, true);
    }

    // 面板上的翻頁：Fcitx5 還在用那份清單，排到主迴圈下一輪再做（engine.rs:1928-2004）。
    void requestPage(int32_t delta) {
        dispatcher_.schedule([this, delta, ref = owner_] {
            auto *ic = ref.get();
            if (!engine_ || !ic || ic != owner_.get()) return;  // 排進來之後換過擁有者：不翻別人的頁
            ShanjieOutput *o = nullptr;
            const int32_t rc = shanjie_engine_page(engine_, delta, &o);
            auto out = copyOut(o);
            if (rc == 2) return;
            if (rc != 0 || !out) {
                fail(ic, rc);
                return;
            }
            render(ic, *out);
        });
    }

private:
    static bool isPassword(fcitx::InputContext *ic) {
        return ic->capabilityFlags().testAny(fcitx::CapabilityFlag::PasswordOrSensitive);
    }

    // 背景建引擎；做好的引擎放進有鎖的槽，lambda 只負責通知（docs/spec/linux-fcitx5.md §3.6）。
    // shared 交給執行緒，用完由它釋放；nullptr 是全新載入。同一時間只有一條建引擎的執行緒。
    void startBuild(ShanjieShared *shared) {
        if (builder_.joinable()) builder_.join();
        building_ = true;
        buildSettings_ = settings_;
        buildStart_ = std::chrono::steady_clock::now();
        builder_ = std::thread([this, s = settings_, dir = dataDir(), shared] {
            ShanjieEngine *e = shared ? buildEngine([&] { return makeShared(shared, dir, s); }, s)
                                      : buildEngine([&] { return makeFull(dir, s); }, s);
            shanjie_shared_free(shared);
            {
                std::lock_guard lock(loadedMutex_);
                loaded_ = e;
            }
            dispatcher_.schedule([this] { onBuilt(); });
        });
    }

    // 換排列或詞包（windows 同：新引擎先放著，等組字結束才換）。正在建時不重複開，建好時會比對設定。
    void rebuild() {
        if (building_) return;
        ShanjieShared *shared = nullptr;
        if (engine_ && shanjie_engine_share(engine_, &shared) != 0) shared = nullptr;
        startBuild(shared);
    }

    void onBuilt() {
        if (builder_.joinable()) builder_.join();
        building_ = false;
        ShanjieEngine *e = nullptr;
        {
            std::lock_guard lock(loadedMutex_);
            e = std::exchange(loaded_, nullptr);
        }
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - buildStart_).count();
        if (!e) {
            SJ_ERROR() << (engine_ ? "engine rebuild failed after " : "engine failed to load after ") << ms << " ms";
            // 建的途中排列或詞包又改了就照新的再試；沒變就放棄，免得壞掉的詞包檔一直重試。
            if (!settings_.sameEngine(buildSettings_)) rebuild();
            return;
        }
        if (!settings_.sameEngine(buildSettings_)) {  // 建的途中排列或詞包又改了
            shanjie_engine_free(e);
            rebuild();
            return;
        }
        applyChanged(e, buildSettings_, settings_);  // 建的途中改的其他設定
        if (!engine_) {
            engine_ = e;
            install(engine_);
            SJ_INFO() << "engine loaded in " << ms << " ms";
            return;
        }
        if (pending_) shanjie_engine_free(pending_);
        pending_ = e;
        SJ_INFO() << "engine rebuilt in " << ms << " ms";
        trySwap();
    }

    void trySwap() {
        if (!pending_ || composing_) return;
        rerank_.discard();
        pred_.discard();
        shanjie_engine_free(engine_);
        engine_ = std::exchange(pending_, nullptr);
        install(engine_);
        resetShown();
        if (auto *ic = owner_.get()) clearUI(ic);  // 組字結束後還可能留著舊引擎的聯想列
        SJ_INFO() << "engine swapped";
    }

    // 引擎開始使用時（主執行緒）才開選字記憶檔（windows/host/src/engine.rs:971-987 swap_engine_locked）：
    // 還沒換上的引擎不開檔，舊引擎繼續寫的東西就不會被新引擎第一次的整檔重寫蓋掉，清除也只要處理正在用的引擎。
    void install(ShanjieEngine *e) {
        const std::string dir = fcitx::StandardPath::global().userDirectory(fcitx::StandardPath::Type::PkgData) +
                                "/shanjie/learning";
        const int32_t rc = shanjie_engine_learning_open(e, dir.c_str());
        learningOpenOk_ = rc == 0;
        if (rc != 0) SJ_ERROR() << "learning_open failed, rc=" << rc << "; learning stays in memory only";
        check("set_learning", shanjie_engine_set_learning(e, 0));
        if (std::exchange(clearQueued_, false)) clearLearning(e);
    }

    void clearLearning(ShanjieEngine *e) {
        lastClearRc_ = shanjie_engine_learning_clear(e);
        if (lastClearRc_ != 0) SJ_ERROR() << "learning_clear failed, rc=" << lastClearRc_;
    }

    // 學不學（docs/spec/linux-fcitx5.md §3.10）：設定開著、而且不是密碼欄。上游還擋「認不出的 App」，Linux 永遠認不出，
    // 照擋的話等於永遠不學，所以只擋密碼欄（使用者決定，2026-12-07）。
    void allowLearning(fcitx::InputContext *ic) {
        const uint32_t on = *config_.learning && !isPassword(ic) ? 1 : 0;
        check("set_learning", shanjie_engine_set_learning(engine_, on));
    }

    void stopLearning() {
        if (engine_) check("set_learning", shanjie_engine_set_learning(engine_, 0));
    }

    void sendLeftContext(fcitx::InputContext *ic) {
        std::string ctx;
        const auto &st = ic->surroundingText();
        const bool fresh = !isPassword(ic) && surroundingFresh_ && st.isValid() &&
                           ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText);
        if (fresh) {
            ctx = leftContextOf(st.text(), std::min(st.cursor(), st.anchor()));
            // 讀到新鮮的前文時，順便定出游標前面那個字（macOS 的做法，english-mixed.md §9）；
            // 行首或空欄位前面沒有字，當成「其他」，不補空白。
            lastKind_ = ctx.empty() ? CharKind::Other : spaceOut(ctx, CharKind::Unknown, false);
        }
        check("set_left_context", shanjie_engine_set_left_context(engine_, ctx.empty() ? nullptr : ctx.c_str()));
    }

    // 所有送出都走這裡：中英之間補空白（預設關，密碼欄不補），記下最後一個字的類別。
    void commitText(fcitx::InputContext *ic, std::string text) {
        if (text.empty()) return;
        lastKind_ = spaceOut(text, lastKind_, *config_.cjkSpacing && !isPassword(ic));
        ic->commitString(text);
        surroundingFresh_ = false;
    }

    // 設定變了：其他設定直接送進現有的引擎（含等著換上的那顆），排列或詞包變了就重建。
    // 組字中改了會動到目前組字的設定（setter）時，先送出畫面上的字：setter 會改組字或清聯想列，
    // 舊的候選留在畫面上會選錯（windows 用 config_gen 叫 TIP 重畫）。只換排列或詞包不打斷：新引擎等組字結束才換上。
    void applySettings() {
        const Settings next = fromConfig(config_);
        bool touchesComposition = false;
        for (const Setter &st : kSetters) touchesComposition |= next.*st.field != settings_.*st.field;
        if (auto *ic = owner_.get(); ic && engine_ && composing_ && touchesComposition) {
            endComposition(ic, isPassword(ic) ? 1 : 0);
        }
        const Settings prev = std::exchange(settings_, next);
        for (ShanjieEngine *e : {engine_, pending_}) {
            if (e) applyChanged(e, prev, settings_);
        }
        if (!prev.sameEngine(settings_) || !engine_) rebuild();  // 沒有引擎（第一次載入失敗）也再試
    }

    // 換擁有者（docs/spec/linux-fcitx5.md §3.5）。舊 IC 還有焦點（不在同一個焦點群組，例如沒有 display 的
    // DBus 客戶端）就照常送出給它；沒焦點或已經不在了就用 mode 1 丟掉（失去焦點時組字已經處理過）。
    void claim(fcitx::InputContext *ic) {
        if (owner_.get() == ic) return;
        auto *old = owner_.get();
        if (old && old->hasFocus() && composing_) {
            endComposition(old, isPassword(old) ? 1 : 0);
        } else {
            if (old) clearUI(old);
            if (composing_ && snap([&](auto o) { return shanjie_engine_reset(engine_, 1, o); }) != 0) {
                SJ_ERROR() << "reset failed";
            }
            rerank_.discard();
            pred_.discard();
            resetShown();
        }
        stopLearning();
        owner_ = ic->watch();
        surroundingFresh_ = true;  // 換了輸入框：它回報的前文跟我們送給別人的字無關
        lastKind_ = CharKind::Unknown;
    }


    void endComposition(fcitx::InputContext *ic, uint32_t mode) {
        rerank_.discard();
        pred_.discard();
        ShanjieOutput *o = nullptr;
        const int32_t rc = shanjie_engine_reset(engine_, mode, &o);
        auto out = copyOut(o);
        if (rc == 0 && out) commitText(ic, out->commit);
        stopLearning();
        clearUI(ic);
        resetShown();
    }

    // 核心回非 0（Shell.swift:2769 fail()）：reset mode 1、清畫面、清背景槽。
    void fail(fcitx::InputContext *ic, int32_t rc) {
        SJ_ERROR() << "core call failed, rc=" << rc;
        if (engine_ && snap([&](auto o) { return shanjie_engine_reset(engine_, 1, o); }) != 0) SJ_ERROR() << "reset failed";
        rerank_.discard();
        pred_.discard();
        stopLearning();
        if (ic) clearUI(ic);
        resetShown();
        lastKind_ = CharKind::Unknown;
    }

    void resetShown() {
        composing_ = false;
        lastSelected_ = -1;
        lastVertical_ = 0;
        lastRow_.clear();
        rowDwell_.reset();
    }

    void clearUI(fcitx::InputContext *ic) {
        ic->inputPanel().reset();
        ic->updatePreedit();
        ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
    }

    // 每次 key／pick 之後拿背景工作（shanjie.h set_pred_async：key、pick、rerank_apply 會排工作）。
    void takeJobs(fcitx::InputContext *ic, bool rerank) {
        if (rerank) {
            ShanjieRerankJob *job = nullptr;
            const int32_t rc = shanjie_engine_rerank_take(engine_, &job);
            if (rc != 0) {
                fail(ic, rc);
                return;
            }
            if (job) {
                rerank_.put(job);
            } else if (!composing_) {
                rerank_.discard();  // 組字結束：舊的不要了（windows/host/src/engine.rs:1574-1615）
            }
        }
        ShanjiePredJob *job = nullptr;
        const int32_t rc = shanjie_engine_pred_take(engine_, &job);
        if (rc != 0) {
            fail(ic, rc);
            return;
        }
        if (job) {
            pred_.put(job);
        } else {
            uint32_t pending = 0;
            if (!composing_ || (shanjie_engine_pred_pending(engine_, &pending) == 0 && !pending)) pred_.discard();
        }
    }

    void applyRerank(fcitx::InputContext *ic, ShanjieRerankJob *job) {
        ShanjieOutput *o = nullptr;
        const int32_t rc = shanjie_engine_rerank_apply(engine_, job, &o);
        shanjie_rerank_free(job);
        auto out = copyOut(o);
        if (rc == SHANJIE_NO_CHANGE) return;
        if (rc != 0 || !out) {
            fail(ic, rc);
            return;
        }
        render(ic, *out);
        takeJobs(ic, false);
    }

    void applyPred(fcitx::InputContext *ic, ShanjiePredJob *job) {
        ShanjieOutput *o = nullptr;
        const int32_t rc = shanjie_engine_pred_apply(engine_, job, &o);
        shanjie_pred_free(job);
        auto out = copyOut(o);
        if (rc == SHANJIE_NO_CHANGE) return;
        if (rc != 0 || !out) {
            fail(ic, rc);
            return;
        }
        render(ic, *out);
    }

    // 工作執行緒通知後在主執行緒跑：先語意校正、再聯想列（windows/host/src/engine.rs:2154-2213）。
    void drainJobs() {
        auto *ic = owner_.get();
        if (ShanjieRerankJob *job = rerank_.takeDone()) {
            if (engine_ && ic) {
                applyRerank(ic, job);
            } else {
                shanjie_rerank_free(job);
            }
        }
        if (ShanjiePredJob *job = pred_.takeDone()) {
            if (engine_ && ic) {
                applyPred(ic, job);
            } else {
                shanjie_pred_free(job);
            }
        }
    }

    // docs/spec/linux-fcitx5.md §3.2–§3.4。
    void render(fcitx::InputContext *ic, const Out &out) {
        commitText(ic, out.commit);
        if (!out.handled && out.commit.empty()) return;  // 什麼都不碰（Shell.swift:2644）
        const bool password = isPassword(ic);
        auto &panel = ic->inputPanel();
        panel.reset();

        // 組字結束＝組字是空的而且候選窗沒開（windows/host/src/engine.rs:1575）。
        composing_ = !out.preedit.empty() || out.selected >= 0;
        if (!out.preedit.empty()) {
            const bool client = ic->capabilityFlags().test(fcitx::CapabilityFlag::Preedit);
            fcitx::TextFormatFlags base = client ? fcitx::TextFormatFlags{fcitx::TextFormatFlag::Underline}
                                                 : fcitx::TextFormatFlags{fcitx::TextFormatFlag::NoFlag};
            if (password) base |= fcitx::TextFormatFlag::DontCommit;
            // 高亮：英文段優先，沒有才用 active_span（windows/tip/src/doc.rs:157-163）。
            uint32_t hs = 0, hl = 0;
            if (out.englishLen > 0) {
                hs = out.englishStart, hl = out.englishLen;
            } else if (out.activeLen > 0) {
                hs = out.activeStart, hl = out.activeLen;
            }
            const size_t b0 = utf16ToByte(out.preedit, hs), b1 = utf16ToByte(out.preedit, hs + hl);
            fcitx::Text text;
            if (b0 > 0) text.append(out.preedit.substr(0, b0), base);
            if (b1 > b0) text.append(out.preedit.substr(b0, b1 - b0), base | fcitx::TextFormatFlag::HighLight);
            if (b1 < out.preedit.size()) text.append(out.preedit.substr(b1), base);
            text.setCursor(static_cast<int>(utf16ToByte(out.preedit, out.cursor)));
            if (client) {
                panel.setClientPreedit(text);
            } else {
                panel.setPreedit(text);
            }
        }

        const bool window = out.selected >= 0;
        const bool showList = !out.candidates.empty() && (window || !password);
        const bool hint = !showList && out.englishLen > 0 && out.candidates.empty() && !password;
        // 聯想列等新結果（docs/spec/macos-shell.md §14.3）：新的還在算時，舊的照樣顯示（點了不送，見 pick），最多 100 ms。
        // 按鍵的輸出一律不帶聯想列（shanjie.h:663-666），不留的話每按一鍵就閃掉。
        bool keepRow = false;
        if (!showList && !hint && !window && !password && !lastRow_.empty()) {
            uint32_t pending = 0;
            keepRow = shanjie_engine_pred_pending(engine_, &pending) == 0 && pending;
        }
        if (showList) {
            panel.setCandidateList(makeList(out.candidates, window, out.first, out.total, out.vertical, out.selected));
        } else if (keepRow) {
            panel.setCandidateList(makeList(lastRow_, false, 0, 0, lastRowVertical_, -1));
        } else if (hint) {
            panel.setAuxUp(fcitx::Text(kEnglishHint));
        }
        if (showList && !window) {
            lastRow_ = out.candidates;
            lastRowVertical_ = out.vertical;
        } else if (!keepRow) {
            lastRow_.clear();
        }
        if (!keepRow) {
            rowDwell_.reset();
        } else if (!rowDwell_ || rowDwellFired_) {  // 上一個計時已經跑完（回呼裡不能把它清掉）：重新開始
            startRowDwell(ic);
        }
        lastSelected_ = showList ? out.selected : -1;
        lastVertical_ = showList ? out.vertical : 0;

        // 不做 macOS 的去重（Shell.swift:2680-2690，那是為了 marked text 會重設 App 狀態）；Fcitx5 自己會略過重複的空組字。
        ic->updatePreedit();
        ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
    }

    std::unique_ptr<fcitx::CandidateList> makeList(const std::vector<std::string> &cands, bool window, uint32_t first,
                                                   uint32_t total, uint32_t vertical, int32_t selected) {
        const auto count = static_cast<uint32_t>(cands.size());
        auto list = std::make_unique<ShanjieCandidateList>(this, window && first > 0, window && first + count < total);
        list->setLayoutHint(vertical == 1 || vertical == 2 ? fcitx::CandidateLayoutHint::Vertical
                                                           : fcitx::CandidateLayoutHint::Horizontal);
        list->setPageSize(static_cast<int>(count));
        std::vector<std::string> labels;
        for (uint32_t i = 0; i < count; i++) {
            // 候選窗標 1–9；聯想列只在第一格標 ⇥（shanjie.h:118、CandidateCells.swift:214-219）。
            labels.push_back(window ? std::to_string(i + 1) + ". " : (i == 0 ? "⇥ " : ""));
            list->append<ShanjieCandidateWord>(this, cands[i], i);
        }
        list->setLabels(labels);
        if (window) list->setGlobalCursorIndex(selected);
        return list;
    }

    // 時間到還沒有新結果：收起聯想列，組字留著。回呼裡不能動 rowDwell_ 本身（正在執行它）。
    void startRowDwell(fcitx::InputContext *ic) {
        SJ_DEBUG() << "row dwell started";
        rowDwellFired_ = false;
        rowDwell_ = instance_->eventLoop().addTimeEvent(
            // 精確度給 1 ms：給 0 是 sd-event 的預設值（最多晚 250 ms），實測會晚到 220 ms。
            CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + kRowDwellUsec, 1000,
            [this, ref = ic->watch()](fcitx::EventSourceTime *, uint64_t) {
                rowDwellFired_ = true;
                auto *ic = ref.get();
                SJ_DEBUG() << "row dwell fired, owner=" << (ic && ic == owner_.get()) << " row=" << lastRow_.size();
                if (!ic || ic != owner_.get() || lastRow_.empty()) return true;
                lastRow_.clear();
                ic->inputPanel().setCandidateList(nullptr);
                ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
                return true;
            });
    }

    fcitx::Instance *instance_;
    fcitx::EventDispatcher dispatcher_;
    ShanjieEngine *engine_ = nullptr;
    ShanjieConfig config_;
    Settings settings_{};
    std::thread builder_;
    bool building_ = false;
    Settings buildSettings_{};
    std::chrono::steady_clock::time_point buildStart_;
    std::mutex loadedMutex_;
    ShanjieEngine *loaded_ = nullptr;   // 建好、還沒交給主執行緒的
    ShanjieEngine *pending_ = nullptr;  // 交給主執行緒、等組字結束才換上的
    Slots<RerankOps> rerank_;
    Slots<PredOps> pred_;
    fcitx::TrackableObjectReference<fcitx::InputContext> owner_;
    bool composing_ = false;
    int32_t lastSelected_ = -1;
    uint32_t lastVertical_ = 0;
    std::vector<std::string> lastRow_;  // 畫面上的被動聯想列（等新結果時照樣顯示）
    uint32_t lastRowVertical_ = 0;
    std::unique_ptr<fcitx::EventSourceTime> rowDwell_;
    bool rowDwellFired_ = false;
    std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>> surroundingWatch_;
    bool surroundingFresh_ = true;  // surrounding text 在我們上次送出之後更新過
    CharKind lastKind_ = CharKind::Unknown;  // 游標前面那個字（中英自動空白）
    bool learningOpenOk_ = false;
    int32_t lastClearRc_ = -1;
    bool clearQueued_ = false;
    mutable LearningState learningState_;
    mutable UpdateState updateState_;
    std::unique_ptr<Updater> updater_;
};

void ShanjieCandidateWord::select(fcitx::InputContext *ic) const { addon_->pick(ic, index_); }
void ShanjieCandidateList::prev() { addon_->requestPage(-1); }
void ShanjieCandidateList::next() { addon_->requestPage(1); }

class ShanjieEngineFactory final : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager *manager) override {
        return new ShanjieEngineAddon(manager->instance());
    }
};

}  // namespace

FCITX_ADDON_FACTORY(ShanjieEngineFactory)
