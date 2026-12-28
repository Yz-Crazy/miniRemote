import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiniRemote.Session
import "Theme.js" as Theme

Popup {
    id: panel
    objectName: "sessionInfoPanel"
    required property Session presentation
    required property size frameSize
    required property bool gpuTexture
    required property bool nativeVideo
    required property string dxgiError
    required property bool dxgiActive
    required property string decoderName
    required property string qualityName
    property real presentationFps: -1
    property real swapDelayMs: -1
    readonly property var info: presentation.sessionInfo
    readonly property var test: presentation.performance
    readonly property var stats: presentation.liveStats
    readonly property bool rtc: info.rtc === true
    readonly property string network: info.loopback ? qsTr("本机回环")
                                     : presentation.siteMode ? qsTr("站点直连") : qsTr("局域网直连")
    readonly property string channel: {
        if (!info.hostIp)
            return "—"
        if (!rtc)
            return "TCP + " + network
        if (stats.route === "relay")
            return qsTr("— + TURN 中继")
        if (stats.route === "direct_udp")
            return "UDP + " + network
        return info.videoReady ? "—" : qsTr("正在建链")
    }
    readonly property string capture: {
        switch (info.capture) {
        case "dxgi": return qsTr("DXGI 主屏幕")
        case "qscreen": return qsTr("Qt QScreen 主屏幕")
        case "test": return qsTr("动态测试图")
        default: return "—"
        }
    }
    function metric(value, digits, unit) {
        return typeof value === "number" && isFinite(value) ? value.toFixed(digits) + unit : "—"
    }
    function bandwidth(value) {
        return value < 1 ? metric(value * 1000, 1, " kbps") : metric(value, 2, " Mbps")
    }

    width: Math.min(398, parent.width - 20)
    height: Math.min(Overlay.overlay.height - y - 10, rows.implicitHeight + heading.implicitHeight + 48)
    padding: 16
    modal: false
    dim: false
    focus: false
    background: Rectangle {
        radius: 12
        color: Theme.surface
        border.color: Theme.outline
    }

    component Detail: RowLayout {
        required property string name
        required property string value
        Layout.fillWidth: true
        spacing: 10
        Label {
            text: parent.name
            color: Theme.muted
        }
        Label {
            Layout.fillWidth: true
            text: parent.value
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignRight
            wrapMode: Text.WrapAnywhere
            color: Theme.text
        }
    }
    component Section: Label {
        Layout.topMargin: 6
        font.weight: Font.DemiBold
        color: Theme.accent
    }

    contentItem: ColumnLayout {
        spacing: 8
        RowLayout {
            id: heading
            Label {
                text: qsTr("会话信息")
                font.pixelSize: 18
                font.weight: Font.DemiBold
                color: Theme.text
            }
            Item { Layout.fillWidth: true }
            Label { text: qsTr("每秒刷新"); color: Theme.muted }
            Button {
                objectName: "closeSessionInfo"
                focusPolicy: Qt.NoFocus
                text: qsTr("关闭")
                onClicked: panel.close()
            }
        }
        ScrollView {
            id: scroll
            focusPolicy: Qt.NoFocus
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            clip: true
            contentWidth: availableWidth
            ColumnLayout {
                id: rows
                width: scroll.availableWidth - 12
                spacing: 7
                Section { visible: panel.rtc; text: qsTr("双机性能测试") }
                RowLayout {
                    visible: panel.info.performanceSupported === true
                    Layout.fillWidth: true
                    ComboBox {
                        id: scenario
                        focusPolicy: Qt.NoFocus
                        Layout.fillWidth: true
                        enabled: !panel.test.active
                        model: [qsTr("游戏"), qsTr("桌面")]
                        Accessible.name: qsTr("测试场景")
                    }
                    ComboBox {
                        id: duration
                        focusPolicy: Qt.NoFocus
                        Layout.fillWidth: true
                        enabled: !panel.test.active
                        model: [qsTr("10 分钟"), qsTr("2 分钟"), qsTr("30 秒")]
                        Accessible.name: qsTr("测试时长")
                    }
                    Button {
                        objectName: "performanceButton"
                        focusPolicy: Qt.NoFocus
                        highlighted: true
                        enabled: panel.test.active || panel.info.videoReady === true
                        text: panel.test.active ? qsTr("结束 %1").arg(panel.test.time) : qsTr("开始双机测试")
                        onClicked: {
                            if (panel.test.active)
                                panel.presentation.stopPerformance()
                            else if (panel.presentation.startPerformance([600, 120, 30][duration.currentIndex],
                                                                        scenario.currentIndex === 0))
                                panel.close()
                        }
                    }
                }
                Label {
                    Layout.fillWidth: true
                    visible: panel.rtc
                    color: Theme.muted
                    wrapMode: Text.Wrap
                    text: !panel.info.performanceSupported ? qsTr("被控端版本不支持双机测试。")
                          : panel.test.active ? qsTr("采样中，可关闭面板继续操作。")
                          : panel.test.status || qsTr("按当前画质记录两端设备型号与性能，不录屏。")
                }
                RowLayout {
                    visible: panel.rtc
                    Button {
                        visible: panel.test.latest
                        text: qsTr("打开本次报告")
                        onClicked: panel.presentation.openReports(true)
                    }
                    Button {
                        text: qsTr("查看历史报告")
                        onClicked: panel.presentation.openReports(false)
                    }
                }
                Section { text: qsTr("实时性能") }
                Detail {
                    name: panel.rtc ? qsTr("网络延时 · ICE RTT") : qsTr("网络延时 · WSS RTT")
                    value: panel.metric(panel.stats.rttMs, 1, " ms")
                }
                Detail {
                    name: panel.rtc ? qsTr("帧延时 · 收包至解码") : qsTr("帧延时 · JPEG 解码")
                    value: panel.metric(panel.stats.frameMs, 1, " ms")
                }
                Detail { name: qsTr("接收帧率"); value: panel.metric(panel.stats.fps, 1, " fps") }
                Detail {
                    name: panel.nativeVideo ? qsTr("提交帧率 · DXGI") : qsTr("呈现帧率 · Qt 换帧")
                    value: panel.dxgiError.length > 0 || panel.presentationFps < 0 ? "—" : panel.metric(panel.presentationFps, 1, " fps")
                }
                Detail {
                    visible: panel.rtc
                    name: qsTr("视频编码码率 · 估算")
                    value: panel.bandwidth(panel.stats.videoMbps)
                }
                Detail {
                    name: panel.rtc ? qsTr("下行带宽") : qsTr("JPEG 下行带宽")
                    value: panel.bandwidth(panel.stats.downMbps)
                }
                Detail { visible: panel.rtc; name: qsTr("上行带宽"); value: panel.bandwidth(panel.stats.upMbps) }
                Detail { name: qsTr("视频丢包率"); value: panel.metric(panel.stats.lossPercent, 2, " %") }
                Section { visible: panel.rtc; text: qsTr("视频分段耗时 · 区间平均") }
                Detail {
                    visible: panel.rtc && panel.info.capture === "dxgi"
                    name: qsTr("DXGI 等待新帧")
                    value: panel.metric(panel.stats.acquireMs, 2, " ms")
                }
                Detail {
                    visible: panel.rtc && panel.info.capture === "dxgi"
                    name: qsTr("回读与缩放")
                    value: panel.metric(panel.stats.readbackMs, 2, " ms")
                }
                Detail {
                    visible: panel.rtc && panel.info.capture === "dxgi"
                    name: qsTr("采集后排队")
                    value: panel.metric(panel.stats.captureQueueMs, 2, " ms")
                }
                Detail {
                    visible: panel.rtc && panel.info.capture === "dxgi"
                    name: qsTr("本期被替换的采集帧")
                    value: panel.metric(panel.stats.captureReplaced, 0, qsTr(" 帧"))
                }
                Detail { visible: panel.rtc; name: qsTr("格式转换与提交"); value: panel.metric(panel.stats.submitMs, 2, " ms") }
                Detail {
                    visible: panel.info.hardwareVideo === true
                    name: qsTr("提交至硬编入口")
                    value: panel.metric(panel.stats.encoderWaitMs, 2, " ms")
                }
                Detail { visible: panel.rtc; name: qsTr("视频编码"); value: panel.metric(panel.stats.encodeMs, 2, " ms") }
                Detail { visible: panel.rtc; name: qsTr("发送等待 · 每包"); value: panel.metric(panel.stats.sendDelayMs, 2, " ms") }
                Detail { visible: panel.rtc; name: qsTr("接收抖动缓冲"); value: panel.metric(panel.stats.jitterBufferMs, 2, " ms") }
                Detail { visible: panel.rtc; name: qsTr("视频解码"); value: panel.metric(panel.stats.decodeMs, 2, " ms") }
                Detail { visible: panel.rtc; name: qsTr("解码交付后排队"); value: panel.metric(panel.stats.sinkWaitMs, 2, " ms") }
                Detail {
                    visible: panel.rtc
                    name: qsTr("本期被替换的解码帧")
                    value: panel.metric(panel.stats.sinkReplaced, 0, qsTr(" 帧"))
                }
                Detail {
                    visible: panel.rtc
                    name: panel.nativeVideo ? qsTr("预览接帧至 DXGI 提交") : qsTr("预览接帧至 Qt 换帧")
                    value: panel.dxgiError.length > 0 || panel.swapDelayMs < 0 ? "—" : panel.metric(panel.swapDelayMs, 2, " ms")
                }
                Section { text: qsTr("连接与媒体") }
                Detail { name: qsTr("加密通道"); value: panel.channel }
                Detail { visible: panel.info.qualitySupported === true; name: qsTr("目标上限"); value: panel.qualityName }
                Detail {
                    name: qsTr("实际分辨率")
                    value: panel.presentation.hasPreviewFrame
                           ? qsTr("%1 × %2").arg(panel.frameSize.width).arg(panel.frameSize.height) : "—"
                }
                Detail {
                    name: qsTr("编解码器")
                    value: !panel.presentation.previewAvailable ? "—" : !panel.rtc ? "JPEG"
                           : panel.info.videoReady ? panel.info.videoCodec + (panel.info.audio ? " + Opus" : "") : "—"
                }
                Detail {
                    name: qsTr("编码模式")
                    value: panel.info.openH264Encoder ? qsTr("软件编码 · OpenH264")
                           : panel.info.videoReady && panel.info.videoCodec === "VP8" ? qsTr("软件编码 · libvpx")
                           : panel.info.videoReady ? qsTr("硬件编码")
                           : !panel.rtc && panel.presentation.previewAvailable ? qsTr("软件编码 · Qt") : "—"
                }
                Detail {
                    visible: panel.rtc
                    name: qsTr("解码模式")
                    value: !panel.info.videoReady ? "—"
                           : panel.info.ffmpegDecoder ? qsTr("软件解码 · FFmpeg")
                           : panel.decoderName.length ? qsTr("硬件解码 · %1").arg(panel.decoderName)
                           : panel.info.hardwareVideo ? qsTr("硬件解码") : qsTr("软件解码 · libvpx")
                }
                Detail {
                    visible: panel.info.hardwareVideo === true || (panel.nativeVideo && panel.rtc)
                    name: qsTr("画面传递")
                    value: panel.dxgiError.length ? qsTr("DXGI 呈现失败")
                           : !panel.presentation.hasPreviewFrame ? "—"
                           : panel.nativeVideo && !panel.dxgiActive ? qsTr("等待 DXGI 提交")
                           : panel.dxgiActive && panel.info.ffmpegDecoder ? qsTr("CPU 上传 · DXGI 独立交换链")
                           : panel.dxgiActive ? qsTr("GPU · DXGI 独立交换链")
                           : panel.gpuTexture ? qsTr("GPU · Metal 纹理") : qsTr("CPU · 图像转换")
                }
                Detail { name: qsTr("采集方式"); value: panel.capture }
                Section { text: qsTr("被控端") }
                Detail { name: qsTr("被控端 IP"); value: panel.info.hostIp || "—" }
                Detail { name: qsTr("客户端版本"); value: panel.info.hostVersion || "—" }
                Detail { name: qsTr("系统"); value: panel.info.hostSystem || "—" }
                Section { text: qsTr("主控端") }
                Detail { name: qsTr("主控端 IP"); value: panel.info.viewerIp || "—" }
                Detail { name: qsTr("客户端版本"); value: panel.info.viewerVersion || "—" }
                Detail { name: qsTr("系统"); value: panel.info.viewerSystem || "—" }
            }
        }
    }
}
