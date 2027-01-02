pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import XKeys

Rectangle {
    id: root

    required property Controller controller
    required property Theme theme
    property bool bindingTransaction: false

    readonly property string trackedTabId: controller.activeDeviceTabId
    readonly property string trackedProfileId: controller.selectedProfileId
    readonly property bool trackedEditing: controller.editing
    readonly property string trimmedToken: tokenInput.text.trim()
    readonly property bool tokenValid: trimmedToken.length > 0 && controller.isValidGenericControlToken(trimmedToken)
    readonly property int displayLayer: (controller.editing || controller.previewing) ? controller.editLayer : 1

    onTrackedTabIdChanged: root.resetInput()
    onTrackedProfileIdChanged: root.resetInput()
    onTrackedEditingChanged: root.resetInput()

    readonly property var controlPresets: [
        {
            "label": qsTr("Choose a common mouse / wheel control…"),
            "token": ""
        },
        {
            "label": qsTr("Side Button 1 (ev:mouse:key:275)"),
            "token": "ev:mouse:key:275"
        },
        {
            "label": qsTr("Side Button 2 (ev:mouse:key:276)"),
            "token": "ev:mouse:key:276"
        },
        {
            "label": qsTr("Middle Click (ev:mouse:key:274)"),
            "token": "ev:mouse:key:274"
        },
        {
            "label": qsTr("Extra Button 1 / Forward (ev:mouse:key:277)"),
            "token": "ev:mouse:key:277"
        },
        {
            "label": qsTr("Extra Button 2 / Back (ev:mouse:key:278)"),
            "token": "ev:mouse:key:278"
        },
        {
            "label": qsTr("Extra Button 3 (ev:mouse:key:279)"),
            "token": "ev:mouse:key:279"
        },
        {
            "label": qsTr("Extra Button 4 (ev:mouse:key:280)"),
            "token": "ev:mouse:key:280"
        },
        {
            "label": qsTr("Scroll Up (ev:mouse:rel_pos:8)"),
            "token": "ev:mouse:rel_pos:8"
        },
        {
            "label": qsTr("Scroll Down (ev:mouse:rel_neg:8)"),
            "token": "ev:mouse:rel_neg:8"
        }
    ]

    objectName: "genericControlList"
    implicitWidth: 480
    implicitHeight: 345
    color: root.theme.surface
    border.color: root.theme.border
    radius: root.theme.radius

    function resetInput(): void {
        tokenInput.text = "";
        presetSelector.currentIndex = 0;
    }

    function selectToken(): void {
        if (!root.tokenValid || !root.controller.editing || root.controller.pending || root.bindingTransaction)
            return;
        const token = root.trimmedToken;
        root.controller.beginEdit(token, root.controller.editLayer);
        root.resetInput();
    }

    component ControlActionButton: ThemedButton {
        theme: root.theme
        idleColor: root.theme.background
        minWidth: 112
        minHeight: 34
        compactFont: true
        emphasizeHighlighted: true
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 6

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Text {
                objectName: "genericDeviceHeader"
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: root.controller.selectedDeviceDisplayName
                color: root.theme.foreground
                font.pixelSize: Math.max(15, root.theme.textSize + 4)
                font.bold: true
                elide: Text.ElideRight
            }

            StatusBadge {
                objectName: "genericDeviceStatusBadge"
                theme: root.theme
                text: root.controller.selectedDeviceConnected ? qsTr("Connected") : qsTr("Offline")
                toneColor: root.controller.selectedDeviceConnected ? root.theme.green : root.theme.orange
                fillColor: Qt.alpha(root.controller.selectedDeviceConnected ? root.theme.green : root.theme.orange, root.theme.light ? 0.16 : 0.18)
                fontSizeOffset: -1
                minFontSize: 10
            }

            StatusBadge {
                theme: root.theme
                text: qsTr("Layer %1").arg(root.displayLayer)
                toneColor: root.theme.border
                textColor: root.theme.muted
                fillColor: root.theme.background
                boldText: false
                fontSizeOffset: -1
                minFontSize: 10
            }
        }

        Text {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: qsTr("Dynamic controls (0–64 per layer, keyboard shortcuts only).")
            color: root.theme.muted
            font.pixelSize: Math.max(10, root.theme.textSize - 2)
            elide: Text.ElideRight
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 54

            Rectangle {
                objectName: "genericControlsEmptyState"
                anchors.centerIn: parent
                visible: root.controller.genericControls.length === 0
                width: Math.min(parent.width - 16, 420)
                implicitHeight: emptyCol.implicitHeight + 32
                color: root.theme.background
                border.color: root.theme.border
                radius: Math.min(4, root.theme.radius)

                ColumnLayout {
                    id: emptyCol
                    anchors.fill: parent
                    anchors.margins: 16
                    spacing: 6

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: qsTr("No controls mapped on Layer %1 yet").arg(root.displayLayer)
                        color: root.theme.foreground
                        font.pixelSize: Math.max(13, root.theme.textSize + 1)
                        font.bold: true
                        wrapMode: Text.Wrap
                    }

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: root.controller.editing ? qsTr("Choose a preset or enter a canonical control token below to assign a keyboard shortcut.") : qsTr("Click Edit to add controls and assign keyboard shortcuts for this device.")
                        color: root.theme.muted
                        font.pixelSize: Math.max(11, root.theme.textSize)
                        wrapMode: Text.Wrap
                    }
                }
            }

            ScrollView {
                anchors.fill: parent
                visible: root.controller.genericControls.length > 0
                clip: true
                contentWidth: availableWidth

                ColumnLayout {
                    width: parent.width
                    spacing: 8

                    Repeater {
                        model: root.controller.genericControls

                        Button {
                            id: controlRow

                            required property var modelData
                            required property int index

                            readonly property string ctrlId: String(modelData.controlId)
                            readonly property bool isSelected: root.controller.selectedControl === ctrlId
                            readonly property bool isBlank: Boolean(modelData.blank)

                            objectName: "genericControlRow-" + ctrlId
                            Layout.fillWidth: true
                            topInset: 0
                            bottomInset: 0
                            leftInset: 0
                            rightInset: 0
                            leftPadding: 14
                            rightPadding: 12
                            topPadding: 10
                            bottomPadding: 10
                            implicitHeight: Math.max(54, rowLayout.implicitHeight + topPadding + bottomPadding)
                            focusPolicy: Qt.StrongFocus
                            enabled: root.controller.editing && !root.controller.pending && !root.bindingTransaction
                            Accessible.name: String(modelData.friendlyName) + ", " + String(modelData.bindingLabel)
                            onClicked: root.controller.beginEdit(controlRow.ctrlId, root.controller.editLayer)

                            background: Rectangle {
                                color: controlRow.isSelected ? Qt.alpha(root.theme.accent, root.theme.light ? 0.14 : 0.16) : (controlRow.down ? root.theme.selection : (controlRow.hovered ? root.theme.surfaceHover : root.theme.background))
                                border.color: controlRow.activeFocus ? root.theme.foreground : (controlRow.isSelected ? root.theme.accent : root.theme.border)
                                border.width: (controlRow.activeFocus || controlRow.isSelected) ? 2 : 1
                                radius: Math.min(4, root.theme.radius)
                                opacity: root.controller.editing ? (controlRow.enabled ? 1.0 : 0.6) : 0.9

                                Rectangle {
                                    visible: controlRow.isSelected && root.controller.editing
                                    anchors.left: parent.left
                                    anchors.top: parent.top
                                    anchors.bottom: parent.bottom
                                    anchors.margins: 2
                                    width: 3
                                    color: root.theme.accent
                                    radius: Math.min(2, root.theme.radius)
                                }
                            }

                            contentItem: RowLayout {
                                id: rowLayout
                                spacing: 10

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignVCenter
                                    spacing: 2

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8

                                        Text {
                                            textFormat: Text.PlainText
                                            text: String(controlRow.modelData.friendlyName)
                                            color: root.theme.foreground
                                            font.pixelSize: Math.max(12, root.theme.textSize + 1)
                                            font.bold: true
                                            elide: Text.ElideRight
                                        }

                                        Text {
                                            Layout.fillWidth: true
                                            visible: String(controlRow.modelData.actionLabel).length > 0
                                            textFormat: Text.PlainText
                                            text: "· " + String(controlRow.modelData.actionLabel)
                                            color: root.theme.foreground
                                            font.pixelSize: Math.max(11, root.theme.textSize)
                                            elide: Text.ElideRight
                                        }
                                    }

                                    Text {
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: controlRow.ctrlId
                                        color: root.theme.muted
                                        font.pixelSize: Math.max(10, root.theme.textSize - 2)
                                        elide: Text.ElideRight
                                    }
                                }

                                Rectangle {
                                    Layout.alignment: Qt.AlignVCenter
                                    implicitWidth: Math.max(64, shortcutText.implicitWidth + 16)
                                    implicitHeight: shortcutText.implicitHeight + 8
                                    radius: Math.min(4, root.theme.radius)
                                    color: root.theme.surface
                                    border.color: controlRow.isBlank ? root.theme.border : root.theme.accent
                                    border.width: 1

                                    Text {
                                        id: shortcutText
                                        anchors.centerIn: parent
                                        textFormat: Text.PlainText
                                        text: String(controlRow.modelData.bindingLabel)
                                        color: controlRow.isBlank ? root.theme.muted : root.theme.accent
                                        font.pixelSize: Math.max(11, root.theme.textSize)
                                        font.bold: !controlRow.isBlank
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            objectName: "addGenericControlSection"
            visible: root.controller.editing
            Layout.fillWidth: true
            implicitHeight: addControlCol.implicitHeight + 16
            color: root.theme.background
            border.color: root.theme.border
            radius: Math.min(4, root.theme.radius)

            ColumnLayout {
                id: addControlCol
                anchors.fill: parent
                anchors.margins: 8
                spacing: 6

                ComboBox {
                    id: presetSelector
                    objectName: "genericPresetSelector"
                    Layout.fillWidth: true
                    implicitHeight: 32
                    model: root.controlPresets
                    textRole: "label"
                    enabled: !root.controller.pending && !root.bindingTransaction
                    onActivated: {
                        const preset = root.controlPresets[currentIndex];
                        if (preset && String(preset.token).length > 0) {
                            tokenInput.text = String(preset.token);
                            tokenInput.forceActiveFocus();
                        }
                    }
                    background: Rectangle {
                        color: root.theme.surface
                        border.color: presetSelector.activeFocus ? root.theme.accent : root.theme.border
                        border.width: presetSelector.activeFocus ? 2 : 1
                        radius: Math.min(4, root.theme.radius)
                    }
                    contentItem: Text {
                        textFormat: Text.PlainText
                        text: presetSelector.displayText
                        color: root.theme.foreground
                        verticalAlignment: Text.AlignVCenter
                        leftPadding: 10
                        rightPadding: presetSelector.indicator.width + 8
                        elide: Text.ElideRight
                    }
                    delegate: ItemDelegate {
                        id: presetItem
                        required property var modelData
                        required property int index
                        width: presetSelector.width
                        highlighted: presetSelector.highlightedIndex === index
                        contentItem: Text {
                            textFormat: Text.PlainText
                            text: String(presetItem.modelData.label)
                            color: root.theme.foreground
                            elide: Text.ElideRight
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    TextField {
                        id: tokenInput
                        objectName: "genericTokenInput"
                        Layout.fillWidth: true
                        implicitHeight: 34
                        maximumLength: 48
                        enabled: !root.controller.pending && !root.bindingTransaction
                        color: root.theme.foreground
                        verticalAlignment: TextInput.AlignVCenter
                        leftPadding: 10
                        rightPadding: 10
                        topPadding: 0
                        bottomPadding: 0
                        background: Rectangle {
                            color: root.theme.surface
                            border.color: tokenInput.activeFocus ? root.theme.accent : (root.trimmedToken.length > 0 && !root.tokenValid ? root.theme.orange : root.theme.border)
                            border.width: tokenInput.activeFocus ? 2 : 1
                            radius: Math.min(4, root.theme.radius)

                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.leftMargin: 10
                                anchors.rightMargin: 10
                                visible: tokenInput.text.length === 0 && tokenInput.preeditText.length === 0
                                textFormat: Text.PlainText
                                text: qsTr("e.g. ev:mouse:key:275")
                                color: root.theme.muted
                                font: tokenInput.font
                                elide: Text.ElideRight
                            }
                        }
                        onAccepted: root.selectToken()
                    }

                    ControlActionButton {
                        objectName: "addGenericControlButton"
                        text: qsTr("Select control")
                        highlighted: root.tokenValid
                        enabled: root.tokenValid && !root.controller.pending && !root.bindingTransaction
                        onClicked: root.selectToken()
                    }
                }

                Text {
                    objectName: "genericTokenError"
                    Layout.fillWidth: true
                    visible: root.trimmedToken.length > 0 && !root.tokenValid
                    textFormat: Text.PlainText
                    text: qsTr("Use canonical token format ev:<role>:<key|rel_pos|rel_neg>:<code> (e.g. ev:mouse:key:275).")
                    color: root.theme.orange
                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                    wrapMode: Text.Wrap
                }
            }
        }
    }
}
