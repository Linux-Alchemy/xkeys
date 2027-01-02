pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import XKeys

Dialog {
    id: root

    required property Theme theme

    anchors.centerIn: Overlay.overlay
    modal: true
    enter: Transition {}
    exit: Transition {}
    padding: 18

    Material.theme: root.theme.light ? Material.Light : Material.Dark
    Material.background: root.theme.surface
    Material.foreground: root.theme.foreground
    Material.accent: root.theme.accent

    Overlay.modal: Rectangle {
        color: Qt.alpha(root.theme.light ? root.theme.foreground : root.theme.background, 0.45)
    }

    background: Rectangle {
        color: root.theme.surface
        border.color: root.theme.border
        radius: root.theme.radius
    }

    header: Item {
        implicitWidth: dialogTitle.implicitWidth + 36
        implicitHeight: dialogTitle.implicitHeight + 24

        Text {
            id: dialogTitle
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: 18
            anchors.rightMargin: 18
            anchors.topMargin: 16
            textFormat: Text.PlainText
            text: root.title
            color: root.theme.foreground
            font.pixelSize: Math.max(15, root.theme.textSize + 4)
            font.bold: true
            elide: Text.ElideRight
        }
    }
}
