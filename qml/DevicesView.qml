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
                            topInset: 0
                            bottomInset: 0
                            leftInset: 0
                            rightInset: 0
                            leftPadding: 14
                            rightPadding: 14
                            topPadding: 14
                            bottomPadding: 14
                            implicitHeight: Math.max(106, cardCol.implicitHeight + topPadding + bottomPadding)
                            focusPolicy: Qt.StrongFocus
                            Accessible.name: String(modelData.name) + ", " + String(modelData.classLabel) + ", " + String(modelData.transportLabel) + ", " + String(modelData.accessLabel)
                            enabled: root.controller.connected && !root.controller.pending && !root.navigationLocked
                            onClicked: root.controller.openDevice(deviceCard.modelData.id)

                            background: Rectangle {
                                color: deviceCard.down ? root.theme.selection : (deviceCard.hovered ? root.theme.surfaceHover : root.theme.surface)
                                border.color: deviceCard.activeFocus ? root.theme.foreground : (deviceCard.modelData.isMapped ? root.theme.accent : root.theme.border)
                                border.width: (deviceCard.activeFocus || deviceCard.modelData.isMapped) ? 2 : 1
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

                                    StatusBadge {
                                        theme: root.theme
                                        text: String(deviceCard.modelData.accessLabel)
                                        toneColor: root.accessColor(String(deviceCard.modelData.access))
                                        fillColor: Qt.alpha(root.accessColor(String(deviceCard.modelData.access)), root.theme.light ? 0.16 : 0.18)
                                        fontSizeOffset: -1
                                        minFontSize: 10
                                        horizontalInset: 14
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    StatusBadge {
                                        theme: root.theme
                                        text: String(deviceCard.modelData.classLabel)
                                        toneColor: root.theme.border
                                        textColor: root.theme.foreground
                                        fillColor: root.theme.background
                                        boldText: false
                                        fontSizeOffset: -1
                                        minFontSize: 10
                                    }

                                    StatusBadge {
                                        theme: root.theme
                                        text: String(deviceCard.modelData.transportLabel)
                                        toneColor: root.theme.border
                                        textColor: root.theme.muted
                                        fillColor: root.theme.background
                                        boldText: false
                                        fontSizeOffset: -1
                                        minFontSize: 10
                                    }

                                    StatusBadge {
                                        visible: Boolean(deviceCard.modelData.isMapped)
                                        theme: root.theme
                                        text: qsTr("Mapped")
                                        toneColor: root.theme.accent
                                        fillColor: Qt.alpha(root.theme.accent, root.theme.light ? 0.16 : 0.18)
                                        fontSizeOffset: -1
                                        minFontSize: 10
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
                                        text: qsTr("%1 interfaces · %2 profiles").arg(deviceCard.modelData.interfaceCount).arg(deviceCard.modelData.profileCount)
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
