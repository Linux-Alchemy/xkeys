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

    objectName: "profilesView"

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
        return qsTr("Inactive");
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

            Text {
                textFormat: Text.PlainText
                text: qsTr("Profiles")
                color: root.theme.foreground
                font.pixelSize: Math.max(18, root.theme.textSize + 6)
                font.bold: true
            }

            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: root.controller.profiles.length === 1 ? qsTr("1 saved profile") : qsTr("%1 saved profiles").arg(root.controller.profiles.length)
                color: root.theme.muted
                font.pixelSize: Math.max(11, root.theme.textSize)
                elide: Text.ElideRight
            }

            ViewButton {
                objectName: "profilesNewProfileButton"
                text: qsTr("New profile")
                highlighted: true
                enabled: root.controller.connected && !root.controller.pending && !root.navigationLocked
                onClicked: root.requestNewProfile()
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            Rectangle {
                objectName: "noProfilesCard"
                anchors.centerIn: parent
                visible: root.controller.profiles.length === 0
                width: Math.min(parent.width - 32, 480)
                implicitHeight: emptyCol.implicitHeight + 44
                color: root.theme.surface
                border.color: root.theme.border
                radius: root.theme.radius

                ColumnLayout {
                    id: emptyCol
                    anchors.fill: parent
                    anchors.margins: 22
                    spacing: 12

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: qsTr("Create your first profile")
                        color: root.theme.foreground
                        font.pixelSize: Math.max(16, root.theme.textSize + 4)
                        font.bold: true
                        wrapMode: Text.Wrap
                    }

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: qsTr("New profiles start with two blank layers. Nothing is grabbed or emitted until you explicitly choose Edit, Test, or Activate.")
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
                visible: root.controller.profiles.length > 0
                clip: true
                contentWidth: availableWidth

                ColumnLayout {
                    width: parent.width
                    spacing: 10

                    Repeater {
                        model: root.controller.profiles

                        Button {
                            id: profileCard

                            required property var modelData
                            required property int index

                            readonly property string statusTag: root.profileStatus(String(modelData.id))
                            readonly property color tagColor: root.statusColor(statusTag)

                            objectName: "profileCard-" + modelData.id
                            Layout.fillWidth: true
                            topInset: 0
                            bottomInset: 0
                            leftInset: 0
                            rightInset: 0
                            leftPadding: 14
                            rightPadding: 14
                            topPadding: 12
                            bottomPadding: 12
                            implicitHeight: Math.max(68, cardRow.implicitHeight + topPadding + bottomPadding)
                            focusPolicy: Qt.StrongFocus
                            Accessible.name: String(modelData.name) + ", " + String(modelData.deviceSummary || modelData.deviceName) + ", " + statusTag
                            enabled: root.controller.connected && !root.controller.pending && !root.navigationLocked
                            onClicked: root.controller.openProfile(String(profileCard.modelData.id))

                            background: Rectangle {
                                color: profileCard.down ? root.theme.selection : (profileCard.hovered ? root.theme.surfaceHover : root.theme.surface)
                                border.color: profileCard.activeFocus ? root.theme.foreground : (profileCard.statusTag === qsTr("Active") ? root.theme.green : root.theme.border)
                                border.width: (profileCard.activeFocus || profileCard.statusTag === qsTr("Active")) ? 2 : 1
                                radius: root.theme.radius
                                opacity: profileCard.enabled ? 1.0 : 0.6
                            }

                            contentItem: RowLayout {
                                id: cardRow
                                spacing: 12

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    Text {
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: String(profileCard.modelData.name)
                                        color: root.theme.foreground
                                        font.pixelSize: Math.max(14, root.theme.textSize + 2)
                                        font.bold: true
                                        elide: Text.ElideRight
                                    }

                                    Flow {
                                        Layout.fillWidth: true
                                        spacing: 6

                                        Repeater {
                                            model: profileCard.modelData.devices || []

                                            Rectangle {
                                                id: devBadge

                                                required property var modelData

                                                width: Math.min(devBadgeText.implicitWidth + 12, 220)
                                                implicitWidth: width
                                                implicitHeight: devBadgeText.implicitHeight + 6
                                                radius: Math.min(4, root.theme.radius)
                                                color: root.theme.background
                                                border.color: root.theme.border

                                                Text {
                                                    id: devBadgeText
                                                    anchors.verticalCenter: parent.verticalCenter
                                                    anchors.left: parent.left
                                                    anchors.right: parent.right
                                                    anchors.leftMargin: 6
                                                    anchors.rightMargin: 6
                                                    textFormat: Text.PlainText
                                                    text: String(devBadge.modelData.displayName)
                                                    color: root.theme.foreground
                                                    font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                                    elide: Text.ElideRight
                                                }
                                            }
                                        }

                                        Text {
                                            visible: Boolean(profileCard.modelData.thumbLayer)
                                            textFormat: Text.PlainText
                                            text: qsTr("Thumb Layer 2")
                                            color: root.theme.muted
                                            font.pixelSize: Math.max(10, root.theme.textSize - 1)
                                        }
                                    }
                                }

                                StatusBadge {
                                    theme: root.theme
                                    text: profileCard.statusTag
                                    toneColor: profileCard.tagColor
                                    fillColor: profileCard.statusTag === qsTr("Inactive") ? root.theme.background : Qt.alpha(profileCard.tagColor, root.theme.light ? 0.16 : 0.18)
                                    boldText: profileCard.statusTag !== qsTr("Inactive")
                                    fontSizeOffset: -1
                                    minFontSize: 10
                                    horizontalInset: 14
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
