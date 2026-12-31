pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import XKeys

Item {
    id: root

    required property Controller controller
    required property Theme theme
    required property bool navigationLocked

    objectName: "devicesView"

    function accessColor(access: string): color {
        if (access === "ready")
            return root.theme.green;
        if (access === "partialAccess")
            return root.theme.yellow;
        return root.theme.orange;
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            Text {
                textFormat: Text.PlainText
                text: qsTr("Devices")
                color: root.theme.foreground
                font.pixelSize: Math.max(18, root.theme.textSize + 6)
                font.bold: true
            }

            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: root.controller.discoveredDevices.length === 1 ? qsTr("1 peripheral discovered") : qsTr("%1 peripherals discovered").arg(root.controller.discoveredDevices.length)
                color: root.theme.muted
                font.pixelSize: Math.max(11, root.theme.textSize)
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideRight
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            Rectangle {
                objectName: "noDevicesCard"
                anchors.centerIn: parent
                visible: root.controller.discoveredDevices.length === 0
                width: Math.min(parent.width - 32, 480)
                implicitHeight: emptyCol.implicitHeight + 40
                color: root.theme.surface
                border.color: root.theme.border
                radius: root.theme.radius

                ColumnLayout {
                    id: emptyCol
                    anchors.fill: parent
                    anchors.margins: 20
                    spacing: 10

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: qsTr("No input peripherals discovered")
                        color: root.theme.foreground
                        font.pixelSize: Math.max(15, root.theme.textSize + 4)
                        font.bold: true
                        wrapMode: Text.Wrap
                    }

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: qsTr("Connect a USB, 2.4 GHz wireless, or Bluetooth peripheral. Devices appear here automatically without grabbing input.")
                        color: root.theme.muted
                        font.pixelSize: Math.max(11, root.theme.textSize)
                        wrapMode: Text.Wrap
                    }
                }
            }

            ScrollView {
                anchors.fill: parent
                visible: root.controller.discoveredDevices.length > 0
                clip: true
                contentWidth: availableWidth

                GridLayout {
                    width: parent.width
                    columns: root.width >= 760 ? 2 : 1
                    columnSpacing: 12
                    rowSpacing: 12

                    Repeater {
                        model: root.controller.discoveredDevices

                        Button {
                            id: deviceCard

                            required property var modelData
                            required property int index

                            objectName: "deviceCard-" + modelData.id
                            Layout.fillWidth: true
                            implicitHeight: Math.max(106, cardCol.implicitHeight + 28)
                            padding: 14
                            focusPolicy: Qt.StrongFocus
                            Accessible.name: String(modelData.name) + ", " + String(modelData.classLabel) + ", " + String(modelData.transportLabel) + ", " + String(modelData.accessLabel)
                            enabled: root.controller.connected && !root.controller.pending && !root.navigationLocked
                            onClicked: root.controller.openDevice(deviceCard.modelData.id)

                            background: Rectangle {
                                color: deviceCard.down ? root.theme.selection : (deviceCard.hovered ? root.theme.surfaceHover : root.theme.surface)
                                border.color: deviceCard.activeFocus ? root.theme.foreground : (deviceCard.modelData.supportedForProfiles ? root.theme.accent : root.theme.border)
                                border.width: (deviceCard.activeFocus || deviceCard.modelData.supportedForProfiles) ? 2 : 1
                                radius: root.theme.radius
                                opacity: deviceCard.enabled ? 1.0 : 0.6
                            }

                            contentItem: ColumnLayout {
                                id: cardCol
                                spacing: 8

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    Text {
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: String(deviceCard.modelData.name)
                                        color: root.theme.foreground
                                        font.pixelSize: Math.max(14, root.theme.textSize + 2)
                                        font.bold: true
                                        elide: Text.ElideRight
                                    }

                                    Rectangle {
                                        implicitWidth: accessText.implicitWidth + 14
                                        implicitHeight: accessText.implicitHeight + 6
                                        radius: Math.min(4, root.theme.radius)
                                        color: Qt.alpha(root.accessColor(String(deviceCard.modelData.access)), root.theme.light ? 0.16 : 0.18)
                                        border.color: root.accessColor(String(deviceCard.modelData.access))
                                        border.width: 1

                                        Text {
                                            id: accessText
                                            anchors.centerIn: parent
                                            textFormat: Text.PlainText
                                            text: String(deviceCard.modelData.accessLabel)
                                            color: root.accessColor(String(deviceCard.modelData.access))
                                            font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                            font.bold: true
                                        }
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    Rectangle {
                                        implicitWidth: classText.implicitWidth + 12
                                        implicitHeight: classText.implicitHeight + 6
                                        radius: Math.min(4, root.theme.radius)
                                        color: root.theme.background
                                        border.color: root.theme.border

                                        Text {
                                            id: classText
                                            anchors.centerIn: parent
                                            textFormat: Text.PlainText
                                            text: String(deviceCard.modelData.classLabel)
                                            color: root.theme.foreground
                                            font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                        }
                                    }

                                    Rectangle {
                                        implicitWidth: transportText.implicitWidth + 12
                                        implicitHeight: transportText.implicitHeight + 6
                                        radius: Math.min(4, root.theme.radius)
                                        color: root.theme.background
                                        border.color: root.theme.border

                                        Text {
                                            id: transportText
                                            anchors.centerIn: parent
                                            textFormat: Text.PlainText
                                            text: String(deviceCard.modelData.transportLabel)
                                            color: root.theme.muted
                                            font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                        }
                                    }

                                    Rectangle {
                                        visible: Boolean(deviceCard.modelData.supportedForProfiles)
                                        implicitWidth: mappedText.implicitWidth + 12
                                        implicitHeight: mappedText.implicitHeight + 6
                                        radius: Math.min(4, root.theme.radius)
                                        color: Qt.alpha(root.theme.accent, root.theme.light ? 0.16 : 0.18)
                                        border.color: root.theme.accent

                                        Text {
                                            id: mappedText
                                            anchors.centerIn: parent
                                            textFormat: Text.PlainText
                                            text: qsTr("Mapped")
                                            color: root.theme.accent
                                            font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                            font.bold: true
                                        }
                                    }

                                    Item {
                                        Layout.fillWidth: true
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    Text {
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: Boolean(deviceCard.modelData.supportedForProfiles) ? qsTr("%1 interfaces · %2 profiles").arg(deviceCard.modelData.interfaceCount).arg(deviceCard.modelData.profileCount) : qsTr("%1 interfaces").arg(deviceCard.modelData.interfaceCount)
                                        color: root.theme.muted
                                        font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                        elide: Text.ElideRight
                                    }

                                    Text {
                                        textFormat: Text.PlainText
                                        text: "→"
                                        color: root.theme.muted
                                        font.pixelSize: Math.max(12, root.theme.textSize + 1)
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
