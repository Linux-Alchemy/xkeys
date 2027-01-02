pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import XKeys

Button {
    id: root

    required property Theme theme
    property color idleColor: root.theme.surface
    property real minWidth: 96
    property real minHeight: 36
    property bool compactFont: false
    property bool emphasizeHighlighted: false

    contentItem: Label {
        textFormat: Text.PlainText
        text: root.text
        font.family: root.font.family
        font.pixelSize: root.compactFont ? Math.min(13, Math.max(11, root.theme.textSize)) : root.font.pixelSize
        font.weight: (root.emphasizeHighlighted && root.highlighted) ? Font.DemiBold : root.font.weight
        color: root.highlighted ? root.theme.accentForeground : (!root.enabled ? root.theme.muted : root.theme.foreground)
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    background: Rectangle {
        implicitWidth: root.minWidth
        implicitHeight: root.minHeight
        color: root.highlighted ? root.theme.accent : (root.down ? root.theme.selection : (root.hovered ? root.theme.surfaceHover : root.idleColor))
        border.color: root.activeFocus ? root.theme.foreground : (root.highlighted ? root.theme.accent : root.theme.border)
        border.width: (root.highlighted || root.activeFocus) ? 2 : 1
        radius: Math.min(4, root.theme.radius)
        opacity: (root.enabled || root.highlighted) ? 1.0 : 0.45
    }
}
