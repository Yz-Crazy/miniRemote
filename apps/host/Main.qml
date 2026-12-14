import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiniRemote.Session
import "Theme.js" as Theme

ApplicationWindow {
    id: window
    required property Session session
    required property string monospaceFamily
    required property string previewDescription
    width: 610
    height: 500
    minimumWidth: 490
    minimumHeight: 465
    visible: true
    title: qsTr("miniRemote · 被控端")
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
                text: qsTr("被控端")
                color: Theme.text
                font.pixelSize: 30
                font.weight: Font.DemiBold
            }
            Label {
                text: window.previewDescription.length === 0 ? qsTr("局域网连接开发版")
                      : window.session.previewRequested ? qsTr("正在共享：%1").arg(window.previewDescription)
                      : qsTr("待共享：%1").arg(window.previewDescription)
                color: Theme.muted
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: hostPanel.implicitHeight + 36
            radius: 12
            color: Theme.surface
            border.color: Theme.outline

            ColumnLayout {
                id: hostPanel
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 18
                spacing: 12

                RowLayout {
                    Layout.fillWidth: true
                    Layout.minimumHeight: 34
                    ComboBox {
                        id: bindAddress
                        Layout.fillWidth: true
                        Accessible.name: qsTr("监听 IPv4 地址")
                        visible: !window.session.listening
                        enabled: window.session.ready
                        model: window.session.listenAddresses()
                        Connections {
                            target: bindAddress.popup
                            function onAboutToShow() {
                                const addresses = window.session.listenAddresses()
                                if (addresses.join(",") !== bindAddress.model.join(",")) {
                                    const selected = bindAddress.currentText
                                    bindAddress.model = addresses
                                    bindAddress.currentIndex = Math.max(0, bindAddress.find(selected))
                                }
                            }
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: window.session.listening
                        text: window.session.endpoint
                        color: Theme.text
                        font.pixelSize: 18
                        font.weight: Font.DemiBold
                        font.family: window.monospaceFamily
                    }
                    Button {
                        text: window.session.listening ? qsTr("关闭监听") : qsTr("开启监听")
                        enabled: window.session.ready
                        highlighted: !window.session.listening
                        onClicked: window.session.listening ? window.session.stopListening()
                                                           : window.session.startListening(bindAddress.currentText)
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: window.session.status
                    color: window.session.state === Session.Connected ? Theme.accent : Theme.muted
                    wrapMode: Text.Wrap
                }

                GridLayout {
                    Layout.fillWidth: true
                    visible: window.session.listening
                    columns: 2
                    Label {
                        text: qsTr("设备 ID")
                        color: Theme.text
                    }
                    TextField {
                        Layout.fillWidth: true
                        Accessible.name: qsTr("设备 ID")
                        text: window.session.deviceId
                        readOnly: true
                        selectByMouse: true
                        font.family: window.monospaceFamily
                    }
                    Label {
                        text: qsTr("临时密码")
                        color: Theme.text
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        TextField {
                            Layout.fillWidth: true
                            Accessible.name: qsTr("临时密码")
                            text: window.session.temporaryPassword
                            placeholderText: qsTr("当前不可用")
                            readOnly: true
                            selectByMouse: true
                            font.family: window.monospaceFamily
                        }
                        Button {
                            text: qsTr("刷新密码")
                            enabled: window.session.state === Session.Idle
                            onClicked: window.session.refreshPassword()
                        }
                    }
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: window.session.peerId.length > 0
            spacing: 8
            Label {
                text: qsTr("已连接设备指纹")
                color: Theme.muted
            }
            Label {
                Layout.fillWidth: true
                text: window.session.peerId
                color: Theme.text
                font.family: window.monospaceFamily
                wrapMode: Text.WrapAnywhere
            }
            Button {
                text: qsTr("本地结束")
                visible: window.session.state === Session.Connected
                highlighted: true
                onClicked: window.session.disconnectPeer()
            }
        }

        Item { Layout.fillHeight: true }
    }
}
