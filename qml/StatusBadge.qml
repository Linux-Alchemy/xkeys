pragma ComponentBehavior: Bound

import QtQuick
import XKeys

Rectangle {
    id: root

    required property Theme theme
    required property string text
    property color toneColor: root.theme.border
    property color textColor: root.toneColor
    property color fillColor: Qt.alpha(root.toneColor, root.theme.light ? 0.14 : 0.16)
    property bool boldText: true
    property int fontSizeOffset: -2
    property int minFontSize: 9
    property int horizontalInset: 12
    property int verticalInset: 6
    property string labelObjectName: ""

    implicitWidth: badgeText.implicitWidth + root.horizontalInset
    implicitHeight: badgeText.implicitHeight + root.verticalInset
    radius: Math.min(4, root.theme.radius)
    color: root.fillColor
    border.color: root.toneColor
    border.width: 1

    Text {
        id: badgeText
        objectName: root.labelObjectName
        anchors.centerIn: parent
        textFormat: Text.PlainText
        text: root.text
        color: root.textColor
        font.pixelSize: Math.max(root.minFontSize, root.theme.textSize + root.fontSizeOffset)
        font.bold: root.boldText
    }
}
