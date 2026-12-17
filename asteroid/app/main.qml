// SPDX-License-Identifier: AGPL-3.0-or-later
// "Sleep" - dark, understated monitor for the sleeplogd automatic sleep logger.
import QtQuick
import org.asteroid.controls

Application {
    id: app
    centerColor: "#000000"
    outerColor: "#000000"

    readonly property color fg: "#b8b8b8"
    readonly property color dim: "#6a6a6a"
    readonly property color faint: "#3c3c3c"
    readonly property color accent: "#8f9aa6"   // muted grey-blue, only for the recording dot

    Timer { interval: 1000; running: app.visible; repeat: true; onTriggered: Sleep.refresh() }

    Flickable {
        anchors.fill: parent
        contentWidth: width
        contentHeight: Math.max(height, col.height + Dims.h(6))
        clip: true
        boundsBehavior: Flickable.DragOverBounds

        Column {
            id: col
            width: parent.width * 0.8
            anchors.horizontalCenter: parent.horizontalCenter
            topPadding: Dims.h(8)
            spacing: Dims.h(0.6)

            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: Dims.w(2)
                Rectangle {
                    width: Dims.l(2.2); height: width; radius: width / 2
                    anchors.verticalCenter: parent.verticalCenter
                    color: Sleep.recording ? accent : faint
                    SequentialAnimation on opacity {
                        running: Sleep.recording; loops: Animation.Infinite
                        NumberAnimation { from: 1; to: 0.35; duration: 1600 }
                        NumberAnimation { from: 0.35; to: 1; duration: 1600 }
                    }
                }
                Text { text: "Sleep"; color: dim; font.pixelSize: Dims.l(5.2); font.letterSpacing: 1 }
            }
            Item { width: 1; height: Dims.h(1.5) }

            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: Sleep.stateLabel
                color: fg
                font.pixelSize: Dims.l(7.4)
                font.weight: Font.Light
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: Sleep.stateDetail
                color: dim
                font.pixelSize: Dims.l(4.6)
                visible: text.length > 0
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: "Storage " + Sleep.storageText
                color: dim
                font.pixelSize: Dims.l(4.2)
            }

            Item { width: 1; height: Dims.h(2) }
            Rectangle { width: parent.width * 0.5; height: 1; color: "#1e1e1e"; anchors.horizontalCenter: parent.horizontalCenter }
            Item { width: 1; height: Dims.h(1.6) }

            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: Sleep.haveLast ? "LAST SESSION · " + Sleep.lastTitle.toUpperCase() : "LAST SESSION"
                color: faint
                font.pixelSize: Dims.l(3.6)
                font.letterSpacing: 1.5
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: !Sleep.haveLast
                text: "No session recorded yet"
                color: dim
                font.pixelSize: Dims.l(5)
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: Sleep.haveLast
                text: Sleep.lastRange
                color: fg
                font.pixelSize: Dims.l(5.4)
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: Sleep.haveLast
                text: Sleep.lastDuration
                color: dim
                font.pixelSize: Dims.l(4.4)
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: Sleep.haveLast
                text: Sleep.lastRei
                color: fg
                font.pixelSize: Dims.l(8.5)
                font.weight: Font.Light
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: Sleep.haveLast
                text: "estimated breathing interruptions"
                color: dim
                font.pixelSize: Dims.l(3.8)
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: Sleep.haveLast && Sleep.lastReiDetail.length > 0
                text: Sleep.lastReiDetail
                color: dim
                font.pixelSize: Dims.l(4)
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: Sleep.haveLast && Sleep.lastBreathing.length > 0
                text: Sleep.lastBreathing
                color: dim
                font.pixelSize: Dims.l(4)
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                visible: Sleep.haveLast
                text: Sleep.lastNote
                color: faint
                font.pixelSize: Dims.l(3.4)
            }
            Item { width: 1; height: Dims.h(3) }
        }
    }

    // development only: --shot renders to /tmp/sleep-shot.png and exits
    Component.onCompleted: if (Qt.application.arguments.indexOf("--shot") >= 0) shotTimer.start()
    Timer { id: shotTimer; interval: 1200; onTriggered: app.grabToImage(function(r) { r.saveToFile("/tmp/sleep-shot.png"); Qt.quit() }) }
}
