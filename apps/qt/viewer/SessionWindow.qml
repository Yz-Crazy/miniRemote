import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiniRemote.Session
import "Theme.js" as Theme

ApplicationWindow {
    id: remoteWindow
    objectName: "sessionWindow"
    required property Session presentation
    required property string deviceId
    property bool waitingForSwap: false
    readonly property var info: presentation.sessionInfo
    readonly property bool compact: width < (info.relativeMouse === true ? 920 : 730)
    signal attemptFinished(real milliseconds)
    transientParent: null
    title: qsTr("miniRemote · 远程会话 · %1").arg(deviceId)
           + (preview.clickToFirstSwapMs >= 0 ? qsTr(" · 点击至首帧 %1 ms").arg(preview.clickToFirstSwapMs) : "")
    minimumWidth: 480
    minimumHeight: 300
    color: "#090c10"
    // Only a connection transition should restore a window minimized by the user.
    readonly property bool connected: presentation.state === Session.Connected
    property bool restoreMaximized: false
    visibility: connected ? Window.Windowed : Window.Hidden
    onClosing: presentation.disconnectPeer()
    Component.onCompleted: {
        width = Math.min(1280, Screen.desktopAvailableWidth * 0.85)
        height = Math.min(width * 9 / 16 + toolbar.height, Screen.desktopAvailableHeight * 0.85)
    }

    function beginAttempt() {
        preview.beginAttempt()
        waitingForSwap = true
    }

    function finishAttempt(milliseconds: real) {
        if (!waitingForSwap)
            return
        waitingForSwap = false
        attemptFinished(milliseconds)
    }

    Connections {
        target: remoteWindow.presentation
        function onStatsChanged() {
            sessionInfo.presentationFps = preview.samplePresentationFps()
            sessionInfo.swapDelayMs = preview.sampleSwapDelayMs()
            remoteWindow.presentation.tracePresentation(sessionInfo.presentationFps, sessionInfo.swapDelayMs,
                                                        preview.gpuTexture, preview.nativeVideo)
        }
        function onChanged() {
            if (remoteWindow.presentation.state === Session.Idle) {
                qualityMenu.close()
                sessionInfo.close()
                sessionInfo.presentationFps = -1
                sessionInfo.swapDelayMs = -1
                remoteWindow.finishAttempt(-1)
                preview.resetAttempt()
            }
        }
    }

    function bringToFront() {
        if (visibility === Window.Minimized)
            showNormal()
        raise()
        requestActivate()
    }

    component QualityChoice: Button {
        required property bool selected
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.minimumWidth: 0
        padding: 4
        Accessible.name: text
        Accessible.checked: selected
        background: Rectangle {
            radius: 6
            color: parent.selected ? Theme.accent : parent.hovered && parent.enabled ? "#3d4955" : Theme.outline
            border.color: parent.visualFocus ? Theme.text : "transparent"
        }
        contentItem: Text {
            text: parent.text
            color: !parent.enabled ? "#83909b" : parent.selected ? Theme.ink : Theme.text
            font.weight: parent.selected ? Font.DemiBold : Font.Normal
            font.pixelSize: 13
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    header: Rectangle {
        id: toolbar
        implicitHeight: controls.implicitHeight + 20
        color: Theme.surface
        RowLayout {
            id: controls
            anchors.fill: parent
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            spacing: remoteWindow.compact ? 4 : 10
            Label {
                objectName: "controlStatus"
                visible: (!forwardMouse.visible && (!preview.nativeVideo || !remoteWindow.compact))
                         || remoteWindow.width >= (gameMouseButton.visible ? 1040 : 850)
                text: remoteWindow.presentation.controlAllowed ? qsTr("控制通道已授权") : qsTr("只读预览")
                color: Theme.accent
                font.weight: Font.DemiBold
            }
            CheckBox {
                id: forwardMouse
                objectName: "forwardMouse"
                focusPolicy: Qt.TabFocus
                text: remoteWindow.compact ? qsTr("鼠标") : qsTr("转发鼠标")
                visible: remoteWindow.presentation.controlAllowed
                enabled: visible && !remoteWindow.presentation.recoveringVideo && remoteWindow.active && remoteWindow.visibility !== Window.Minimized
                         && remoteWindow.presentation.state === Session.Connected && remoteWindow.presentation.hasPreviewFrame
                         && (!preview.nativeVideo || remoteWindow.info.rtc !== true || preview.dxgiActive)
                onEnabledChanged: if (!enabled) checked = false
            }
            CheckBox {
                id: forwardKeyboard
                objectName: "forwardKeyboard"
                focusPolicy: Qt.TabFocus
                text: remoteWindow.compact ? qsTr("键盘") : checked ? qsTr("键盘 · Esc 停止") : qsTr("转发键盘")
                visible: remoteWindow.presentation.keyboardAllowed
                enabled: visible && forwardMouse.enabled
                onEnabledChanged: if (!enabled) checked = false
                onToggled: if (checked) preview.forceActiveFocus()
            }
            Button {
                id: gameMouseButton
                objectName: "gameMouseButton"
                focusPolicy: Qt.NoFocus
                visible: preview.nativeVideo && remoteWindow.info.relativeMouse === true && forwardMouse.checked
                enabled: visible && forwardMouse.enabled && !preview.gameMouse && !sessionInfo.visible && !qualityMenu.visible
                text: preview.gameMouse ? qsTr("Esc 退出") : qsTr("游戏鼠标")
                onClicked: {
                    if (!preview.captureGameMouse())
                        captureError.open()
                }
                ToolTip {
                    id: captureError
                    text: qsTr("无法捕获鼠标，请保持会话窗口在前台后重试")
                    timeout: 3000
                }
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                color: Theme.text
                elide: Text.ElideRight
                text: remoteWindow.info.videoReady && remoteWindow.info.qualityRejected
                      ? qsTr("切换失败，已保留原设置")
                      : !remoteWindow.presentation.performance.active && remoteWindow.presentation.performance.status
                      && remoteWindow.info.videoReady
                      ? remoteWindow.presentation.performance.status : remoteWindow.presentation.status
            }
            Label {
                visible: remoteWindow.presentation.hasPreviewFrame
                         && remoteWindow.width >= (gameMouseButton.visible ? 1160 : forwardMouse.visible ? 960 : 730)
                text: qsTr("%1 × %2").arg(preview.frameSize.width).arg(preview.frameSize.height)
                color: Theme.muted
            }
            Button {
                id: qualityButton
                objectName: "qualityButton"
                visible: remoteWindow.info.qualitySupported === true
                enabled: visible && remoteWindow.info.videoReady && remoteWindow.presentation.hasPreviewFrame
                         && !remoteWindow.info.qualityPending
                text: remoteWindow.info.qualityPending ? qsTr("切换中…")
                      : remoteWindow.info.qualityRejected ? qsTr("切换失败")
                      : remoteWindow.compact ? qsTr("画质")
                      : remoteWindow.info.qualityLabel || qsTr("画质")
                Accessible.name: qsTr("画质与帧率")
                onClicked: qualityMenu.visible ? qualityMenu.close() : qualityMenu.open()
                onEnabledChanged: if (!enabled) qualityMenu.close()
                Popup {
                    id: qualityMenu
                    objectName: "qualityMenu"
                    property int preset: -1
                    property int fps: 0
                    readonly property var presets: remoteWindow.info.qualityPresets || []
                    readonly property var choice: presets.find(item => item.id === preset)
                    readonly property bool valid: !!choice && choice.rates.includes(fps)
                    readonly property bool changedTarget: preset !== remoteWindow.info.qualityPreset
                                                          || fps !== remoteWindow.info.qualityFps
                    width: Math.min(392, remoteWindow.width - 20)
                    // Reserve both rows before the repeaters finish their first layout.
                    height: Math.max(210, implicitHeight)
                    x: Math.max(-qualityButton.x - controls.x + 10, qualityButton.width - width)
                    y: qualityButton.height + 6
                    padding: 14
                    // Keep the preview focused while changing quality so active
                    // keyboard and mouse forwarding are not revoked by the popup.
                    focus: false
                    closePolicy: Popup.CloseOnPressOutsideParent | Popup.CloseOnEscape
                    onAboutToShow: {
                        sessionInfo.close()
                        preset = remoteWindow.info.qualityPreset
                        fps = remoteWindow.info.qualityFps
                    }
                    background: Rectangle {
                        radius: 12
                        color: Theme.surface
                        border.color: Theme.outline
                    }
                    contentItem: ColumnLayout {
                        spacing: 8
                        RowLayout {
                            Label { text: qsTr("画质"); color: Theme.text; font.bold: true }
                            Item { Layout.fillWidth: true }
                            Label {
                                color: Theme.muted
                                text: qualityMenu.choice?.nominalMbps
                                      ? qsTr("标称 %1 Mbps").arg(qualityMenu.choice.nominalMbps) : ""
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Repeater {
                                objectName: "qualityPresets"
                                model: qualityMenu.presets
                                QualityChoice {
                                    required property var modelData
                                    objectName: "qualityPreset" + modelData.id
                                    Layout.preferredHeight: 48
                                    text: modelData.name + "\n" + modelData.size
                                    enabled: modelData.rates.length > 0
                                    selected: qualityMenu.preset === modelData.id
                                    onClicked: qualityMenu.preset = modelData.id
                                }
                            }
                        }
                        Label { text: qsTr("帧率上限 (FPS)"); color: Theme.text; font.bold: true }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Repeater {
                                objectName: "qualityRates"
                                model: remoteWindow.info.frameRates || []
                                QualityChoice {
                                    required property int modelData
                                    objectName: "qualityFps" + modelData
                                    Layout.preferredHeight: 32
                                    text: modelData
                                    selected: qualityMenu.fps === modelData
                                    enabled: !!qualityMenu.choice && qualityMenu.choice.rates.includes(modelData)
                                    onClicked: qualityMenu.fps = modelData
                                }
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Label {
                                Layout.fillWidth: true
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                                color: qualityMenu.valid ? Theme.muted : "#ffca80"
                                text: !qualityMenu.valid ? qsTr("当前画质不支持 %1 FPS，请另选帧率").arg(qualityMenu.fps)
                                      : remoteWindow.info.qualityRejected && !qualityMenu.changedTarget
                                      ? qsTr("被控端未能切换，已保留原设置")
                                      : qsTr("当前 %1").arg(remoteWindow.info.qualityLabel || "—")
                            }
                            Button {
                                objectName: "qualityApply"
                                text: qsTr("应用")
                                highlighted: true
                                enabled: qualityMenu.valid && qualityMenu.changedTarget && qualityButton.enabled
                                onClicked: {
                                    if (remoteWindow.presentation.requestVideoTarget(qualityMenu.preset, qualityMenu.fps))
                                        qualityMenu.close()
                                }
                            }
                        }
                    }
                }
            }
            Button {
                objectName: "sessionInfoButton"
                focusPolicy: Qt.TabFocus
                text: remoteWindow.presentation.performance.active
                      ? remoteWindow.presentation.performance.time
                      : preview.nativeVideo && remoteWindow.compact ? qsTr("信息") : qsTr("会话信息")
                highlighted: remoteWindow.presentation.performance.active
                Accessible.name: qsTr("会话信息与性能测试")
                onClicked: sessionInfo.visible ? sessionInfo.close() : sessionInfo.open()
            }
            Button {
                objectName: "fullScreenButton"
                visible: preview.nativeVideo
                focusPolicy: Qt.TabFocus
                text: remoteWindow.visibility === Window.FullScreen ? qsTr("退出全屏") : qsTr("全屏")
                onClicked: {
                    if (remoteWindow.visibility === Window.FullScreen) {
                        if (remoteWindow.restoreMaximized)
                            remoteWindow.showMaximized()
                        else
                            remoteWindow.showNormal()
                    } else {
                        remoteWindow.restoreMaximized = remoteWindow.visibility === Window.Maximized
                        remoteWindow.showFullScreen()
                    }
                }
            }
            Button {
                objectName: "endSessionButton"
                text: qsTr("本地结束")
                onClicked: remoteWindow.presentation.disconnectPeer()
            }
        }
    }

    SessionInfo {
        id: sessionInfo
        presentation: remoteWindow.presentation
        frameSize: preview.frameSize
        gpuTexture: preview.gpuTexture
        nativeVideo: preview.nativeVideo
        dxgiActive: preview.dxgiActive
        decoderName: preview.decoderName
        dxgiError: preview.dxgiError
        qualityName: remoteWindow.info.qualityLabel || "—"
        // A toolbar press must not auto-close the panel before the button toggles it.
        parent: toolbar
        x: parent.width - width - 10
        y: toolbar.height + 6
        closePolicy: forwardMouse.checked || forwardKeyboard.checked ? Popup.NoAutoClose
                                                                      : Popup.CloseOnPressOutsideParent | Popup.CloseOnEscape
    }

    PreviewItem {
        id: preview
        anchors.fill: parent
        visible: remoteWindow.presentation.hasPreviewFrame && !preview.dxgiError.length
        panelArea: sessionInfo.visible ? Qt.rect(sessionInfo.x, sessionInfo.y, sessionInfo.width, sessionInfo.height)
                                       : Qt.rect(0, 0, 0, 0)
        menuArea: qualityMenu.visible ? qualityButton.mapToItem(null, qualityMenu.x, qualityMenu.y,
                                                              qualityMenu.width, qualityMenu.height)
                                      : Qt.rect(0, 0, 0, 0)
        // Keep the toolbar choice checked while the quality popup is open, but
        // pause forwarding until the popup closes so its clicks and key events
        // never reach the remote desktop.
        mouseSession: forwardMouse.enabled && forwardMouse.checked && !qualityMenu.visible
                      ? remoteWindow.presentation : null
        keyboardSession: forwardKeyboard.enabled && forwardKeyboard.checked && !qualityMenu.visible
                        ? remoteWindow.presentation : null
        onActiveFocusChanged: {
            // Toolbar and quality controls may take focus while the session
            // window remains active. Release input after leaving the session
            // window, while preserving the choices during the quality popup.
            if (!activeFocus && !qualityMenu.visible) {
                forwardKeyboard.checked = false
                if (gameMouse)
                    forwardMouse.checked = false
            }
        }
        onStopForwarding: {
            forwardKeyboard.checked = false
            forwardMouse.checked = false
        }
        frameSource: remoteWindow.presentation
        onFirstSwapChanged: {
            if (clickToFirstSwapMs >= 0) {
                remoteWindow.presentation.traceFirstSwap(clickToFirstSwapMs, preview.gpuTexture, preview.nativeVideo)
                remoteWindow.finishAttempt(clickToFirstSwapMs)
            }
        }
    }
    Label {
        objectName: "previewStatus"
        anchors.centerIn: parent
        visible: !remoteWindow.presentation.hasPreviewFrame || preview.dxgiError.length > 0
        color: Theme.muted
        text: preview.dxgiError.length > 0 ? preview.dxgiError
              : remoteWindow.presentation.recoveringVideo ? qsTr("正在恢复视频，已暂停键鼠控制")
              : remoteWindow.presentation.previewAvailable ? qsTr("等待画面") : qsTr("被控端未提供画面")
    }
}
