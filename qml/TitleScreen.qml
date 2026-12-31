pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import XKeys

Rectangle {
    id: root

    required property Controller controller
    required property Theme theme

    readonly property int splashDurationMs: 3000
    readonly property bool splashActive: root.visible && root.controller.currentView === "title"
    property real progress: 0.0
    property int loadingDots: 1

    objectName: "titleScreen"
    color: root.theme.background
    focus: root.visible

    Timer {
        interval: root.splashDurationMs
        running: root.splashActive
        repeat: false
        onTriggered: root.controller.dismissTitle()
    }

    Timer {
        interval: 450
        running: root.splashActive
        repeat: true
        onTriggered: root.loadingDots = (root.loadingDots % 3) + 1
    }

    NumberAnimation {
        target: root
        property: "progress"
        from: 0.0
        to: 1.0
        duration: root.splashDurationMs
        easing.type: Easing.InOutCubic
        running: root.splashActive
    }

    Keys.onPressed: event => {
        root.controller.dismissTitle();
        event.accepted = true;
    }

    MouseArea {
        anchors.fill: parent
        onClicked: root.controller.dismissTitle()
    }

    ColumnLayout {
        anchors.centerIn: parent
        spacing: 14

        Rectangle {
            Layout.alignment: Qt.AlignHCenter
            implicitWidth: 64
            implicitHeight: 3
            radius: Math.min(2, root.theme.radius)
            color: root.theme.accent
        }

        Text {
            objectName: "titleWordmark"
            Layout.alignment: Qt.AlignHCenter
            textFormat: Text.PlainText
            text: "xkeys"
            color: root.theme.foreground
            font.pixelSize: Math.max(44, root.theme.textSize + 34)
            font.bold: true
            font.letterSpacing: 3
        }

        Text {
            Layout.alignment: Qt.AlignHCenter
            textFormat: Text.PlainText
            text: root.controller.liveMode ? qsTr("OMARCHY PERIPHERAL REMAPPER") : qsTr("OMARCHY PERIPHERAL REMAPPER · DEMO")
            color: root.theme.muted
            font.pixelSize: Math.max(11, root.theme.textSize)
            font.letterSpacing: 2.2
        }

        ColumnLayout {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 18
            spacing: 8

            Rectangle {
                objectName: "titleProgressTrack"
                Layout.alignment: Qt.AlignHCenter
                implicitWidth: 220
                implicitHeight: 4
                radius: Math.min(2, root.theme.radius)
                color: root.theme.surface
                border.color: root.theme.border
                border.width: 1
                clip: true

                Rectangle {
                    objectName: "titleProgressFill"
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: Math.round(parent.width * root.progress)
                    radius: parent.radius
                    color: root.theme.accent
                }
            }

            Text {
                objectName: "titleLoadingLabel"
                Layout.alignment: Qt.AlignHCenter
                textFormat: Text.PlainText
                text: root.loadingDots === 1 ? qsTr("Loading.") : (root.loadingDots === 2 ? qsTr("Loading..") : qsTr("Loading..."))
                color: root.theme.muted
                font.pixelSize: Math.max(10, root.theme.textSize - 1)
                font.letterSpacing: 0.8
            }
        }
    }

    Text {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 28
        textFormat: Text.PlainText
        text: qsTr("Click or press any key to continue")
        color: root.theme.muted
        font.pixelSize: Math.max(10, root.theme.textSize - 1)
    }
}
