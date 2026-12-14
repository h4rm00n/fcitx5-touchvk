#include "touchvk.h"
#include <fcitx/addonmanager.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputpanel.h>
#include <fcitx/candidatelist.h>
#include <fcitx/event.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/key.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <ctime>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <algorithm>
#include <QtGlobal>
#include <sstream>

FCITX_DEFINE_LOG_CATEGORY(touchvk_log, "touchvk");
#define TVK_INFO() FCITX_LOGC(touchvk_log, Info)
#define TVK_DEBUG() FCITX_LOGC(touchvk_log, Debug)

static const char *SOCK_PATH = "/tmp/touchvk.sock";
// 形态判定：sheng-tablet-mode 守护进程的最终输出（tablet = 未吸附 OR 折叠霍尔=1），
// "1"=tablet。守护进程挂掉时降级读吸附位（0444 可读，但读不到折叠位）
static const char *TABLET_STATE = "/run/sheng-tablet-mode";
static const char *KBD_ATTACHED =
    "/sys/devices/platform/soc@0/8c0000.geniqup/884000.i2c/i2c-2/2-004c/"
    "misc/nanosic_hinge/keyboard_attached";

TouchVK::TouchVK(fcitx::Instance *instance) : instance_(instance) {
    setupSocket();
    pollMode();

    handlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextFocusIn,
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::Event &event) {
            auto *ic = static_cast<fcitx::InputContextEvent &>(event).inputContext();
            // 形态按需轮询：决策只在 FocusIn 这一刻需要新鲜值（fcitx5 5.1.25 的
            // TimeEvent 周期重排是坏的，不能靠常驻定时器，见 AGENTS.md 硬约束 12）
            pollMode();
            if (hideTimer_) {
                // 窗口间切换输入焦点：撤销延迟收起，键盘/面板进程无缝延续
                hideTimer_.reset();
                pushCandidates(ic);
                return;
            }
            // laptop 模式（folio 吸附）：有物理键盘，不自动弹，Ctrl+Alt+V 手动召唤
            if (laptopMode_) return;
            // 面板不抢焦点(KeyboardInteractivityNone)，FocusIn 是真实聚焦 → 弹
            if (!visible_) showVirtualKeyboard();
        }));

    // 失焦 → 延迟收（去抖：窗口切换的 FocusOut 与下一个 FocusIn 几乎同时到）
    handlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextFocusOut,
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::Event &) {
            if (visible_ && !hideTimer_) requestHide();
        }));

    // 任何来源的 InputPanel 变化（面板按键/classicui 点击/硬件键）→ 推送候选
    handlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextUpdateUI,
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::Event &event) {
            auto &ue = static_cast<fcitx::InputContextUpdateUIEvent &>(event);
            if (visible_ && ue.component() == fcitx::UserInterfaceComponent::InputPanel)
                pushCandidates(ue.inputContext());
        }));

    // IM 切换（Ctrl+Space 等）→ 同步面板中英显示
    handlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextSwitchInputMethod,
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::Event &event) {
            if (!visible_) return;
            auto *ic = static_cast<fcitx::InputContextEvent &>(event).inputContext();
            pushCandidates(ic);
        }));

    handlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextKeyEvent,
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            auto &ke = static_cast<fcitx::KeyEvent &>(event);
            // Ctrl+Alt+V 手动召唤/收起（laptop 模式下的唯一键盘入口）
            if (!ke.isRelease() && ke.rawKey() == fcitx::Key("Ctrl+Alt+V")) {
                if (visible_) hideVirtualKeyboard();
                else showVirtualKeyboard();
                return;
            }
            if (visible_ && !ke.isRelease() && !ke.rawKey().isVirtual())
                hideVirtualKeyboard();
        }));

    TVK_INFO() << "TouchVK: bidirectional socket IPC ready";
}

TouchVK::~TouchVK() {
    hideVirtualKeyboard();
    if (sockFd_ >= 0) { close(sockFd_); unlink(SOCK_PATH); }
    if (clientFd_ >= 0) close(clientFd_);
}

void TouchVK::setupSocket() {
    unlink(SOCK_PATH);
    sockFd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (sockFd_ < 0) { TVK_INFO() << "socket() failed"; return; }
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, SOCK_PATH, sizeof(addr.sun_path) - 1);
    if (bind(sockFd_, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        TVK_INFO() << "bind() failed";
        return;
    }
    chmod(SOCK_PATH, 0666);
    listen(sockFd_, 1);

    sockEvent_ = instance_->eventLoop().addIOEvent(sockFd_,
        fcitx::IOEventFlags(fcitx::IOEventFlag::In),
        [this](fcitx::EventSourceIO *, int, fcitx::IOEventFlags) {
            acceptClient();
            return true;
        });
    TVK_INFO() << "socket listening at " << SOCK_PATH;
}

void TouchVK::acceptClient() {
    int fd = accept(sockFd_, nullptr, nullptr);
    if (fd < 0) return;
    if (!visible_) {
        // 收起/失焦后迟到的连接：直接关掉，面板收到 EOF 自行退出
        close(fd);
        return;
    }
    if (clientFd_ >= 0) close(clientFd_);  // 挤掉旧客户端（EOF 后旧面板自退）
    clientFd_ = fd;
    panelPid_ = 0;  // 等新面板上报 pid
    clientEvent_ = instance_->eventLoop().addIOEvent(clientFd_,
        fcitx::IOEventFlags(fcitx::IOEventFlag::In),
        [this](fcitx::EventSourceIO *, int, fcitx::IOEventFlags) {
            readClient();
            return true;
        });
    TVK_INFO() << "panel connected";
    // 连接建立后立即推一次当前候选状态
    auto *ic = instance_->inputContextManager().lastFocusedInputContext();
    if (ic) pushCandidates(ic);
}

void TouchVK::readClient() {
    char buf[256];
    int n = read(clientFd_, buf, sizeof(buf) - 1);
    if (n <= 0) {
        TVK_INFO() << "panel disconnected";
        hideTimer_.reset();
        close(clientFd_); clientFd_ = -1; clientEvent_.reset();
        // 面板异常退出（非收起流程）→ 兜底杀残留 + 清状态，让下次 FocusIn 能重新弹
        visible_ = false;
        if (panelPid_ > 0 && ::kill(panelPid_, 0) == 0) ::kill(panelPid_, SIGTERM);
        panelPid_ = 0;
        return;
    }
    buf[n] = 0;
    char *line = strtok(buf, "\n");
    while (line) {
        if (strncmp(line, "pid:", 4) == 0) {
            panelPid_ = atoi(line + 4);
            TVK_INFO() << "panel pid=" << panelPid_;
        } else {
            handleKeyFromPanel(line);
        }
        line = strtok(nullptr, "\n");
    }
}

void TouchVK::handleKeyFromPanel(const std::string &key) {
    auto *ic = instance_->inputContextManager().lastFocusedInputContext();
    if (!ic) { TVK_INFO() << "no focused IC, drop key " << key.c_str(); return; }

    fcitx::Key k;
    if (key == "backspace") k = fcitx::Key(FcitxKey_BackSpace);
    else if (key == "enter") k = fcitx::Key(FcitxKey_Return);
    else if (key == "space") k = fcitx::Key(FcitxKey_space);
    else if (key == "tab") k = fcitx::Key(FcitxKey_Tab);
    else if (key == "shift") k = fcitx::Key(FcitxKey_Shift_L);
    else if (key.rfind("cand:", 0) == 0) {
        auto cands = ic->inputPanel().candidateList();
        if (key == "cand:prev" || key == "cand:next") {
            // 翻页 = 驱动 fcitx5 自身分页状态（页大小跟随引擎配置），
            // 与 classicui 悬浮窗共享同一列表，两边永远同步
            if (cands) {
                auto *pageable = cands->toPageable();
                if (pageable) {
                    if (key == "cand:prev") pageable->prev();
                    else pageable->next();
                    // 分页本身不触发 UI 更新，由 UI 负责刷新（classicui 同款）
                    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
                }
            }
            return;
        }
        if (cands) {
            int idx = std::stoi(key.substr(5));
            if (idx >= 0 && idx < cands->size()) {
                TVK_INFO() << "select candidate " << idx;
                cands->candidate(idx).select(ic);
            }
        }
        return;
    }
    else if (key.rfind("char:", 0) == 0) {
        // 单字符: char:x（区分多字节/特殊名）
        k = fcitx::Key(key.substr(5));
    }
    else k = fcitx::Key(key);

    if (k.sym() == FcitxKey_None) {
        TVK_INFO() << "unparseable key: " << key.c_str();
        return;
    }

    // keyEvent 走完整管线：拼音合成 preedit → 候选；未消费的键转发给客户端
    fcitx::Key vk(k.sym(), fcitx::KeyStates(fcitx::KeyState::Virtual));
    TVK_DEBUG() << "keyEvent sym=" << key.c_str();
    fcitx::KeyEvent ev(ic, vk, false);
    ic->keyEvent(ev);
    if (!ev.accepted()) {
        // IME 没吃掉（英文模式/无组合态）→ 转发客户端（真实退格/回车/字母）
        ic->forwardKey(vk, false);
    }
    fcitx::KeyEvent evR(ic, vk, true);
    ic->keyEvent(evR);
    if (!evR.accepted()) {
        ic->forwardKey(vk, true);
    }
    // 推送更新后的候选
    pushCandidates(ic);
}

void TouchVK::update(fcitx::UserInterfaceComponent component,
                     fcitx::InputContext *ic) {
    if (component != fcitx::UserInterfaceComponent::InputPanel) return;
    if (!visible_) return;
    pushCandidates(ic);
}

void TouchVK::pushCandidates(fcitx::InputContext *ic) {
    if (!ic || clientFd_ < 0) return;
    auto &panel = ic->inputPanel();
    auto cands = panel.candidateList();

    std::ostringstream out;
    out << "im:" << instance_->currentInputMethod() << "\n";
    out << "preedit:" << panel.preedit().toString() << "\n";
    if (cands) {
        // 跟随 fcitx5 自身分页：推当前页切片 + 页信息（页大小 = 引擎 PageSize 配置）。
        // 注意 CommonCandidateList 语义：size() = 当前页条数；candidate(i) = 页内索引
        // （内部自动加 currentPage_*pageSize），所以推本页直接用 candidate(i)。
        auto *common = dynamic_cast<fcitx::CommonCandidateList *>(cands.get());
        int offset = 0, count;
        if (common && common->pageSize() > 0) {
            int cur = common->currentPage();
            if (cur < 0) cur = 0;
            offset = cur * common->pageSize();
            count = common->size();
            out << "candoffset:" << offset << "\n";
            out << "candpage:" << cur << "," << common->totalPages() << "\n";
        } else {
            count = std::min(cands->size(), 10);  // 非标准列表：旧行为
        }
        for (int i = 0; i < count; i++) {
            out << "candtext:" << cands->candidate(i).text().toString() << "\n";
        }
    }
    out << "end\n";
    std::string data = out.str();
    ssize_t r = write(clientFd_, data.data(), data.size());
    Q_UNUSED(r);
}

void TouchVK::showVirtualKeyboard() {
    // 面板进程还活着（visible_ 被断开回调误清零等）→ 直接收编，杜绝双键盘
    if (panelPid_ > 0 && ::kill(panelPid_, 0) == 0) {
        visible_ = true;
        TVK_INFO() << "VK adopt living panel pid=" << panelPid_;
        return;
    }
    panelPid_ = 0;
    visible_ = true;
    pid_t child = fork();
    if (child == 0) {
        pid_t gc = fork();
        if (gc == 0) {
            setsid();
            for (int fd = 3; fd < 1024; fd++) close(fd);
            execl("/usr/lib/fcitx5/touchvk-panel", "touchvk-panel", nullptr);
            _exit(1);
        }
        _exit(0);
    }
    if (child > 0) waitpid(child, nullptr, 0);
    // pid 由面板连上 socket 后自报（pid: 行），不再走 pid 文件 + sleep 等待
    TVK_INFO() << "VK spawning panel";
}

void TouchVK::pollMode() {
    bool laptop;
    std::ifstream f(TABLET_STATE);
    if (f) {
        int tablet = 0;
        f >> tablet;
        laptop = !tablet;
    } else {
        // 降级：只有吸附位，反折形态会误判 laptop（Ctrl+Alt+V 可召唤）
        bool attached = false;
        std::ifstream g(KBD_ATTACHED);
        if (g) g >> attached;
        laptop = attached;
    }
    if (laptop != laptopMode_) {
        laptopMode_ = laptop;
        TVK_INFO() << (laptopMode_ ? "laptop mode (folio)" : "tablet mode");
    }
}

void TouchVK::requestHide() {
    // 去抖 200ms：期间来了 FocusIn 就由其撤销，避免窗口切换时杀面板再冷启动（闪烁源）
    hideTimer_ = instance_->eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, 200000, 0,
        [this](fcitx::EventSourceTime *, uint64_t) {
            hideTimer_.reset();
            hideVirtualKeyboard();
            return false;
        });
    TVK_INFO() << "VK hide scheduled (debounce 200ms)";
}

void TouchVK::hideVirtualKeyboard() {
    hideTimer_.reset();
    if (!visible_) return;
    visible_ = false;
    if (panelPid_ > 0) { ::kill(panelPid_, SIGTERM); panelPid_ = 0; }
    if (clientFd_ >= 0) { close(clientFd_); clientFd_ = -1; clientEvent_.reset(); }
    TVK_INFO() << "VK hidden";
}

fcitx::AddonInstance *TouchVKFactory::create(fcitx::AddonManager *manager) {
    return new TouchVK(manager->instance());
}
FCITX_ADDON_FACTORY(TouchVKFactory);