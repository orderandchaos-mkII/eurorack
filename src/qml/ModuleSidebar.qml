import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Left 172px module sidebar with sleek Omarchy accent edge, live search filter,
// and categorized 94-module catalog.
Rectangle {
    id: root

    property var catalog: []
    property alias searchFocused: searchInput.activeFocus

    signal moduleAddRequested(string moduleTypeId)

    function swatchColor(token) {
        let s = 2
        if (token === "module-color-one") s = 0
        else if (token === "module-color-two") s = 1
        else if (token === "module-color-three") s = 2
        else if (token === "module-color-four") s = 3
        else if (token === "module-color-five") s = 4
        else if (token === "module-color-six") s = 5
        else if (token === "module-color-seven") s = 5
        else if (token === "module-color-eight") s = 6
        else if (token === "module-color-nine") s = 3
        else if (token === "module-color-ten") s = 4
        else if (token === "module-color-eleven") s = 7
        else if (token === "module-color-twelve") s = 6
        return theme.light
            ? Qt.darker(theme.background, 1.04 + s * 0.03)
            : Qt.lighter(theme.background, 1.15 + s * 0.06)
    }

    function trDyn(s) {
        if (!s)
            return ""
        if (typeof translator !== "undefined" && translator)
            return translator.translateDynamic(s)
        return s
    }

    function filteredItems() {
        // Read translator.language so dynamic plugin/module labels re-evaluate on live language switch.
        const _lang = (typeof translator !== "undefined" && translator) ? translator.language : ""
        const q = searchInput.text.trim().toLowerCase()
        const order = ["midi", "clock", "sequencer", "quantizer", "source", "voice", "filter", "modulation", "effect", "utility", "output", "other"]
        const byCat = ({})
        for (let i = 0; i < catalog.length; ++i) {
            const m = catalog[i]
            const tName = root.trDyn(m.name)
            const tPlug = root.trDyn(m.pluginName || "")
            if (q !== ""
                && m.name.toLowerCase().indexOf(q) === -1
                && tName.toLowerCase().indexOf(q) === -1
                && m.id.toLowerCase().indexOf(q) === -1
                && m.category.toLowerCase().indexOf(q) === -1
                && (m.pluginId || "").toLowerCase().indexOf(q) === -1
                && (m.pluginName || "").toLowerCase().indexOf(q) === -1
                && tPlug.toLowerCase().indexOf(q) === -1) {
                continue
            }
            if (!byCat[m.category])
                byCat[m.category] = []
            byCat[m.category].push(m)
        }
        const rows = []
        for (let c = 0; c < order.length; ++c) {
            const cat = order[c]
            if (!byCat[cat] || byCat[cat].length === 0)
                continue
            rows.push({ kind: "header", title: cat.toUpperCase() })
            const catMods = byCat[cat]
            const coreMods = []
            const pluginOrder = []
            const byPlugin = ({})
            for (let k = 0; k < catMods.length; ++k) {
                const mod = catMods[k]
                const pid = mod.pluginId || "core"
                if (pid === "core") {
                    coreMods.push(mod)
                } else {
                    if (!byPlugin[pid]) {
                        byPlugin[pid] = {
                            pluginId: pid,
                            pluginName: root.trDyn(mod.pluginName || pid),
                            modules: []
                        }
                        pluginOrder.push(pid)
                    }
                    byPlugin[pid].modules.push(mod)
                }
            }
            for (let k = 0; k < coreMods.length; ++k)
                rows.push({ kind: "module", data: coreMods[k] })
            for (let p = 0; p < pluginOrder.length; ++p) {
                const grp = byPlugin[pluginOrder[p]]
                rows.push({ kind: "subheader", title: grp.pluginName.toUpperCase(), pluginId: grp.pluginId })
                for (let k = 0; k < grp.modules.length; ++k)
                    rows.push({ kind: "module", data: grp.modules[k] })
            }
        }
        return rows
    }

    color: theme.light ? Qt.darker(theme.background, 1.02) : Qt.lighter(theme.background, 1.04)

    // Sleek 4px vertical Omarchy accent bar on left edge
    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 4
        color: theme.accent
    }

    // Crisp 1px right separator
    Rectangle {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: Qt.alpha(theme.foreground, 0.35)
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 4
        anchors.rightMargin: 1
        spacing: 0

        // Search filter input
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 32
            color: theme.background

            TextInput {
                id: searchInput
                objectName: "sidebarSearchInput"
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 24
                verticalAlignment: TextInput.AlignVCenter
                font.family: "monospace"
                font.pixelSize: 10
                color: theme.foreground
                selectionColor: theme.accent
                selectedTextColor: theme.accentForeground
                clip: true
                Keys.onEscapePressed: focus = false
                Keys.onReturnPressed: focus = false
                Keys.onEnterPressed: focus = false

                Label {
                    anchors.fill: parent
                    verticalAlignment: Text.AlignVCenter
                    visible: searchInput.text === ""
                    text: qsTr("Filter modules...")
                    font.family: "monospace"
                    font.pixelSize: 10
                    color: theme.colors.muted || theme.foreground
                    opacity: 0.65
                }
            }

            Label {
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                visible: searchInput.text !== ""
                text: "×"
                font.family: "monospace"
                font.pixelSize: 12
                font.bold: true
                color: theme.foreground

                MouseArea {
                    anchors.fill: parent
                    anchors.margins: -4
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        searchInput.text = ""
                        searchInput.focus = false
                    }
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Qt.alpha(theme.foreground, 0.35)
            }
        }

        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: root.filteredItems()

            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: Item {
                required property var modelData
                width: ListView.view.width
                height: modelData.kind === "header" ? 24 : (modelData.kind === "subheader" ? 20 : 29)

                // Category header
                Rectangle {
                    anchors.fill: parent
                    visible: modelData.kind === "header"
                    color: theme.light ? Qt.darker(theme.background, 1.04) : Qt.lighter(theme.background, 1.08)

                    Label {
                        anchors.left: parent.left
                        anchors.leftMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        text: modelData.kind === "header" ? modelData.title : ""
                        font.family: "monospace"
                        font.pixelSize: 9
                        font.weight: Font.Black
                        font.letterSpacing: 1.0
                        color: theme.accent
                    }

                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: Qt.alpha(theme.foreground, 0.18)
                    }
                }

                // Plugin sub-header inside a category section
                Rectangle {
                    anchors.fill: parent
                    visible: modelData.kind === "subheader"
                    color: Qt.alpha(theme.accent, theme.light ? 0.08 : 0.11)

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 6

                        Rectangle {
                            Layout.preferredWidth: 5
                            Layout.preferredHeight: 5
                            radius: 2.5
                            color: theme.accent
                        }

                        Label {
                            text: modelData.kind === "subheader" ? modelData.title : ""
                            font.family: "monospace"
                            font.pixelSize: 8
                            font.weight: Font.Bold
                            font.letterSpacing: 0.9
                            color: Qt.alpha(theme.foreground, 0.8)
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 1
                            color: Qt.alpha(theme.accent, 0.28)
                        }
                    }
                }

                // Module button row
                Rectangle {
                    anchors.fill: parent
                    visible: modelData.kind === "module"
                    color: sideMouse.containsMouse ? theme.accent : "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 7

                        Rectangle {
                            Layout.preferredWidth: 10
                            Layout.preferredHeight: 10
                            radius: Math.min(2, theme.radius)
                            color: modelData.kind === "module" ? root.swatchColor(modelData.data.colorToken) : "transparent"
                            border.width: 1
                            border.color: sideMouse.containsMouse ? theme.accentForeground : Qt.alpha(theme.foreground, 0.65)
                        }

                        Label {
                            Layout.fillWidth: true
                            text: {
                                const _l = (typeof translator !== "undefined" && translator) ? translator.language : ""
                                return modelData.kind === "module" ? root.trDyn(modelData.data.name) : ""
                            }
                            font.family: "sans-serif"
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                            color: sideMouse.containsMouse ? theme.accentForeground : theme.foreground
                            elide: Text.ElideRight
                        }

                        Label {
                            text: modelData.kind === "module" ? (modelData.data.hp + "HP") : ""
                            font.family: "monospace"
                            font.pixelSize: 9
                            font.weight: Font.Medium
                            color: sideMouse.containsMouse ? theme.accentForeground : Qt.alpha(theme.foreground, 0.6)
                        }
                    }

                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: Qt.alpha(theme.foreground, 0.1)
                    }

                    MouseArea {
                        id: sideMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            searchInput.focus = false
                            if (modelData.kind === "module")
                                root.moduleAddRequested(modelData.data.id)
                        }
                    }
                }
            }
        }
    }
}
