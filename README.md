# fcitx5-touchvk

fcitx5 触屏虚拟键盘（平板/桌面二合一输入法的平板形态）MVP。

## 架构

```
┌────────────────┐  Wayland input-method-v2   ┌──────────────┐
│     KWin       │◄──────────────────────────►│    fcitx5    │
│  (compositor)  │                            │  waylandim   │
└────────────────┘                            │  ┌──────────┐ │
                                              │  │ touchvk  │ │  ← 本项目 addon
                                              │  │ (addon)  │ │    (UIType=OnScreenKeyboard)
                                              │  └────┬─────┘ │
                                              │       │       │
                                              │  pinyin 引擎   │
                                              │  (云拼音+词库)  │
                                              └───────────────┘
                                                    ▲ │ Unix socket /tmp/touchvk.sock
                                     按键(keyEvent) │ │ 候选/预编辑/IM状态推送
                                                    │ ▼
                                              ┌──────────────┐
                                              │ touchvk-panel│  ← 独立 QML 进程
                                              │ LayerShellQt │    (底部锚定 overlay)
                                              │  QML 键盘    │
                                              └──────────────┘
```

- **addon**（`libtouchvk.so`）：fcitx5 内注册 `VirtualKeyboardUserInterface`。管理面板进程生命周期
  （double-fork 启动），通过 Unix socket 与面板双向通信。按键经 `ic->keyEvent()` 走完整 IME 管线
  （拼音合成/热键），未消费的键 `forwardKey()` 转发客户端；全部带 `KeyState::Virtual` 标记，
  与硬件键区分。
- **panel**（`touchvk-panel`）：独立进程（fcitx5 进程内无 QGuiApplication，不能跑 QML）。
  LayerShellQt 底部锚定、`KeyboardInteractivityNone`（不抢焦点）。QML 布局：
  候选栏 + QWERTY + 数字符号页 + 中英切换 + 收起按钮。
- **候选回传**：addon 监听 `InputContextUpdateUI`（任何来源：面板按键/classicui 悬浮窗点击/
  硬件键），序列化 preedit + 候选 + 当前 IM 推给面板；面板每收到 `preedit:` 行清空旧候选。
- **中英状态统一**：推送流携带 `im:` 行，面板显示与 fcitx5 托盘实时一致（含 Ctrl+Space 切换）。

## 模式切换（Android 同款逻辑）

| 事件 | 行为 |
|------|------|
| 输入框获得焦点（触屏） | 弹出虚拟键盘 |
| 硬件键盘任意按键 | 收起（回桌面候选窗模式） |
| 输入框失焦 | 收起 |
| 面板收起按钮 | 退出面板进程（addon 检测断连重置状态） |

## 构建

依赖：fcitx5 (headers)、Qt6 (Core/Gui/Qml/Quick/DBus)、LayerShellQt、ECM。

```bash
cmake -B build -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
sudo cmake --install build
```

安装产物：
- `/usr/lib/fcitx5/libtouchvk.so`
- `/usr/lib/fcitx5/touchvk-panel`
- `/usr/share/fcitx5/addon/touchvk.conf`
- `/usr/share/fcitx5/touchvk/Keyboard.qml`

## 运行前提

- fcitx5 以 KWin InputMethod 方式运行（`kwinrc` → `InputMethod=org.fcitx.Fcitx5.desktop`），
  非 `QT_IM_MODULE=fcitx` 客户端模式（后者 VK 弹不出）。
- classicui 悬浮候选窗与面板候选栏共存（双显示面）。

## 已知限制（MVP）

- 候选栏候选词宽度不均分；翻页按钮无长按连翻
- 长按/滑动输入未实现
- 旋转屏适配未做（尺寸固定 320px）
- 布局只有 en US + 拼音

主题：面板跟随系统 Breeze 配色（含深色模式与强调色，通过 QT_QPA_PLATFORMTHEME=kde +
QPalette 暴露给 QML）。候选翻页直接驱动 fcitx5 自身分页（面板 ◀▶ 与 classicui 悬浮窗
共享同一列表状态），页大小自动跟随引擎 PageSize 配置。

## 路线参考

按键注入/候选推送的协议设计与 [Kylin Virtual Keyboard](https://gitee.com/openkylin/kylin-virtual-keyboard)
（注册 impanel D-Bus 服务接收 fcitx5 推送）同构，本项目用 Unix socket 替代 D-Bus 简化 IPC。
