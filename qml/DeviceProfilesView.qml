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

    signal requestNewProfile

    readonly property var device: root.controller.inspectedDevice
    readonly property bool supported: Boolean(device && device.supportedForProfiles)

    objectName: "deviceProfilesView"

    function accessColor(access: string): color {
        if (access === "ready")
            return root.theme.green;
        if (access === "partialAccess")
            return root.theme.yellow;
        return root.theme.orange;
    }

    function hexId(value: var): string {
        const num = Number(value || 0);
        return num.toString(16).padStart(4, "0");
    }

    function profileStatus(profileId: string): string {
        if (root.controller.activeProfileId === profileId) {
            if (root.controller.mode === "Active")
                return qsTr("Active");
            if (root.controller.mode === "Test")
                return qsTr("Testing");
            if (root.controller.mode === "Suppressed")
                return qsTr("Suppressed");
            if (root.controller.mode === "Fault")
                return qsTr("Fault");
        }
        if (root.controller.editing && root.controller.selectedProfileId === profileId)
            return qsTr("Editing");
        return "";
    }

    function statusColor(status: string): color {
        if (status === qsTr("Active"))
            return root.theme.green;
        if (status === qsTr("Testing") || status === qsTr("Editing"))
            return root.theme.accent;
        if (status === qsTr("Suppressed"))
            return root.theme.yellow;
        if (status === qsTr("Fault"))
            return root.theme.orange;
        return root.theme.muted;
    }

    component ViewButton: Button {
        id: viewButton

        contentItem: Label {
            textFormat: Text.PlainText
            text: viewButton.text
            font: viewButton.font
            color: viewButton.highlighted ? root.theme.accentForeground : (!viewButton.enabled ? root.theme.muted : root.theme.foreground)
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        background: Rectangle {
            implicitWidth: 96
            implicitHeight: 36
            color: viewButton.highlighted ? root.theme.accent : (viewButton.down ? root.theme.selection : (viewButton.hovered ? root.theme.surfaceHover : root.theme.surface))
            border.color: viewButton.activeFocus ? root.theme.foreground : (viewButton.highlighted ? root.theme.accent : root.theme.border)
            border.width: (viewButton.highlighted || viewButton.activeFocus) ? 2 : 1
            radius: Math.min(4, root.theme.radius)
            opacity: (viewButton.enabled || viewButton.highlighted) ? 1.0 : 0.45
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            ViewButton {
                objectName: "backToDevicesButton"
                text: qsTr("← Devices")
                enabled: root.controller.connected && !root.controller.pending && !root.navigationLocked
                onClicked: root.controller.showDevices()
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Text {
                    objectName: "inspectedDeviceName"
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: root.device && root.device.name ? String(root.device.name) : qsTr("Device")
                    color: root.theme.foreground
                    font.pixelSize: Math.max(17, root.theme.textSize + 5)
                    font.bold: true
                    elide: Text.ElideRight
                }

                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: root.device && root.device.name ? qsTr("%1 · %2 · %3 · %4:%5").arg(String(root.device.classLabel)).arg(String(root.device.transportLabel)).arg(String(root.device.accessLabel)).arg(root.hexId(root.device.vendor)).arg(root.hexId(root.device.product)) : ""
                    color: root.theme.muted
                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                    elide: Text.ElideRight
                }
            }

            ViewButton {
                objectName: "deviceNewProfileButton"
                text: qsTr("New profile")
                highlighted: root.supported
                enabled: root.supported && root.controller.connected && !root.controller.pending && !root.navigationLocked
                onClicked: root.requestNewProfile()
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            Rectangle {
                objectName: "deviceUnsupportedNotice"
                anchors.centerIn: parent
                visible: !root.supported
                width: Math.min(parent.width - 32, 540)
                implicitHeight: unsupportedCol.implicitHeight + 44
                color: root.theme.surface
                border.color: root.theme.border
                radius: root.theme.radius

                ColumnLayout {
                    id: unsupportedCol
                    anchors.fill: parent
                    anchors.margins: 22
                    spacing: 10

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: qsTr("Generic & multi-device profiles arrive in V2.2")
                        color: root.theme.foreground
                        font.pixelSize: Math.max(15, root.theme.textSize + 4)
                        font.bold: true
                        wrapMode: Text.Wrap
                    }

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: qsTr("This device is discovered cleanly via read-only metadata. Profiles in V2.1 remain scoped to the Razer Tartarus V2 until multi-device Schema v3 and generic bind-by-feel controls land next.")
                        color: root.theme.muted
                        font.pixelSize: Math.max(11, root.theme.textSize)
                        wrapMode: Text.Wrap
                    }

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: root.device && root.device.accessLabel ? qsTr("Current access: %1 (%2 interfaces)").arg(String(root.device.accessLabel)).arg(root.device.interfaceCount) : ""
                        color: root.device && root.device.access ? root.accessColor(String(root.device.access)) : root.theme.muted
                        font.pixelSize: Math.max(11, root.theme.textSize)
                        font.bold: true
                        wrapMode: Text.Wrap
                    }
                }
            }

            Rectangle {
                objectName: "deviceNoProfilesCard"
                anchors.centerIn: parent
                visible: root.supported && root.controller.inspectedDeviceProfiles.length === 0
                width: Math.min(parent.width - 32, 480)
                implicitHeight: emptyDeviceProfilesCol.implicitHeight + 44
                color: root.theme.surface
                border.color: root.theme.border
                radius: root.theme.radius

                ColumnLayout {
                    id: emptyDeviceProfilesCol
                    anchors.fill: parent
                    anchors.margins: 22
                    spacing: 12

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: qsTr("No profiles for this device yet")
                        color: root.theme.foreground
                        font.pixelSize: Math.max(15, root.theme.textSize + 4)
                        font.bold: true
                        wrapMode: Text.Wrap
                    }

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: qsTr("Create a profile to configure bindings. Nothing is grabbed or emitted until you explicitly choose Edit, Test, or Activate.")
                        color: root.theme.muted
                        font.pixelSize: Math.max(11, root.theme.textSize)
                        wrapMode: Text.Wrap
                    }

                    ViewButton {
                        text: qsTr("New profile")
                        highlighted: true
                        enabled: root.controller.connected && !root.controller.pending && !root.navigationLocked
                        onClicked: root.requestNewProfile()
                    }
                }
            }

            ScrollView {
                anchors.fill: parent
                visible: root.supported && root.controller.inspectedDeviceProfiles.length > 0
                clip: true
                contentWidth: availableWidth

                ColumnLayout {
                    width: parent.width
                    spacing: 10

                    Repeater {
                        model: root.controller.inspectedDeviceProfiles

                        Button {
                            id: deviceProfileCard

                            required property var modelData
                            required property int index

                            readonly property string statusTag: root.profileStatus(String(modelData.id))
                            readonly property color tagColor: root.statusColor(statusTag)

                            objectName: "deviceProfileCard-" + modelData.id
                            Layout.fillWidth: true
                            implicitHeight: Math.max(66, profileRow.implicitHeight + 24)
                            padding: 14
                            focusPolicy: Qt.StrongFocus
                            Accessible.name: String(modelData.name) + (statusTag.length > 0 ? ", " + statusTag : "")
                            enabled: root.controller.connected && !root.controller.pending && !root.navigationLocked
                            onClicked: root.controller.openProfile(String(deviceProfileCard.modelData.id))

                            background: Rectangle {
                                color: deviceProfileCard.down ? root.theme.selection : (deviceProfileCard.hovered ? root.theme.surfaceHover : root.theme.surface)
                                border.color: deviceProfileCard.activeFocus ? root.theme.foreground : (deviceProfileCard.statusTag.length > 0 ? deviceProfileCard.tagColor : root.theme.border)
                                border.width: (deviceProfileCard.activeFocus || deviceProfileCard.statusTag.length > 0) ? 2 : 1
                                radius: root.theme.radius
                                opacity: deviceProfileCard.enabled ? 1.0 : 0.6
                            }

                            contentItem: RowLayout {
                                id: profileRow
                                spacing: 12

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4

                                    Text {
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: String(deviceProfileCard.modelData.name)
                                        color: root.theme.foreground
                                        font.pixelSize: Math.max(14, root.theme.textSize + 2)
                                        font.bold: true
                                        elide: Text.ElideRight
                                    }

                                    Text {
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: Boolean(deviceProfileCard.modelData.thumbLayer) ? qsTr("Thumb Layer 2 enabled · Read-only preview on open") : qsTr("Single layer · Read-only preview on open")
                                        color: root.theme.muted
                                        font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                        elide: Text.ElideRight
                                    }
                                }

                                Rectangle {
                                    visible: deviceProfileCard.statusTag.length > 0
                                    implicitWidth: statusLabel.implicitWidth + 14
                                    implicitHeight: statusLabel.implicitHeight + 6
                                    radius: Math.min(4, root.theme.radius)
                                    color: Qt.alpha(deviceProfileCard.tagColor, root.theme.light ? 0.16 : 0.18)
                                    border.color: deviceProfileCard.tagColor

                                    Text {
                                        id: statusLabel
                                        objectName: "deviceProfileStatus-" + deviceProfileCard.modelData.id
                                        anchors.centerIn: parent
                                        textFormat: Text.PlainText
                                        text: deviceProfileCard.statusTag
                                        color: deviceProfileCard.tagColor
                                        font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                        font.bold: true
                                    }
                                }

                                Text {
                                    textFormat: Text.PlainText
                                    text: qsTr("Open →")
                                    color: root.theme.accent
                                    font.pixelSize: Math.max(11, root.theme.textSize)
                                    font.bold: true
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
