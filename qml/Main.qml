pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import XKeys

ApplicationWindow {
    id: root

    required property Controller controller
    required property Theme theme

    readonly property bool bindingTransaction: controller.recordingBusy || controller.recordingState === "Draft" || controller.recordingState === "Saving"
    readonly property bool onTitleScreen: controller.currentView === "title"
    readonly property bool inWorkspace: controller.currentView === "workspace"
    readonly property bool showWorkspace: controller.connected && inWorkspace && (controller.hasProfile || controller.activeProfileId.length > 0)

    onActiveChanged: controller.setWindowActive(active && visible)
    onVisibleChanged: controller.setWindowActive(active && visible)
    onClosing: controller.cancelDraft()

    objectName: "mainWindow"
    visible: true
    title: root.controller.liveMode ? qsTr("xkeys") : qsTr("Xkeys Demo")
    width: 1120
    height: 820
    minimumWidth: 880
    minimumHeight: 680
    color: root.theme.background

    Material.theme: root.theme.light ? Material.Light : Material.Dark
    Material.accent: root.theme.accent
    Material.background: root.theme.background
    Material.foreground: root.theme.foreground

    function controlName(id: string): string {
        return id.length > 0 ? controller.friendlyControlName(id) : "";
    }
    function profileIndex(): int {
        for (let index = 0; index < controller.profiles.length; ++index) {
            if (controller.profiles[index].id === controller.selectedProfileId)
                return index;
        }
        return -1;
    }
    function bannerText(): string {
        if (!controller.connected)
            return "";
        if (controller.liveMode) {
            if (controller.mode === "Active")
                return qsTr("Active: %1 · Layer %2 · Emitting shortcuts").arg(controller.activeProfileName).arg(controller.activeLayer);
            if (controller.mode === "Test")
                return qsTr("Testing: %1 · Layer %2 · Output off").arg(controller.activeProfileName).arg(controller.activeLayer);
            if (controller.mode === "Suppressed")
                return controller.modeReason.length > 0 ? controller.modeReason : qsTr("Suppressed: %1 · Resume Test or Deactivate").arg(controller.activeProfileName);
            if (controller.mode === "Fault")
                return controller.modeReason.length > 0 ? qsTr("Fault: %1").arg(controller.modeReason) : qsTr("Device fault");
            if (controller.editing)
                return controller.modeReason.length > 0 ? qsTr("Editing %1 · %2").arg(controller.selectedProfileName).arg(controller.modeReason) : qsTr("Editing %1 · output off").arg(controller.selectedProfileName);
            if (controller.mode === "Edit")
                return qsTr("Another editor is editing");
            if (!controller.hasProfile && controller.activeProfileId.length === 0)
                return "";
            return controller.modeReason.length > 0 ? controller.modeReason : qsTr("Inactive (factory pad)");
        }
        if (controller.activeProfileId.length > 0)
            return qsTr("Active demo: %1 · Layer %2").arg(controller.activeProfileName).arg(controller.activeLayer);
        if (controller.editing)
            return qsTr("Editing %1 · output off").arg(controller.selectedProfileName);
        if (controller.mode === "Edit")
            return qsTr("Another editor is editing");
        return "";
    }
    function guidanceText(): string {
        if (!controller.connected)
            return controller.liveMode ? qsTr("Start service to reconnect.") : qsTr("Start demo to reconnect.");
        if (controller.previewing) {
            if (controller.liveMode)
                return qsTr("Previewing %1 · Layer %2 · read only. Choose Activate, Test, or Edit explicitly.").arg(controller.selectedProfileName).arg(controller.editLayer);
            return qsTr("Previewing %1 · Layer %2 · read only. Choose Edit to change bindings or Activate to use this profile.").arg(controller.selectedProfileName).arg(controller.editLayer);
        }
        if (controller.editing) {
            if (controller.selectedDeviceIsGeneric)
                return qsTr("Layer %1: select or add a control for %2, click Start recording, then press the shortcut on your keyboard. Save or Cancel explicitly.").arg(controller.editLayer).arg(controller.selectedDeviceDisplayName);
            return controller.liveMode ? qsTr("Layer %1: click a control or press it on the Tartarus, click Start recording, then press the shortcut on your keyboard. Save or Cancel explicitly.").arg(controller.editLayer) : qsTr("Layer %1: select a button and recording device, click Start recording, then press the shortcut when ready. Save or Cancel explicitly.").arg(controller.editLayer);
        }
        if (controller.liveMode) {
            if (controller.mode === "Active")
                return qsTr("Mappings are active on the Tartarus and continue if you close this window. Click Deactivate to restore factory behaviour.");
            if (controller.mode === "Test")
                return qsTr("Press physical controls on the Tartarus. Factory input is suppressed and no shortcuts are emitted.");
            if (controller.mode === "Suppressed")
                return qsTr("The pad remains grabbed and suppressed. Click Resume Test, Activate, or Deactivate to restore factory behaviour.");
            if (controller.mode === "Fault")
                return qsTr("Waiting for the Tartarus to reconnect with all controls released, or click Deactivate to stop.");
            return qsTr("Create or choose a profile, then explicitly Activate, Test, or Edit.");
        }
        if (controller.mode === "Active")
            return qsTr("Filled controls are held. The result and transitions come from the running demo.");
        return qsTr("Create or choose a profile, then explicitly Activate or Edit. New profiles have two blank layers.");
    }

    component AppText: Text {
        textFormat: Text.PlainText
        color: root.theme.foreground
        font.pixelSize: Math.max(11, root.theme.textSize + 1)
        wrapMode: Text.Wrap
    }
    component ActionButton: ThemedButton {
        theme: root.theme
        minWidth: 88
    }
    component AppDialog: ThemedDialog {
        id: appDialog

        theme: root.theme
        footer: DialogButtonBox {
            standardButtons: Dialog.Ok | Dialog.Cancel
            padding: 14
            spacing: 10
            background: Rectangle {
                color: "transparent"
            }
            delegate: ActionButton {}
            onAccepted: appDialog.accept()
            onRejected: appDialog.reject()
        }
    }

    TitleScreen {
        anchors.fill: parent
        z: 10
        visible: root.onTitleScreen
        controller: root.controller
        theme: root.theme
    }

    ColumnLayout {
        id: windowContent

        anchors.fill: parent
        anchors.margins: 22
        visible: !root.onTitleScreen
        spacing: 12
        ToolTip.toolTip.contentItem: Item {
            implicitWidth: Math.min(tipMetrics.advanceWidth + 4, 320)
            implicitHeight: tipText.implicitHeight

            TextMetrics {
                id: tipMetrics
                font: tipText.font
                text: tipText.text
            }
            Text {
                id: tipText
                width: parent.width
                textFormat: Text.PlainText
                text: windowContent.ToolTip.toolTip.text
                color: root.theme.foreground
                font.pixelSize: Math.max(11, root.theme.textSize)
                wrapMode: Text.Wrap
            }
        }
        ToolTip.toolTip.background: Rectangle {
            color: root.theme.surface
            border.color: root.theme.border
            radius: Math.min(4, root.theme.radius)
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            AppText {
                text: "xkeys"
                font.pixelSize: Math.max(22, root.theme.textSize + 14)
                font.bold: true
                color: root.theme.foreground
            }

            ActionButton {
                objectName: "navDevicesButton"
                text: qsTr("Devices")
                highlighted: root.controller.currentView === "devices" || root.controller.currentView === "deviceProfiles"
                enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                onClicked: root.controller.showDevices()
            }

            ActionButton {
                objectName: "navProfilesButton"
                text: qsTr("Profiles")
                highlighted: root.controller.currentView === "profiles"
                enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                onClicked: root.controller.showProfiles()
            }

            AppText {
                text: root.controller.liveMode ? qsTr("PHYSICAL") : (root.controller.recordingAvailable ? qsTr("DEMO · RECORDING") : qsTr("DEMO"))
                color: root.controller.liveMode && root.controller.mode === "Active" ? root.theme.green : root.theme.accent
                font.pixelSize: Math.max(10, root.theme.textSize - 1)
                font.letterSpacing: 1
            }

            Item {
                Layout.fillWidth: true
            }

            Rectangle {
                implicitWidth: 8
                implicitHeight: 8
                radius: 4
                color: root.controller.connected ? root.theme.green : root.theme.orange
            }

            AppText {
                objectName: "connectionStatus"
                text: root.controller.connected ? qsTr("Connected") : root.controller.statusText
                color: root.controller.connected ? root.theme.muted : root.theme.orange
            }
        }

        Rectangle {
            objectName: "globalActiveBanner"
            Layout.fillWidth: true
            visible: root.controller.connected && root.controller.activeProfileId.length > 0 && !root.inWorkspace
            implicitHeight: globalBannerRow.implicitHeight + 16
            color: root.theme.surface
            border.color: root.controller.mode === "Fault" ? root.theme.orange : (root.controller.mode === "Suppressed" ? root.theme.yellow : root.theme.green)
            border.width: 1
            radius: Math.min(4, root.theme.radius)

            RowLayout {
                id: globalBannerRow
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                anchors.topMargin: 8
                anchors.bottomMargin: 8
                spacing: 10

                AppText {
                    Layout.fillWidth: true
                    text: root.bannerText()
                    color: root.controller.mode === "Fault" ? root.theme.orange : (root.controller.mode === "Suppressed" ? root.theme.yellow : root.theme.green)
                    font.bold: true
                    elide: Text.ElideRight
                }

                ActionButton {
                    objectName: "openActiveProfileButton"
                    text: qsTr("Open active")
                    enabled: !root.controller.pending && !root.bindingTransaction
                    onClicked: root.controller.openProfile(root.controller.activeProfileId)
                }

                ActionButton {
                    objectName: "bannerDeactivateButton"
                    text: qsTr("Deactivate")
                    enabled: root.controller.mode !== "Inactive" && !root.controller.pending && !root.bindingTransaction
                    onClicked: root.controller.deactivate()
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            Rectangle {
                objectName: "disconnectedCard"
                anchors.centerIn: parent
                visible: !root.controller.connected && root.controller.statusText === "Disconnected"
                width: Math.min(parent.width - 40, 480)
                implicitHeight: disconnectedColumn.implicitHeight + 44
                color: root.theme.surface
                border.color: root.theme.border
                radius: root.theme.radius

                ColumnLayout {
                    id: disconnectedColumn
                    anchors.fill: parent
                    anchors.margins: 22
                    spacing: 12

                    AppText {
                        Layout.fillWidth: true
                        text: root.controller.liveMode ? qsTr("Background service is not running") : qsTr("Demo service is not running")
                        font.pixelSize: Math.max(16, root.theme.textSize + 5)
                        font.bold: true
                        color: root.theme.foreground
                    }
                    AppText {
                        Layout.fillWidth: true
                        text: root.controller.liveMode ? qsTr("Start the service to manage profiles, test the Tartarus, or activate mappings.") : qsTr("Start the demo service to test profiles and simulated controls.")
                        color: root.theme.muted
                    }
                    ActionButton {
                        objectName: "reconnectButton"
                        text: root.controller.liveMode ? qsTr("Start service") : qsTr("Start demo")
                        highlighted: true
                        enabled: !root.controller.pending
                        onClicked: root.controller.reconnectService()
                    }
                }
            }

            DevicesView {
                anchors.fill: parent
                visible: root.controller.connected && root.controller.currentView === "devices"
                controller: root.controller
                theme: root.theme
                navigationLocked: root.bindingTransaction
            }

            DeviceProfilesView {
                anchors.fill: parent
                visible: root.controller.connected && root.controller.currentView === "deviceProfiles"
                controller: root.controller
                theme: root.theme
                navigationLocked: root.bindingTransaction
                onRequestNewProfile: deviceId => newProfileDialog.openForDevice(deviceId)
            }

            ProfilesView {
                anchors.fill: parent
                visible: root.controller.connected && root.controller.currentView === "profiles"
                controller: root.controller
                theme: root.theme
                navigationLocked: root.bindingTransaction
                onRequestNewProfile: newProfileDialog.open()
            }

            ColumnLayout {
                objectName: "workspaceView"
                anchors.fill: parent
                visible: root.controller.connected && root.inWorkspace
                spacing: 12

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    ComboBox {
                        id: profileSelector
                        objectName: "profileSelector"
                        Layout.fillWidth: true
                        implicitHeight: 38
                        model: root.controller.profiles
                        textRole: "name"
                        valueRole: "id"
                        currentIndex: root.profileIndex()
                        displayText: currentIndex < 0 ? qsTr("Choose a profile") : currentText
                        enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                        onActivated: root.controller.selectProfile(currentValue)
                        background: Rectangle {
                            color: root.theme.surface
                            border.color: profileSelector.activeFocus ? root.theme.accent : root.theme.border
                            border.width: profileSelector.activeFocus ? 2 : 1
                            radius: Math.min(4, root.theme.radius)
                        }
                        contentItem: Text {
                            textFormat: Text.PlainText
                            text: profileSelector.displayText
                            color: root.theme.foreground
                            verticalAlignment: Text.AlignVCenter
                            leftPadding: 10
                            rightPadding: profileSelector.indicator.width + 8
                            elide: Text.ElideRight
                        }
                        delegate: ItemDelegate {
                            id: profileDelegate

                            required property var modelData
                            required property int index

                            width: profileSelector.width
                            highlighted: profileSelector.highlightedIndex === index
                            contentItem: Text {
                                textFormat: Text.PlainText
                                text: profileDelegate.modelData.name
                                color: root.theme.foreground
                                elide: Text.ElideRight
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                    }
                    ActionButton {
                        objectName: "newProfileButton"
                        text: qsTr("New profile")
                        enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                        onClicked: newProfileDialog.open()
                    }
                    ActionButton {
                        text: qsTr("Rename")
                        enabled: root.controller.hasProfile && root.controller.connected && !root.controller.pending && !root.bindingTransaction
                        onClicked: renameDialog.open()
                    }
                    ActionButton {
                        objectName: "deleteProfileButton"
                        text: qsTr("Delete")
                        enabled: root.controller.hasProfile && root.controller.connected && !root.controller.pending && !root.bindingTransaction
                        onClicked: deleteDialog.open()
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    ActionButton {
                        objectName: "activateButton"
                        text: qsTr("Activate")
                        highlighted: root.controller.mode === "Active"
                        enabled: root.controller.hasProfile && root.controller.connected && !root.controller.pending && !root.bindingTransaction
                        onClicked: root.controller.activateSelected()
                    }
                    ActionButton {
                        objectName: "testButton"
                        visible: root.controller.liveMode
                        text: qsTr("Test")
                        highlighted: root.controller.mode === "Test"
                        enabled: root.controller.hasProfile && root.controller.connected && !root.controller.pending && !root.bindingTransaction
                        onClicked: root.controller.enterTestSelected()
                    }
                    ActionButton {
                        objectName: "resumeTestButton"
                        visible: root.controller.liveMode && (root.controller.mode === "Suppressed" || root.controller.mode === "Fault")
                        text: qsTr("Resume Test")
                        enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                        onClicked: root.controller.resumeTest()
                    }
                    ActionButton {
                        objectName: "editProfileButton"
                        text: qsTr("Edit")
                        highlighted: root.controller.editing
                        enabled: root.controller.hasProfile && root.controller.connected && !root.controller.pending && !root.bindingTransaction && !root.controller.editing
                        onClicked: root.controller.editSelected()
                    }
                    ActionButton {
                        objectName: "deactivateButton"
                        text: qsTr("Deactivate")
                        enabled: root.controller.mode !== "Inactive" && root.controller.connected && !root.controller.pending && !root.bindingTransaction
                        onClicked: root.controller.deactivate()
                    }
                    AppText {
                        objectName: "activeProfileBanner"
                        Layout.fillWidth: true
                        text: root.bannerText()
                        color: root.controller.mode === "Fault" ? root.theme.orange : (root.controller.mode === "Suppressed" ? root.theme.yellow : (root.controller.activeProfileId.length > 0 ? root.theme.green : root.theme.muted))
                        horizontalAlignment: Text.AlignRight
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: !root.controller.liveMode && root.controller.connected && root.controller.mode === "Active" && !root.controller.previewing
                    spacing: 10
                    CheckBox {
                        id: holdMode
                        objectName: "holdMode"
                        text: qsTr("Hold controls")
                        enabled: !root.controller.pending
                        contentItem: Text {
                            leftPadding: holdMode.indicator && !holdMode.mirrored ? holdMode.indicator.width + holdMode.spacing : 0
                            rightPadding: holdMode.indicator && holdMode.mirrored ? holdMode.indicator.width + holdMode.spacing : 0
                            textFormat: Text.PlainText
                            text: holdMode.text
                            font: holdMode.font
                            color: holdMode.enabled ? root.theme.foreground : root.theme.muted
                            verticalAlignment: Text.AlignVCenter
                        }
                        onClicked: {
                            if (!checked && root.controller.heldControls.length > 0)
                                root.controller.releaseAll();
                        }
                    }
                    AppText {
                        Layout.fillWidth: true
                        text: holdMode.checked ? qsTr("Click to press and hold; click again to release. Wheel arrows always tap.") : qsTr("Click a control to tap its binding.")
                        color: root.theme.muted
                    }
                    ActionButton {
                        objectName: "releaseAllButton"
                        text: qsTr("Release all")
                        enabled: root.controller.heldControls.length > 0 && !root.controller.pending
                        onClicked: root.controller.releaseAll()
                    }
                }

                Flow {
                    objectName: "deviceTabBar"
                    Layout.fillWidth: true
                    visible: root.showWorkspace && root.controller.selectedProfileDevices.length > 1
                    spacing: 8

                    Repeater {
                        model: root.controller.selectedProfileDevices

                        Button {
                            id: deviceTab

                            required property var modelData
                            required property int index

                            readonly property string tabDeviceId: String(modelData.deviceId)
                            readonly property bool activeTab: root.controller.activeDeviceTabId === tabDeviceId
                            readonly property bool isConnected: Boolean(modelData.connected)

                            objectName: "deviceTab-" + tabDeviceId
                            highlighted: activeTab
                            enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                            topPadding: 6
                            bottomPadding: 6
                            leftPadding: 12
                            rightPadding: 12
                            focusPolicy: Qt.StrongFocus
                            Accessible.name: String(modelData.displayName) + (isConnected ? "" : ", Offline")
                            onClicked: root.controller.setActiveDeviceTab(deviceTab.tabDeviceId)

                            background: Rectangle {
                                implicitHeight: 34
                                color: deviceTab.activeTab ? root.theme.accent : (deviceTab.down ? root.theme.selection : (deviceTab.hovered ? root.theme.surfaceHover : root.theme.surface))
                                border.color: deviceTab.activeFocus ? root.theme.foreground : (deviceTab.activeTab ? root.theme.accent : root.theme.border)
                                border.width: (deviceTab.activeFocus || deviceTab.activeTab) ? 2 : 1
                                radius: Math.min(4, root.theme.radius)
                                opacity: (deviceTab.enabled || deviceTab.activeTab) ? 1.0 : 0.45
                            }

                            contentItem: RowLayout {
                                spacing: 6

                                Text {
                                    Layout.maximumWidth: 200
                                    textFormat: Text.PlainText
                                    text: String(deviceTab.modelData.displayName)
                                    color: deviceTab.activeTab ? root.theme.accentForeground : (!deviceTab.enabled ? root.theme.muted : root.theme.foreground)
                                    font.pixelSize: Math.max(11, root.theme.textSize)
                                    font.bold: deviceTab.activeTab
                                    elide: Text.ElideRight
                                }

                                Rectangle {
                                    objectName: "deviceTabOffline-" + deviceTab.tabDeviceId
                                    visible: !deviceTab.isConnected
                                    implicitWidth: tabOfflineLabel.implicitWidth + 8
                                    implicitHeight: tabOfflineLabel.implicitHeight + 4
                                    radius: Math.min(4, root.theme.radius)
                                    color: deviceTab.activeTab ? Qt.alpha(root.theme.accentForeground, 0.2) : Qt.alpha(root.theme.orange, root.theme.light ? 0.16 : 0.18)
                                    border.color: deviceTab.activeTab ? root.theme.accentForeground : root.theme.orange
                                    border.width: 1

                                    Text {
                                        id: tabOfflineLabel
                                        anchors.centerIn: parent
                                        textFormat: Text.PlainText
                                        text: qsTr("Offline")
                                        color: deviceTab.activeTab ? root.theme.accentForeground : root.theme.orange
                                        font.pixelSize: Math.max(9, root.theme.textSize - 2)
                                        font.bold: true
                                    }
                                }
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: root.controller.editing || root.controller.previewing
                    spacing: 10
                    AppText {
                        text: root.controller.previewing ? qsTr("Preview layer") : qsTr("Edit layer")
                        color: root.theme.muted
                    }
                    ActionButton {
                        objectName: "editLayerOneButton"
                        text: qsTr("Layer 1")
                        highlighted: root.controller.editLayer === 1
                        enabled: !root.controller.pending && !root.controller.recordingBusy && root.controller.recordingState !== "Saving"
                        onClicked: root.controller.setEditLayer(1)
                    }
                    ActionButton {
                        objectName: "editLayerTwoButton"
                        text: qsTr("Layer 2")
                        highlighted: root.controller.editLayer === 2
                        enabled: !root.controller.pending && !root.controller.recordingBusy && root.controller.recordingState !== "Saving"
                        onClicked: root.controller.setEditLayer(2)
                    }
                    CheckBox {
                        id: thumbLayerCheckbox
                        objectName: "thumbLayerCheckbox"
                        visible: root.controller.editing && root.controller.selectedDeviceSupportsThumbLayer
                        text: qsTr("Hold thumb for Layer 2")
                        checked: root.controller.thumbLayer
                        enabled: !root.controller.pending && !root.bindingTransaction
                        contentItem: Text {
                            leftPadding: thumbLayerCheckbox.indicator && !thumbLayerCheckbox.mirrored ? thumbLayerCheckbox.indicator.width + thumbLayerCheckbox.spacing : 0
                            rightPadding: thumbLayerCheckbox.indicator && thumbLayerCheckbox.mirrored ? thumbLayerCheckbox.indicator.width + thumbLayerCheckbox.spacing : 0
                            textFormat: Text.PlainText
                            text: thumbLayerCheckbox.text
                            font: thumbLayerCheckbox.font
                            color: thumbLayerCheckbox.enabled ? root.theme.foreground : root.theme.muted
                            verticalAlignment: Text.AlignVCenter
                        }
                        onClicked: {
                            root.controller.setThumbLayer(checked);
                            checked = Qt.binding(() => root.controller.thumbLayer);
                        }
                    }
                    AppText {
                        Layout.fillWidth: true
                        visible: root.controller.editing
                        text: root.controller.recordingState === "Draft" ? qsTr("Switching layers discards this unsaved draft.") : (!root.controller.selectedDeviceSupportsThumbLayer ? qsTr("Per-device layers · Generic controls.") : (!root.controller.thumbLayer ? qsTr("Enable the thumb control to use Layer 2 during playback.") : qsTr("The thumb switches layers; it does not send a shortcut.")))
                        color: root.theme.muted
                    }
                    ActionButton {
                        objectName: "manageDevicesButton"
                        visible: root.controller.editing
                        text: qsTr("Manage devices")
                        enabled: !root.controller.pending && !root.bindingTransaction
                        onClicked: manageDevicesDialog.open()
                    }
                }

                AppText {
                    Layout.fillWidth: true
                    objectName: "profileGuidance"
                    visible: root.showWorkspace
                    text: root.guidanceText()
                    color: root.theme.muted
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    Rectangle {
                        objectName: "emptyStateCard"
                        anchors.centerIn: parent
                        visible: root.controller.connected && !root.showWorkspace
                        width: Math.min(parent.width - 40, 480)
                        implicitHeight: emptyStateColumn.implicitHeight + 44
                        color: root.theme.surface
                        border.color: root.theme.border
                        radius: root.theme.radius

                        ColumnLayout {
                            id: emptyStateColumn
                            anchors.fill: parent
                            anchors.margins: 22
                            spacing: 12

                            AppText {
                                Layout.fillWidth: true
                                text: root.controller.profiles.length > 0 ? qsTr("Select a profile to inspect or edit") : qsTr("Create your first profile")
                                font.pixelSize: Math.max(16, root.theme.textSize + 5)
                                font.bold: true
                                color: root.theme.foreground
                            }
                            AppText {
                                Layout.fillWidth: true
                                text: root.controller.profiles.length > 0 ? qsTr("Choose a saved profile above, then explicitly Activate, Test, or Edit it. Opening the editor never activates mappings.") : qsTr("New profiles start with two blank layers. Nothing is grabbed or emitted until you explicitly choose Edit, Test, or Activate.")
                                color: root.theme.muted
                            }
                            ActionButton {
                                visible: root.controller.profiles.length === 0
                                text: qsTr("New profile")
                                highlighted: true
                                enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                                onClicked: newProfileDialog.open()
                            }
                        }
                    }

                    RowLayout {
                        anchors.fill: parent
                        visible: root.showWorkspace
                        spacing: 22
                        Keypad {
                            objectName: "keypad"
                            visible: !root.controller.selectedDeviceIsGeneric
                            theme: root.theme
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.maximumHeight: 420
                            Layout.alignment: Qt.AlignVCenter
                            controls: root.controller.controls
                            selectedControl: root.controller.connected && !root.controller.previewing ? root.controller.selectedControl : ""
                            heldControls: root.controller.previewing ? [] : root.controller.heldControls
                            controlLabels: root.controller.controlLabels
                            controlActionLabels: root.controller.controlActionLabels
                            editing: root.controller.editing
                            ready: root.controller.connected && !root.controller.pending && !root.bindingTransaction && (root.controller.editing || ((root.controller.mode === "Active" || root.controller.mode === "Test") && !root.controller.previewing))
                            onControlPressed: controlId => {
                                if (root.controller.editing)
                                    root.controller.selectControl(controlId);
                                else if (!root.controller.liveMode)
                                    root.controller.simulate(controlId, holdMode.checked);
                            }
                        }
                        GenericControlList {
                            visible: root.controller.selectedDeviceIsGeneric
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumWidth: 300
                            controller: root.controller
                            theme: root.theme
                            bindingTransaction: root.bindingTransaction
                        }
                        ColumnLayout {
                            Layout.preferredWidth: root.controller.editing ? 350 : 240
                            Layout.minimumWidth: root.controller.editing ? 350 : 240
                            Layout.maximumWidth: root.controller.editing ? 350 : 240
                            Layout.fillHeight: root.controller.editing
                            Layout.alignment: Qt.AlignVCenter
                            spacing: 10
                            BindingEditor {
                                theme: root.theme
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.maximumHeight: 620
                                visible: root.controller.editing
                                controller: root.controller
                                targetName: root.controlName(root.controller.selectedControl)
                            }
                            Rectangle {
                                objectName: "profilePreviewCard"
                                visible: root.controller.previewing
                                Layout.fillWidth: true
                                color: root.theme.surface
                                border.color: root.theme.border
                                radius: root.theme.radius
                                implicitHeight: previewCardColumn.implicitHeight + 28
                                ColumnLayout {
                                    id: previewCardColumn
                                    anchors.fill: parent
                                    anchors.margins: 14
                                    spacing: 6
                                    AppText {
                                        text: qsTr("READ-ONLY PREVIEW")
                                        color: root.theme.muted
                                        font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                        font.letterSpacing: 1.2
                                    }
                                    AppText {
                                        objectName: "profilePreviewSummary"
                                        Layout.fillWidth: true
                                        text: !root.controller.selectedDeviceSupportsThumbLayer ? qsTr("Saved bindings · Layer %1\nGeneric control list (keyboard shortcuts only).").arg(root.controller.editLayer) : (root.controller.thumbLayer ? qsTr("Saved bindings · Layer %1\nThumb control: hold for Layer 2.").arg(root.controller.editLayer) : qsTr("Saved bindings · Layer %1\nThumb layer switching is off.").arg(root.controller.editLayer))
                                        color: root.theme.foreground
                                    }
                                }
                            }
                            Rectangle {
                                objectName: "activeLiveCard"
                                visible: root.controller.liveMode && root.controller.mode === "Active" && !root.controller.editing && !root.controller.previewing
                                Layout.fillWidth: true
                                color: root.theme.surface
                                border.color: root.theme.green
                                radius: root.theme.radius
                                implicitHeight: activeCardColumn.implicitHeight + 32
                                ColumnLayout {
                                    id: activeCardColumn
                                    anchors.fill: parent
                                    anchors.margins: 16
                                    spacing: 8
                                    AppText {
                                        text: qsTr("ACTIVE PROFILE")
                                        color: root.theme.green
                                        font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                        font.letterSpacing: 1.2
                                    }
                                    AppText {
                                        Layout.fillWidth: true
                                        text: root.controller.activeProfileName
                                        color: root.theme.foreground
                                        font.pixelSize: Math.max(15, root.theme.textSize + 5)
                                        font.bold: true
                                    }
                                    AppText {
                                        Layout.fillWidth: true
                                        text: qsTr("Layer %1 · Emitting shortcuts to focused window.").arg(root.controller.activeLayer)
                                        color: root.theme.foreground
                                    }
                                    AppText {
                                        Layout.fillWidth: true
                                        text: qsTr("Closing this window leaves active mappings running.")
                                        color: root.theme.muted
                                        font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                    }
                                }
                            }
                            TestPopup {
                                theme: root.theme
                                visible: !root.controller.editing && !root.controller.previewing && !(root.controller.liveMode && root.controller.mode === "Active")
                                Layout.fillWidth: true
                                controlId: root.controller.selectedControl
                                controlName: root.controlName(root.controller.selectedControl)
                                actionLabel: root.controller.actionLabel
                                bindingLabel: root.controller.bindingLabel
                                activeLayer: root.controller.selectedLayer
                                blank: root.controller.blank
                                connected: root.controller.connected
                                editing: root.controller.editing
                                physicalTest: root.controller.liveMode
                            }
                            AppText {
                                Layout.fillWidth: true
                                visible: !root.controller.editing && !root.controller.previewing
                                text: qsTr("Held output: %1").arg(root.controller.connected ? root.controller.heldOutputLabel : qsTr("None"))
                                color: root.theme.accent
                            }
                            AppText {
                                visible: !root.controller.editing && !root.controller.previewing && !root.controller.liveMode
                                text: qsTr("SIMULATED TRANSITIONS")
                                color: root.theme.muted
                                font.pixelSize: Math.max(10, root.theme.textSize - 2)
                                font.letterSpacing: 1
                            }
                            ScrollView {
                                visible: !root.controller.editing && !root.controller.previewing && !root.controller.liveMode
                                Layout.fillWidth: true
                                Layout.preferredHeight: 95
                                clip: true
                                contentWidth: availableWidth
                                TextArea {
                                    objectName: "outputEvents"
                                    readOnly: true
                                    text: root.controller.outputEvents.join("\n")
                                    wrapMode: TextEdit.Wrap
                                    color: root.theme.foreground
                                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                    background: Rectangle {
                                        color: root.theme.surface
                                        border.color: root.theme.border
                                        radius: Math.min(4, root.theme.radius)
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        AppText {
            objectName: "errorMessage"
            Layout.fillWidth: true
            visible: text.length > 0
            text: root.controller.visibleErrorText
            color: root.theme.orange
        }
        AppText {
            objectName: "themeStatus"
            Layout.fillWidth: true
            visible: root.theme.statusText.length > 0
            text: root.theme.statusText
            color: root.theme.muted
            font.pixelSize: Math.max(10, root.theme.textSize - 1)
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            AppText {
                Layout.fillWidth: true
                text: root.controller.liveMode ? qsTr("Live mode: Active emits shortcuts via xkeys virtual keyboard; Test suppresses input without injecting.") : (root.controller.recordingAvailable ? qsTr("Pad output is simulated. Recording captures only the chosen keyboard.") : qsTr("Simulation only. Your physical keypad is untouched."))
                color: root.theme.muted
                font.pixelSize: Math.max(10, root.theme.textSize - 1)
            }
            ActionButton {
                objectName: "stopButton"
                text: root.controller.liveMode ? qsTr("Stop service") : qsTr("Stop demo")
                enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                onClicked: root.controller.stopService()
            }
        }
    }

    Connections {
        target: root.controller
        function onConnectionChanged(): void {
            if (!root.controller.connected) {
                if (renameDialog.visible)
                    renameDialog.close();
                if (deleteDialog.visible)
                    deleteDialog.close();
            }
        }
        function onProfileChanged(): void {
            if (!root.controller.hasProfile) {
                if (renameDialog.visible)
                    renameDialog.close();
                if (deleteDialog.visible)
                    deleteDialog.close();
            }
        }
    }

    NewProfileDialog {
        id: newProfileDialog
        controller: root.controller
        theme: root.theme
    }
    ManageDevicesDialog {
        id: manageDevicesDialog
        controller: root.controller
        theme: root.theme
    }
    AppDialog {
        id: renameDialog
        title: qsTr("Rename profile")
        onOpened: {
            renameInput.text = root.controller.selectedProfileName;
            renameInput.forceActiveFocus();
        }
        onAccepted: root.controller.renameSelected(renameInput.text)
        TextField {
            id: renameInput
            onAccepted: renameDialog.accept()
            implicitWidth: 320
            maximumLength: 80
        }
    }
    AppDialog {
        id: deleteDialog
        objectName: "deleteProfileDialog"
        title: qsTr("Delete profile?")
        onAccepted: root.controller.deleteSelected()
        Item {
            implicitWidth: 320
            implicitHeight: deleteConfirmLabel.implicitHeight
            Label {
                id: deleteConfirmLabel
                textFormat: Text.PlainText
                width: parent.width
                text: qsTr("Delete “%1” and all its saved bindings?").arg(root.controller.selectedProfileName)
                wrapMode: Text.Wrap
            }
        }
    }
}
