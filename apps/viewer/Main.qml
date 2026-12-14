import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiniRemote.Session
import "Theme.js" as Theme

ApplicationWindow {
    id: window
    required property Session session
    required property string monospaceFamily
    width: 820
    height: 760
    minimumWidth: 490
    minimumHeight: 630
    visible: true
    title: qsTr("miniRemote · 主控端")
    color: Theme.background
    palette.windowText: Theme.text
    palette.text: Theme.text
    palette.buttonText: Theme.text
    palette.base: Theme.background
    palette.button: Theme.outline
    palette.highlight: Theme.accent
    palette.highlightedText: Theme.ink
    palette.accent: Theme.accent

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 28
        spacing: 20

        ColumnLayout {
            spacing: 5
            Label {
                text: qsTr("主控端")
                color: Theme.text
                font.pixelSize: 30
                font.weight: Font.DemiBold
            }
            Label {
                text: qsTr("局域网 · 只读预览")
                color: Theme.muted
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: viewerPanel.implicitHeight + 36
            radius: 12
            color: Theme.surface
            border.color: Theme.outline

            ColumnLayout {
                id: viewerPanel
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 18
                spacing: 9

                Label {
                    text: qsTr("被控端设备 ID")
                    color: Theme.text
                }
                TextField {
                    id: deviceIdField
                    Layout.fillWidth: true
                    placeholderText: qsTr("输入 9 位设备 ID")
                    Accessible.name: qsTr("被控端设备 ID")
                    enabled: window.session.ready && window.session.state === Session.Idle
                    selectByMouse: true
                    maximumLength: 9
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: RegularExpressionValidator { regularExpression: /[1-9][0-9]{8}/ }
                    font.family: window.monospaceFamily
                }
                Label {
                    text: qsTr("验证码")
                    color: Theme.text
                }
                TextField {
                    id: passwordField
                    Layout.fillWidth: true
                    enabled: window.session.ready && window.session.state === Session.Idle
                    Accessible.name: qsTr("验证码")
                    placeholderText: qsTr("输入被控端提供的验证码")
                    echoMode: TextInput.Password
                    selectByMouse: true
                    maximumLength: 16
                    inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                    validator: RegularExpressionValidator {
                        regularExpression: /(?:[A-Za-z0-9_-]{16}|(?=[A-Za-z0-9]*[A-Za-z])(?=[A-Za-z0-9]*[0-9])[A-Za-z0-9]{8,16})/
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    Layout.topMargin: 6
                    Button {
                        text: window.session.state === Session.Idle ? qsTr("请求连接") : qsTr("断开")
                        enabled: window.session.ready && (window.session.state !== Session.Idle ||
                                                         (deviceIdField.acceptableInput && passwordField.acceptableInput))
                        highlighted: true
                        onClicked: {
                            if (window.session.state === Session.Idle) {
                                window.session.connectTo(deviceIdField.text, passwordField.text)
                                passwordField.clear()
                            } else {
                                window.session.disconnectPeer()
                            }
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        text: window.session.status
                        color: window.session.state === Session.Connected ? Theme.accent : Theme.muted
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: window.session.state === Session.Connected
            spacing: 8
            Label {
                text: qsTr("已连接被控端指纹")
                color: Theme.muted
            }
            Label {
                Layout.fillWidth: true
                text: window.session.peerId
                color: Theme.text
                font.family: window.monospaceFamily
                wrapMode: Text.WrapAnywhere
            }
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 120
            color: Theme.ink
            border.color: Theme.outline
            clip: true

            PreviewItem {
                anchors.fill: parent
                anchors.margins: 1
                visible: window.session.hasPreviewFrame
                frame: window.session.previewFrame
            }
            Label {
                anchors.centerIn: parent
                visible: !window.session.hasPreviewFrame
                color: Theme.muted
                text: window.session.previewAvailable ? qsTr("等待画面")
                      : window.session.state === Session.Connected ? qsTr("被控端未提供画面") : qsTr("未连接")
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            visible: window.session.ready
            spacing: 6
            Label {
                text: qsTr("本机设备指纹")
                color: Theme.muted
            }
            Label {
                Layout.fillWidth: true
                text: window.session.localId
                color: Theme.text
                font.family: window.monospaceFamily
                wrapMode: Text.WrapAnywhere
            }
        }
    }
}
