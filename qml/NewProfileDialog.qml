pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import XKeys

ThemedDialog {
    id: root

    required property Controller controller

    property var selectedDeviceIds: []
    property string pendingPreselectDeviceId: ""

    readonly property bool canSubmit: root.controller.connected && profileNameInput.text.trim().length > 0 && selectedDeviceIds.length >= 1 && selectedDeviceIds.length <= 8 && !controller.pending

    objectName: "newProfileDialog"
    title: qsTr("New blank profile")
    width: Math.min(parent ? parent.width - 48 : 480, 480)

    function openForDevice(deviceId: string): void {
        root.pendingPreselectDeviceId = deviceId;
        root.open();
    }

    function isSelected(deviceId: string): bool {
        return root.selectedDeviceIds.indexOf(deviceId) >= 0;
    }

    function toggleDevice(deviceId: string): void {
        const next = root.selectedDeviceIds.slice();
        const idx = next.indexOf(deviceId);
        if (idx >= 0) {
            next.splice(idx, 1);
        } else {
            if (next.length >= 8)
                return;
            next.push(deviceId);
        }
        root.selectedDeviceIds = next;
    }

    function initializeSelection(): void {
        const devices = root.controller.availableDevicesForPicker;
        const targetId = root.pendingPreselectDeviceId;
        root.pendingPreselectDeviceId = "";

        if (targetId.length > 0) {
            for (let i = 0; i < devices.length; ++i) {
                if (String(devices[i].deviceId) === targetId) {
                    root.selectedDeviceIds = [targetId];
                    return;
                }
            }
        }
        root.selectedDeviceIds = [];
    }

    function submit(): void {
        if (!root.canSubmit)
            return;
        const name = profileNameInput.text.trim();
        const ids = root.selectedDeviceIds.slice();
        root.accept();
        root.controller.createProfileForDevices(name, ids);
    }

    Connections {
        target: root.controller
        function onConnectionChanged(): void {
            if (root.visible && !root.controller.connected)
                root.close();
        }
        function onDevicesChanged(): void {
            if (!root.visible)
                return;
            const available = root.controller.availableDevicesForPicker;
            const validIds = {};
            for (let i = 0; i < available.length; ++i)
                validIds[String(available[i].deviceId)] = true;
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

    function accessColor(access: string): color {
        if (access === "ready")
            return root.theme.green;
        if (access === "partialAccess")
            return root.theme.yellow;
        return root.theme.orange;
    }

    function scrollSelectedIntoView(): void {
        if (root.selectedDeviceIds.length === 0)
            return;
        const targetId = String(root.selectedDeviceIds[0]);
        for (let i = 0; i < deviceRepeater.count; ++i) {
            const item = deviceRepeater.itemAt(i);
            if (!item || String(item.objectName) !== ("newProfileDeviceCheck-" + targetId))
                continue;
            const flick = deviceScroll.contentItem as Flickable;
            if (!flick || flick.contentHeight <= flick.height)
                return;
            const itemTop = item.y;
            const itemBottom = item.y + item.height;
            if (itemTop < flick.contentY) {
                flick.contentY = Math.max(0, itemTop - 4);
            } else if (itemBottom > flick.contentY + flick.height) {
                flick.contentY = Math.min(flick.contentHeight - flick.height, itemBottom - flick.height + 4);
            }
            return;
        }
    }

    onAboutToShow: {
        profileNameInput.text = "";
        root.initializeSelection();
    }

    onOpened: {
        profileNameInput.forceActiveFocus();
        Qt.callLater(root.scrollSelectedIntoView);
    }

    contentItem: ColumnLayout {
        spacing: 10

        Text {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: qsTr("PROFILE NAME")
            color: root.theme.muted
            font.pixelSize: Math.max(10, root.theme.textSize - 1)
            font.letterSpacing: 0.8
        }

        TextField {
            id: profileNameInput
            objectName: "newProfileNameInput"
            Layout.fillWidth: true
            implicitHeight: 38
            maximumLength: 80
            color: root.theme.foreground
            verticalAlignment: TextInput.AlignVCenter
            leftPadding: 10
            rightPadding: 10
            topPadding: 0
            bottomPadding: 0
            background: Rectangle {
                color: root.theme.background
                border.color: profileNameInput.activeFocus ? root.theme.accent : root.theme.border
                border.width: profileNameInput.activeFocus ? 2 : 1
                radius: Math.min(4, root.theme.radius)

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    visible: profileNameInput.text.length === 0 && profileNameInput.preeditText.length === 0
                    textFormat: Text.PlainText
                    text: qsTr("e.g. Warcraft")
                    color: root.theme.muted
                    font: profileNameInput.font
                    elide: Text.ElideRight
                }
            }
            onAccepted: root.submit()
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: qsTr("DEVICES")
                color: root.theme.muted
                font.pixelSize: Math.max(10, root.theme.textSize - 1)
                font.letterSpacing: 0.8
            }

            Text {
                objectName: "newProfileDeviceCountLabel"
                textFormat: Text.PlainText
                text: qsTr("%1 / 8 selected").arg(root.selectedDeviceIds.length)
                color: root.theme.muted
                font.pixelSize: Math.max(10, root.theme.textSize - 1)
            }
        }

        ScrollView {
            id: deviceScroll
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(280, Math.max(96, deviceChecklist.implicitHeight + 4))
            clip: true
            contentWidth: availableWidth
            rightPadding: ScrollBar.vertical.size < 1.0 ? 12 : 0
            ScrollBar.vertical.policy: ScrollBar.AsNeeded

            ColumnLayout {
                id: deviceChecklist
                objectName: "newProfileDeviceList"
                width: deviceScroll.availableWidth
                spacing: 8

                Repeater {
                    id: deviceRepeater
                    model: root.controller.availableDevicesForPicker

                    Button {
                        id: deviceRow

                        required property var modelData
                        required property int index

                        readonly property string devId: String(modelData.deviceId)
                        readonly property bool isChecked: root.isSelected(devId)
                        readonly property bool atLimit: !isChecked && root.selectedDeviceIds.length >= 8

                        objectName: "newProfileDeviceCheck-" + devId
                        Layout.fillWidth: true
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        leftPadding: 12
                        rightPadding: 12
                        topPadding: 10
                        bottomPadding: 10
                        implicitHeight: Math.max(54, rowContent.implicitHeight + topPadding + bottomPadding)
                        checkable: true
                        checked: isChecked
                        enabled: !atLimit
                        focusPolicy: Qt.StrongFocus
                        Accessible.name: String(modelData.displayName) + (isChecked ? ", selected" : ", not selected")
                        onClicked: {
                            root.toggleDevice(deviceRow.devId);
                            checked = Qt.binding(() => deviceRow.isChecked);
                        }

                        background: Rectangle {
                            color: deviceRow.isChecked ? Qt.alpha(root.theme.accent, root.theme.light ? 0.14 : 0.16) : (deviceRow.hovered ? root.theme.surfaceHover : root.theme.background)
                            border.color: deviceRow.activeFocus ? root.theme.foreground : (deviceRow.isChecked ? root.theme.accent : root.theme.border)
                            border.width: (deviceRow.activeFocus || deviceRow.isChecked) ? 2 : 1
                            radius: Math.min(4, root.theme.radius)
                            opacity: deviceRow.enabled ? 1.0 : 0.5
                        }

                        contentItem: RowLayout {
                            id: rowContent
                            spacing: 12

                            Rectangle {
                                Layout.alignment: Qt.AlignVCenter
                                implicitWidth: 18
                                implicitHeight: 18
                                radius: Math.min(3, root.theme.radius)
                                color: deviceRow.isChecked ? root.theme.accent : "transparent"
                                border.color: deviceRow.isChecked ? root.theme.accent : root.theme.border
                                border.width: 1

                                Text {
                                    anchors.centerIn: parent
                                    visible: deviceRow.isChecked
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
                                    text: String(deviceRow.modelData.displayName)
                                    color: root.theme.foreground
                                    font.pixelSize: Math.max(12, root.theme.textSize)
                                    font.bold: deviceRow.isChecked
                                    elide: Text.ElideRight
                                }

                                Text {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: qsTr("%1 · %2").arg(String(deviceRow.modelData.classLabel)).arg(String(deviceRow.modelData.transportLabel))
                                    color: root.theme.muted
                                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                    elide: Text.ElideRight
                                }
                            }

                            StatusBadge {
                                Layout.alignment: Qt.AlignVCenter
                                theme: root.theme
                                text: String(deviceRow.modelData.accessLabel)
                                toneColor: root.accessColor(String(deviceRow.modelData.access))
                            }
                        }
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: root.selectedDeviceIds.length >= 8 ? qsTr("Maximum of 8 devices per profile reached.") : qsTr("Select 1 device for a direct workspace, or 2–8 for a tabbed multi-device workspace.")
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
                objectName: "cancelCreateProfileButton"
                theme: root.theme
                idleColor: root.theme.background
                text: qsTr("Cancel")
                onClicked: root.reject()
            }

            ThemedButton {
                objectName: "confirmCreateProfileButton"
                theme: root.theme
                idleColor: root.theme.background
                text: qsTr("Create")
                highlighted: true
                enabled: root.canSubmit
                onClicked: root.submit()
            }
        }
    }
}
