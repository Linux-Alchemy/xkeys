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

    signal requestNewProfile(string deviceId)

    readonly property var device: root.controller.inspectedDevice
    readonly property bool isMapped: Boolean(device && device.isMapped)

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

    component ViewButton: ThemedButton {
        theme: root.theme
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
                highlighted: true
                enabled: root.controller.connected && !root.controller.pending && !root.navigationLocked
                onClicked: root.requestNewProfile(root.controller.inspectedDeviceId)
            }
        }

        Rectangle {
            objectName: "deviceUnsupportedNotice"
            Layout.fillWidth: true
            visible: Boolean(root.device && root.device.name && !root.isMapped)
            implicitHeight: noticeCol.implicitHeight + 20
            color: root.theme.surface
            border.color: root.theme.border
            radius: Math.min(4, root.theme.radius)

            ColumnLayout {
                id: noticeCol
                anchors.fill: parent
                anchors.margins: 10
                spacing: 4

                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: qsTr("Profiles and bindings can be saved now. Live hardware capture for non-Tartarus devices lands in a later phase.")
                    color: root.theme.foreground
                    font.pixelSize: Math.max(11, root.theme.textSize)
                    wrapMode: Text.Wrap
                }

                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: root.device && root.device.accessLabel ? qsTr("Current access: %1 (%2 interfaces)").arg(String(root.device.accessLabel)).arg(root.device.interfaceCount) : ""
                    color: root.device && root.device.access ? root.accessColor(String(root.device.access)) : root.theme.muted
                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                    font.bold: true
                    wrapMode: Text.Wrap
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            Rectangle {
                objectName: "deviceNoProfilesCard"
                anchors.centerIn: parent
                visible: root.controller.inspectedDeviceProfiles.length === 0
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
                        onClicked: root.requestNewProfile(root.controller.inspectedDeviceId)
                    }
                }
            }

            ScrollView {
                anchors.fill: parent
                visible: root.controller.inspectedDeviceProfiles.length > 0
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
                            readonly property int devCount: Number(modelData.deviceCount || 1)

                            objectName: "deviceProfileCard-" + modelData.id
                            Layout.fillWidth: true
                            topInset: 0
                            bottomInset: 0
                            leftInset: 0
                            rightInset: 0
                            leftPadding: 14
                            rightPadding: 14
                            topPadding: 12
                            bottomPadding: 12
                            implicitHeight: Math.max(66, profileRow.implicitHeight + topPadding + bottomPadding)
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
                                        text: deviceProfileCard.devCount > 1 ? qsTr("%1 devices: %2").arg(deviceProfileCard.devCount).arg(String(deviceProfileCard.modelData.deviceSummary || deviceProfileCard.modelData.deviceName)) : (Boolean(deviceProfileCard.modelData.thumbLayer) ? qsTr("Thumb Layer 2 enabled · Read-only preview on open") : qsTr("Single device · Read-only preview on open"))
                                        color: root.theme.muted
                                        font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                        elide: Text.ElideRight
                                    }
                                }

                                StatusBadge {
                                    visible: deviceProfileCard.statusTag.length > 0
                                    theme: root.theme
                                    text: deviceProfileCard.statusTag
                                    toneColor: deviceProfileCard.tagColor
                                    fillColor: Qt.alpha(deviceProfileCard.tagColor, root.theme.light ? 0.16 : 0.18)
                                    fontSizeOffset: -1
                                    minFontSize: 10
                                    horizontalInset: 14
                                    labelObjectName: "deviceProfileStatus-" + deviceProfileCard.modelData.id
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
