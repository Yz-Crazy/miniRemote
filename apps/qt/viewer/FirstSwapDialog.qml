import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Theme.js" as Theme

Dialog {
    id: dialog
    objectName: "firstSwapHistory"
    title: qsTr("点击至首帧 · 最近 10 次")
    modal: true
    property var samples: []
    readonly property var report: {
        const sorted = samples.filter(value => value !== null).sort((left, right) => left - right)
        return {
            click_to_first_swap_ms: samples,
            no_frame_count: samples.length - sorted.length,
            p50_ms: sorted.length ? sorted[Math.ceil(sorted.length * 0.5) - 1] : null,
            p95_ms: sorted.length ? sorted[Math.ceil(sorted.length * 0.95) - 1] : null
        }
    }

    function record(milliseconds: real) {
        samples = samples.slice(-9).concat([milliseconds < 0 ? null : milliseconds])
    }

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 12
        Label {
            text: qsTr("共 %1 次 · 未出画 %2 次").arg(dialog.samples.length).arg(dialog.report.no_frame_count)
            color: Theme.text
        }
        Label {
            visible: dialog.report.p50_ms !== null
            text: visible ? qsTr("P50  %1 ms     P95  %2 ms").arg(dialog.report.p50_ms).arg(dialog.report.p95_ms) : ""
            color: Theme.accent
            font.weight: Font.DemiBold
        }
        Label {
            Layout.fillWidth: true
            text: qsTr("按时间从早到晚排列。未出画记为 null，不计入耗时统计。仅保留本次运行的记录。")
            color: Theme.muted
            wrapMode: Text.Wrap
        }
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 180
            TextArea {
                id: details
                objectName: "firstSwapReport"
                readOnly: true
                selectByMouse: true
                wrapMode: TextEdit.WrapAnywhere
                text: JSON.stringify(dialog.report, null, 2)
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Button {
                objectName: "clearFirstSwapHistory"
                text: qsTr("清空")
                onClicked: {
                    dialog.samples = []
                    dialog.close()
                }
            }
            Item { Layout.fillWidth: true }
            Button {
                text: qsTr("复制 JSON")
                onClicked: {
                    details.selectAll()
                    details.copy()
                    details.deselect()
                }
            }
            Button {
                text: qsTr("关闭")
                onClicked: dialog.close()
            }
        }
    }
}
