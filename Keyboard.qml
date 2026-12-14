import QtQuick
import QtQuick.Layouts
import QtQuick.Controls

Window {
    id: root
    width: Screen.width
    height: 320
    visible: false
    flags: Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint | Qt.WindowDoesNotAcceptFocus
    color: vkBackend.kbBg

    property var candidates: vkBackend.candidates
    property string preedit: vkBackend.preedit
    property bool chinese: vkBackend.chineseMode
    property bool shifted: false
    property int page: 0  // 0=主键盘 1=数字符号
    // 分页状态由 addon 推送（跟随引擎 PageSize，面板 ◀▶ 驱动 fcitx5 同一分页状态）

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // === 候选词栏 ===
        Rectangle {
            Layout.fillWidth: true
            height: 44
            color: vkBackend.barColor
            border.color: vkBackend.keyBorderColor
            border.width: 1

            RowLayout {
                anchors.fill: parent
                anchors.margins: 4
                spacing: 2

                // 预编辑显示
                Label {
                    text: root.preedit
                    font.pixelSize: 16
                    color: vkBackend.accentColor
                    visible: root.preedit.length > 0
                    Layout.rightMargin: 8
                }

                // 翻页 ◀（fcitx5 分页有多页才出现）
                Rectangle {
                    visible: vkBackend.pageTotal > 1
                    enabled: vkBackend.pageCur > 0
                    Layout.preferredWidth: 40
                    Layout.fillHeight: true
                    radius: 6
                    color: pagePrevArea.pressed ? vkBackend.keyPressedColor : "transparent"
                    Label {
                        anchors.centerIn: parent
                        text: "◀"
                        font.pixelSize: 16
                        color: parent.enabled ? vkBackend.textColor : vkBackend.placeholderColor
                    }
                    MouseArea {
                        id: pagePrevArea
                        anchors.fill: parent
                        onClicked: vkBackend.sendKey("cand:prev")
                    }
                }

                // 候选词（当前页切片，由 addon 按引擎 PageSize 推送；
                // 选中发页内索引，addon 侧 candidate() 本身按页内索引寻址）
                Repeater {
                    model: root.candidates
                    delegate: Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        radius: 6
                        color: vkBackend.candOffset === 0 && index === 0 ? vkBackend.accentColor
                             : (candArea.pressed ? vkBackend.keyPressedColor : "transparent")

                        Label {
                            anchors.centerIn: parent
                            text: modelData
                            font.pixelSize: 16
                            color: vkBackend.candOffset === 0 && index === 0 ? vkBackend.accentTextColor : vkBackend.textColor
                        }
                        MouseArea {
                            id: candArea
                            anchors.fill: parent
                            onClicked: vkBackend.selectCandidate(index)
                        }
                    }
                }

                // 页码指示
                Label {
                    visible: vkBackend.pageTotal > 1
                    text: (vkBackend.pageCur + 1) + "/" + vkBackend.pageTotal
                    font.pixelSize: 12
                    color: vkBackend.placeholderColor
                    Layout.leftMargin: 2
                    Layout.rightMargin: 2
                }

                // 翻页 ▶
                Rectangle {
                    visible: vkBackend.pageTotal > 1
                    enabled: vkBackend.pageCur < vkBackend.pageTotal - 1
                    Layout.preferredWidth: 40
                    Layout.fillHeight: true
                    radius: 6
                    color: pageNextArea.pressed ? vkBackend.keyPressedColor : "transparent"
                    Label {
                        anchors.centerIn: parent
                        text: "▶"
                        font.pixelSize: 16
                        color: parent.enabled ? vkBackend.textColor : vkBackend.placeholderColor
                    }
                    MouseArea {
                        id: pageNextArea
                        anchors.fill: parent
                        onClicked: vkBackend.sendKey("cand:next")
                    }
                }

                // 无候选时占位
                Label {
                    visible: root.candidates.length === 0 && root.preedit.length === 0
                    text: root.chinese ? "拼音" : "English"
                    color: vkBackend.placeholderColor
                    font.pixelSize: 14
                }
            }
        }

        // === 键盘区 ===
        GridLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 3
            columns: 10
            rowSpacing: 3
            columnSpacing: 3

            // 第一行: q w e r t y u i o p
            Repeater {
                model: root.page === 0
                    ? (root.shifted ? "QWERTYUIOP".split("") : "qwertyuiop".split(""))
                    : "1234567890".split("")
                delegate: KeyButton { keyText: modelData }
            }

            // 第二行: a s d f g h j k l
            Repeater {
                model: root.page === 0
                    ? (root.shifted ? "ASDFGHJKL".split("") : "asdfghjkl".split(""))
                    : "@#$%&-+()".split("")
                delegate: KeyButton { keyText: modelData }
            }
            // 第二行补一个退格
            KeyButton { keyText: "⌫"; special: "backspace"; span: 1 }

            // 第三行: shift z x c v b n m , .
            // 符号页：shift 槽位换成 = 键（与 Android 正式键盘同思路）
            KeyButton {
                keyText: root.page === 0 ? "⇧" : "="
                special: root.page === 0 ? "shift" : ""
                highlighted: root.page === 0 && root.shifted
            }
            Repeater {
                model: root.page === 0
                    ? (root.shifted ? "ZXCVBNM".split("") : "zxcvbnm".split(""))
                    : "\"'!?_/\\".split("")
                delegate: KeyButton { keyText: modelData }
            }
            KeyButton { keyText: root.page === 0 ? "," : ";"; }
            KeyButton { keyText: root.page === 0 ? "." : ":"; }

            // 第四行: 中/英 | 符号 | 空格 | 回车 | 收起
            KeyButton {
                keyText: root.chinese ? "中" : "En"
                special: "toggle"
                span: 1
                highlighted: root.chinese
            }
            KeyButton {
                keyText: root.page === 0 ? "?123" : "ABC"
                special: "page"
                span: 1
            }
            KeyButton { keyText: " "; special: "space"; span: 5 }
            KeyButton { keyText: "⏎"; special: "enter"; span: 2 }
            KeyButton { keyText: "▼"; special: "hide"; span: 1 }
        }
    }

    // === 按键组件 ===
    component KeyButton: Rectangle {
        property string keyText: ""
        property string special: ""
        property int span: 1
        property bool highlighted: false

        Layout.columnSpan: span
        Layout.fillWidth: true
        Layout.fillHeight: true
        radius: 6
        color: highlighted ? vkBackend.accentColor
             : (keyArea.pressed ? vkBackend.keyPressedColor : vkBackend.keyColor)
        border.color: vkBackend.keyBorderColor
        border.width: 1

        Label {
            anchors.centerIn: parent
            text: parent.keyText
            font.pixelSize: parent.special ? 14 : 18
            font.bold: parent.special === "shift" || parent.special === "enter"
            color: parent.highlighted ? vkBackend.accentTextColor : vkBackend.textColor
        }

        MouseArea {
            id: keyArea
            anchors.fill: parent
            onClicked: {
                if (parent.special === "shift") {
                    root.shifted = !root.shifted;
                } else if (parent.special === "toggle") {
                    vkBackend.toggleChinese();
                } else if (parent.special === "page") {
                    root.page = root.page === 0 ? 1 : 0;
                } else if (parent.special === "hide") {
                    vkBackend.hideKeyboard();
                } else if (parent.special === "space") {
                    vkBackend.sendKey("space");
                } else if (parent.special === "enter") {
                    vkBackend.sendKey("enter");
                } else if (parent.special === "backspace") {
                    vkBackend.sendKey("backspace");
                } else {
                    vkBackend.sendKey(parent.keyText);
                    if (root.shifted && root.page === 0) root.shifted = false;
                }
            }
        }
    }
}
