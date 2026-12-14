#pragma once
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/instance.h>
#include <fcitx/userinterface.h>
#include <fcitx-utils/eventloopinterface.h>
#include <fcitx-utils/event.h>
#include <memory>
#include <vector>
#include <sys/types.h>

class TouchVK : public fcitx::VirtualKeyboardUserInterface {
public:
    TouchVK(fcitx::Instance *instance);
    ~TouchVK() override;
    bool available() override { return true; }
    void suspend() override { hideVirtualKeyboard(); }
    void resume() override {}
    void update(fcitx::UserInterfaceComponent component, fcitx::InputContext *ic) override;
    bool isVirtualKeyboardVisible() const override { return visible_; }
    void showVirtualKeyboard() override;
    void hideVirtualKeyboard() override;
    void handleKeyFromPanel(const std::string &key);
    void pushCandidates(fcitx::InputContext *ic);
private:
    fcitx::Instance *instance_;
    bool visible_ = false;
    bool laptopMode_ = false;  // folio 键盘吸附中（keyboard_attached=1）
    pid_t panelPid_ = 0;
    int sockFd_ = -1;
    int clientFd_ = -1;
    std::unique_ptr<fcitx::EventSource> sockEvent_;
    std::unique_ptr<fcitx::EventSource> clientEvent_;
    std::unique_ptr<fcitx::EventSourceTime> hideTimer_;  // FocusOut 去抖，见 requestHide
    std::vector<std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>>> handlers_;
    void setupSocket();
    void acceptClient();
    void readClient();
    void requestHide();
    void pollMode();
};

class TouchVKFactory : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager *manager) override;
};
