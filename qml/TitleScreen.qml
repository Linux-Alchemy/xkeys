pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import XKeys

Rectangle {
    id: root

    required property Controller controller
    required property Theme theme

    objectName: "titleScreen"
    color: root.theme.background
    focus: root.visible

    Timer {
        interval: 750
        running: root.visible && root.controller.currentView === "title"
        repeat: false
        onTriggered: root.controller.dismissTitle()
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
