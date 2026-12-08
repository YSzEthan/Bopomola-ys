#!/usr/bin/env python3
"""非官方的 Linux 移植，與上游無關。

起一個真的 fcitx5，扮演 DBus 客戶端送鍵，檢查外掛的行為（docs/linux-port-plan.md 第 4 步的 DBus 測試）。
由 linux/tests/run.sh 在隔離環境裡執行，不要直接跑。參數：要跑的測試編號（不給就全跑）。
"""
import os
import re
import shlex
import shutil
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

SERVICE = "org.fcitx.Fcitx5"
IM = "shanjie"

CAP_PREEDIT = 1 << 1
CAP_PASSWORD = 1 << 3
CAP_FORMATTED_PREEDIT = 1 << 4
CAP_CLIENT_UNFOCUS_COMMIT = 1 << 5
CAP_SURROUNDING_TEXT = 1 << 6
CAP_CLIENT_SIDE_INPUT_PANEL = 1 << 39
BASE_CAPS = CAP_FORMATTED_PREEDIT | CAP_CLIENT_SIDE_INPUT_PANEL

FMT_UNDERLINE = 1 << 3
FMT_HIGHLIGHT = 1 << 4
FMT_DONT_COMMIT = 1 << 5

KEY_BACKSPACE = 0xFF08
KEY_TAB = 0xFF09
KEY_RETURN = 0xFF0D
KEY_ESCAPE = 0xFF1B
KEY_HOME = 0xFF50
KEY_LEFT = 0xFF51
KEY_DOWN = 0xFF54
KEY_PAGE_UP = 0xFF55
KEY_PAGE_DOWN = 0xFF56
KEY_F5 = 0xFFC2
STATE_SHIFT = 1 << 0
STATE_ALT = 1 << 3
STATE_CTRL = 1 << 2
STATE_NUM_LOCK = 1 << 4
CAP_SENSITIVE = 1 << 36


class Client:
    """一個輸入框：收集 fcitx5 送來的訊號。"""

    def __init__(self, bus, program="shanjie-dbus-test", caps=CAP_PREEDIT | BASE_CAPS, focus=True):
        self.commits = []
        self.preedit = ""
        self.preedit_segments = []
        self.preedit_history = []
        self.panel_preedit = ""
        self.candidates = []
        self.candidate_cursor = -1
        self.aux_up = ""
        self.has_prev = False
        self.has_next = False
        self.layout = 0
        self.candidate_history = []
        self.context = GLib.MainContext.default()
        portal = bus.get_object(SERVICE, "/org/freedesktop/portal/inputmethod")
        path, _uuid = portal.CreateInputContext([("program", program)], dbus_interface="org.fcitx.Fcitx.InputMethod1")
        self.ic = dbus.Interface(bus.get_object(SERVICE, path), "org.fcitx.Fcitx.InputContext1")
        self.ic.connect_to_signal("CommitString", self.on_commit)
        self.ic.connect_to_signal("UpdateFormattedPreedit", self.on_preedit)
        self.ic.connect_to_signal("UpdateClientSideUI", self.on_client_side_ui)
        self.ic.SetCapability(dbus.UInt64(caps))
        if focus:
            self.ic.FocusIn()
        self.settle(0.1)

    def on_commit(self, text):
        self.commits.append(str(text))

    def on_preedit(self, segments, _cursor):
        self.preedit_segments = [(str(text), int(flags)) for text, flags in segments]
        self.preedit = "".join(text for text, _ in self.preedit_segments)
        self.preedit_history.append(self.preedit)

    def on_client_side_ui(self, preedit, _cursor, aux_up, _aux_down, candidates, cursor, layout, has_prev, has_next):
        self.panel_preedit = "".join(str(text) for text, _flags in preedit)
        self.candidates = [(str(label), str(text)) for label, text in candidates]
        self.candidate_history.append([text for _label, text in self.candidates])
        self.candidate_cursor = int(cursor)
        self.aux_up = "".join(str(text) for text, _flags in aux_up)
        self.has_prev = bool(has_prev)
        self.has_next = bool(has_next)
        self.layout = int(layout)

    def settle(self, seconds=0.08):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            while self.context.iteration(False):
                pass
            time.sleep(0.005)

    def key(self, sym, state=0, settle=0.08):
        handled = bool(self.ic.ProcessKeyEvent(dbus.UInt32(sym), dbus.UInt32(0), dbus.UInt32(state), False, dbus.UInt32(0)))
        self.ic.ProcessKeyEvent(dbus.UInt32(sym), dbus.UInt32(0), dbus.UInt32(state), True, dbus.UInt32(0))
        self.settle(settle)
        return handled

    def type(self, text, state=0, settle=0.08):
        return [self.key(ord(ch), state, settle) for ch in text]

    def texts(self):
        return [text for _label, text in self.candidates]

    def labels(self):
        return [label for label, _text in self.candidates]

    def destroy(self):
        self.ic.DestroyIC()
        self.settle()


class Report:
    def __init__(self):
        self.total = 0
        self.failed = 0

    def check(self, what, ok, detail=""):
        self.total += 1
        self.failed += 0 if ok else 1
        print(f"  [{'PASS' if ok else 'FAIL'}] {what}{('：' + detail) if detail else ''}", flush=True)

    def equal(self, what, got, want):
        self.check(what, got == want, f"得到 {got!r}，預期 {want!r}")


def wait_for_name(bus, name, present=True, timeout=15.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if bus.name_has_owner(name) == present:
            return True
        time.sleep(0.05)
    return False


class Fcitx:
    def __init__(self, bus, log_path, extra_env=None, enable=""):
        self.bus = bus
        cmd = shlex.split(os.environ.get("SHANJIE_FCITX5_CMD", "fcitx5"))
        env = dict(os.environ)
        extra_env = extra_env or {}
        env.update(extra_env)
        if "flatpak" in cmd:  # 指令是 `env HOME=… flatpak run …`；明確用 --env= 帶進沙盒，不靠 flatpak 自己轉
            at = cmd.index("run") + 1
            cmd[at:at] = [f"--env={k}={v}" for k, v in extra_env.items()]
        if os.environ.get("SHANJIE_PRELOAD"):
            env["LD_PRELOAD"] = os.environ["SHANJIE_PRELOAD"]
        self.process = subprocess.Popen(
            cmd + ["--disable=all", f"--enable=dbus,dbusfrontend,keyboard,{IM}{enable}", f"--verbose={IM}=5"],
            stdout=open(log_path, "a"), stderr=subprocess.STDOUT, env=env)
        if not wait_for_name(bus, SERVICE):
            raise RuntimeError("fcitx5 沒有在私有 DBus 上註冊")
        self.controller = dbus.Interface(bus.get_object(SERVICE, "/controller"), "org.fcitx.Fcitx.Controller1")

    def stop(self):
        try:
            self.controller.Exit()
        except dbus.DBusException:
            self.process.terminate()
        try:
            self.process.wait(timeout=20)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
        wait_for_name(self.bus, SERVICE, present=False, timeout=5)
        return self.process.returncode


def wait_loaded(client, timeout=180.0):
    """載入完成前所有鍵都放行；一直送 s 直到出現注音。"""
    start = time.monotonic()
    while time.monotonic() - start < timeout:
        if client.key(ord("s")) and client.preedit == "ㄋ":
            client.key(KEY_ESCAPE)
            return time.monotonic() - start
        client.settle(0.1)
    return None


def load_ms(log_path):
    m = re.findall(r"engine loaded in (\d+) ms", open(log_path, errors="replace").read())
    return int(m[-1]) if m else None


CONTROLLER = None


def fresh(bus, **kw):
    """新的輸入框，FocusIn 後切到善解（每個輸入框各自記輸入法狀態）。"""
    c = Client(bus, **kw)
    CONTROLLER.Activate()
    c.settle(0.1)
    return c


def t1(r, bus, fx, log):
    print("1. 載入完成")
    c = fresh(bus)
    r.equal("目前輸入法", str(fx.controller.CurrentInputMethod()), IM)
    waited = wait_loaded(c)
    r.check("載入完成、可以打字", waited is not None, f"DBus 端等了 {waited:.2f} 秒" if waited else "逾時")
    r.check("log 裡記了載入時間（含暖機）", load_ms(log) is not None, f"{load_ms(log)} ms")
    c.destroy()


def t2(r, bus, fx, log):
    print("2. su3cl3 + Enter；空組字時 Enter 放行")
    c = fresh(bus)
    handled = c.type("su3cl3")
    r.check("每個鍵都被吃掉", all(handled), str(handled))
    r.equal("組字", c.preedit, "你好")
    r.check("Enter 被吃掉", c.key(KEY_RETURN))
    r.equal("送出剛好一次", c.commits, ["你好"])
    c.settle(0.5)  # 讓聯想列進來
    c.key(KEY_ESCAPE)
    r.check("組字空時 Enter 放行", not c.key(KEY_RETURN))
    r.equal("沒有多送", c.commits, ["你好"])
    c.destroy()


def t3(r, bus, fx, log):
    print("3. 候選窗：Down 打開、數字選字、SelectCandidate、NextPage／PrevPage")
    c = fresh(bus)
    c.type("su3")
    r.check("Down 被吃掉", c.key(KEY_DOWN))
    texts, labels = c.texts(), c.labels()
    r.check("候選窗打開", len(texts) >= 2, str(texts))
    r.check("標籤是 1. 2. …", labels[:2] == ["1. ", "2. "], str(labels[:3]))
    r.equal("預設橫排", c.layout, 2)  # CandidateLayoutHint::Horizontal
    c.key(KEY_ESCAPE)
    c.key(KEY_ESCAPE)  # 關窗之後再清組字，免得換設定時把它送出
    set_conf(fx, CandidateVertical=True)  # 這一項之後的按鍵照直排測（Windows 的預設）
    c.type("su3")
    c.key(KEY_DOWN)
    r.equal("直排", c.layout, 1)  # CandidateLayoutHint::Vertical
    texts = c.texts()
    second = texts[1] if len(texts) > 1 else None
    c.key(ord("2"))
    r.equal("按 2 選第二個", c.preedit, second)
    c.key(KEY_RETURN)
    r.equal("送出", c.commits, [second])
    c.key(KEY_ESCAPE)

    c.type("su3")
    c.key(KEY_DOWN)
    page1 = c.texts()
    r.check("第一頁有下一頁", c.has_next and not c.has_prev, f"prev={c.has_prev} next={c.has_next}")
    c.ic.NextPage()
    c.settle(0.2)
    r.check("NextPage 換頁", c.texts() != page1 and c.has_prev, f"{c.texts()[:3]} prev={c.has_prev}")
    c.ic.PrevPage()
    c.settle(0.2)
    r.equal("PrevPage 回第一頁", c.texts(), page1)
    target = page1[2]
    c.ic.SelectCandidate(2)
    c.settle(0.2)
    r.equal("SelectCandidate(2)", c.preedit, target)
    c.key(KEY_RETURN)
    r.equal("送出", c.commits[-1:], [target])
    c.key(KEY_ESCAPE)
    set_conf(fx, CandidateVertical=False)
    c.destroy()


def t4(r, bus, fx, log):
    print("4. PageDown：只有直排候選窗開著才吃；NumLock 不影響")
    set_conf(fx, CandidateVertical=True)
    c = fresh(bus)
    c.type("su3")
    c.key(KEY_DOWN)
    page1 = c.texts()
    r.check("候選窗開著時 PageDown 被吃掉", c.key(KEY_PAGE_DOWN))
    r.check("換頁了", c.texts() != page1, str(c.texts()[:3]))
    r.check("NumLock 開著時 PageUp 也被吃掉", c.key(KEY_PAGE_UP, STATE_NUM_LOCK))
    r.equal("回第一頁", c.texts(), page1)
    r.check("Shift+PageDown 放行", not c.key(KEY_PAGE_DOWN, STATE_SHIFT))
    r.equal("而且先送出組字", c.commits, ["你"])
    c.commits.clear()
    c.type("su3")
    r.check("候選窗沒開時 PageDown 放行", not c.key(KEY_PAGE_DOWN))
    r.equal("而且先送出組字", c.commits, ["你"])
    c.commits.clear()
    set_conf(fx, CandidateVertical=False)
    c.type("su3")
    c.key(KEY_DOWN)
    r.check("橫排候選窗開著時 PageDown 放行", not c.key(KEY_PAGE_DOWN))
    r.equal("而且先送出組字", c.commits, ["你"])
    c.destroy()


def t5(r, bus, fx, log):
    print("5. Esc 清組字；客戶端 Reset 送出剛好一次")
    c = fresh(bus)
    c.type("su3")
    r.check("Esc 被吃掉", c.key(KEY_ESCAPE))
    r.equal("組字清空", c.preedit, "")
    r.equal("沒有送字", c.commits, [])
    c.type("su3")
    c.ic.Reset()
    c.settle(0.2)
    r.equal("Reset 送出剛好一次", c.commits, ["你"])
    r.equal("組字清空", c.preedit, "")
    c.destroy()


def t6(r, bus, fx, log):
    print("6. FocusOut 四種能力組合；切換輸入法")
    cases = [
        ("客戶端組字", CAP_PREEDIT, 1),
        ("客戶端組字＋ClientUnfocusCommit（客戶端自己送）", CAP_PREEDIT | CAP_CLIENT_UNFOCUS_COMMIT, 0),
        ("面板組字", 0, 1),
        ("面板組字＋ClientUnfocusCommit", CAP_CLIENT_UNFOCUS_COMMIT, 1),
    ]
    for name, caps, want in cases:
        c = fresh(bus, caps=caps | BASE_CAPS)
        c.type("su3")
        shown = c.preedit if caps & CAP_PREEDIT else c.panel_preedit
        r.equal(f"{name}：組字", shown, "你")
        c.ic.FocusOut()
        c.settle(0.2)
        r.equal(f"{name}：DBus 收到的送出", c.commits, ["你"] * want)
        c.ic.FocusIn()
        c.settle(0.1)
        c.key(KEY_RETURN)
        r.equal(f"{name}：回來後引擎是空的（Enter 放行、沒再送）", c.commits, ["你"] * want)
        c.destroy()

    c = fresh(bus)
    c.type("su3")
    fx.controller.SetCurrentIM("keyboard-us")
    c.settle(0.2)
    r.equal("切到 keyboard-us 時送出剛好一次", c.commits, ["你"])
    fx.controller.Activate()
    c.settle(0.2)
    r.equal("切回來", str(fx.controller.CurrentInputMethod()), IM)
    c.destroy()


def t15(r, bus, fx, log):
    print("15. 點組字區（InvokeAction）；打字途中切換 Preedit 後失去焦點")
    c = fresh(bus)
    c.type("su3")
    c.ic.InvokeAction(dbus.UInt32(0), dbus.Int32(0))
    c.settle(0.2)
    r.equal("點組字區送出剛好一次", c.commits, ["你"])
    r.equal("組字清空", c.preedit, "")
    c.commits.clear()
    c.type("su3")
    c.key(ord("p"), STATE_CTRL | STATE_ALT)  # Fcitx5 預設的 TogglePreedit：關掉內嵌組字
    c.ic.FocusOut()
    c.settle(0.2)
    r.equal("切換後失去焦點：送出剛好一次", c.commits, ["你"])
    c.ic.FocusIn()
    c.settle(0.1)
    c.key(ord("p"), STATE_CTRL | STATE_ALT)  # 切回來
    c.commits.clear()
    c.type("su3")
    c.key(ord("p"), STATE_CTRL | STATE_ALT)  # 組字在面板上時打開內嵌組字
    c.key(ord("p"), STATE_CTRL | STATE_ALT)
    c.ic.FocusOut()
    c.settle(0.2)
    r.equal("切兩次後失去焦點：送出剛好一次", c.commits, ["你"])
    c.destroy()


def t7(r, bus, fx, log):
    print("7. 兩個輸入框：換擁有者")
    a = fresh(bus)
    a.type("su3")
    b = fresh(bus)  # FocusIn b 會讓 a 失去焦點：Fcitx5 送出 a 的組字一次
    r.equal("a 失去焦點時送出一次", a.commits, ["你"])
    b.type("cl3")
    r.equal("b 的組字", b.preedit, "好")
    b.key(KEY_RETURN)
    r.equal("b 送出", b.commits, ["好"])
    r.equal("a 沒有再收到", a.commits, ["你"])
    a.ic.FocusIn()
    a.settle(0.1)
    r.equal("a 回來後組字是空的", a.preedit, "")
    a.type("su3")
    r.equal("a 可以繼續打", a.preedit, "你")
    a.key(KEY_ESCAPE)
    a.destroy()
    b.destroy()


def t8(r, bus, fx, log):
    print("8. Alt 放行；NumLock 下照常打字；F5 先送出再放行")
    c = fresh(bus)
    r.check("Alt+a 放行", not c.key(ord("a"), STATE_ALT))
    r.equal("沒有組字", c.preedit, "")
    r.check("NumLock 下 s 被吃掉", c.key(ord("s"), STATE_NUM_LOCK))
    r.equal("組字", c.preedit, "ㄋ")
    c.key(KEY_ESCAPE)
    c.type("su3")
    r.check("F5 放行", not c.key(KEY_F5))
    r.equal("F5 前先送出", c.commits, ["你"])
    c.destroy()


def t9(r, bus, fx, log):
    print("9. 密碼欄")
    c = fresh(bus, caps=CAP_PREEDIT | CAP_PASSWORD | BASE_CAPS)
    r.check("Password：Fcitx5 預設改用鍵盤輸入法，鍵放行", not c.key(ord("s")), c.preedit)
    c.destroy()
    c = fresh(bus, caps=CAP_PREEDIT | CAP_SENSITIVE | BASE_CAPS)
    c.type("su3")
    c.settle(0.5)
    r.equal("Sensitive：照常組字", c.preedit, "你")
    r.check("組字帶 DontCommit", c.preedit_segments and all(f & FMT_DONT_COMMIT for _t, f in c.preedit_segments),
            str(c.preedit_segments))
    r.equal("不顯示聯想列", c.texts(), [])
    c.ic.FocusOut()
    c.settle(0.2)
    r.equal("FocusOut 不送字", c.commits, [])
    c.ic.FocusIn()
    c.settle(0.1)
    c.type("su3cl3")
    c.key(KEY_RETURN)
    r.equal("Enter 照常送出", c.commits, ["你好"])
    c.key(ord("G"), STATE_SHIFT)
    c.key(ord("1"))
    r.equal("不顯示英文斷開提示", c.aux_up, "")
    c.key(KEY_ESCAPE)
    c.destroy()


RERANK_KEYS = "w8 ql32k7cp3dj94"  # n-gram：她跑得很快；書面情境的語意校正：他跑得很快
RERANK_NGRAM, RERANK_FINAL = "她跑得很快", "他跑得很快"


def t10(r, bus, fx, log):
    print("10. 語意校正（背景算）")
    c = fresh(bus)
    c.type(RERANK_KEYS)
    c.settle(1.0)
    r.check("先顯示 n-gram 的結果", RERANK_NGRAM in c.preedit_history, str(c.preedit_history[-4:]))
    r.equal("之後換成校正過的句子", c.preedit, RERANK_FINAL)
    c.key(KEY_RETURN)
    r.equal("Enter 送出校正過的句子", c.commits, [RERANK_FINAL])
    c.settle(0.3)
    # 上游的 Enter 最多等 100 ms（windows/host/src/engine.rs:266）。這台機器上這句校正要跑約 100 ms，
    # 所以「打完立刻按」不保證等得到；這裡只驗證：Enter 有在等、不超過上限，等到的結果會被用上。
    c.commits.clear()
    c.type(RERANK_KEYS, settle=0)
    t0 = time.monotonic()
    c.key(KEY_RETURN, settle=0)
    waited = (time.monotonic() - t0) * 1000
    c.settle(0.3)
    r.check("打完立刻按 Enter：等了一下但不超過約 100 ms", 50 <= waited <= 180, f"{waited:.0f} ms，送出 {c.commits}")
    r.check("送出的是兩種之一、剛好一次", len(c.commits) == 1 and c.commits[0] in (RERANK_NGRAM, RERANK_FINAL), str(c.commits))
    got = []
    for delay in (0.12, 0.15, 0.18):
        c.commits.clear()
        c.type(RERANK_KEYS, settle=0)
        time.sleep(delay)  # 不收訊號：外掛還沒把結果畫給我們看，Enter 進來時工作快跑完
        c.key(KEY_RETURN, settle=0.3)
        got += c.commits
    r.check("最後一份工作在等待時間內跑完時，送出校正過的句子", RERANK_FINAL in got, str(got))
    c.destroy()


def t11(r, bus, fx, log):
    print("11. 聯想列（組字中，背景算）")
    c = fresh(bus)
    c.type("su3")
    c.settle(0.5)
    labels, texts = c.labels(), c.texts()
    r.check("打完一個音節後出現聯想列", len(texts) > 0, str(texts[:5]))
    r.check("第一格標 ⇥、其他不標", labels[:1] == ["⇥ "] and all(l == "" for l in labels[1:]), str(labels))
    if texts:
        first = texts[0]
        c.ic.SelectCandidate(0)
        c.settle(0.3)
        r.check("點第一格接在組字後面", c.preedit.startswith("你") and c.preedit.endswith(first), c.preedit)
        c.key(KEY_ESCAPE)
        c.type("su3")
        c.settle(0.5)
        r.check("Tab 被吃掉（進入聯想列）", c.key(KEY_TAB))
        r.check("進入後標 1. 2. …", c.labels()[:1] == ["1. "], str(c.labels()[:3]))
    c.key(KEY_ESCAPE)
    c.key(KEY_ESCAPE)
    c.destroy()


def t12(r, bus, fx, log):
    print("12. 英文段的提示")
    c = fresh(bus)
    c.key(ord("G"), STATE_SHIFT)
    c.key(ord("1"))
    r.equal("組字", c.preedit, "G1")
    r.equal("沒有候選", c.texts(), [])
    r.equal("aux 顯示提示", c.aux_up, "空白：英文斷開")
    r.check("英文段高亮", any(f & FMT_HIGHLIGHT for _t, f in c.preedit_segments), str(c.preedit_segments))
    c.key(KEY_ESCAPE)
    c.destroy()


def t14(r, bus, log):
    """卸載：載入途中、背景工作在跑時各結束 fcitx5 兩次。用 ASan／TSan 編的外掛跑時，報告由 run.sh 檢查。"""
    global CONTROLLER
    print("14. 卸載")
    for n in range(2):
        fx = Fcitx(bus, log)
        CONTROLLER = fx.controller
        c = fresh(bus)
        c.key(ord("s"))  # 載入完成前：放行
        r.equal(f"載入途中結束（第 {n + 1} 次）：結束碼", fx.stop(), 0)
    for n in range(2):
        fx = Fcitx(bus, log)
        CONTROLLER = fx.controller
        c = fresh(bus)
        wait_loaded(c, timeout=180)
        c.type(RERANK_KEYS, settle=0)
        r.equal(f"背景工作在跑時結束（第 {n + 1} 次）：結束碼", fx.stop(), 0)
    text = open(log, errors="replace").read()
    r.check("log 裡沒有 crash", "Segmentation fault" not in text and "Aborted" not in text and "terminate called" not in text)


CONF_URI = "fcitx://config/inputmethod/" + IM
MEDICAL_KEYS, MEDICAL_WORD = "au04nj4xu4286aj3", "面速力達母"  # 只有醫學詞包有的詞


def get_conf(fx):
    value, _desc = fx.controller.GetConfig(CONF_URI)
    return value


def set_conf(fx, **values):
    payload = {}
    for k, v in values.items():
        if isinstance(v, bool):
            v = "True" if v else "False"
        if isinstance(v, list):
            v = dbus.Dictionary({str(i): x for i, x in enumerate(v)}, signature="sv")
        payload[k] = v
    fx.controller.SetConfig(CONF_URI, dbus.Dictionary(payload, signature="sv"))


def log_count(log, text):
    return open(log, errors="replace").read().count(text)


def wait_log(log, text, count, timeout=60.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if log_count(log, text) >= count:
            return True
        time.sleep(0.1)
    return False


SETTINGS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "settings", "fcitx5-shanjie-settings")


def run_settings(*args, env=None):
    p = subprocess.run([sys.executable, SETTINGS, *args], capture_output=True, text=True, timeout=60,
                       env={**os.environ, **(env or {})})
    return p.returncode, p.stdout.strip(), p.stderr.strip()


def settings_tool(r):
    print("   設定程式")
    code, out, err = run_settings("--check")
    r.check("分頁表涵蓋外掛的每個選項", code == 0, out or err)
    code, out, err = run_settings("--set", "RerankLevel=Aggressive")
    r.check("命令列寫選項", code == 0 and "RerankLevel=Aggressive" in out, err[-200:])
    run_settings("--set", "RerankLevel=Standard")
    code, out, err = run_settings("--set", "Tone3=False")
    r.check("命令列寫開關", code == 0 and "Tone3=False" in out, err[-200:])
    run_settings("--set", "Tone3=True")
    code, _out, err = run_settings("--set", "Prediction=false")
    r.check("命令列擋下不認得的值", code == 1 and "True" in err, err[-200:])
    if not shutil.which("gtk4-broadwayd"):
        print("     （沒有 gtk4-broadwayd，不測視窗）")
        return
    display = ":7"
    broadway = subprocess.Popen(["gtk4-broadwayd", display], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.5)
    try:
        code, out, err = run_settings("--self-test",
                                      env={"GDK_BACKEND": "broadway", "BROADWAY_DISPLAY": display, "GSK_RENDERER": "cairo"})
        print("     " + out.replace("\n", "\n     "))
        r.check("視窗建得起來、每個選項一列、開關會寫回去", code == 0, err[-300:])
    finally:
        broadway.terminate()


def t16(r, bus, log):
    """設定：讀寫、立即生效、重建引擎、存檔後重啟還在。"""
    global CONTROLLER
    print("16. 設定")
    fx = Fcitx(bus, log)
    CONTROLLER = fx.controller
    try:
        c = fresh(bus)
        wait_loaded(c)
        conf = get_conf(fx)
        r.check("沒有按鍵習慣與標點選項", not {"KeyScheme", "PunctLayout", "HalfPunct"} & set(conf), str(sorted(conf)))
        r.equal("預設：醫學詞包關", str(conf.get("PackMedical")), "False")
        r.equal("預設：橫排", str(conf.get("CandidateVertical")), "False")
        r.check("沒有聊天／書面選項", not {"ProfileMode", "ChatPrograms"} & set(conf), str(sorted(conf)))
        desc = fx.controller.GetConfig(CONF_URI)[1]
        labels = {str(o[0]): str(o[2]) for d in desc for o in d[1]}
        r.equal("選項標籤", labels.get("Rerank"), "語意校正")

        set_conf(fx, CandidateVertical=True)
        c.type("su3")
        c.key(KEY_DOWN)
        r.equal("打開直排：候選窗直排", c.layout, 1)  # CandidateLayoutHint::Vertical
        c.key(KEY_ESCAPE)
        c.key(KEY_ESCAPE)
        set_conf(fx, CandidateVertical=False)
        c.type("su3")
        c.key(KEY_DOWN)
        r.equal("關掉直排：候選窗橫排", c.layout, 2)  # CandidateLayoutHint::Horizontal
        c.key(KEY_ESCAPE)
        c.key(KEY_ESCAPE)

        c.type(MEDICAL_KEYS)
        r.check("醫學詞包關著：打不出", c.preedit != MEDICAL_WORD, c.preedit)
        c.key(KEY_ESCAPE)
        c.type("su3")  # 組字中改詞包：新引擎要等組字結束才換上
        built = log_count(log, "engine rebuilt in")
        swapped = log_count(log, "engine swapped")
        set_conf(fx, PackMedical=True)
        r.check("背景重建完成", wait_log(log, "engine rebuilt in", built + 1), "")
        c.settle(0.2)
        r.equal("組字中還沒換引擎", log_count(log, "engine swapped"), swapped)
        r.equal("組字沒被打斷", c.preedit, "你")
        c.key(KEY_RETURN)
        r.equal("照常送出", c.commits[-1:], ["你"])
        c.type(MEDICAL_KEYS)
        r.equal("組字結束後換上新引擎", log_count(log, "engine swapped"), swapped + 1)
        r.equal("醫學詞包開著：打得出", c.preedit, MEDICAL_WORD)
        c.key(KEY_ESCAPE)
        c.key(KEY_ESCAPE)

        c.type("su3")
        c.settle(0.5)
        r.check("組字中有聯想列", c.texts() != [], str(c.texts()[:3]))
        set_conf(fx, Prediction=False)  # 組字中改設定：先送出畫面上的字
        c.settle(0.2)
        r.equal("組字中改設定先送出", c.commits[-1:], ["你"])
        r.equal("候選與組字清掉", (c.preedit, c.texts()), ("", []))
        set_conf(fx, Prediction=True)
        ms = re.findall(r"engine rebuilt in (\d+) ms", open(log, errors="replace").read())
        print(f"     重建花了 {ms[-1]} ms")

        c.destroy()
        settings_tool(r)
    finally:
        r.equal("結束碼", fx.stop(), 0)

    conf_file = os.path.join(os.environ["XDG_CONFIG_HOME"], "fcitx5", "conf", "shanjie.conf")
    text = open(conf_file).read() if os.path.exists(conf_file) else ""
    r.check("存進 conf/shanjie.conf", "PackMedical=True" in text, conf_file)

    fx = Fcitx(bus, log)
    CONTROLLER = fx.controller
    try:
        c = fresh(bus)
        wait_loaded(c)
        r.equal("重啟後設定還在", str(get_conf(fx).get("PackMedical")), "True")
        c.type(MEDICAL_KEYS)
        r.equal("重啟後醫學詞包開著", c.preedit, MEDICAL_WORD)
        c.key(KEY_ESCAPE)
        c.destroy()
    finally:
        r.equal("結束碼", fx.stop(), 0)


# ---- 選字學習、前文、自動空白、聯想列等 100 ms（docs/linux-port-plan.md §1.10–§1.12） ----

LEARN_KEYS = "ej/ g4"  # ㄍㄨㄥ ㄕˋ：沒學過是「公視」，選過「攻勢」之後第一名變「攻勢」（用 learnprobe 在核心上試過）
LEARN_DEFAULT, LEARN_WORD = "公視", "攻勢"
CONTEXT_TEXT = "敵軍發動"  # 帶這段前文時 LEARN_KEYS 是「攻勢」（ctxprobe 試過）
LEARNING_URI = "fcitx://config/addon/shanjie/learning"


def type_commit(c, keys):
    c.type(keys)
    c.key(KEY_RETURN)
    return c.commits[-1] if c.commits else None


def pick_word(c, keys, word):
    """打讀音、游標移到開頭、開候選窗，用數字鍵選 word，再按 Enter 送出。"""
    c.type(keys)
    c.key(KEY_HOME)
    c.key(KEY_DOWN)
    texts = c.texts()
    if word not in texts:
        c.key(KEY_ESCAPE)
        c.key(KEY_ESCAPE)
        return f"候選裡沒有 {word}：{texts}"
    c.key(ord(str(texts.index(word) + 1)))
    c.key(KEY_RETURN)
    return c.commits[-1] if c.commits else None


def learning_state(fx):
    value, _desc = fx.controller.GetConfig(LEARNING_URI)
    return {str(k): str(v) for k, v in value.items()}


def learning_dir():
    return os.path.join(os.environ["XDG_DATA_HOME"], "fcitx5", "shanjie", "learning")


def t17(r, bus, log):
    """選字學習：選過的詞排前面、密碼欄與關掉時不學、忘記、重啟後還在、重建引擎不蓋掉、清除、開不了檔。"""
    global CONTROLLER
    print("17. 選字學習")
    shutil.rmtree(learning_dir(), ignore_errors=True)
    fx = Fcitx(bus, log)
    CONTROLLER = fx.controller
    try:
        c = fresh(bus)
        wait_loaded(c)
        r.equal("預設：選字學習開", str(get_conf(fx).get("Learning")), "True")
        r.equal("選字記憶檔已開啟", learning_state(fx).get("OpenOk"), "True")

        set_conf(fx, Learning=False)
        r.equal("關掉時選「攻勢」", pick_word(c, LEARN_KEYS, LEARN_WORD), LEARN_WORD)
        r.equal("關掉時不學", type_commit(c, LEARN_KEYS), LEARN_DEFAULT)
        set_conf(fx, Learning=True)

        p = fresh(bus, caps=CAP_PREEDIT | CAP_SENSITIVE | BASE_CAPS)
        r.equal("密碼欄選「攻勢」", pick_word(p, LEARN_KEYS, LEARN_WORD), LEARN_WORD)
        p.destroy()
        c = fresh(bus)
        r.equal("密碼欄不學", type_commit(c, LEARN_KEYS), LEARN_DEFAULT)

        r.equal("選「攻勢」", pick_word(c, LEARN_KEYS, LEARN_WORD), LEARN_WORD)
        r.equal("學過之後第一名是「攻勢」", type_commit(c, LEARN_KEYS), LEARN_WORD)
        tsv = os.path.join(learning_dir(), "learning.tsv")
        r.check("寫進 learning.tsv", os.path.exists(tsv) and LEARN_WORD in open(tsv, errors="replace").read(), tsv)

        c.type(LEARN_KEYS)
        c.key(KEY_HOME)
        c.key(KEY_DOWN)
        r.equal("候選窗第一個是學過的詞", c.texts()[:1], [LEARN_WORD])
        r.check("Ctrl+Backspace 被吃掉（忘記）", c.key(KEY_BACKSPACE, STATE_CTRL))
        c.key(KEY_ESCAPE)
        c.key(KEY_ESCAPE)
        r.equal("忘記之後回到「公視」", type_commit(c, LEARN_KEYS), LEARN_DEFAULT)

        pick_word(c, LEARN_KEYS, LEARN_WORD)
        swapped = log_count(log, "engine swapped")
        set_conf(fx, PackQuotes=True)  # 換詞包：新引擎換上時才開檔
        wait_log(log, "engine rebuilt in", log_count(log, "engine rebuilt in") + 1)
        c.type("su3")  # 按鍵時換上新引擎
        c.key(KEY_ESCAPE)
        c.key(KEY_ESCAPE)
        r.equal("換上新引擎", log_count(log, "engine swapped"), swapped + 1)
        r.equal("換引擎之後還記得", type_commit(c, LEARN_KEYS), LEARN_WORD)
        set_conf(fx, PackQuotes=False)
        c.destroy()
    finally:
        r.equal("結束碼", fx.stop(), 0)

    fx = Fcitx(bus, log)
    CONTROLLER = fx.controller
    try:
        c = fresh(bus)
        wait_loaded(c)
        c.type("su3")  # 讓 fcitx5 處理完設定改動造成的重建
        c.key(KEY_ESCAPE)
        r.equal("重啟後還記得", type_commit(c, LEARN_KEYS), LEARN_WORD)
        code, out, err = run_settings("--clear-learning")
        r.check("設定程式清除選字記憶", code == 0 and "已清除" in out, (out + err)[-200:])
        r.equal("清除的回傳碼", learning_state(fx).get("LastClearRc"), "0")
        r.equal("清除之後回到「公視」", type_commit(c, LEARN_KEYS), LEARN_DEFAULT)
        c.destroy()
    finally:
        r.equal("結束碼", fx.stop(), 0)

    shutil.rmtree(learning_dir(), ignore_errors=True)
    os.makedirs(os.path.dirname(learning_dir()), exist_ok=True)
    open(learning_dir(), "w").close()  # 路徑是一般檔案：開不了
    fx = Fcitx(bus, log)
    CONTROLLER = fx.controller
    try:
        c = fresh(bus)
        wait_loaded(c)
        r.equal("開不了檔：OpenOk", learning_state(fx).get("OpenOk"), "False")
        code, out, _err = run_settings("--learning")
        r.check("設定程式顯示無法存檔", "無法存檔" in out, out[-200:])
        r.equal("開不了檔也照常打字", type_commit(c, "su3"), "你")
        c.destroy()
    finally:
        r.equal("結束碼", fx.stop(), 0)
        os.remove(learning_dir())


def t18(r, bus, log):
    """聯想列等 100 ms：用只給測試的延遲讓背景工作變慢。"""
    global CONTROLLER
    print("18. 聯想列等 100 ms")
    fx = Fcitx(bus, log, extra_env={"SHANJIE_TEST_PRED_DELAY_MS": "500"})
    CONTROLLER = fx.controller
    try:
        c = fresh(bus)
        wait_loaded(c)
        c.type("su3")
        c.settle(0.8)
        row = c.texts()
        r.check("聯想列出現", len(row) > 0, str(row[:3]))
        mark = len(c.candidate_history)
        c.key(ord("c"), settle=0.03)
        # 看這一鍵畫出來的第一次更新，不看牆上時間：機器忙的時候 100 ms 計時可能已經先到。
        after = c.candidate_history[mark:mark + 1]
        r.equal("新的還在算：舊的照樣顯示", after, [row])
        before = c.preedit
        c.ic.SelectCandidate(0)
        c.settle(0.02)
        r.equal("新的還在算：點了不送", c.preedit, before)
        c.settle(0.15)
        r.equal("超過 100 ms：收起來", c.texts(), [])
        r.equal("組字留著", c.preedit, before)
        c.key(ord("l"))
        c.key(ord("3"))
        c.settle(0.8)
        r.check("新的算好：顯示新的聯想列", len(c.texts()) > 0 and c.texts() != row, str(c.texts()[:3]))
        c.key(KEY_ESCAPE)
        c.key(KEY_ESCAPE)
        c.destroy()
    finally:
        r.equal("結束碼", fx.stop(), 0)

    fx = Fcitx(bus, log, extra_env={"SHANJIE_TEST_PRED_DELAY_MS": "30"})
    CONTROLLER = fx.controller
    try:
        c = fresh(bus)
        wait_loaded(c)
        c.type("su3")
        c.settle(0.5)
        r.check("聯想列出現", len(c.texts()) > 0, str(c.texts()[:3]))
        c.candidate_history.clear()
        c.type("cl3", settle=0.01)
        c.settle(0.5)
        shown = [h for h in c.candidate_history]
        if os.environ.get("SHANJIE_PRELOAD"):
            # ASan／TSan 下慢好幾倍，30 ms 的工作會超過 100 ms，照設計就會收起來；這一項只在一般建置下檢查。
            print(f"     （sanitizer 建置，不檢查時間：{shown[:6]}）")
        else:
            r.check("新的在 100 ms 內算好：中間沒有閃掉", shown and all(len(h) > 0 for h in shown), str(shown[:6]))
        c.key(KEY_ESCAPE)
        c.key(KEY_ESCAPE)
        c.destroy()
    finally:
        r.equal("結束碼", fx.stop(), 0)


def t19(r, bus, fx, log):
    print("19. 前文")
    caps = CAP_PREEDIT | CAP_SURROUNDING_TEXT | BASE_CAPS
    c = fresh(bus, caps=caps)
    r.equal("沒有前文", type_commit(c, LEARN_KEYS), LEARN_DEFAULT)
    c.ic.SetSurroundingText(CONTEXT_TEXT, dbus.UInt32(4), dbus.UInt32(4))
    c.settle(0.1)
    r.equal(f"前文「{CONTEXT_TEXT}」", type_commit(c, LEARN_KEYS), LEARN_WORD)
    r.equal("送出後客戶端還沒回報新前文：不用舊的", type_commit(c, LEARN_KEYS), LEARN_DEFAULT)
    c.ic.SetSurroundingText(CONTEXT_TEXT, dbus.UInt32(4), dbus.UInt32(4))
    c.settle(0.1)
    r.equal("回報之後又用", type_commit(c, LEARN_KEYS), LEARN_WORD)
    c.ic.SetSurroundingText(CONTEXT_TEXT + "\n", dbus.UInt32(5), dbus.UInt32(5))
    c.settle(0.1)
    r.equal("換行之後不算前文", type_commit(c, LEARN_KEYS), LEARN_DEFAULT)
    c.destroy()
    p = fresh(bus, caps=CAP_PREEDIT | CAP_SENSITIVE | CAP_SURROUNDING_TEXT | BASE_CAPS)
    p.ic.SetSurroundingText(CONTEXT_TEXT, dbus.UInt32(4), dbus.UInt32(4))
    p.settle(0.1)
    r.equal("密碼欄不用前文", type_commit(p, LEARN_KEYS), LEARN_DEFAULT)
    p.destroy()


def t20(r, bus, fx, log):
    print("20. 中英文之間自動加空格")
    set_conf(fx, CJKSpacing=True)
    try:
        c = fresh(bus)
        type_commit(c, "su3")
        c.key(ord("G"), STATE_SHIFT)
        c.key(KEY_RETURN)
        type_commit(c, "su3")
        r.equal("中文、英文、中文之間加空格", c.commits, ["你", " G", " 你"])
        c.key(KEY_LEFT)  # 放行的移動鍵：不知道游標前面是什麼了
        c.key(ord("G"), STATE_SHIFT)
        c.key(KEY_RETURN)
        r.equal("移動游標之後不加", c.commits[-1:], ["G"])
        c.destroy()
        c = fresh(bus, caps=CAP_PREEDIT | CAP_SURROUNDING_TEXT | BASE_CAPS)
        c.ic.SetSurroundingText("中文", dbus.UInt32(2), dbus.UInt32(2))
        c.settle(0.1)
        c.key(ord("G"), STATE_SHIFT)
        c.key(KEY_RETURN)
        r.equal("前文最後是漢字：英文前面加空格", c.commits, [" G"])
        c.destroy()
        p = fresh(bus, caps=CAP_PREEDIT | CAP_SENSITIVE | BASE_CAPS)
        type_commit(p, "su3")
        p.key(ord("G"), STATE_SHIFT)
        p.key(KEY_RETURN)
        r.equal("密碼欄不加", p.commits, ["你", "G"])
        p.destroy()
    finally:
        set_conf(fx, CJKSpacing=False)
    c = fresh(bus)
    type_commit(c, "su3")
    c.key(ord("G"), STATE_SHIFT)
    c.key(KEY_RETURN)
    r.equal("關著時不加", c.commits, ["你", "G"])
    c.destroy()



def t21(r, bus, fx, log):
    """上游 2026-12 加的全形鍵（shanjie.h scheme 1 的說明）：外掛要把這些鍵交給核心。"""
    print("21. 反引號與 Ctrl+Shift+符號打全形")
    c = fresh(bus)
    c.type("su3")
    r.check("反引號被吃掉", c.key(ord("`")))
    r.check("反引號後的 1 被吃掉", c.key(ord("1")))
    r.equal("反引號加 1 是全形 １", c.preedit, "你１")
    c.key(ord("!"), STATE_CTRL | STATE_SHIFT)  # 美式鍵盤的 Ctrl+Shift+1：keysym 是 exclam
    r.equal("Ctrl+Shift+1 是全形 ！", c.preedit, "你１！")
    c.key(KEY_RETURN)
    r.equal("送出", c.commits, ["你１！"])
    c.destroy()


UPDATE_URI = "fcitx://config/addon/shanjie/update"
NOTIFY_IFACE = "org.freedesktop.Notifications"


class FakeReleases:
    """假的 api.github.com/…/releases/latest，只聽 127.0.0.1。mode：ok、500、hang（收了請求不回）。"""

    def __init__(self):
        self.tag, self.mode, self.requests = "linux-v99.0.0", "ok", 0
        self.release = threading.Event()
        owner = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                owner.requests += 1
                owner.user_agent = self.headers.get("User-Agent")
                if owner.mode == "hang":
                    owner.release.wait(30)
                    return
                if owner.mode == "500":
                    self.send_error(500)
                    return
                body = ('{"tag_name": "%s", "draft": false, "prerelease": false}' % owner.tag).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *_args):
                pass

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}/releases/latest"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def close(self):
        self.release.set()
        self.server.shutdown()


class FakeNotifications(dbus.service.Object):
    """私有 DBus 上的通知服務：記下外掛送來的通知。"""

    def __init__(self, bus):
        self.name = dbus.service.BusName(NOTIFY_IFACE, bus)
        super().__init__(bus, "/org/freedesktop/Notifications")
        self.sent = []

    @dbus.service.method(NOTIFY_IFACE, in_signature="", out_signature="as")
    def GetCapabilities(self):
        return ["actions", "body"]

    @dbus.service.method(NOTIFY_IFACE, in_signature="", out_signature="ssss")
    def GetServerInformation(self):
        return ("fake", "test", "1", "1.2")

    @dbus.service.method(NOTIFY_IFACE, in_signature="susssasa{sv}i", out_signature="u")
    def Notify(self, _app, replace, _icon, summary, body, actions, _hints, _timeout):
        self.sent.append({"replace": int(replace), "summary": str(summary), "body": str(body),
                          "actions": [str(a) for a in actions]})
        return len(self.sent)

    @dbus.service.method(NOTIFY_IFACE, in_signature="u", out_signature="")
    def CloseNotification(self, _notification_id):
        pass


def pump(until, timeout):
    """跑 GLib 主迴圈（假通知服務要靠它收呼叫），直到 until() 成立或逾時。"""
    context = GLib.MainContext.default()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        while context.iteration(False):
            pass
        if until():
            return True
        time.sleep(0.02)
    return until()


def update_state(fx):
    value, _desc = fx.controller.GetConfig(UPDATE_URI)
    return {str(k): str(v) for k, v in value.items()}


def check_now(fx):
    fx.controller.SetConfig(UPDATE_URI, dbus.Dictionary({"CheckNow": "True"}, signature="sv"))


def update_conf_path():
    return os.path.join(os.environ["XDG_CONFIG_HOME"], "fcitx5", "conf", "shanjie-update.conf")


def t22(r, bus, log):
    """查更新：用本機的假 Release 與假通知服務，不連 GitHub（docs/linux-port-plan.md「查更新」）。"""
    print("22. 查更新與通知")
    server = FakeReleases()
    notes = FakeNotifications(bus)
    env = {"SHANJIE_UPDATE_TEST_URL": server.url}

    def start(extra=env, notify=True):
        fx = Fcitx(bus, log, extra_env=extra, enable=",notifications")
        set_conf(fx, UpdateAutoCheck=True, UpdateNotify=notify)  # 一併載入外掛；第一次背景檢查在載入後 1 秒
        return fx

    def checked(fx, n):
        return pump(lambda: server.requests >= n and update_state(fx).get("Checking") == "False", 15)

    try:
        if os.path.exists(update_conf_path()):
            os.remove(update_conf_path())
        fx = start()
        try:
            version = update_state(fx).get("Version")
            r.check("背景檢查有連到假的 Release", checked(fx, 1), f"請求 {server.requests} 次")
            r.equal("User-Agent 只寫程式名", server.user_agent, "fcitx5-shanjie")
            st = update_state(fx)
            r.equal("有新版本", (st.get("Result"), st.get("Available")), ("Available", "99.0.0"))
            r.check("發了一則通知", pump(lambda: len(notes.sent) == 1, 5), str(notes.sent))
            if notes.sent:
                r.check("通知標題有版本", "99.0.0" in notes.sent[0]["summary"], notes.sent[0]["summary"])
                r.equal("按通知開下載頁", notes.sent[0]["actions"], ["default", "開啟下載頁"])
                r.equal("不取代別的通知", notes.sent[0]["replace"], 0)
            pump(lambda: False, 3)
            r.equal("同一天不再背景檢查", server.requests, 1)
            r.equal("也不再發通知", len(notes.sent), 1)

            server.tag = "linux-v" + version
            check_now(fx)
            r.check("立即檢查", checked(fx, 2))
            st = update_state(fx)
            r.equal("已是最新：清掉已知的版本", (st.get("Result"), st.get("Available")), ("UpToDate", ""))

            server.tag = "v2.0.0"
            check_now(fx)
            checked(fx, 3)
            r.equal("tag 不是 linux-v 開頭：檢查失敗", update_state(fx).get("Result"), "Failed")

            server.tag = "linux-v99.0.0"
            check_now(fx)
            checked(fx, 4)
            r.equal("立即檢查查到新版本", update_state(fx).get("Result"), "Available")
            r.equal("立即檢查不發通知", len(notes.sent), 1)

            server.mode = "500"
            check_now(fx)
            checked(fx, 5)
            st = update_state(fx)
            r.equal("伺服器錯誤：檢查失敗、保留已知的版本", (st.get("Result"), st.get("Available")), ("Failed", "99.0.0"))

            server.mode = "ok"
            set_conf(fx, UpdateAutoCheck=False)
            check_now(fx)
            r.check("自動檢查關著，立即檢查照樣會查", checked(fx, 6), f"請求 {server.requests} 次")
        finally:
            r.equal("結束碼", fx.stop(), 0)

        os.remove(update_conf_path())  # 忘掉上次檢查的時間，下次啟動就會背景檢查
        fx = start(notify=False)
        try:
            r.check("「通知我」關著：照樣背景檢查", checked(fx, 7), f"請求 {server.requests} 次")
            pump(lambda: False, 1)
            r.equal("「通知我」關著：不發通知", len(notes.sent), 1)
        finally:
            fx.stop()

        # 等詞庫載好（只量查更新的收尾），再讓立即檢查卡住、馬上結束。
        loaded = log_count(log, "engine loaded in")
        fx = start()
        wait_log(log, "engine loaded in", loaded + 1, timeout=180)
        pump(lambda: update_state(fx).get("Checking") == "False", 15)
        server.mode = "hang"
        before = server.requests
        check_now(fx)
        r.check("請求卡住", pump(lambda: server.requests > before, 15) and update_state(fx).get("Checking") == "True")
        began = time.monotonic()
        code = fx.stop()
        took = time.monotonic() - began
        r.check("請求卡住時結束 fcitx5：幾秒內結束", code == 0 and took < 5, f"結束碼 {code}，{took:.1f} 秒")
        server.release.set()

        os.remove(update_conf_path())
        server.mode = "ok"
        before = server.requests
        fx = start({"SHANJIE_UPDATE_TEST_URL": server.url.replace("127.0.0.1", "127.0.0.1.invalid")})
        try:
            pump(lambda: False, 3)
            r.equal("不是本機的測試網址：不檢查", (update_state(fx).get("Checks"), server.requests), ("False", before))
            r.check("log 記了不接受", "SHANJIE_UPDATE_TEST_URL ignored" in open(log, errors="replace").read())
        finally:
            set_conf(fx, UpdateAutoCheck=False)  # 後面的測試不要連網（發版的外掛會連 GitHub）
            fx.stop()
    finally:
        server.close()
        notes.remove_from_connection()
        del notes.name

TESTS = {"1": t1, "2": t2, "3": t3, "4": t4, "5": t5, "6": t6, "7": t7, "8": t8, "9": t9, "10": t10, "11": t11, "12": t12, "15": t15, "19": t19, "20": t20, "21": t21}


STANDALONE = {"14": t14, "16": t16, "17": t17, "18": t18, "22": t22}  # 自己起停 fcitx5 的測試


def main():
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    log = os.environ["FCITX5_LOG"]
    open(log, "w").close()
    # 發版的外掛（deb、flatpak 擴充）會在載入 60 秒後連 GitHub 查更新；測試一律先關掉（第 22 項自己開，連的是本機）。
    conf = os.path.join(os.environ["XDG_CONFIG_HOME"], "fcitx5", "conf", "shanjie.conf")
    if not os.path.exists(conf):
        os.makedirs(os.path.dirname(conf), exist_ok=True)
        with open(conf, "w") as f:
            f.write("UpdateAutoCheck=False\n")
    wanted = sys.argv[1:] or list(TESTS) + ["16", "17", "18", "22"]  # 14 要載入四次，預設不跑
    r = Report()
    global CONTROLLER
    regular = [k for k in wanted if k in TESTS]
    if regular:
        fx = Fcitx(bus, log)
        CONTROLLER = fx.controller
        try:
            if "1" not in regular:
                t1(Report(), bus, fx, log)
            set_conf(fx, Learning=False)  # 一般測試會選字；不讓學到的東西影響後面的測試（學習在第 17 項測）
            for k in regular:
                TESTS[k](r, bus, fx, log)
            set_conf(fx, Learning=True)
        finally:
            print(f"fcitx5 結束碼 {fx.stop()}")
    for k in wanted:
        if k in STANDALONE:
            STANDALONE[k](r, bus, log)
    print(f"\n{r.total - r.failed}/{r.total} 通過")
    return 1 if r.failed else 0


if __name__ == "__main__":
    sys.exit(main())
