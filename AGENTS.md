# AGENTS.md — fcitx5-touchvk 开发上下文

给在本仓库工作的 AI/人看的工程上下文。架构总览见 README.md，本文件记**开发工作流**与**踩坑纪律**。

## 项目本质

fcitx5 触屏虚拟键盘（MVP，跑在 Xiaomi Pad 6S Pro / Arch Linux ARM / Plasma 6.8 Wayland）。
两个部署件：

| 文件 | 部署位置 | 角色 |
|------|---------|------|
| `touchvk.cpp/h` + `touchvk.conf` | `/usr/lib/fcitx5/libtouchvk.so` + `/usr/share/fcitx5/addon/touchvk.conf` | fcitx5 addon：管面板进程生命周期 + socket 服务端 + 按键注入 |
| `panel-main.cpp` + `Keyboard.qml` | `/usr/lib/fcitx5/touchvk-panel` + `/usr/share/fcitx5/touchvk/Keyboard.qml` | 独立 QML 进程：LayerShell 底部键盘 UI + socket 客户端 |

**IPC**：`/tmp/touchvk.sock`（Unix 流式）。面板→addon：行协议（首行 `pid:<自报pid>`，addon 以它
做生命周期管理；其后为 `n` / `backspace` / `cand:2`）。addon→面板：推送块（`im:` / `preedit:` /
`candtext:` / `end`）。

## 构建与调试工作流

```bash
# 全程普通用户可做，只有 install 一步要 sudo
cmake -B build -DCMAKE_INSTALL_PREFIX=/usr && cmake --build build -j$(nproc)
sudo cmake --install build

# 重载 addon（fcitx5 是 KWin 拉起的；但 busctl Restart 可能静默不生效，见硬约束 11）
busctl --user call org.fcitx.Fcitx5 /controller org.fcitx.Fcitx.Controller1 Restart
# 不生效时：杀掉让 KWin 重拉（惰性：杀掉后到下一次输入框聚焦才真正起新进程，
# 稍等或点一下输入框即可，不要 fcitx5 -d 手动起——会和 KWin 的实例抢 D-Bus 名）
killall fcitx5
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
10. **面板生命周期必须挂在 socket 上，不靠 pid 文件**（曾因 pid 文件竞态 + 断开只清状态不杀进程
   + 面板 EOF 后 1s 重连，窗口切换的焦点风暴下叠出双键盘，双面板互挤唯一连接位每秒互踢）。
   三条不变式：面板连上即自报 `pid:` 行，addon 只信实际连接者；面板 socket EOF 一律 `quit()`
   （重连 = 和新面板打架）；addon `showVirtualKeyboard` 先收编活面板（`kill(pid,0)` 探活）再
   fork，`!visible_` 时拒收新连接（迟到连接 close → 面板 EOF 自退）。
11. **`busctl Restart` 可能静默不生效**（exit 0 但进程没重 exec、内存里还是旧 addon——2026-12-14
   连续两次如此，杀掉 fcitx5 让 KWin 重拉才加载新 .so）。重启后必须核对 socket mtime 变新 +
   journal 出现 touchvk 初始化/spawning 日志，否则是在调旧代码。
12. **fcitx5 5.1.25 的 TimeEvent 不能做周期轮询**（实测 3 组对照：先注册的定时器触发一次后
   重排失效，之后注册的其它定时器饿死不触发，一次性退出定时器反而正常）。周期任务一律改成
   **按需轮询**——在需要新鲜值的决策点（FocusIn/热键）当场读一次数据源，不要常驻定时器。
   一次性延时（如 hideTimer_ 去抖）每次重新 `addTimeEvent` 是可靠的。

## 运行前提（设备侧一次性配置）

- `kwinrc`: `InputMethod[$e]=/usr/share/applications/org.fcitx.Fcitx5.desktop`（KWin 拉起，
  **不要** `QT_IM_MODULE=fcitx` 客户端模式，否则 VK 弹不出）。
- 旧 `fcitx5-virtualkeyboard-ui-git` 已移除（`libvirtualkeyboardui.so.disabled`）——它抢
  OnScreenKeyboard 槽位且无按键管线。
- fcitx5 profile：`keyboard-us` + `pinyin`（云拼音 + zhwiki 词库已开）。
- 热键格式是 fcitx5 语法 `Control+space`（`CTRL_SPACE` 是 fcitx4 的，写入后静默变空）。
- 不要手写 config 文件再改——曾因格式问题热键全空。config 留给 fcitx5 自己 Save。

- **弹出策略跟随 folio 形态**：addon 在 FocusIn 决策时按需读 `/run/sheng-tablet-mode`（`sheng-tablet-mode.service`
  的最终判定，"1"=tablet = 未吸附 OR 折叠霍尔=1）。laptop = **不自动弹**（Ctrl+Alt+V 手动召唤/收起），
  tablet = 自动弹。守护进程挂掉时降级读 `keyboard_attached` sysfs（读不到折叠位）。已给 daemon 加
  状态文件导出（`/usr/local/bin/sheng-tablet-mode.py`，备份 /tmp/sheng-tablet-mode.py.bak）。
  通用性结论（勿再追）：KWin 6.8.4 **没有任何平板模式对外接口**（对象树/属性/supportInformation
  全查过零命中，Plasma 5 的 /TabletModeManager 已移除），IM 协议层也不携带设备形态；真正通用的
  层是内核 libinput SW_TABLET_MODE，跨设备可移植方案是探测链 `/run 文件 → evdev 直读 → sysfs`，
  未实现（YAGNI）。

## 代码地图

- `touchvk.cpp`：构造函数里的 `watchEvent` 是行为核心（FocusIn 弹[laptop 模式抑制] / FocusOut
  去抖收 / 硬件键收 + Ctrl+Alt+V 召唤 / UpdateUI 推候选 + SwitchInputMethod 推状态）。
  `handleKeyFromPanel` 是按键入口，`pollMode` 是形态轮询。
- `panel-main.cpp`：`FcitxBridge` 是 QML ↔ socket 桥；连接成功即自报 `pid:`，EOF 一律退出
  （retry 定时器只服务初始连接，addon socket 可能比面板晚就绪）。
- `Keyboard.qml`：候选栏（44px）+ QWERTY 四行布局 + 符号页（10 列对齐主键盘）。改布局改这里。

## 已知限制 / 下一步

- 候选宽度不均分；翻页无长按连翻（点按式）
- 无长按/滑行输入；无旋转适配（固定 320px）
- classicui 悬浮窗与面板候选栏**双显示面是有意设计**，勿删（两者共享同一 candidate list
  分页状态：面板 ◀▶ 发 `cand:prev/next`，addon 调 `toPageable()->prev()/next()` 后必须手动
  `ic->updateUserInterface(InputPanel)` 触发重推；推送含 `candoffset:`/`candpage:cur,total` 行，
  页大小自动跟随引擎 PageSize。注意 `cand:prev/next` 解析必须挡在 `std::stoi` 之前）
- 面板主题跟随：fcitx5 环境无 QT_QPA_PLATFORMTHEME，面板 main 里自行 qputenv "kde"，
  QPalette 经 FcitxBridge 暴露给 QML（fcitx5 环境缺这个变量，别删）
- 免 sudo install：fcitx5 支持用户级 addon 目录（XDG 路径），未验证，待试
- **窗口切换键盘会闪**（已知，用户判定可接受）：FocusOut 去抖 200ms 只覆盖快速切换，
  切窗手势/动画超过 200ms 仍会收起→面板冷启动重弹。根治 = 常驻面板 + IPC hide/show
  消息（收起只藏窗口不杀进程），未做
- busctl Restart 静默失效的坑见硬约束 11；重启后 IM 会回到 keyboard-us
