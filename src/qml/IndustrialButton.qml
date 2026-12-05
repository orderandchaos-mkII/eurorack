import QtQuick
import QtQuick.Controls

// Clean industrial button harmonized with Omarchy OS theme & Eurorack hardware
Rectangle {
    id: ibtn
    property string text: ""
    property bool active: false
    property bool primary: false
    property bool danger: false
    signal clicked()

    implicitWidth: ibtnLabel.implicitWidth + 16
    implicitHeight: 28
    radius: Math.min(4, theme.radius)
    color: {
        if (ibtn.danger)
            return ibtnMouse.containsMouse ? Qt.darker(theme.colors.red || "#c44", 1.1) : (theme.colors.red || "#c44")
        if (ibtn.primary || ibtn.active)
            return ibtnMouse.containsMouse ? Qt.darker(theme.accent, 1.08) : theme.accent
        return ibtnMouse.containsMouse ? Qt.alpha(theme.foreground, 0.1) : theme.background
    }
    border.width: 1
    border.color: (ibtn.primary || ibtn.active)
        ? theme.accent
        : (ibtn.danger ? (theme.colors.red || "#c44") : Qt.alpha(theme.foreground, ibtnMouse.containsMouse ? 0.85 : 0.45))

    Behavior on color { ColorAnimation { duration: 80 } }

    Label {
        id: ibtnLabel
        anchors.centerIn: parent
        text: ibtn.text.toUpperCase()
        font.family: "sans-serif"
        font.pixelSize: 10
        font.weight: Font.DemiBold
        font.letterSpacing: 0.55
        color: (ibtn.primary || ibtn.active)
            ? theme.accentForeground
            : (ibtn.danger ? "white" : theme.foreground)
    }

    MouseArea {
        id: ibtnMouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: {
            ibtn.forceActiveFocus()
            ibtn.clicked()
        }
    }
}
