# AGENTS.md — fcitx5-touchvk 开发上下文

给在本仓库工作的 AI/人看的工程上下文。架构总览见 README.md，本文件记**开发工作流**与**踩坑纪律**。

## 项目本质

fcitx5 触屏虚拟键盘（MVP，跑在 Xiaomi Pad 6S Pro / Arch Linux ARM / Plasma 6.8 Wayland）。
两个部署件：

| 文件 | 部署位置 | 角色 |
|------|---------|------|
| `touchvk.cpp/h` + `touchvk.conf` | `/usr/lib/fcitx5/libtouchvk.so` + `/usr/share/fcitx5/addon/touchvk.conf` | fcitx5 addon：管面板进程生命周期 + socket 服务端 + 按键注入 |
| `panel-main.cpp` + `Keyboard.qml` | `/usr/lib/fcitx5/touchvk-panel` + `/usr/share/fcitx5/touchvk/Keyboard.qml` | 独立 QML 进程：LayerShell 底部键盘 UI + socket 客户端 |

**IPC**：`/tmp/touchvk.sock`（Unix 流式）。面板→addon：行协议（`n` / `backspace` / `cand:2`）。
addon→面板：推送块（`im:` / `preedit:` / `candtext:` / `end`）。

## 构建与调试工作流

```bash
# 全程普通用户可做，只有 install 一步要 sudo
cmake -B build -DCMAKE_INSTALL_PREFIX=/usr && cmake --build build -j$(nproc)
sudo cmake --install build

# 重载 addon（fcitx5 是 KWin 拉起的，Restart 是 exec 原地重启，WAYLAND_SOCKET 不丢）
busctl --user call org.fcitx.Fcitx5 /controller org.fcitx.Fcitx.Controller1 Restart
# 注意 Restart 后默认回到 keyboard-us，测拼音记得：
fcitx5-remote -s pinyin

# 只改面板时：不用重启 fcitx5，收起面板重弹即是新版
# 日志
journalctl --user -n 20 _COMM=fcitx5 | grep -i touch
# 手动单测按键注入（面板未起时）
printf 'n\ncand:0\n' | socat - UNIX-CONNECT:/tmp/touchvk.sock
```

## 硬约束（违反即出当时踩过的坑）

1. **fcitx5 进程内没有 QGuiApplication**。addon 里严禁创建 QQmlApplicationEngine/QWindow
   （SIGABRT）。GUI 必须走独立进程，addon 只做 fork/exec + socket。
2. **fork 后必须 double-fork + 关 fd**（`for (fd=3; fd<1024) close(fd)`）。单 fork 会让子进程
   继承 D-Bus/socket fd，干扰父进程状态。
3. **面板 LayerShell 必须 `KeyboardInteractivityNone`**。OnDemand 会在点击时抢焦点 →
   FocusOut/FocusIn 循环 → 键盘闪烁。None 后 FocusOut→hide 才能安全挂。
4. **按键注入用 `ic->keyEvent()`，不用 `ic->forwardKey()`**。forwardKey 是"跳过 IME 直接给客户端"
   ——拼音不合成直接上屏。正确姿势：`keyEvent()` 后查 `ev.accepted()`，未消费才 `forwardKey()`
   （对应 waylandim 自身的分发逻辑）。
5. **注入键必须带 `fcitx::KeyStates(fcitx::KeyState::Virtual)`**。裸键会被 addon 自己的
   "硬件键→收面板" watcher 吃掉（按一个键键盘就消失）。
6. **面板推送以 `preedit:` 行开头的块**，面板收到 `preedit:` 先 `candidates_.clear()`——
   否则候选堆积（退格缩短拼音后旧候选残留）。
7. **面板进程退出（收起按钮 quit）必须让 addon 感知**：socket 断开回调里重置
   `visible_=false; panelPid_=0`，否则 FocusIn 被 `if (visible_) return` 永久挡住
   （"只有第一次能弹"病）。
8. **QProcess 在 addon 里不工作**（fcitx5 事件循环非 Qt 的，start() 空转）。起进程用
   `fork+execl`，杀进程用 `::kill(pid, SIGTERM)`。
9. **中英状态唯一真相源是 fcitx5**（`instance_->currentInputMethod()`）。面板不得本地维护
   切换状态，只能显示推送来的 `im:` 行解析结果（`pinyin`=中，`keyboard-*`=En）。

## 运行前提（设备侧一次性配置）

- `kwinrc`: `InputMethod[$e]=/usr/share/applications/org.fcitx.Fcitx5.desktop`（KWin 拉起，
  **不要** `QT_IM_MODULE=fcitx` 客户端模式，否则 VK 弹不出）。
- 旧 `fcitx5-virtualkeyboard-ui-git` 已移除（`libvirtualkeyboardui.so.disabled`）——它抢
  OnScreenKeyboard 槽位且无按键管线。
- fcitx5 profile：`keyboard-us` + `pinyin`（云拼音 + zhwiki 词库已开）。
- 热键格式是 fcitx5 语法 `Control+space`（`CTRL_SPACE` 是 fcitx4 的，写入后静默变空）。
- 不要手写 config 文件再改——曾因格式问题热键全空。config 留给 fcitx5 自己 Save。

## 代码地图

- `touchvk.cpp`：构造函数里的四个 `watchEvent` 是行为核心（FocusIn 弹 / FocusOut 收 /
  硬件键收 / UpdateUI 推候选 + SwitchInputMethod 推状态）。`handleKeyFromPanel` 是按键入口。
- `panel-main.cpp`：`FcitxBridge` 是 QML ↔ socket 桥；`connectSocket` 带断线重连（1s 重试）。
- `Keyboard.qml`：候选栏（44px）+ QWERTY 四行布局。改布局改这里，不用动 C++。

## 已知限制 / 下一步

- 候选栏无翻页（用 classicui 悬浮窗翻）；候选宽度不均分
- 无长按/滑行输入；无 Breeze 主题跟随；无旋转适配（固定 320px）
- classicui 悬浮窗与面板候选栏**双显示面是有意设计**，勿删
- 免 sudo install：fcitx5 支持用户级 addon 目录（XDG 路径），未验证，待试
