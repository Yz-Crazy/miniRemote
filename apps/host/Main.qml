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
    height: minimumHeight
    minimumWidth: 490
    minimumHeight: session.controlSupported ? 620 : 570
    visible: true
    onClosing: session.stopListening()
    title: session.desktopInput && session.controlAllowed && session.previewRequested
           ? (session.keyboardAllowed ? qsTr("miniRemote · 键鼠已授权 · 按住 Esc 撤销")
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
    readonly property bool showRandomCode: session.verificationMode !== Session.CustomOnly
    readonly property bool canEditVerification: session.ready && session.state === Session.Idle

    Dialog {
        id: mouseConsent
        objectName: "mouseConsent"
        anchors.centerIn: parent
        width: Math.min(window.width - 48, 410)
        modal: true
        title: window.session.desktopInput ? qsTr("允许下次连接操作本机？") : qsTr("授权测试画面交互")
        standardButtons: Dialog.Cancel | Dialog.Ok
        onAboutToShow: allowKeyboard.checked = false
        onAccepted: window.session.grantControl(allowKeyboard.checked)
        ColumnLayout {
            anchors.left: parent.left
            anchors.right: parent.right
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: window.session.desktopInput
                      ? qsTr("下一台通过验证的其他设备可以操作主屏鼠标。仅向可信人员提供验证码。按住本机 Esc 或点击「撤销授权」可停止控制。同机连接保持只读。")
                      : qsTr("仅在测试图中显示鼠标位置和按键数量，不操作本机桌面。")
            }
            CheckBox {
                id: allowKeyboard
                objectName: "allowKeyboard"
                text: window.session.desktopInput ? qsTr("同时允许键盘输入到前台应用") : qsTr("同时测试键盘")
            }
        }
    }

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
                text: window.session.desktopInput
                      ? qsTr("耗时单位为微秒，仅记录本机释放操作，不代表目标应用已响应。")
                      : qsTr("仅记录测试画面的释放通知，不操作系统键鼠。")
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 230
                TextArea {
                    id: releaseReport
                    objectName: "inputReleaseReport"
                    text: window.session.inputReleaseReport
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
            text: window.session.localId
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
        title: window.session.customPasswordSet ? qsTr("修改自定义验证码") : qsTr("设置自定义验证码")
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
                        if (window.session.setCustomPassword(customCode.text)) {
                            window.session.setVerificationMode(customCodeDialog.modeAfterSave)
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
                    text: window.session.siteMode ? qsTr("被控端 · 站点目录") : qsTr("被控端")
                    color: Theme.text
                    font.pixelSize: 30
                    font.weight: Font.DemiBold
                }
                Button {
                    objectName: "inputReleaseButton"
                    visible: window.session.inputReleaseReport.length > 0
                    text: qsTr("释放记录")
                    onClicked: releaseDialog.open()
                }
                Button {
                    objectName: "fingerprintButton"
                    text: qsTr("本机指纹")
                    enabled: window.session.ready
                    onClicked: fingerprintDialog.open()
                }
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
                    CheckBox {
                        objectName: "shareSystemAudio"
                        text: qsTr("共享系统声音")
                        visible: window.session.audioSupported
                        enabled: window.session.ready && !window.session.listening
                        checked: window.session.shareSystemAudio
                        onToggled: window.session.shareSystemAudio = checked
                    }
                    Item { Layout.fillWidth: true }
                    Switch {
                        id: assistanceSwitch
                        objectName: "assistanceSwitch"
                        text: qsTr("允许他人远程协助")
                        enabled: window.session.ready
                        checked: window.session.listening
                        onToggled: {
                            if (checked) {
                                if (!window.session.startListening(bindAddress.currentText, listenPort.text))
                                    checked = Qt.binding(() => window.session.listening)
                            } else {
                                window.session.stopListening()
                                revealCode.checked = false
                            }
                        }
                    }
                }

                GridLayout {
                    Layout.fillWidth: true
                    columns: 2
                    Label {
                        visible: window.session.controlSupported
                        text: window.session.desktopInput ? qsTr("桌面控制") : qsTr("控制通道")
                        color: Theme.text
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: window.session.controlSupported
                        Button {
                            objectName: "controlPermissionButton"
                            text: window.session.controlAllowed ? qsTr("撤销授权") : qsTr("授权下次连接")
                            enabled: window.session.controlAllowed ||
                                     (window.canEditVerification && !window.session.listening)
                            onClicked: {
                                if (window.session.controlAllowed)
                                    window.session.controlAllowed = false
                                else
                                    mouseConsent.open()
                            }
                        }
                        Label {
                            objectName: "hostControlStatus"
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            color: window.session.controlAllowed ? Theme.accent : Theme.muted
                            text: window.session.controlAllowed && window.session.desktopInput
                                  ? (window.session.keyboardAllowed ? qsTr("键鼠已授权") : qsTr("仅鼠标已授权"))
                                    + (window.session.previewRequested ? qsTr("，按住 Esc 撤销") : qsTr("，仅限一次"))
                                  : window.session.controlAllowed ? qsTr("仅测试图，不操作桌面")
                                  : window.session.listening ? qsTr("只读，关闭协助后可授权")
                                  : qsTr("只读预览")
                        }
                    }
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
                        text: qsTr("监听地址")
                        color: Theme.text
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: !window.session.listening
                        enabled: window.session.ready
                        ComboBox {
                            id: bindAddress
                            Layout.fillWidth: true
                            Accessible.name: qsTr("监听 IPv4 地址")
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
                            text: qsTr("端口")
                            color: Theme.text
                        }
                        TextField {
                            id: listenPort
                            objectName: "listenPortField"
                            Layout.preferredWidth: 84
                            Accessible.name: qsTr("监听 TCP 端口")
                            text: window.session.listenPort
                            placeholderText: "1–65535"
                            inputMethodHints: Qt.ImhDigitsOnly
                            selectByMouse: true
                            font.family: window.monospaceFamily
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: window.session.listening
                        text: window.session.endpoint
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
                        currentIndex: indexOfValue(window.session.verificationMode)
                        onActivated: {
                            const mode = currentValue
                            if (mode !== Session.RandomOnly && !window.session.customPasswordSet) {
                                currentIndex = Qt.binding(() => indexOfValue(window.session.verificationMode))
                                customCodeDialog.modeAfterSave = mode
                                customCodeDialog.open()
                            } else if (!window.session.setVerificationMode(mode)) {
                                currentIndex = Qt.binding(() => indexOfValue(window.session.verificationMode))
                            }
                            revealCode.checked = false
                        }
                    }
                    Label {
                        text: qsTr("自定义验证码")
                        color: Theme.text
                    }
                    Button {
                        text: window.session.customPasswordSet ? qsTr("修改验证码") : qsTr("设置验证码")
                        enabled: window.canEditVerification
                        onClicked: {
                            customCodeDialog.modeAfterSave = window.session.verificationMode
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
                            text: window.session.temporaryPassword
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
                            enabled: window.session.temporaryPassword.length > 0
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
                                window.session.refreshPassword()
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
                        currentIndex: indexOfValue(window.session.refreshPolicy)
                        onActivated: if (!window.session.setRefreshPolicy(currentValue))
                            currentIndex = Qt.binding(() => indexOfValue(window.session.refreshPolicy))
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
