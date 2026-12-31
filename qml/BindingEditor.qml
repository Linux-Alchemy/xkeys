pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import XKeys

Rectangle {
    id: root

    required property Theme theme
    required property Controller controller
    required property string targetName
    readonly property bool conflictDecision: controller.recordingState === "Draft" && (controller.bindingConflicts.length > 0 || !controller.conflictsChecked)

    objectName: "bindingEditor"
    color: root.theme.surface
    border.color: root.theme.border
    radius: root.theme.radius
    implicitWidth: 350
    implicitHeight: 540

    function keyboardIndex(): int {
        for (let index = 0; index < controller.recordingKeyboards.length; ++index) {
            if (controller.recordingKeyboards[index].id === controller.recordingKeyboardId)
                return index;
        }
        return -1;
    }

    function keyboardDisplay(): string {
        const index = keyboardIndex();
        return index >= 0 ? controller.recordingKeyboards[index].name : qsTr("Choose recording device");
    }

    function savedSummary(): string {
        if (root.targetName.length === 0)
            return qsTr("Your saved binding stays unchanged until Save.");
        if (root.controller.actionLabel.length > 0)
            return qsTr("Saved: %1 (%2)").arg(root.controller.actionLabel).arg(root.controller.bindingLabel);
        return qsTr("Saved: %1").arg(root.controller.bindingLabel);
    }

    component EditorButton: Button {
        id: editorButton

        leftPadding: 8
        rightPadding: 8
        contentItem: Label {
            textFormat: Text.PlainText
            text: editorButton.text
            font.pixelSize: Math.min(13, Math.max(11, root.theme.textSize))
            font.weight: editorButton.highlighted ? Font.DemiBold : Font.Normal
            color: editorButton.highlighted ? root.theme.accentForeground : (!editorButton.enabled ? root.theme.muted : root.theme.foreground)
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        background: Rectangle {
            implicitWidth: 88
            implicitHeight: 36
            color: editorButton.highlighted ? root.theme.accent : (editorButton.down ? root.theme.selection : (editorButton.hovered ? root.theme.surfaceHover : root.theme.background))
            border.color: editorButton.activeFocus ? root.theme.foreground : (editorButton.highlighted ? root.theme.accent : root.theme.border)
            border.width: (editorButton.highlighted || editorButton.activeFocus) ? 2 : 1
            radius: Math.min(4, root.theme.radius)
            opacity: (editorButton.enabled || editorButton.highlighted) ? 1.0 : 0.45
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10
        Text {
            textFormat: Text.PlainText
            objectName: "recordingTarget"
            Layout.fillWidth: true
            text: root.targetName.length > 0 ? qsTr("%1 · Layer %2").arg(root.targetName).arg(root.controller.editLayer) : (root.controller.liveMode ? qsTr("Click or press a pad button · Layer %1").arg(root.controller.editLayer) : qsTr("Select a button · Layer %1").arg(root.controller.editLayer))
            color: root.theme.foreground
            font.pixelSize: Math.max(16, root.theme.textSize + 7)
            font.bold: true
            wrapMode: Text.Wrap
        }
        Text {
            textFormat: Text.PlainText
            objectName: "savedChord"
            Layout.fillWidth: true
            text: root.savedSummary()
            color: root.theme.muted
            font.pixelSize: Math.max(11, root.theme.textSize)
            wrapMode: Text.Wrap
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            clip: true

            ColumnLayout {
                width: parent.width
                spacing: 10
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        text: qsTr("Recording device")
                        color: root.theme.muted
                        font.pixelSize: Math.max(11, root.theme.textSize)
                    }
                    EditorButton {
                        objectName: "refreshKeyboardsButton"
                        text: qsTr("Refresh")
                        enabled: root.controller.recordingAvailable && !root.controller.recordingBusy && root.controller.recordingState !== "Draft" && root.controller.recordingState !== "Saving"
                        onClicked: root.controller.refreshRecordingKeyboards()
                    }
                }
                ComboBox {
                    id: keyboardCombo
                    objectName: "recordingKeyboardSelector"
                    Layout.fillWidth: true
                    implicitHeight: 38
                    model: root.controller.recordingKeyboards
                    textRole: "name"
                    valueRole: "id"
                    currentIndex: root.keyboardIndex()
                    displayText: root.keyboardDisplay()
                    background: Rectangle {
                        color: root.theme.background
                        border.color: keyboardCombo.activeFocus ? root.theme.accent : root.theme.border
                        border.width: keyboardCombo.activeFocus ? 2 : 1
                        radius: Math.min(4, root.theme.radius)
                    }
                    contentItem: Text {
                        textFormat: Text.PlainText
                        text: keyboardCombo.displayText
                        color: root.theme.foreground
                        verticalAlignment: Text.AlignVCenter
                        leftPadding: 10
                        rightPadding: keyboardCombo.indicator.width + 8
                        elide: Text.ElideRight
                    }
                    delegate: ItemDelegate {
                        id: keyboardEntry
                        required property var modelData
                        required property int index
                        width: keyboardCombo.width
                        enabled: modelData.accessible
                        highlighted: keyboardCombo.highlightedIndex === index
                        contentItem: Text {
                            textFormat: Text.PlainText
                            text: keyboardEntry.modelData.name
                            color: root.theme.foreground
                            opacity: keyboardEntry.enabled ? 1 : 0.5
                            elide: Text.ElideRight
                        }
                        ToolTip.visible: hovered && !enabled
                        ToolTip.text: modelData.reason
                    }
                    enabled: root.controller.recordingAvailable && !root.controller.recordingBusy && root.controller.recordingState !== "Draft" && root.controller.recordingState !== "Saving"
                    onActivated: root.controller.setRecordingKeyboard(currentValue)
                }
                Text {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    text: qsTr("Keyboard shortcuts only for now. Native mouse clicks and scrolling are not supported yet.")
                    color: root.theme.muted
                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                    wrapMode: Text.Wrap
                }
                Text {
                    textFormat: Text.PlainText
                    objectName: "recordingStatus"
                    Layout.fillWidth: true
                    text: root.controller.recordingUnavailableReason.length > 0 && (root.controller.recordingState === "Idle" || root.controller.recordingState === "Error") ? root.controller.recordingUnavailableReason : root.controller.recordingMessage
                    color: root.controller.recordingState === "Error" ? root.theme.orange : root.theme.foreground
                    font.pixelSize: Math.max(12, root.theme.textSize + 1)
                    wrapMode: Text.Wrap
                }
                Text {
                    textFormat: Text.PlainText
                    objectName: "recordedChord"
                    Layout.fillWidth: true
                    text: root.controller.draftChord.length > 0 ? root.controller.draftChord : "—"
                    color: root.controller.draftChord.length > 0 ? root.theme.accent : root.theme.muted
                    font.pixelSize: Math.max(18, Math.min(24, root.theme.textSize + 10))
                    font.bold: root.controller.draftChord.length > 0
                    wrapMode: Text.Wrap
                }
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: conflictContent.implicitHeight + 22
                    visible: root.conflictDecision || root.controller.conflictCheckNote.length > 0
                    color: root.conflictDecision ? Qt.alpha(root.theme.yellow, root.theme.light ? 0.16 : 0.14) : root.theme.background
                    border.color: root.conflictDecision ? root.theme.yellow : root.theme.border
                    radius: Math.min(4, root.theme.radius)

                    ColumnLayout {
                        id: conflictContent
                        anchors.fill: parent
                        anchors.margins: 11
                        spacing: 6
                        Text {
                            Layout.fillWidth: true
                            visible: root.conflictDecision
                            text: root.controller.bindingConflicts.length > 0 ? qsTr("Desktop shortcut conflict") : qsTr("Desktop check incomplete")
                            textFormat: Text.PlainText
                            color: root.theme.yellow
                            font.pixelSize: Math.max(12, root.theme.textSize + 1)
                            font.bold: true
                            wrapMode: Text.Wrap
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: root.controller.bindingConflicts.length > 0
                            text: root.controller.bindingConflicts.join("\n")
                            textFormat: Text.PlainText
                            color: root.theme.foreground
                            font.pixelSize: Math.max(11, root.theme.textSize)
                            wrapMode: Text.Wrap
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: text.length > 0
                            text: root.controller.conflictCheckNote
                            textFormat: Text.PlainText
                            color: root.theme.muted
                            font.pixelSize: Math.max(10, root.theme.textSize - 1)
                            wrapMode: Text.Wrap
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: root.conflictDecision
                            text: qsTr("Use this binding anyway, or record a different shortcut.")
                            textFormat: Text.PlainText
                            color: root.theme.foreground
                            font.pixelSize: Math.max(11, root.theme.textSize)
                            wrapMode: Text.Wrap
                        }
                    }
                }
                Text {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    visible: root.controller.recordingState === "Recording"
                    text: qsTr("%1 s remaining · Release all keys to finish. Use mouse Cancel; Esc can be recorded.").arg(root.controller.recordingRemainingSeconds)
                    color: root.theme.muted
                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                    wrapMode: Text.Wrap
                }
                Text {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    text: qsTr("KEY DESCRIPTION (OPTIONAL)")
                    color: root.theme.muted
                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                    font.letterSpacing: 0.8
                }
                TextField {
                    id: actionLabelInput
                    objectName: "draftActionLabel"
                    Layout.fillWidth: true
                    implicitHeight: 38
                    text: root.controller.draftActionLabel
                    enabled: root.controller.canEditActionLabel
                    maximumLength: 80
                    color: root.theme.foreground
                    verticalAlignment: TextInput.AlignVCenter
                    leftPadding: 10
                    rightPadding: 10
                    topPadding: 0
                    bottomPadding: 0
                    background: Rectangle {
                        color: root.theme.background
                        border.color: actionLabelInput.activeFocus ? root.theme.accent : root.theme.border
                        border.width: actionLabelInput.activeFocus ? 2 : 1
                        radius: Math.min(4, root.theme.radius)
                        opacity: actionLabelInput.enabled ? 1.0 : 0.55

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            visible: actionLabelInput.text.length === 0 && actionLabelInput.preeditText.length === 0
                            textFormat: Text.PlainText
                            text: qsTr("e.g. Buy Market")
                            color: root.theme.muted
                            font: actionLabelInput.font
                            elide: Text.ElideRight
                        }
                    }
                    onTextEdited: root.controller.draftActionLabel = text
                    onAccepted: if (root.controller.canSaveDraft)
                        root.controller.saveDraft()
                }
            }
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            uniformCellWidths: true
            uniformCellHeights: true
            rowSpacing: 8
            columnSpacing: 8
            EditorButton {
                objectName: "saveBindingButton"
                visible: !root.conflictDecision
                highlighted: root.controller.canSaveDraft
                text: qsTr("Save")
                Layout.fillWidth: true
                enabled: root.controller.canSaveDraft
                onClicked: root.controller.saveDraft()
            }
            EditorButton {
                objectName: "useConflictBindingButton"
                Layout.fillWidth: true
                visible: root.conflictDecision
                highlighted: root.controller.canAcknowledgeConflict
                enabled: root.controller.canAcknowledgeConflict
                text: qsTr("Use binding anyway")
                onClicked: {
                    root.controller.setConflictAcknowledged(true);
                    root.controller.saveDraft();
                }
            }
            EditorButton {
                objectName: "cancelRecordingButton"
                text: root.controller.recordingBusy ? qsTr("Cancel recording") : qsTr("Cancel draft")
                Layout.fillWidth: true
                enabled: (root.controller.recordingState !== "Idle" || root.controller.canSaveDraft || (root.controller.canEditActionLabel && root.controller.draftActionLabel !== root.controller.actionLabel)) && root.controller.recordingState !== "Saving"
                onClicked: root.controller.cancelDraft()
            }
            EditorButton {
                objectName: "recordAgainButton"
                visible: !root.conflictDecision
                text: root.controller.recordingState === "Draft" ? qsTr("Record again") : qsTr("Start recording")
                Layout.fillWidth: true
                enabled: root.targetName.length > 0 && !(root.controller.thumbLayer && root.controller.selectedIsLayerControl) && root.controller.recordingAvailable && root.controller.recordingKeyboardId.length > 0 && !root.controller.recordingBusy && !root.controller.pending && root.controller.recordingState !== "Saving"
                onClicked: root.controller.recordAgain()
            }
            EditorButton {
                objectName: "recordDifferentShortcutButton"
                Layout.fillWidth: true
                visible: root.conflictDecision
                text: qsTr("Record different")
                onClicked: root.controller.recordAgain()
            }
            EditorButton {
                objectName: "clearBindingButton"
                text: qsTr("Clear binding")
                Layout.fillWidth: true
                enabled: root.targetName.length > 0 && !root.controller.recordingBusy && !root.controller.pending && root.controller.recordingState !== "Saving"
                onClicked: root.controller.clearBinding()
            }
        }
    }
}
