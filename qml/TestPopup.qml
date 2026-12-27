import QtQuick
import QtQuick.Layouts
import XKeys

Rectangle {
    id: root

    required property Theme theme
    required property string controlId
    required property string controlName
    required property string bindingLabel
    property string actionLabel: ""
    required property int activeLayer
    required property bool blank
    required property bool connected
    property bool editing: false
    property bool physicalTest: false

    objectName: "testPopup"
    color: root.theme.surface
    border.color: root.theme.border
    radius: root.theme.radius
    implicitWidth: 235
    implicitHeight: 240

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 18
        spacing: 10

        Text {
            textFormat: Text.PlainText
            text: root.editing ? qsTr("SAVED BINDING") : qsTr("TEST RESULT")
            color: root.theme.muted
            font.pixelSize: Math.max(10, root.theme.textSize - 1)
            font.letterSpacing: 1.2
        }
        Text {
            textFormat: Text.PlainText
            Layout.fillWidth: true
            text: !root.connected ? qsTr("Disconnected") : (root.controlId.length === 0 ? (root.physicalTest ? qsTr("Press a pad control") : qsTr("Select a control")) : root.controlName)
            color: root.actionLabel.length > 0 ? root.theme.muted : root.theme.foreground
            font.pixelSize: root.actionLabel.length > 0 ? Math.max(11, root.theme.textSize + 1) : Math.max(14, root.theme.textSize + 5)
            wrapMode: Text.Wrap
        }
        Text {
            textFormat: Text.PlainText
            objectName: "resolvedActionLabel"
            Layout.fillWidth: true
            visible: root.connected && root.controlId.length > 0 && root.actionLabel.length > 0
            text: root.actionLabel
            color: root.theme.foreground
            font.pixelSize: Math.max(15, root.theme.textSize + 6)
            font.bold: true
            wrapMode: Text.Wrap
        }
        Text {
            textFormat: Text.PlainText
            objectName: "resolvedBinding"
            Layout.fillWidth: true
            text: root.connected && root.controlId.length > 0 ? root.bindingLabel : "—"
            color: root.blank ? root.theme.muted : root.theme.accent
            font.pixelSize: Math.max(18, root.theme.textSize + 9)
            font.bold: true
            wrapMode: Text.Wrap
        }
        Text {
            textFormat: Text.PlainText
            Layout.fillWidth: true
            text: root.connected && root.controlId.length > 0 ? qsTr("Layer %1 · %2").arg(root.activeLayer).arg(root.blank ? qsTr("Unassigned") : qsTr("Assigned")) : (root.physicalTest ? qsTr("Press any key, wheel, or thumb control on the Tartarus.") : qsTr("Click a key or thumb control to see its demo binding."))
            color: root.theme.muted
            font.pixelSize: Math.max(11, root.theme.textSize)
            wrapMode: Text.Wrap
        }
        Item {
            Layout.fillHeight: true
        }
    }
}
