import QtQuick
import QtQuick.Controls

// Flat industrial button matching eurorack-js #toolbar button
Rectangle {
    id: ibtn
    property string text: ""
    property bool active: false
    property bool primary: false
    signal clicked()

    implicitWidth: ibtnLabel.implicitWidth + 18
    implicitHeight: 30
    color: (ibtnMouse.containsMouse || ibtn.active || ibtn.primary) ? theme.accent : theme.background
    border.width: 2
    border.color: theme.foreground

    Label {
        id: ibtnLabel
        anchors.centerIn: parent
        text: ibtn.text.toUpperCase()
        font.family: "monospace"
        font.pixelSize: 10
        font.weight: Font.Black
        color: (ibtnMouse.containsMouse || ibtn.active || ibtn.primary) ? theme.accentForeground : theme.foreground
    }

    MouseArea {
        id: ibtnMouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: ibtn.clicked()
    }
}
