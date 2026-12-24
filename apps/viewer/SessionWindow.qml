import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiniRemote.Session
import "Theme.js" as Theme

ApplicationWindow {
    id: remoteWindow
    objectName: "sessionWindow"
    required property Session session
    required property string deviceId
    property bool waitingForSwap: false
    signal attemptFinished(real milliseconds)
    transientParent: null
    title: qsTr("miniRemote · 远程会话 · %1").arg(deviceId)
           + (preview.clickToFirstSwapMs >= 0 ? qsTr(" · 点击至首帧 %1 ms").arg(preview.clickToFirstSwapMs) : "")
    minimumWidth: 480
    minimumHeight: 300
    color: "#090c10"
    visible: session.state === Session.Connected
    onClosing: session.disconnectPeer()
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
        target: remoteWindow.session
        function onChanged() {
            if (remoteWindow.session.state === Session.Idle) {
                sessionInfo.close()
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

    header: Rectangle {
        id: toolbar
        implicitHeight: controls.implicitHeight + 20
        color: Theme.surface
        RowLayout {
            id: controls
            anchors.fill: parent
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            spacing: 10
            Label {
                objectName: "controlStatus"
                visible: !forwardMouse.visible || remoteWindow.width >= 680
                text: remoteWindow.session.controlAllowed ? qsTr("控制通道已授权") : qsTr("只读预览")
                color: Theme.accent
                font.weight: Font.DemiBold
            }
            CheckBox {
                id: forwardMouse
                objectName: "forwardMouse"
                focusPolicy: Qt.TabFocus
                text: qsTr("转发鼠标")
                visible: remoteWindow.session.controlAllowed
                enabled: visible && remoteWindow.active && remoteWindow.visibility !== Window.Minimized
                         && remoteWindow.session.state === Session.Connected && remoteWindow.session.hasPreviewFrame
                onEnabledChanged: if (!enabled) checked = false
            }
            CheckBox {
                id: forwardKeyboard
                objectName: "forwardKeyboard"
                focusPolicy: Qt.TabFocus
                text: checked ? qsTr("键盘 · Esc 停止") : qsTr("转发键盘")
                visible: remoteWindow.session.keyboardAllowed
                enabled: visible && forwardMouse.enabled
                onEnabledChanged: if (!enabled) checked = false
                onToggled: if (checked) preview.forceActiveFocus()
            }
            Label {
                Layout.fillWidth: true
                color: Theme.text
                elide: Text.ElideRight
                text: remoteWindow.session.status
            }
            Label {
                visible: remoteWindow.session.hasPreviewFrame && remoteWindow.width >= (forwardMouse.visible ? 800 : 600)
                text: qsTr("%1 × %2").arg(preview.frameSize.width).arg(preview.frameSize.height)
                color: Theme.muted
            }
            Button {
                objectName: "sessionInfoButton"
                text: qsTr("会话信息")
                onClicked: sessionInfo.open()
            }
            Button {
                objectName: "endSessionButton"
                text: qsTr("本地结束")
                onClicked: remoteWindow.session.disconnectPeer()
            }
        }
    }

    SessionInfo {
        id: sessionInfo
        session: remoteWindow.session
        parent: Overlay.overlay
        x: parent.width - width - 10
        y: toolbar.height + 6
        onAboutToShow: {
            forwardKeyboard.checked = false
            forwardMouse.checked = false
        }
    }

    PreviewItem {
        id: preview
        anchors.fill: parent
        fillColor: remoteWindow.color
        visible: remoteWindow.session.hasPreviewFrame
        mouseSession: forwardMouse.enabled && forwardMouse.checked ? remoteWindow.session : null
        keyboardSession: forwardKeyboard.enabled && forwardKeyboard.checked && activeFocus ? remoteWindow.session : null
        onActiveFocusChanged: if (!activeFocus) forwardKeyboard.checked = false
        onStopForwarding: {
            forwardKeyboard.checked = false
            forwardMouse.checked = false
        }
        frame: remoteWindow.session.previewFrame
        onFirstSwapChanged: {
            if (clickToFirstSwapMs >= 0)
                remoteWindow.finishAttempt(clickToFirstSwapMs)
        }
    }
    Label {
        anchors.centerIn: parent
        visible: !remoteWindow.session.hasPreviewFrame
        color: Theme.muted
        text: remoteWindow.session.previewAvailable ? qsTr("等待画面") : qsTr("被控端未提供画面")
    }
}
