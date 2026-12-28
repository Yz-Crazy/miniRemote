import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiniRemote.Session
import "Theme.js" as Theme

ApplicationWindow {
    id: window
    required property Session presentation
    required property string monospaceFamily
    required property string previewDescription
    width: 610
    height: minimumHeight
    minimumWidth: 490
    minimumHeight: presentation.controlSupported ? 620 : 570
    visible: true
    onClosing: presentation.stopListening()
    title: presentation.desktopInput && presentation.controlAllowed && presentation.previewRequested
           ? (presentation.keyboardAllowed ? qsTr("miniRemote · 键鼠已授权 · 按住 Esc 撤销")
                                      : qsTr("miniRemote · 鼠标已授权 · 按住 Esc 撤销"))
           : qsTr("miniRemote · 被控端")
    color: Theme.background
    palette.windowText: Theme.text
    palette.text: Theme.text
    palette.buttonText: Theme.text
    palette.base: Theme.background
    palette.button: Theme.outline
    palette.highlight: Theme.accent
    palette.highlightedText: Theme.ink
    palette.accent: Theme.accent
    readonly property bool showRandomCode: presentation.verificationMode !== Session.CustomOnly
    readonly property bool canEditVerification: presentation.ready && presentation.state === Session.Idle

    Dialog {
        id: releaseDialog
        anchors.centerIn: parent
        width: Math.min(window.width - 48, 490)
        modal: true
        title: qsTr("最近一次键鼠释放")
        standardButtons: Dialog.Close
        ColumnLayout {
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: 10
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: window.presentation.desktopInput
                      ? qsTr("耗时单位为微秒，仅记录本机释放操作，不代表目标应用已响应。")
                      : qsTr("仅记录测试画面的释放通知，不操作系统键鼠。")
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 230
                TextArea {
                    id: releaseReport
                    objectName: "inputReleaseReport"
                    text: window.presentation.inputReleaseReport
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.WrapAnywhere
                    font.family: window.monospaceFamily
                }
            }
            Button {
                text: qsTr("复制 JSON")
                onClicked: {
                    releaseReport.selectAll()
                    releaseReport.copy()
                    releaseReport.deselect()
                }
            }
        }
    }

    Dialog {
        id: fingerprintDialog
        objectName: "fingerprintDialog"
        anchors.centerIn: parent
        width: Math.min(window.width - 48, 440)
        title: qsTr("本机设备指纹")
        modal: true
        standardButtons: Dialog.Close
        TextArea {
            objectName: "hostFingerprint"
            text: window.presentation.localId
            readOnly: true
            selectByMouse: true
            wrapMode: TextEdit.WrapAnywhere
            font.family: window.monospaceFamily
        }
    }

    Dialog {
        id: customCodeDialog
        anchors.centerIn: parent
        width: Math.min(window.width - 48, 380)
        modal: true
        title: window.presentation.customPasswordSet ? qsTr("修改自定义验证码") : qsTr("设置自定义验证码")
        property int modeAfterSave: Session.RandomOnly
        onOpened: customCode.forceActiveFocus()
        onClosed: customCode.clear()

        ColumnLayout {
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: 12
            Label {
                Layout.fillWidth: true
                text: qsTr("输入 8–16 位字母和数字，至少各包含一个。")
                wrapMode: Text.Wrap
            }
            TextField {
                id: customCode
                Layout.fillWidth: true
                Accessible.name: qsTr("新的自定义验证码")
                echoMode: TextInput.Password
                maximumLength: 16
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                validator: RegularExpressionValidator { regularExpression: /[A-Za-z0-9]{0,16}/ }
                onAccepted: if (saveCustomCode.enabled) saveCustomCode.clicked()
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                Button {
                    text: qsTr("取消")
                    onClicked: customCodeDialog.close()
                }
                Button {
                    id: saveCustomCode
                    text: qsTr("保存")
                    highlighted: true
                    enabled: window.canEditVerification && /^[A-Za-z0-9]{8,16}$/.test(customCode.text)
                             && /[A-Za-z]/.test(customCode.text) && /[0-9]/.test(customCode.text)
                    onClicked: {
                        if (window.presentation.setCustomPassword(customCode.text)) {
                            window.presentation.setVerificationMode(customCodeDialog.modeAfterSave)
                            customCodeDialog.close()
                        }
                    }
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 28
        spacing: 20

        ColumnLayout {
            spacing: 5
            Layout.fillWidth: true
            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: window.presentation.siteMode ? qsTr("被控端 · 站点目录") : qsTr("被控端")
                    color: Theme.text
                    font.pixelSize: 30
                    font.weight: Font.DemiBold
                }
                Button {
                    objectName: "inputReleaseButton"
                    visible: window.presentation.inputReleaseReport.length > 0
                    text: qsTr("释放记录")
                    onClicked: releaseDialog.open()
                }
                Button {
                    objectName: "fingerprintButton"
                    text: qsTr("本机指纹")
                    enabled: window.presentation.ready
                    onClicked: fingerprintDialog.open()
                }
            }
            Label {
                text: window.previewDescription.length === 0 ? qsTr("局域网连接开发版")
                      : window.presentation.previewRequested ? qsTr("正在共享：%1").arg(window.previewDescription)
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
                    CheckBox {
                        objectName: "shareSystemAudio"
                        text: qsTr("共享系统声音")
                        visible: window.presentation.audioSupported
                        enabled: window.presentation.ready && !window.presentation.listening
                        checked: window.presentation.shareSystemAudio
                        onToggled: window.presentation.shareSystemAudio = checked
                    }
                    Item { Layout.fillWidth: true }
                    Switch {
                        id: assistanceSwitch
                        objectName: "assistanceSwitch"
                        text: qsTr("允许他人远程协助")
                        enabled: window.presentation.ready
                        checked: window.presentation.listening
                        onToggled: {
                            if (checked) {
                                const grant = window.presentation.controlSupported && allowMouse.checked
                                if (grant)
                                    window.presentation.grantControl(allowKeyboard.checked)
                                if ((grant && !window.presentation.controlAllowed)
                                        || !window.presentation.startListening(bindAddress.currentText, listenPort.text)) {
                                    window.presentation.controlAllowed = false
                                    checked = Qt.binding(() => window.presentation.listening)
                                }
                            } else {
                                window.presentation.stopListening()
                                revealCode.checked = false
                            }
                        }
                    }
                }

                GridLayout {
                    Layout.fillWidth: true
                    columns: 2
                    Label {
                        visible: window.presentation.controlSupported
                        text: window.presentation.desktopInput ? qsTr("桌面控制") : qsTr("控制通道")
                        color: Theme.text
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: window.presentation.controlSupported
                        CheckBox {
                            id: allowMouse
                            objectName: "allowMouse"
                            visible: !window.presentation.listening
                            text: qsTr("允许鼠标")
                            checked: true
                        }
                        CheckBox {
                            id: allowKeyboard
                            objectName: "allowKeyboard"
                            visible: !window.presentation.listening
                            text: qsTr("允许键盘")
                            enabled: allowMouse.checked
                            checked: true
                        }
                        Button {
                            objectName: "controlPermissionButton"
                            text: qsTr("撤销授权")
                            visible: window.presentation.listening
                            enabled: window.presentation.controlAllowed
                            onClicked: window.presentation.controlAllowed = false
                        }
                        Label {
                            objectName: "hostControlStatus"
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            color: window.presentation.controlAllowed ? Theme.accent : Theme.muted
                            text: window.presentation.controlAllowed && window.presentation.desktopInput
                                  ? (window.presentation.keyboardAllowed ? qsTr("键鼠已授权") : qsTr("仅鼠标已授权"))
                                    + (window.presentation.previewRequested ? qsTr("，按住 Esc 撤销") : qsTr("，重连仍有效"))
                                  : window.presentation.controlAllowed ? qsTr("仅测试图，不操作桌面")
                                  : window.presentation.listening ? qsTr("当前只读")
                                  : !allowMouse.checked ? qsTr("只读预览")
                                  : window.presentation.desktopInput ? qsTr("协助开启期间有效") : qsTr("仅测试图")
                        }
                    }
                    Label {
                        text: qsTr("设备 ID")
                        color: Theme.text
                    }
                    TextField {
                        Layout.fillWidth: true
                        Accessible.name: qsTr("设备 ID")
                        text: window.presentation.deviceId
                        readOnly: true
                        selectByMouse: true
                        font.family: window.monospaceFamily
                    }
                    Label {
                        text: qsTr("监听地址")
                        color: Theme.text
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: !window.presentation.listening
                        enabled: window.presentation.ready
                        ComboBox {
                            id: bindAddress
                            Layout.fillWidth: true
                            Accessible.name: qsTr("监听 IPv4 地址")
                            model: window.presentation.listenAddresses()
                            Connections {
                                target: bindAddress.popup
                                function onAboutToShow() {
                                    const addresses = window.presentation.listenAddresses()
                                    if (addresses.join(",") !== bindAddress.model.join(",")) {
                                        const selected = bindAddress.currentText
                                        bindAddress.model = addresses
                                        bindAddress.currentIndex = Math.max(0, bindAddress.find(selected))
                                    }
                                }
                            }
                        }
                        Label {
                            text: qsTr("端口")
                            color: Theme.text
                        }
                        TextField {
                            id: listenPort
                            objectName: "listenPortField"
                            Layout.preferredWidth: 84
                            Accessible.name: qsTr("监听 TCP 端口")
                            text: window.presentation.listenPort
                            placeholderText: "1–65535"
                            inputMethodHints: Qt.ImhDigitsOnly
                            selectByMouse: true
                            font.family: window.monospaceFamily
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: window.presentation.listening
                        text: window.presentation.endpoint
                        color: Theme.text
                        font.family: window.monospaceFamily
                    }
                    Label {
                        text: qsTr("验证方式")
                        color: Theme.text
                    }
                    ComboBox {
                        Layout.fillWidth: true
                        Accessible.name: qsTr("验证方式")
                        enabled: window.canEditVerification
                        textRole: "label"
                        valueRole: "mode"
                        model: [
                            { label: qsTr("仅使用随机验证码"), mode: Session.RandomOnly },
                            { label: qsTr("仅使用自定义验证码"), mode: Session.CustomOnly },
                            { label: qsTr("同时使用两种（任一有效）"), mode: Session.EitherCode }
                        ]
                        currentIndex: indexOfValue(window.presentation.verificationMode)
                        onActivated: {
                            const mode = currentValue
                            if (mode !== Session.RandomOnly && !window.presentation.customPasswordSet) {
                                currentIndex = Qt.binding(() => indexOfValue(window.presentation.verificationMode))
                                customCodeDialog.modeAfterSave = mode
                                customCodeDialog.open()
                            } else if (!window.presentation.setVerificationMode(mode)) {
                                currentIndex = Qt.binding(() => indexOfValue(window.presentation.verificationMode))
                            }
                            revealCode.checked = false
                        }
                    }
                    Label {
                        text: qsTr("自定义验证码")
                        color: Theme.text
                    }
                    Button {
                        text: window.presentation.customPasswordSet ? qsTr("修改验证码") : qsTr("设置验证码")
                        enabled: window.canEditVerification
                        onClicked: {
                            customCodeDialog.modeAfterSave = window.presentation.verificationMode
                            customCodeDialog.open()
                        }
                    }
                    Label {
                        visible: window.showRandomCode
                        text: qsTr("临时验证码")
                        color: Theme.text
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: window.showRandomCode
                        TextField {
                            Layout.fillWidth: true
                            Accessible.name: qsTr("临时验证码")
                            text: window.presentation.temporaryPassword
                            placeholderText: qsTr("当前不可用")
                            echoMode: revealCode.checked ? TextInput.Normal : TextInput.Password
                            readOnly: true
                            selectByMouse: revealCode.checked
                            font.family: window.monospaceFamily
                        }
                        ToolButton {
                            id: revealCode
                            implicitWidth: 32
                            implicitHeight: 32
                            enabled: window.presentation.temporaryPassword.length > 0
                            checkable: true
                            Accessible.name: checked ? qsTr("隐藏临时验证码") : qsTr("显示临时验证码")
                            ToolTip.text: Accessible.name
                            ToolTip.visible: hovered
                            onCheckedChanged: eye.requestPaint()
                            contentItem: Canvas {
                                id: eye
                                onPaint: {
                                    const context = getContext("2d")
                                    context.reset()
                                    context.translate(width / 2, height / 2)
                                    context.lineWidth = 1.4
                                    context.lineCap = "round"
                                    context.strokeStyle = revealCode.enabled ? Theme.text : Theme.muted
                                    context.beginPath()
                                    context.moveTo(-8, 0)
                                    context.quadraticCurveTo(0, -10, 8, 0)
                                    context.quadraticCurveTo(0, 10, -8, 0)
                                    context.stroke()
                                    context.beginPath()
                                    context.arc(0, 0, 2.2, 0, Math.PI * 2)
                                    context.stroke()
                                    if (!revealCode.checked) {
                                        context.beginPath()
                                        context.moveTo(-7, 7)
                                        context.lineTo(7, -7)
                                        context.stroke()
                                    }
                                }
                            }
                        }
                        Button {
                            text: qsTr("立即刷新")
                            enabled: window.canEditVerification
                            onClicked: {
                                revealCode.checked = false
                                window.presentation.refreshPassword()
                            }
                        }
                    }
                    Label {
                        visible: window.showRandomCode
                        text: qsTr("自动刷新")
                        color: Theme.text
                    }
                    ComboBox {
                        Layout.fillWidth: true
                        visible: window.showRandomCode
                        Accessible.name: qsTr("自动刷新")
                        enabled: window.canEditVerification
                        textRole: "label"
                        valueRole: "policy"
                        model: [
                            { label: qsTr("每次远程结束"), policy: Session.EachSessionEnd },
                            { label: qsTr("每小时"), policy: Session.Hourly },
                            { label: qsTr("每 12 小时"), policy: Session.Every12Hours },
                            { label: qsTr("每 24 小时"), policy: Session.Every24Hours },
                            { label: qsTr("关闭"), policy: Session.RefreshOff }
                        ]
                        currentIndex: indexOfValue(window.presentation.refreshPolicy)
                        onActivated: if (!window.presentation.setRefreshPolicy(currentValue))
                            currentIndex = Qt.binding(() => indexOfValue(window.presentation.refreshPolicy))
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: window.presentation.performance.active
                          ? qsTr("正在共享性能统计 · 剩余 %1").arg(window.presentation.performance.time)
                          : window.presentation.status
                    color: window.presentation.state === Session.Connected ? Theme.accent : Theme.muted
                    wrapMode: Text.Wrap
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: window.presentation.peerId.length > 0
            spacing: 8
            Label {
                text: qsTr("已连接设备指纹")
                color: Theme.muted
            }
            Label {
                Layout.fillWidth: true
                text: window.presentation.peerId
                color: Theme.text
                font.family: window.monospaceFamily
                wrapMode: Text.WrapAnywhere
            }
            Button {
                text: qsTr("本地结束")
                visible: window.presentation.state === Session.Connected
                highlighted: true
                onClicked: window.presentation.disconnectPeer()
            }
        }

        Item { Layout.fillHeight: true }
    }
}
