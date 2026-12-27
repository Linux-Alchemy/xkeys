pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import XKeys

ApplicationWindow {
    id: root
    required property Controller controller
    readonly property bool bindingTransaction: controller.recordingBusy || controller.recordingState === "Draft" || controller.recordingState === "Saving"
    onActiveChanged: controller.setWindowActive(active && visible)
    onVisibleChanged: controller.setWindowActive(active && visible)
    onClosing: controller.cancelDraft()
    objectName: "mainWindow"
    visible: true
    title: root.controller.liveMode ? qsTr("xkeys") : qsTr("Xkeys Demo")
    width: 1180
    height: 880
    minimumWidth: 1000
    minimumHeight: 780
    color: "#141b23"

    function controlName(id: string): string {
        for (let index = 0; index < controller.controls.length; ++index) {
            const control = controller.controls[index];
            if (control.controlId === id)
                return id.startsWith("key") ? qsTr("Button %1").arg(control.label) : control.label;
        }
        return "";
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
            return qsTr("Disconnected");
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
            return controller.modeReason.length > 0 ? controller.modeReason : qsTr("Inactive (factory pad)");
        }
        if (controller.activeProfileId.length > 0)
            return qsTr("Active demo: %1 · Layer %2").arg(controller.activeProfileName).arg(controller.activeLayer);
        if (controller.editing)
            return qsTr("Editing %1 · output off").arg(controller.selectedProfileName);
        if (controller.mode === "Edit")
            return qsTr("Another editor is editing");
        return qsTr("No active demo profile");
    }
    function guidanceText(): string {
        if (!controller.connected)
            return controller.liveMode ? qsTr("Start service to reconnect.") : qsTr("Start demo to reconnect.");
        if (controller.previewing) {
            if (controller.liveMode)
                return qsTr("Previewing %1 · Layer %2 · read only. Choose Activate, Test, or Edit explicitly.").arg(controller.selectedProfileName).arg(controller.editLayer);
            return qsTr("Previewing %1 · Layer %2 · read only. Choose Edit to change bindings or Activate to use this profile.").arg(controller.selectedProfileName).arg(controller.editLayer);
        }
        if (controller.editing)
            return controller.liveMode ? qsTr("Layer %1: click a control or press it on the Tartarus, click Start recording, then press the shortcut on your keyboard. Save or Cancel explicitly.").arg(controller.editLayer) : qsTr("Layer %1: select a button and recording device, click Start recording, then press the shortcut when ready. Save or Cancel explicitly.").arg(controller.editLayer);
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
        color: "#c5cdd6"
        font.pixelSize: 13
        wrapMode: Text.Wrap
    }
    component ActionButton: Button {
        palette.button: "#293541"
        palette.buttonText: "#e5e9f0"
    }

    ColumnLayout {
        id: windowContent

        anchors.fill: parent
        anchors.margins: 24
        spacing: 14
        ToolTip.toolTip.contentItem: Text {
            textFormat: Text.PlainText
            text: windowContent.ToolTip.toolTip.text
            color: "#e5e9f0"
        }
        ToolTip.toolTip.background: Rectangle {
            color: "#1c2630"
            border.color: "#43505e"
            radius: 3
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 16
            AppText {
                text: "xkeys"
                font.pixelSize: 30
                font.bold: true
                color: "#f0f3f6"
            }
            AppText {
                text: root.controller.liveMode ? qsTr("PHYSICAL REMAPPER") : (root.controller.recordingAvailable ? qsTr("RECORDING EDITOR / PAD OUTPUT SIMULATED") : qsTr("DEMO / SIMULATED CONTROLS"))
                color: root.controller.liveMode && root.controller.mode === "Active" ? "#9ad5b5" : "#8dd4e8"
                font.pixelSize: 12
                font.letterSpacing: 1
            }
            Item {
                Layout.fillWidth: true
            }
            Rectangle {
                implicitWidth: 8
                implicitHeight: 8
                radius: 4
                color: root.controller.connected ? "#9ad5b5" : "#d6b17e"
            }
            AppText {
                objectName: "connectionStatus"
                text: root.controller.connected ? qsTr("Connected") : root.controller.statusText
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            ComboBox {
                id: profileSelector
                objectName: "profileSelector"
                Layout.fillWidth: true
                model: root.controller.profiles
                textRole: "name"
                valueRole: "id"
                currentIndex: root.profileIndex()
                displayText: currentIndex < 0 ? qsTr("Choose a profile") : currentText
                enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                onActivated: root.controller.selectProfile(currentValue)
                contentItem: Text {
                    textFormat: Text.PlainText
                    text: profileSelector.displayText
                    color: "#e5e9f0"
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
                        color: "#e5e9f0"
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
                enabled: root.controller.hasProfile && root.controller.connected && !root.controller.pending && !root.bindingTransaction
                onClicked: root.controller.activateSelected()
            }
            ActionButton {
                objectName: "testButton"
                visible: root.controller.liveMode
                text: qsTr("Test")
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
                color: root.controller.mode === "Fault" ? "#f0bd98" : (root.controller.mode === "Suppressed" ? "#d6b17e" : (root.controller.activeProfileId.length > 0 ? "#9ad5b5" : "#aab6c3"))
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
                palette.windowText: "#c5cdd6"
                onClicked: {
                    if (!checked && root.controller.heldControls.length > 0)
                        root.controller.releaseAll();
                }
            }
            AppText {
                Layout.fillWidth: true
                text: holdMode.checked ? qsTr("Click to press and hold; click again to release. Wheel arrows always tap.") : qsTr("Click a control to tap its binding.")
            }
            ActionButton {
                objectName: "releaseAllButton"
                text: qsTr("Release all")
                enabled: root.controller.heldControls.length > 0 && !root.controller.pending
                onClicked: root.controller.releaseAll()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: root.controller.editing || root.controller.previewing
            spacing: 10
            AppText {
                text: root.controller.previewing ? qsTr("Preview layer") : qsTr("Edit layer")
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
                objectName: "thumbLayerCheckbox"
                visible: root.controller.editing
                text: qsTr("Hold thumb for Layer 2")
                checked: root.controller.thumbLayer
                enabled: !root.controller.pending && !root.bindingTransaction
                palette.windowText: "#c5cdd6"
                onClicked: {
                    root.controller.setThumbLayer(checked);
                    checked = Qt.binding(() => root.controller.thumbLayer);
                }
            }
            AppText {
                Layout.fillWidth: true
                visible: root.controller.editing
                text: root.controller.recordingState === "Draft" ? qsTr("Switching layers discards this unsaved draft.") : (!root.controller.thumbLayer ? qsTr("Enable the thumb control to use Layer 2 during playback.") : qsTr("The thumb switches layers; it does not send a shortcut."))
                color: "#aab6c3"
            }
        }

        AppText {
            Layout.fillWidth: true
            objectName: "profileGuidance"
            text: root.guidanceText()
            color: "#aab6c3"
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 24
            Keypad {
                objectName: "keypad"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.maximumHeight: 420
                Layout.alignment: Qt.AlignVCenter
                controls: root.controller.controls
                selectedControl: root.controller.connected && !root.controller.previewing ? root.controller.selectedControl : ""
                heldControls: root.controller.previewing ? [] : root.controller.heldControls
                controlLabels: root.controller.controlLabels
                ready: root.controller.connected && !root.controller.pending && !root.bindingTransaction && (root.controller.editing || ((root.controller.mode === "Active" || root.controller.mode === "Test") && !root.controller.previewing))
                onControlPressed: controlId => {
                    if (root.controller.editing)
                        root.controller.selectControl(controlId);
                    else if (!root.controller.liveMode)
                        root.controller.simulate(controlId, holdMode.checked);
                }
            }
            ColumnLayout {
                Layout.preferredWidth: root.controller.editing ? 370 : 235
                Layout.fillHeight: root.controller.editing
                Layout.alignment: Qt.AlignVCenter
                spacing: 10
                BindingEditor {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.maximumHeight: 650
                    visible: root.controller.editing
                    controller: root.controller
                    targetName: root.controlName(root.controller.selectedControl)
                }
                AppText {
                    objectName: "profilePreviewSummary"
                    visible: root.controller.previewing
                    Layout.fillWidth: true
                    text: root.controller.thumbLayer ? qsTr("Saved bindings · Layer %1\nThumb control: hold for Layer 2.").arg(root.controller.editLayer) : qsTr("Saved bindings · Layer %1\nThumb layer switching is off.").arg(root.controller.editLayer)
                    color: "#8dd4e8"
                }
                Rectangle {
                    objectName: "activeLiveCard"
                    visible: root.controller.liveMode && root.controller.mode === "Active" && !root.controller.editing && !root.controller.previewing
                    Layout.fillWidth: true
                    color: "#1c2630"
                    border.color: "#9ad5b5"
                    radius: 3
                    implicitHeight: 165
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 16
                        spacing: 8
                        AppText {
                            text: qsTr("ACTIVE PROFILE")
                            color: "#9ad5b5"
                            font.pixelSize: 12
                            font.letterSpacing: 1.2
                        }
                        AppText {
                            Layout.fillWidth: true
                            text: root.controller.activeProfileName
                            color: "#e5e9f0"
                            font.pixelSize: 18
                            font.bold: true
                        }
                        AppText {
                            Layout.fillWidth: true
                            text: qsTr("Layer %1 · Emitting shortcuts to focused window.").arg(root.controller.activeLayer)
                            color: "#c5cdd6"
                        }
                        AppText {
                            Layout.fillWidth: true
                            text: qsTr("Closing this window leaves active mappings running.")
                            color: "#8f9baa"
                            font.pixelSize: 12
                        }
                    }
                }
                TestPopup {
                    visible: !root.controller.editing && !root.controller.previewing && !(root.controller.liveMode && root.controller.mode === "Active")
                    Layout.fillWidth: true
                    controlId: root.controller.selectedControl
                    controlName: root.controlName(root.controller.selectedControl)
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
                    color: "#8dd4e8"
                }
                AppText {
                    visible: !root.controller.editing && !root.controller.previewing && !root.controller.liveMode
                    text: qsTr("SIMULATED TRANSITIONS")
                    font.pixelSize: 11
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
                        color: "#c5cdd6"
                        font.pixelSize: 12
                        background: Rectangle {
                            color: "#1c2630"
                        }
                    }
                }
            }
        }

        AppText {
            objectName: "errorMessage"
            Layout.fillWidth: true
            visible: text.length > 0
            text: root.controller.errorText
            color: "#f0bd98"
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            AppText {
                Layout.fillWidth: true
                text: root.controller.liveMode ? qsTr("Live mode: Active emits shortcuts via xkeys virtual keyboard; Test suppresses input without injecting.") : (root.controller.recordingAvailable ? qsTr("Pad output is simulated. Recording captures only the chosen keyboard.") : qsTr("Simulation only. Your physical keypad is untouched."))
                color: "#8f9baa"
                font.pixelSize: 12
            }
            ActionButton {
                objectName: "reconnectButton"
                text: root.controller.liveMode ? qsTr("Start service") : qsTr("Start demo")
                visible: !root.controller.connected
                enabled: !root.controller.pending
                onClicked: root.controller.reconnectService()
            }
            ActionButton {
                objectName: "stopButton"
                text: root.controller.liveMode ? qsTr("Stop service") : qsTr("Stop demo")
                enabled: root.controller.connected && !root.controller.pending && !root.bindingTransaction
                onClicked: root.controller.stopService()
            }
        }
    }

    Dialog {
        id: newProfileDialog
        objectName: "newProfileDialog"
        anchors.centerIn: Overlay.overlay
        implicitWidth: 360
        title: qsTr("New blank profile")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: {
            newName.text = "";
            newName.forceActiveFocus();
        }
        onAccepted: root.controller.createProfile(newName.text)
        TextField {
            id: newName
            onAccepted: newProfileDialog.accept()
            objectName: "newProfileName"
            width: 300
            placeholderText: qsTr("Profile name")
            maximumLength: 80
        }
    }
    Dialog {
        id: renameDialog
        anchors.centerIn: Overlay.overlay
        implicitWidth: 360
        title: qsTr("Rename profile")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: {
            renameInput.text = root.controller.selectedProfileName;
            renameInput.forceActiveFocus();
        }
        onAccepted: root.controller.renameSelected(renameInput.text)
        TextField {
            id: renameInput
            onAccepted: renameDialog.accept()
            width: 300
            maximumLength: 80
        }
    }
    Dialog {
        id: deleteDialog
        objectName: "deleteProfileDialog"
        anchors.centerIn: Overlay.overlay
        implicitWidth: 360
        title: qsTr("Delete profile?")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: root.controller.deleteSelected()
        Label {
            textFormat: Text.PlainText
            width: 300
            text: qsTr("Delete “%1” and all its saved bindings?").arg(root.controller.selectedProfileName)
            wrapMode: Text.Wrap
        }
    }
}
