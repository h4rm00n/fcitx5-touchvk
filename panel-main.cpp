#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QWindow>
#include <QScreen>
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
public:
    QStringList candidates() const { return candidates_; }
    QString preedit() const { return preedit_; }
    bool chineseMode() const { return chineseMode_; }

    FcitxBridge() {
        connectSocket();
        retryTimer_ = new QTimer(this);
        retryTimer_->setInterval(1000);
        connect(retryTimer_, &QTimer::timeout, this, [this]() {
            if (sockFd_ < 0) connectSocket();
        });
        retryTimer_->start();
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