pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import XKeys

ThemedDialog {
    id: root

    required property Controller controller

    property var selectedDeviceIds: []

    readonly property bool canSave: root.controller.connected && root.controller.editing && selectedDeviceIds.length >= 1 && selectedDeviceIds.length <= 8 && !controller.pending

    objectName: "manageDevicesDialog"
    title: qsTr("Manage profile devices")
    width: Math.min(parent ? parent.width - 48 : 500, 500)

    function isSelected(deviceId: string): bool {
        return root.selectedDeviceIds.indexOf(deviceId) >= 0;
    }

    function toggleDevice(deviceId: string): void {
        const next = root.selectedDeviceIds.slice();
        const idx = next.indexOf(deviceId);
        if (idx >= 0) {
            if (next.length <= 1)
                return;
            next.splice(idx, 1);
        } else {
            if (next.length >= 8)
                return;
            next.push(deviceId);
        }
        root.selectedDeviceIds = next;
    }

    function initializeSelection(): void {
        const selected = [];
        const current = root.controller.selectedProfileDevices;
        for (let i = 0; i < current.length; ++i)
            selected.push(String(current[i].deviceId));
        root.selectedDeviceIds = selected;
    }

    function submit(): void {
        if (!root.canSave)
            return;
        const ids = root.selectedDeviceIds.slice();
        root.accept();
        root.controller.setEditProfileDevices(ids);
    }

    onAboutToShow: root.initializeSelection()

    Connections {
        target: root.controller
        function onConnectionChanged(): void {
            if (root.visible && (!root.controller.connected || !root.controller.editing))
                root.close();
        }
        function onSimulationChanged(): void {
            if (root.visible && !root.controller.editing)
                root.close();
        }
        function onProfileChanged(): void {
            if (root.visible && !root.controller.editing)
                root.close();
        }
        function onSelectedDevicesChanged(): void {
            if (!root.visible)
                return;
            const rows = root.controller.manageableProfileDevices;
            const validIds = {};
            for (let i = 0; i < rows.length; ++i)
                validIds[String(rows[i].deviceId)] = true;
            const pruned = [];
            for (let j = 0; j < root.selectedDeviceIds.length; ++j) {
                const id = String(root.selectedDeviceIds[j]);
                if (validIds[id])
                    pruned.push(id);
            }
            if (pruned.length !== root.selectedDeviceIds.length)
                root.selectedDeviceIds = pruned;
        }
    }

    contentItem: ColumnLayout {
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: qsTr("Add or remove devices in “%1”.").arg(root.controller.selectedProfileName)
                color: root.theme.muted
                font.pixelSize: Math.max(11, root.theme.textSize)
                wrapMode: Text.Wrap
            }

            Text {
                textFormat: Text.PlainText
                text: qsTr("%1 / 8").arg(root.selectedDeviceIds.length)
                color: root.theme.muted
                font.pixelSize: Math.max(10, root.theme.textSize - 1)
                font.bold: true
            }
        }

        ScrollView {
            id: manageScroll
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(280, Math.max(96, manageList.implicitHeight + 4))
            clip: true
            contentWidth: availableWidth
            rightPadding: ScrollBar.vertical.size < 1.0 ? 12 : 0
            ScrollBar.vertical.policy: ScrollBar.AsNeeded

            ColumnLayout {
                id: manageList
                objectName: "manageDevicesList"
                width: manageScroll.availableWidth
                spacing: 8

                Repeater {
                    model: root.controller.manageableProfileDevices

                    Button {
                        id: manageRow

                        required property var modelData
                        required property int index

                        readonly property string devId: String(modelData.deviceId)
                        readonly property bool isChecked: root.isSelected(devId)
                        readonly property bool isLastRemaining: isChecked && root.selectedDeviceIds.length <= 1
                        readonly property bool atLimit: !isChecked && root.selectedDeviceIds.length >= 8

                        objectName: "manageDeviceCheck-" + devId
                        Layout.fillWidth: true
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        leftPadding: 12
                        rightPadding: 12
                        topPadding: 10
                        bottomPadding: 10
                        implicitHeight: Math.max(54, manageRowContent.implicitHeight + topPadding + bottomPadding)
                        checkable: true
                        checked: isChecked
                        enabled: !isLastRemaining && !atLimit
                        focusPolicy: Qt.StrongFocus
                        Accessible.name: String(modelData.displayName) + (isChecked ? ", included" : ", not included")
                        onClicked: {
                            root.toggleDevice(manageRow.devId);
                            checked = Qt.binding(() => manageRow.isChecked);
                        }

                        background: Rectangle {
                            color: manageRow.isChecked ? Qt.alpha(root.theme.accent, root.theme.light ? 0.14 : 0.16) : (manageRow.hovered ? root.theme.surfaceHover : root.theme.background)
                            border.color: manageRow.activeFocus ? root.theme.foreground : (manageRow.isChecked ? root.theme.accent : root.theme.border)
                            border.width: (manageRow.activeFocus || manageRow.isChecked) ? 2 : 1
                            radius: Math.min(4, root.theme.radius)
                            opacity: (manageRow.enabled || manageRow.isChecked) ? 1.0 : 0.5
                        }

                        contentItem: RowLayout {
                            id: manageRowContent
                            spacing: 12

                            Rectangle {
                                Layout.alignment: Qt.AlignVCenter
                                implicitWidth: 18
                                implicitHeight: 18
                                radius: Math.min(3, root.theme.radius)
                                color: manageRow.isChecked ? root.theme.accent : "transparent"
                                border.color: manageRow.isChecked ? root.theme.accent : root.theme.border
                                border.width: 1

                                Text {
                                    anchors.centerIn: parent
                                    visible: manageRow.isChecked
                                    textFormat: Text.PlainText
                                    text: "✓"
                                    color: root.theme.accentForeground
                                    font.pixelSize: 12
                                    font.bold: true
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignVCenter
                                spacing: 2

                                Text {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: String(manageRow.modelData.displayName)
                                    color: root.theme.foreground
                                    font.pixelSize: Math.max(12, root.theme.textSize)
                                    font.bold: manageRow.isChecked
                                    elide: Text.ElideRight
                                }

                                Text {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: manageRow.modelData.inProfile ? (manageRow.isChecked ? qsTr("In profile · %1 saved bindings").arg(manageRow.modelData.bindingCount) : qsTr("Will be removed (%1 saved bindings)").arg(manageRow.modelData.bindingCount)) : qsTr("Available discovered device")
                                    color: (!manageRow.isChecked && manageRow.modelData.inProfile) ? root.theme.orange : root.theme.muted
                                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                    elide: Text.ElideRight
                                }
                            }

                            StatusBadge {
                                Layout.alignment: Qt.AlignVCenter
                                visible: !Boolean(manageRow.modelData.connected)
                                theme: root.theme
                                text: qsTr("Offline")
                                toneColor: root.theme.orange
                            }

                            StatusBadge {
                                Layout.alignment: Qt.AlignVCenter
                                theme: root.theme
                                text: Boolean(manageRow.modelData.isGeneric) ? qsTr("Generic") : qsTr("Mapped")
                                toneColor: root.theme.border
                                textColor: root.theme.muted
                                fillColor: root.theme.surface
                                boldText: false
                            }
                        }
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: root.selectedDeviceIds.length <= 1 ? qsTr("At least 1 device is required in a profile.") : qsTr("Existing bindings for kept devices are preserved.")
            color: root.theme.muted
            font.pixelSize: Math.max(10, root.theme.textSize - 1)
            wrapMode: Text.Wrap
        }
    }

    footer: Item {
        implicitHeight: footerRow.implicitHeight + 24

        RowLayout {
            id: footerRow
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.rightMargin: 18
            spacing: 10

            ThemedButton {
                objectName: "cancelManageDevicesButton"
                theme: root.theme
                idleColor: root.theme.background
                minWidth: 108
                text: qsTr("Cancel")
                onClicked: root.reject()
            }

            ThemedButton {
                objectName: "confirmManageDevicesButton"
                theme: root.theme
                idleColor: root.theme.background
                minWidth: 108
                text: qsTr("Save devices")
                highlighted: true
                enabled: root.canSave
                onClicked: root.submit()
            }
        }
    }
}
