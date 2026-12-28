import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiniRemote.Session
import "Theme.js" as Theme

ApplicationWindow {
    id: window
    required property Session presentation
    required property string monospaceFamily
    width: 610
    height: 570
    minimumWidth: 490
    minimumHeight: 570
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
    onClosing: window.presentation.disconnectPeer()

    SessionWindow {
        id: sessionWindow
        presentation: window.presentation
        deviceId: deviceIdField.text
        palette: window.palette
        onAttemptFinished: milliseconds => historyDialog.record(milliseconds)
    }

    FirstSwapDialog {
        id: historyDialog
        anchors.centerIn: parent
        width: Math.min(window.width - 48, 420)
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 28
        spacing: 20

        RowLayout {
            Layout.fillWidth: true
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 5
                Label {
                    text: qsTr("主控端")
                    color: Theme.text
                    font.pixelSize: 30
                    font.weight: Font.DemiBold
                }
                Label {
                    text: (window.presentation.siteMode ? qsTr("站点目录") : qsTr("局域网"))
                          + (window.presentation.controlAllowed ? qsTr(" · 控制通道已授权") : qsTr(" · 只读预览"))
                    color: Theme.muted
                }
            }
            Button {
                objectName: "performanceHistoryButton"
                text: qsTr("测试报告")
                onClicked: window.presentation.openReports(false)
                ToolTip.visible: hovered && window.presentation.performance.status.length > 0
                ToolTip.text: window.presentation.performance.status
            }
            Button {
                objectName: "firstSwapHistoryButton"
                text: qsTr("首帧记录")
                enabled: historyDialog.samples.length > 0
                onClicked: historyDialog.open()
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
                    objectName: "deviceIdField"
                    Layout.fillWidth: true
                    placeholderText: qsTr("输入 9 位设备 ID")
                    Accessible.name: qsTr("被控端设备 ID")
                    enabled: window.presentation.ready && window.presentation.state === Session.Idle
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
                    objectName: "passwordField"
                    Layout.fillWidth: true
                    enabled: window.presentation.ready && window.presentation.state === Session.Idle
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
                        objectName: "connectButton"
                        text: window.presentation.state === Session.Idle ? qsTr("请求连接") : qsTr("断开")
                        enabled: window.presentation.ready && (window.presentation.state !== Session.Idle ||
                                                         (deviceIdField.acceptableInput && passwordField.acceptableInput))
                        highlighted: true
                        onClicked: {
                            if (window.presentation.state === Session.Idle) {
                                sessionWindow.beginAttempt()
                                window.presentation.connectTo(deviceIdField.text, passwordField.text)
                                passwordField.clear()
                            } else {
                                window.presentation.disconnectPeer()
                            }
                        }
                    }
                    Button {
                        text: qsTr("显示会话")
                        visible: window.presentation.state === Session.Connected
                        onClicked: sessionWindow.bringToFront()
                    }
                    Label {
                        objectName: "connectionStatus"
                        Layout.fillWidth: true
                        text: window.presentation.status
                        color: window.presentation.state === Session.Connected ? Theme.accent : Theme.muted
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: window.presentation.state === Session.Connected
            spacing: 8
            Label {
                text: qsTr("已连接被控端指纹")
                color: Theme.muted
            }
            Label {
                Layout.fillWidth: true
                text: window.presentation.peerId
                color: Theme.text
                font.family: window.monospaceFamily
                wrapMode: Text.WrapAnywhere
            }
        }
        Item { Layout.fillHeight: true }
        ColumnLayout {
            Layout.fillWidth: true
            visible: window.presentation.ready
            spacing: 6
            Label {
                text: qsTr("本机设备指纹")
                color: Theme.muted
            }
            TextEdit {
                objectName: "viewerFingerprint"
                Layout.fillWidth: true
                text: window.presentation.localId
                readOnly: true
                selectByMouse: true
                color: Theme.text
                font.family: window.monospaceFamily
                wrapMode: TextEdit.WrapAnywhere
            }
        }
    }
}
