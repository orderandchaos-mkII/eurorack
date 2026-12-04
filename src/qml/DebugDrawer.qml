import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Right-side Connection Debugger drawer matching eurorack-js RackDebugger.
// View-only static graph inspection; click any issue to select & focus its module.
Rectangle {
    id: root

    property var issues: []
    property int moduleCount: 0
    signal closeRequested()
    signal focusModuleRequested(string moduleId)

    color: theme.background

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 3
        color: theme.foreground
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 3
        spacing: 0

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 38
            color: theme.background

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 8
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Connections").toUpperCase()
                    font.family: "monospace"
                    font.pixelSize: 11
                    font.weight: Font.Black
                    color: theme.foreground
                }

                IndustrialButton {
                    text: qsTr("Close")
                    implicitHeight: 24
                    onClicked: root.closeRequested()
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 2
                color: theme.foreground
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 10
            spacing: 8

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.family: "monospace"
                font.pixelSize: 11
                font.bold: true
                color: root.issues.length > 0 ? theme.accent : theme.foreground
                text: {
                    if (root.moduleCount === 0)
                        return qsTr("Add modules to check their connections.")
                    if (root.issues.length === 0)
                        return qsTr("No connection issues found.")
                    return qsTr("%Ln things to check", "", root.issues.length)
                }
            }

            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: root.issues

                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    width: ListView.view.width
                    implicitHeight: issueRow.implicitHeight + 14
                    color: issueMouse.containsMouse ? theme.accent : theme.background
                    border.width: 2
                    border.color: theme.foreground

                    RowLayout {
                        id: issueRow
                        anchors.fill: parent
                        anchors.margins: 7
                        spacing: 8

                        Rectangle {
                            Layout.preferredWidth: 20
                            Layout.preferredHeight: 20
                            Layout.alignment: Qt.AlignTop
                            color: theme.foreground

                            Label {
                                anchors.centerIn: parent
                                text: String(index + 1)
                                font.family: "monospace"
                                font.pixelSize: 10
                                font.bold: true
                                color: theme.background
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            Label {
                                Layout.fillWidth: true
                                font.family: "monospace"
                                font.pixelSize: 10
                                font.weight: Font.Black
                                color: issueMouse.containsMouse ? theme.accentForeground : theme.foreground
                                text: modelData.moduleIds.length > 0 ? modelData.moduleIds.join(", ") : qsTr("Rack")
                                elide: Text.ElideRight
                            }

                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                font.family: "monospace"
                                font.pixelSize: 10
                                color: issueMouse.containsMouse ? theme.accentForeground : theme.foreground
                                text: modelData.message
                            }
                        }
                    }

                    MouseArea {
                        id: issueMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: modelData.moduleIds.length > 0
                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: {
                            if (modelData.moduleIds.length > 0)
                                root.focusModuleRequested(modelData.moduleIds[0])
                        }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.family: "monospace"
                font.pixelSize: 9
                color: theme.colors.muted || theme.foreground
                opacity: 0.8
                text: qsTr("Checks cable routing only. Spare jacks and feedback loops are allowed.")
            }
        }
    }
}
