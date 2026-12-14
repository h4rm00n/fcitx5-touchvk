#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QWindow>
#include <QScreen>
#include <QPalette>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QSocketNotifier>
#include <QTimer>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstring>
#include <LayerShellQt/window.h>
#include <LayerShellQt/shell.h>

class FcitxBridge : public QObject {
    Q_OBJECT
    Q_PROPERTY(QStringList candidates READ candidates NOTIFY candidatesChanged)
    Q_PROPERTY(QString preedit READ preedit NOTIFY preeditChanged)
    Q_PROPERTY(bool chineseMode READ chineseMode NOTIFY chineseModeChanged)
    // 分页状态由 addon 推送（跟随 fcitx5 引擎 PageSize），QML 只读
    Q_PROPERTY(int candOffset READ candOffset NOTIFY candidatesChanged)
    Q_PROPERTY(int pageCur READ pageCur NOTIFY candidatesChanged)
    Q_PROPERTY(int pageTotal READ pageTotal NOTIFY candidatesChanged)
    // Breeze 配色（跟随系统主题，含深色模式），QML 绑定用
    Q_PROPERTY(QColor kbBg READ kbBg NOTIFY themeChanged)
    Q_PROPERTY(QColor barColor READ barColor NOTIFY themeChanged)
    Q_PROPERTY(QColor keyColor READ keyColor NOTIFY themeChanged)
    Q_PROPERTY(QColor keyBorderColor READ keyBorderColor NOTIFY themeChanged)
    Q_PROPERTY(QColor keyPressedColor READ keyPressedColor NOTIFY themeChanged)
    Q_PROPERTY(QColor textColor READ textColor NOTIFY themeChanged)
    Q_PROPERTY(QColor placeholderColor READ placeholderColor NOTIFY themeChanged)
    Q_PROPERTY(QColor accentColor READ accentColor NOTIFY themeChanged)
    Q_PROPERTY(QColor accentTextColor READ accentTextColor NOTIFY themeChanged)
public:
    QStringList candidates() const { return candidates_; }
    QString preedit() const { return preedit_; }
    bool chineseMode() const { return chineseMode_; }
    int candOffset() const { return candOffset_; }
    int pageCur() const { return pageCur_; }
    int pageTotal() const { return pageTotal_; }

    QColor kbBg() const { return kbBg_; }
    QColor barColor() const { return barColor_; }
    QColor keyColor() const { return keyColor_; }
    QColor keyBorderColor() const { return keyBorderColor_; }
    QColor keyPressedColor() const { return keyPressedColor_; }
    QColor textColor() const { return textColor_; }
    QColor placeholderColor() const { return placeholderColor_; }
    QColor accentColor() const { return accentColor_; }
    QColor accentTextColor() const { return accentTextColor_; }

    FcitxBridge() {
        connectSocket();
        retryTimer_ = new QTimer(this);
        retryTimer_->setInterval(1000);
        connect(retryTimer_, &QTimer::timeout, this, [this]() {
            if (sockFd_ < 0) connectSocket();
        });
        retryTimer_->start();
        refreshPalette();
        // 系统切换配色方案（亮/暗）时跟随（Qt6 弃用 paletteChanged 信号，走事件）
        QGuiApplication::instance()->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject *obj, QEvent *e) override {
        if (obj == QGuiApplication::instance() && e->type() == QEvent::ApplicationPaletteChange)
            refreshPalette();
        return QObject::eventFilter(obj, e);
    }

    Q_INVOKABLE void sendKey(const QString &key) {
        sendToSocket(key);
    }

    Q_INVOKABLE void selectCandidate(int index) {
        sendToSocket("cand:" + QString::number(index));
    }

    Q_INVOKABLE void toggleChinese() {
        chineseMode_ = !chineseMode_;
        Q_EMIT chineseModeChanged();
        QDBusInterface iface("org.fcitx.Fcitx5", "/controller",
                             "org.fcitx.Fcitx.Controller1", QDBusConnection::sessionBus());
        iface.call("SetCurrentIM", chineseMode_ ? "pinyin" : "keyboard-us");
    }

    Q_INVOKABLE void hideKeyboard() {
        QCoreApplication::quit();
    }

Q_SIGNALS:
    void candidatesChanged();
    void preeditChanged();
    void chineseModeChanged();
    void themeChanged();

private:
    void refreshPalette() {
        const QPalette p = QGuiApplication::palette();
        kbBg_ = p.color(QPalette::Window);
        barColor_ = p.color(QPalette::Base);
        keyColor_ = p.color(QPalette::Button);
        keyBorderColor_ = p.color(QPalette::Mid);
        keyPressedColor_ = p.color(QPalette::Midlight);
        textColor_ = p.color(QPalette::ButtonText);
        placeholderColor_ = p.color(QPalette::PlaceholderText);
        accentColor_ = p.color(QPalette::Highlight);
        accentTextColor_ = p.color(QPalette::HighlightedText);
        Q_EMIT themeChanged();
    }

    QColor kbBg_;
    QColor barColor_;
    QColor keyColor_;
    QColor keyBorderColor_;
    QColor keyPressedColor_;
    QColor textColor_;
    QColor placeholderColor_;
    QColor accentColor_;
    QColor accentTextColor_;
    int candOffset_ = 0;
    int pageCur_ = -1;
    int pageTotal_ = -1;

private:
    void connectSocket() {
        if (sockFd_ >= 0) return;
        int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return;
        struct sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        strncpy(addr.sun_path, "/tmp/touchvk.sock", sizeof(addr.sun_path) - 1);
        if (::connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            ::close(fd);
            return;
        }
        sockFd_ = fd;
        notifier_ = new QSocketNotifier(sockFd_, QSocketNotifier::Read, this);
        connect(notifier_, &QSocketNotifier::activated, this,
                [this]() { readSocket(); });
        // 自报 pid：addon 以实际连接者管理生命周期（SIGTERM 收起/防双开）
        QByteArray hello = ("pid:" + QString::number(QCoreApplication::applicationPid())
                            + "\n").toUtf8();
        ::write(sockFd_, hello.constData(), hello.size());
    }

    void readSocket() {
        if (sockFd_ < 0) return;
        char buf[4096];
        int n = ::read(sockFd_, buf, sizeof(buf) - 1);
        if (n <= 0) {
            // addon 侧断开（被新面板挤掉/收起流程/fcitx5 退出）
            // → 直接退出进程；重连会跟新面板打架（双键盘根源之一）
            QCoreApplication::quit();
            return;
        }
        buf[n] = 0;
        buffer_ += QString::fromUtf8(buf);
        int idx;
        while ((idx = buffer_.indexOf('\n')) >= 0) {
            QString line = buffer_.left(idx);
            buffer_ = buffer_.mid(idx + 1);
            processLine(line);
        }
    }

    void processLine(const QString &line) {
        if (line == "end") {
            Q_EMIT candidatesChanged();
            Q_EMIT preeditChanged();
            return;
        }
        if (line.startsWith("im:")) {
            // 与 fcitx5 托盘状态统一：pinyin=中文，keyboard-*=英文
            bool zh = !line.mid(3).startsWith("keyboard-");
            if (zh != chineseMode_) {
                chineseMode_ = zh;
                Q_EMIT chineseModeChanged();
            }
        } else if (line.startsWith("preedit:")) {
            preedit_ = line.mid(8);
            candidates_.clear();  // 新一轮推送：清掉上一批候选
            candOffset_ = 0;
            pageCur_ = -1;
            pageTotal_ = -1;
        } else if (line.startsWith("candoffset:")) {
            candOffset_ = line.mid(11).toInt();
        } else if (line.startsWith("candpage:")) {
            const QStringList parts = line.mid(9).split(',');
            if (parts.size() == 2) {
                pageCur_ = parts[0].toInt();
                pageTotal_ = parts[1].toInt();
            }
        } else if (line.startsWith("candtext:")) {
            candidates_.append(line.mid(9));
        }
    }

    void sendToSocket(const QString &msg) {
        if (sockFd_ < 0) connectSocket();
        if (sockFd_ < 0) return;
        QByteArray data = (msg + "\n").toUtf8();
        ::write(sockFd_, data.constData(), data.size());
    }

    int sockFd_ = -1;
    QSocketNotifier *notifier_ = nullptr;
    QTimer *retryTimer_ = nullptr;
    QString buffer_;
    QStringList candidates_;
    QString preedit_;
    bool chineseMode_ = true;
};

int main(int argc, char *argv[]) {
    // 从 fcitx5（KWin 拉起）继承的环境没有 QT_QPA_PLATFORMTHEME，
    // 不补的话 QPalette 不跟随 Breeze/系统配色
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME"))
        qputenv("QT_QPA_PLATFORMTHEME", "kde");
    QGuiApplication app(argc, argv);
    app.setApplicationName("fcitx5-touchvk-panel");

    FcitxBridge bridge;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("vkBackend", &bridge);
    engine.load(QUrl(QStringLiteral("/usr/share/fcitx5/touchvk/Keyboard.qml")));

    if (engine.rootObjects().isEmpty()) return 1;
    auto *window = qobject_cast<QWindow *>(engine.rootObjects().first());
    if (!window) return 1;

    auto *ls = LayerShellQt::Window::get(window);
    ls->setAnchors(LayerShellQt::Window::Anchors(
        LayerShellQt::Window::AnchorBottom |
        LayerShellQt::Window::AnchorLeft |
        LayerShellQt::Window::AnchorRight));
    ls->setLayer(LayerShellQt::Window::LayerOverlay);
    ls->setExclusiveZone(320);
    ls->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityNone);
    ls->setScope("fcitx5-touchvk");
    ls->setActivateOnShow(false);

    auto *screen = QGuiApplication::primaryScreen();
    window->setWidth(screen->geometry().width());
    window->setHeight(320);
    window->show();

    return app.exec();
}

#include "panel-main.moc"