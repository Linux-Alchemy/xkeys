pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import XKeys

Item {
    id: root

    required property Theme theme
    required property var controls
    required property string selectedControl
    required property bool ready
    required property var heldControls
    required property var controlLabels
    required property var controlActionLabels
    property bool editing: false

    signal controlPressed(string controlId)

    implicitWidth: 610
    implicitHeight: 345

    component PadButton: Button {
        id: padButton

        required property string controlId
        property string accessibleLabel: text
        readonly property string savedShortcut: root.controlLabels[controlId] || ""
        readonly property string actionLabel: root.controlActionLabels[controlId] || ""
        readonly property bool isHeld: root.heldControls.indexOf(controlId) >= 0
        readonly property bool isSelected: root.selectedControl === controlId
        readonly property bool hasAssignedBinding: savedShortcut.length > 0 && savedShortcut !== "Blank"
        readonly property bool compact: controlId.startsWith("wheel")
        readonly property int tileRadius: Math.min(4, root.theme.radius)
        readonly property string tooltipSummary: accessibleLabel + (actionLabel.length > 0 ? " · " + actionLabel : "") + (savedShortcut.length > 0 ? ": " + savedShortcut : "")

        topPadding: compact ? 1 : 4
        bottomPadding: compact ? 1 : 4
        leftPadding: 4
        rightPadding: 4

        objectName: "pad-" + controlId
        implicitWidth: 60
        enabled: root.ready
        Layout.fillWidth: true
        Layout.fillHeight: true
        focusPolicy: Qt.StrongFocus
        Accessible.name: tooltipSummary
        ToolTip.visible: hovered
        ToolTip.text: tooltipSummary
        ToolTip.delay: 500

        contentItem: Item {
            implicitWidth: tileColumn.implicitWidth
            implicitHeight: tileColumn.implicitHeight
            clip: true

            Column {
                id: tileColumn
                anchors.centerIn: parent
                width: parent.width
                spacing: padButton.compact ? 0 : 1

                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    text: padButton.compact && (padButton.actionLabel.length > 0 || padButton.savedShortcut.length > 0) ? padButton.text + " " + (padButton.actionLabel.length > 0 ? padButton.actionLabel : padButton.savedShortcut) : padButton.text
                    color: padButton.isHeld ? root.theme.accentForeground : (!padButton.enabled ? root.theme.muted : (padButton.actionLabel.length > 0 || padButton.hasAssignedBinding ? root.theme.muted : root.theme.foreground))
                    font.pixelSize: padButton.compact ? Math.min(10, Math.max(9, root.theme.textSize - 2)) : (padButton.actionLabel.length > 0 || padButton.hasAssignedBinding ? Math.min(10, Math.max(9, root.theme.textSize - 2)) : Math.min(14, Math.max(12, root.theme.textSize + 1)))
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: !padButton.compact && padButton.actionLabel.length > 0
                    text: padButton.actionLabel
                    color: padButton.isHeld ? root.theme.accentForeground : root.theme.foreground
                    font.pixelSize: Math.min(12, Math.max(10, root.theme.textSize))
                    font.bold: true
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: !padButton.compact && padButton.savedShortcut.length > 0
                    text: padButton.savedShortcut
                    color: padButton.isHeld ? root.theme.accentForeground : (padButton.savedShortcut === "Blank" ? root.theme.muted : root.theme.accent)
                    font.pixelSize: padButton.actionLabel.length > 0 ? Math.min(10, Math.max(9, root.theme.textSize - 2)) : Math.min(11, Math.max(10, root.theme.textSize - 1))
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WrapAnywhere
                    maximumLineCount: padButton.actionLabel.length > 0 ? 1 : 2
                    elide: Text.ElideRight
                }
            }
        }
        background: Rectangle {
            color: padButton.isHeld ? root.theme.accent : (padButton.down ? root.theme.selection : (padButton.hovered ? root.theme.surfaceHover : root.theme.surface))
            border.color: padButton.isHeld ? root.theme.accent : (padButton.activeFocus ? root.theme.foreground : (padButton.isSelected ? root.theme.accent : root.theme.border))
            border.width: (padButton.isHeld || padButton.activeFocus || padButton.isSelected) ? 2 : 1
            radius: padButton.tileRadius

            // In Edit mode, a top accent stripe marks the slot selected for editing
            // distinctly from a solid-filled physically held press.
            Rectangle {
                visible: padButton.isSelected && !padButton.isHeld && root.editing
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 2
                anchors.rightMargin: 2
                anchors.topMargin: 2
                height: 3
                color: root.theme.accent
                radius: Math.min(2, padButton.tileRadius)
            }
        }
        onClicked: root.controlPressed(controlId)
    }

    RowLayout {
        anchors.fill: parent
        spacing: 20

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10

            Text {
                textFormat: Text.PlainText
                text: qsTr("KEYPAD")
                color: root.theme.muted
                font.pixelSize: Math.max(10, root.theme.textSize - 1)
                font.letterSpacing: 1.5
            }
            GridLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                columns: 5
                rowSpacing: 8
                columnSpacing: 8

                Repeater {
                    model: root.controls.slice(0, 19)

                    PadButton {
                        required property var modelData

                        controlId: modelData.controlId
                        text: modelData.label
                        Layout.preferredWidth: 60
                        Layout.preferredHeight: 65
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.preferredWidth: 60
                    Layout.preferredHeight: 65
                    spacing: 2

                    PadButton {
                        controlId: "wheelUp"
                        text: "↑"
                        accessibleLabel: qsTr("Scroll up")
                        Layout.minimumHeight: 20
                    }
                    PadButton {
                        controlId: "wheelClick"
                        text: qsTr("Wheel")
                        accessibleLabel: qsTr("Wheel click")
                        Layout.minimumHeight: 20
                    }
                    PadButton {
                        controlId: "wheelDown"
                        text: "↓"
                        accessibleLabel: qsTr("Scroll down")
                        Layout.minimumHeight: 20
                    }
                }
            }
        }

        ColumnLayout {
            Layout.preferredWidth: 160
            Layout.fillHeight: true
            spacing: 10

            Text {
                textFormat: Text.PlainText
                text: qsTr("THUMB CONTROLS")
                color: root.theme.muted
                font.pixelSize: Math.max(10, root.theme.textSize - 1)
                font.letterSpacing: 1
            }
            PadButton {
                controlId: "thumb"
                text: qsTr("Thumb button")
                Layout.maximumHeight: 48
            }
            GridLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                columns: 3
                uniformCellWidths: true
                uniformCellHeights: true
                rowSpacing: 5
                columnSpacing: 5

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                }
                PadButton {
                    controlId: "dpadUp"
                    text: "↑"
                    accessibleLabel: qsTr("D-pad up")
                }
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                }
                PadButton {
                    controlId: "dpadLeft"
                    text: "←"
                    accessibleLabel: qsTr("D-pad left")
                }
                Text {
                    textFormat: Text.PlainText
                    text: qsTr("D-pad")
                    color: root.theme.muted
                    font.pixelSize: Math.max(9, root.theme.textSize - 2)
                    horizontalAlignment: Text.AlignHCenter
                    Layout.fillWidth: true
                }
                PadButton {
                    controlId: "dpadRight"
                    text: "→"
                    accessibleLabel: qsTr("D-pad right")
                }
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                }
                PadButton {
                    controlId: "dpadDown"
                    text: "↓"
                    accessibleLabel: qsTr("D-pad down")
                }
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                }
            }
            PadButton {
                controlId: "paddle"
                text: qsTr("Thumb paddle")
                Layout.maximumHeight: 55
            }
        }
    }
}
