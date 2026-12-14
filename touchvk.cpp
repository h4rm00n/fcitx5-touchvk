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
#include <QtGlobal>
#include <sstream>

FCITX_DEFINE_LOG_CATEGORY(touchvk_log, "touchvk");
#define TVK_INFO() FCITX_LOGC(touchvk_log, Info)
#define TVK_DEBUG() FCITX_LOGC(touchvk_log, Debug)

static int64_t nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static const char *SOCK_PATH = "/tmp/touchvk.sock";

TouchVK::TouchVK(fcitx::Instance *instance) : instance_(instance) {
    setupSocket();

    handlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextFocusIn,
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::Event &) {
            // 面板不抢焦点(KeyboardInteractivityNone)，FocusIn 是真实聚焦 → 弹
            if (!visible_) showVirtualKeyboard();
        }));

    // 失焦 → 收（面板不抢焦点后不会再闪跳）
    handlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextFocusOut,
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::Event &) {
            if (visible_) hideVirtualKeyboard();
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
    if (clientFd_ >= 0) close(clientFd_);
    clientFd_ = fd;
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
        // 面板进程退出（含收起按钮）→ 完整清理，让下次 FocusIn 能重新弹
        close(clientFd_); clientFd_ = -1; clientEvent_.reset();
        visible_ = false;
        panelPid_ = 0;
        return;
    }
    buf[n] = 0;
    char *line = strtok(buf, "\n");
    while (line) {
        handleKeyFromPanel(line);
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
        int idx = std::stoi(key.substr(5));
        auto cands = ic->inputPanel().candidateList();
        if (cands && idx < cands->size()) {
            TVK_INFO() << "select candidate " << idx;
            cands->candidate(idx).select(ic);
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
        int n = cands->size();
        if (n > 10) n = 10;
        for (int i = 0; i < n; i++) {
            out << "candtext:" << cands->candidate(i).text().toString() << "\n";
        }
    }
    out << "end\n";
    std::string data = out.str();
    ssize_t r = write(clientFd_, data.data(), data.size());
    Q_UNUSED(r);
}

void TouchVK::showVirtualKeyboard() {
    if (visible_) return;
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
        if (gc > 0) {
            FILE *f = fopen("/tmp/touchvk-panel.pid", "w");
            if (f) { fprintf(f, "%d", gc); fclose(f); }
        }
        _exit(0);
    }
    if (child > 0) waitpid(child, nullptr, 0);
    usleep(100000);
    FILE *f = fopen("/tmp/touchvk-panel.pid", "r");
    if (f) { fscanf(f, "%d", &panelPid_); fclose(f); }
    TVK_INFO() << "VK shown pid=" << panelPid_;
}

void TouchVK::hideVirtualKeyboard() {
    if (!visible_) return;
    visible_ = false;
    lastHideMs_ = nowMs();
    if (panelPid_ > 0) { ::kill(panelPid_, SIGTERM); panelPid_ = 0; }
    if (clientFd_ >= 0) { close(clientFd_); clientFd_ = -1; clientEvent_.reset(); }
    TVK_INFO() << "VK hidden";
}

fcitx::AddonInstance *TouchVKFactory::create(fcitx::AddonManager *manager) {
    return new TouchVK(manager->instance());
}
FCITX_ADDON_FACTORY(TouchVKFactory);