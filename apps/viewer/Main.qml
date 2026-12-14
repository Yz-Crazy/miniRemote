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

    Connections {
        target: window.session
        function onChanged() {
            if (window.session.paired)
                invitationField.clear()
        }
    }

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
                    text: qsTr("被控端地址")
                    color: Theme.text
                }
                TextField {
                    id: addressField
                    Layout.fillWidth: true
                    text: "127.0.0.1:47821"
                    Accessible.name: qsTr("被控端地址")
                    enabled: window.session.ready && window.session.state === Session.Idle
                    selectByMouse: true
                    maximumLength: 21
                    font.family: window.monospaceFamily
                }
                Label {
                    visible: !window.session.paired
                    text: qsTr("首次配对邀请")
                    color: Theme.text
                }
                TextField {
                    id: invitationField
                    Layout.fillWidth: true
                    visible: !window.session.paired
                    enabled: window.session.ready && window.session.state === Session.Idle
                    Accessible.name: qsTr("首次配对邀请")
                    placeholderText: qsTr("粘贴被控端复制的邀请")
                    echoMode: TextInput.PasswordEchoOnEdit
                    selectByMouse: true
                    maximumLength: 4096
                }
                RowLayout {
                    Layout.fillWidth: true
                    Layout.topMargin: 6
                    Button {
                        text: window.session.state === Session.Idle ? qsTr("请求连接") : qsTr("断开")
                        enabled: window.session.ready
                        highlighted: true
                        onClicked: {
                            if (window.session.state === Session.Idle)
                                window.session.connectTo(addressField.text, invitationField.text)
                            else
                                window.session.disconnectPeer()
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
            visible: window.session.paired
            spacing: 8
            Label {
                text: qsTr("已配对被控端指纹")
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
                text: qsTr("撤销本地配对")
                onClicked: window.session.forgetPeer()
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
