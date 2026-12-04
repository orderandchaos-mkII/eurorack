import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1220
    height: 760
    minimumWidth: 860
    minimumHeight: 560
    visible: true
    title: backend.dirty ? qsTr("Eurorack — %1 *").arg(backend.patchName) : qsTr("Eurorack — %1").arg(backend.patchName)
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property bool modalOpen: addDialog.opened || patchDialog.opened || pluginsDialog.opened || midiDialog.opened || quitDialog.opened || help.opened
    readonly property bool typing: modalOpen || patchNameInput.activeFocus || codeEditor.activeFocus

    property bool codeDrawerOpen: false
    property bool codeDirtyFromRack: false
    property string pendingModuleId: ""
    property string pendingPortId: ""
    property bool pendingIsOutput: false
    property bool cableDragActive: false
    property real dragPointerX: 0
    property real dragPointerY: 0
    property string detachedCableId: ""
    property string detachedOldToMod: ""
    property string detachedOldToPort: ""
    property int detachedColorIndex: 0
    property string lastCtrlCableJackKey: ""
    property int ctrlCableCycleIndex: 0
    property string dropTargetKey: ""
    readonly property string pendingKey: pendingModuleId !== ""
        ? ((pendingIsOutput ? "out:" : "in:") + pendingModuleId + "." + pendingPortId)
        : ""
    property string hoveredJackInfo: ""
    property var jackItems: ({})
    property var ghostJackItems: ({})
    property int jackLayoutRevision: 0
    property bool forceQuit: false

    // Module drag-and-drop state with rack-aligned shifting ghost
    property bool moduleDragActive: false
    property string draggedModuleId: ""
    property var draggedModuleData: null
    property int draggedModuleWidth: 72
    property int dragGhostRow: 1
    property int dragGhostIndex: 0
    property real moduleDragPointerX: 0
    property real moduleDragPointerY: 0
    property real moduleDragGrabX: 0
    property real moduleDragGrabY: 0

    onActiveChanged: backend.windowActive = active

    onClosing: function(close) {
        if (backend.dirty && !forceQuit) {
            close.accepted = false
            quitDialog.open()
        }
    }

    function requestQuit() {
        if (backend.dirty) {
            quitDialog.open()
        } else {
            forceQuit = true
            Qt.quit()
        }
    }

    function cancelPendingCable() {
        pendingModuleId = ""
        pendingPortId = ""
        pendingIsOutput = false
        cableDragActive = false
        detachedCableId = ""
        detachedOldToMod = ""
        detachedOldToPort = ""
        detachedColorIndex = 0
        dropTargetKey = ""
    }

    function modulePanelWidth(mod) {
        if (!mod)
            return 72
        return mod.type === "seq" ? Math.max(108, mod.hp * 24) : Math.max(52, mod.hp * 24)
    }

    function rowDisplayWidth(rowNum) {
        const list = modulesInRow(rowNum)
        let w = 0
        for (let i = 0; i < list.length; ++i) {
            if (moduleDragActive && list[i].id === draggedModuleId)
                continue
            w += modulePanelWidth(list[i])
        }
        if (moduleDragActive && dragGhostRow === rowNum)
            w += draggedModuleWidth
        return w
    }

    function moduleSlotX(rowNum, modId) {
        const list = modulesInRow(rowNum)
        let x = 0
        let slot = 0
        for (let i = 0; i < list.length; ++i) {
            const m = list[i]
            if (moduleDragActive && m.id === draggedModuleId)
                continue
            if (moduleDragActive && dragGhostRow === rowNum && slot === dragGhostIndex)
                x += draggedModuleWidth
            if (m.id === modId)
                return x
            x += modulePanelWidth(m)
            slot += 1
        }
        return x
    }

    function ghostSlotX(rowNum) {
        if (!moduleDragActive || dragGhostRow !== rowNum)
            return 0
        const list = modulesInRow(rowNum)
        let x = 0
        let slot = 0
        for (let i = 0; i < list.length; ++i) {
            const m = list[i]
            if (m.id === draggedModuleId)
                continue
            if (slot === dragGhostIndex)
                return x
            x += modulePanelWidth(m)
            slot += 1
        }
        return x
    }

    function computeGhostDropSlot(stageX, stageY) {
        // Each rack row is 376px tall with 14px vertical spacing.
        const rawRow = Math.floor(stageY / (376 + 14)) + 1
        const candidateRow = Math.max(1, Math.min(backend.rowCount, rawRow))
        const modHp = draggedModuleData ? draggedModuleData.hp : 0
        let targetRow = dragGhostRow
        if (backend.rowUsedHp(candidateRow, draggedModuleId) + modHp <= 84)
            targetRow = candidateRow

        const list = modulesInRow(targetRow)
        let x = 2
        let slot = 0
        for (let i = 0; i < list.length; ++i) {
            const m = list[i]
            if (m.id === draggedModuleId)
                continue
            const w = modulePanelWidth(m)
            if (stageX < x + w * 0.5)
                return { row: targetRow, index: slot }
            x += w
            slot += 1
        }
        return { row: targetRow, index: slot }
    }

    function beginModuleDrag(modData, sourceItem, grabX, grabY, curX, curY) {
        cancelPendingCable()
        const pt = sourceItem.mapToItem(rackStage, curX, curY)
        draggedModuleId = modData.id
        draggedModuleData = modData
        draggedModuleWidth = modulePanelWidth(modData)
        dragGhostRow = modData.row
        dragGhostIndex = modData.index
        moduleDragGrabX = grabX
        moduleDragGrabY = grabY
        moduleDragPointerX = pt.x
        moduleDragPointerY = pt.y
        ghostJackItems = ({})
        moduleDragActive = true
        jackLayoutRevision += 1
    }

    function updateModuleDrag(sourceItem, curX, curY) {
        if (!moduleDragActive)
            return
        const pt = sourceItem.mapToItem(rackStage, curX, curY)
        moduleDragPointerX = pt.x
        moduleDragPointerY = pt.y
        const slot = computeGhostDropSlot(pt.x, pt.y)
        if (slot.row !== dragGhostRow || slot.index !== dragGhostIndex) {
            dragGhostRow = slot.row
            dragGhostIndex = slot.index
            jackLayoutRevision += 1
        }
    }

    function finishModuleDrag() {
        if (!moduleDragActive)
            return
        const id = draggedModuleId
        const targetRow = dragGhostRow
        const targetIdx = dragGhostIndex
        cancelModuleDrag()
        if (id !== "")
            backend.moveModuleTo(id, targetRow, targetIdx)
    }

    function cancelModuleDrag() {
        moduleDragActive = false
        draggedModuleId = ""
        draggedModuleData = null
        ghostJackItems = ({})
        jackLayoutRevision += 1
    }

    function registerGhostJackItem(key, item) {
        ghostJackItems[key] = item
        jackLayoutRevision += 1
    }

    function unregisterGhostJackItem(key, item) {
        if (ghostJackItems[key] === item) {
            delete ghostJackItems[key]
            jackLayoutRevision += 1
        }
    }

    function findJackNearStagePoint(sx, sy, wantOutput) {
        let best = null
        let bestDistSq = 26 * 26
        const keys = Object.keys(jackItems)
        for (let i = 0; i < keys.length; ++i) {
            const k = keys[i]
            const isOut = k.indexOf("out:") === 0
            if (isOut !== wantOutput)
                continue
            const item = jackItems[k]
            if (!item)
                continue
            const pt = item.mapToItem(rackStage, item.width * 0.5, item.height * 0.5)
            const dx = pt.x - sx
            const dy = pt.y - sy
            const d2 = dx * dx + dy * dy
            if (d2 <= bestDistSq) {
                bestDistSq = d2
                const body = k.slice(isOut ? 4 : 3)
                const dot = body.lastIndexOf(".")
                best = {
                    key: k,
                    moduleId: body.slice(0, dot),
                    portId: body.slice(dot + 1),
                    isOutput: isOut
                }
            }
        }
        return best
    }

    function beginJackDrag(moduleId, portId, isOutput, shiftHeld, ctrlHeld, jackItem, lx, ly) {
        const pt = jackItem.mapToItem(rackStage, lx, ly)
        dragPointerX = pt.x
        dragPointerY = pt.y
        cableDragActive = true
        detachedCableId = ""
        detachedOldToMod = ""
        detachedOldToPort = ""
        detachedColorIndex = 0
        dropTargetKey = ""

        const jackKey = (isOutput ? "out:" : "in:") + moduleId + "." + portId
        const list = backend.cables
        const existing = []
        for (let i = 0; i < list.length; ++i) {
            const c = list[i]
            if ((isOutput && c.fromModule === moduleId && c.fromPort === portId)
                || (!isOutput && c.toModule === moduleId && c.toPort === portId)) {
                existing.push(c)
            }
        }

        // Plain drag on any connected jack detaches that end (anchoring the opposite end).
        // Shift+Drag always starts a new cable (multi-cable fan-out from busy outputs).
        // Ctrl+Drag cycles through multiple cables attached to the same jack.
        if (!shiftHeld && existing.length > 0) {
            let cable = existing[0]
            if (ctrlHeld) {
                if (lastCtrlCableJackKey === jackKey) {
                    ctrlCableCycleIndex = (ctrlCableCycleIndex + 1) % existing.length
                } else {
                    lastCtrlCableJackKey = jackKey
                    ctrlCableCycleIndex = 0
                }
                cable = existing[ctrlCableCycleIndex]
            }
            detachedCableId = cable.id
            detachedOldToMod = cable.toModule
            detachedOldToPort = cable.toPort
            detachedColorIndex = cable.colorIndex
            if (isOutput) {
                pendingModuleId = cable.toModule
                pendingPortId = cable.toPort
                pendingIsOutput = false
            } else {
                pendingModuleId = cable.fromModule
                pendingPortId = cable.fromPort
                pendingIsOutput = true
            }
            return
        }

        pendingModuleId = moduleId
        pendingPortId = portId
        pendingIsOutput = isOutput
    }

    function updateJackDrag(jackItem, lx, ly) {
        if (!cableDragActive)
            return
        const pt = jackItem.mapToItem(rackStage, lx, ly)
        dragPointerX = pt.x
        dragPointerY = pt.y
        const hit = findJackNearStagePoint(pt.x, pt.y, !pendingIsOutput)
        dropTargetKey = hit ? hit.key : ""
    }

    function finishJackDrag(jackItem, lx, ly) {
        if (!cableDragActive)
            return
        const pt = jackItem.mapToItem(rackStage, lx, ly)
        const hit = findJackNearStagePoint(pt.x, pt.y, !pendingIsOutput)
        if (hit && hit.isOutput !== pendingIsOutput) {
            const fromMod = pendingIsOutput ? pendingModuleId : hit.moduleId
            const fromPort = pendingIsOutput ? pendingPortId : hit.portId
            const toMod = pendingIsOutput ? hit.moduleId : pendingModuleId
            const toPort = pendingIsOutput ? hit.portId : pendingPortId
            if (detachedCableId !== "") {
                backend.moveCable(detachedOldToMod, detachedOldToPort, fromMod, fromPort, toMod, toPort)
            } else {
                backend.connectCable(fromMod, fromPort, toMod, toPort)
            }
        } else if (detachedCableId !== "") {
            // Dragged a connected jack onto empty space -> unplug cleanly.
            backend.disconnectCable(detachedOldToMod, detachedOldToPort)
        }
        cancelPendingCable()
    }

    function midiMappedParamSet() {
        const out = ({})
        const map = backend.midiMappings
        const keys = Object.keys(map)
        for (let i = 0; i < keys.length; ++i) {
            const entry = map[keys[i]]
            if (entry && entry.moduleId && entry.paramId)
                out[entry.moduleId + "." + entry.paramId] = keys[i]
        }
        return out
    }

    function handleJackClick(moduleId, portId, isOutput) {
        if (pendingModuleId === "") {
            pendingModuleId = moduleId
            pendingPortId = portId
            pendingIsOutput = isOutput
            return
        }
        if (pendingModuleId === moduleId && pendingPortId === portId && pendingIsOutput === isOutput) {
            cancelPendingCable()
            return
        }
        if (pendingIsOutput === isOutput) {
            pendingModuleId = moduleId
            pendingPortId = portId
            return
        }
        if (pendingIsOutput && !isOutput) {
            backend.connectCable(pendingModuleId, pendingPortId, moduleId, portId)
        } else {
            backend.connectCable(moduleId, portId, pendingModuleId, pendingPortId)
        }
        cancelPendingCable()
    }

    function connectedPortMap() {
        const map = ({})
        const list = backend.cables
        for (let i = 0; i < list.length; ++i) {
            const c = list[i]
            map["out:" + c.fromModule + "." + c.fromPort] = true
            map["in:" + c.toModule + "." + c.toPort] = true
        }
        return map
    }

    function modulesInRow(rowNum) {
        const out = []
        const all = backend.modules
        for (let i = 0; i < all.length; ++i) {
            if (all[i].row === rowNum)
                out.push(all[i])
        }
        return out
    }

    function sidebarItems() {
        const order = ["midi", "clock", "sequencer", "source", "voice", "filter", "modulation", "effect", "utility", "output"]
        const byCat = ({})
        const catList = backend.catalog
        for (let i = 0; i < catList.length; ++i) {
            const m = catList[i]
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
            for (let k = 0; k < byCat[cat].length; ++k) {
                rows.push({ kind: "module", data: byCat[cat][k] })
            }
        }
        return rows
    }

    function swatchColor(token) {
        let s = 2
        if (token === "module-color-one") s = 0
        else if (token === "module-color-three") s = 2
        else if (token === "module-color-five") s = 4
        else if (token === "module-color-six") s = 5
        else if (token === "module-color-eight") s = 6
        else if (token === "module-color-eleven") s = 7
        return theme.light
            ? Qt.darker(theme.background, 1.04 + s * 0.03)
            : Qt.lighter(theme.background, 1.15 + s * 0.06)
    }

    function registerJackItem(key, item) {
        jackItems[key] = item
        jackLayoutRevision += 1
    }

    function unregisterJackItem(key, item) {
        if (jackItems[key] === item) {
            delete jackItems[key]
            jackLayoutRevision += 1
        }
    }

    function syncCodeFromRack() {
        codeEditor.text = backend.patchCode
        codeDirtyFromRack = false
    }

    function toggleCodeDrawer() {
        codeDrawerOpen = !codeDrawerOpen
        if (codeDrawerOpen)
            syncCodeFromRack()
    }

    Component.onCompleted: syncCodeFromRack()

    Connections {
        target: backend
        function onRackChanged() {
            win.jackLayoutRevision += 1
            repositionTimer.restart()
        }
        function onPatchCodeChanged() {
            if (!win.codeDrawerOpen)
                return
            if (!codeEditor.activeFocus)
                win.syncCodeFromRack()
            else
                win.codeDirtyFromRack = true
        }
    }

    Timer {
        id: repositionTimer
        interval: 24
        repeat: false
        onTriggered: win.jackLayoutRevision += 1
    }

    // Inline industrial flat button component matching eurorack-js #toolbar button
    component IndustrialButton: Rectangle {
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

    // Keyboard shortcuts (single-key bindings auto-disabled while typing in fields or code editor)
    Shortcut { sequence: "Space"; enabled: !win.typing; onActivated: backend.togglePlayback() }
    Shortcut { sequence: "Media Toggle Play Pause"; onActivated: backend.togglePlayback() }
    Shortcut { sequence: "Media Play"; onActivated: backend.startAudio() }
    Shortcut { sequence: "Media Pause"; onActivated: backend.stopAudio() }
    Shortcut { sequence: "Media Stop"; onActivated: backend.stopAudio() }
    Shortcut { sequence: "R"; enabled: !win.typing; onActivated: backend.resetRack() }
    Shortcut { sequence: "A"; enabled: !win.typing; onActivated: addDialog.open() }
    Shortcut { sequence: "P"; enabled: !win.typing; onActivated: patchDialog.open() }
    Shortcut { sequence: "M"; enabled: !win.typing; onActivated: { backend.refreshMidiPorts(); midiDialog.open() } }
    Shortcut { sequence: "G"; enabled: !win.typing; onActivated: pluginsDialog.open() }
    Shortcut { sequence: "C"; enabled: !win.typing; onActivated: backend.cablesDimmed = !backend.cablesDimmed }
    Shortcut { sequence: "Ctrl+`"; onActivated: win.toggleCodeDrawer() }
    Shortcut { sequence: "Ctrl+Return"; enabled: win.codeDrawerOpen; onActivated: backend.applyPatchScript(codeEditor.text) }
    Shortcut { sequence: "["; enabled: !win.typing && backend.selectedModuleId !== ""; onActivated: backend.moveModule(backend.selectedModuleId, -1) }
    Shortcut { sequence: "]"; enabled: !win.typing && backend.selectedModuleId !== ""; onActivated: backend.moveModule(backend.selectedModuleId, 1) }
    Shortcut { sequence: "Delete"; enabled: !win.typing && backend.selectedModuleIds.length > 0; onActivated: backend.removeSelectedModules() }
    Shortcut { sequence: "Backspace"; enabled: !win.typing && backend.selectedModuleIds.length > 0; onActivated: backend.removeSelectedModules() }
    Shortcut { sequences: [StandardKey.Copy]; enabled: !win.typing && backend.selectedModuleIds.length > 0; onActivated: backend.copySelectedModules() }
    Shortcut { sequences: [StandardKey.Paste]; enabled: !win.typing; onActivated: backend.pasteModules() }
    Shortcut { sequence: "Escape"; enabled: !win.modalOpen && (win.moduleDragActive || win.pendingModuleId !== "" || win.codeDrawerOpen || backend.selectedModuleIds.length > 0); onActivated: {
        if (win.moduleDragActive)
            win.cancelModuleDrag()
        else if (win.pendingModuleId !== "")
            win.cancelPendingCable()
        else if (win.codeDrawerOpen)
            win.codeDrawerOpen = false
        else
            backend.clearSelection()
    } }
    Shortcut { sequences: [StandardKey.Undo]; enabled: !win.typing; onActivated: backend.undo() }
    Shortcut { sequences: [StandardKey.Redo]; enabled: !win.typing; onActivated: backend.redo() }
    Shortcut { sequences: [StandardKey.Open]; enabled: !win.modalOpen; onActivated: backend.requestOpenPatch() }
    Shortcut { sequences: [StandardKey.Save]; enabled: !win.modalOpen; onActivated: backend.requestSavePatch() }
    Shortcut { sequence: "?"; enabled: !patchNameInput.activeFocus && !codeEditor.activeFocus; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: !win.typing; onActivated: win.requestQuit() }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // Top industrial toolbar (52px, 3px solid ink bottom border — matches eurorack-js #toolbar)
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 52
                color: theme.background

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 6

                    IndustrialButton {
                        id: playButton
                        objectName: "playButton"
                        text: backend.playing ? qsTr("Stop") : qsTr("Start")
                        primary: true
                        onClicked: backend.togglePlayback()
                    }

                    IndustrialButton {
                        objectName: "resetButton"
                        text: qsTr("Reset")
                        onClicked: backend.resetRack()
                    }

                    Rectangle {
                        Layout.preferredWidth: 2
                        Layout.preferredHeight: 30
                        color: theme.foreground
                    }

                    // Inline patch name field (matches eurorack-js #patchName)
                    Rectangle {
                        Layout.preferredWidth: 148
                        Layout.preferredHeight: 30
                        color: patchNameInput.activeFocus ? theme.accent : theme.background
                        border.width: 2
                        border.color: theme.foreground

                        TextInput {
                            id: patchNameInput
                            anchors.fill: parent
                            anchors.leftMargin: 6
                            anchors.rightMargin: 6
                            verticalAlignment: TextInput.AlignVCenter
                            clip: true
                            selectByMouse: true
                            text: backend.patchName
                            font.family: "monospace"
                            font.pixelSize: 11
                            font.weight: Font.Black
                            color: activeFocus ? theme.accentForeground : theme.foreground
                            onEditingFinished: {
                                backend.patchName = text
                                focus = false
                            }
                        }
                    }

                    IndustrialButton {
                        objectName: "saveButton"
                        text: qsTr("Save")
                        primary: backend.dirty
                        onClicked: backend.requestSavePatch()
                    }

                    IndustrialButton {
                        objectName: "patchButton"
                        text: qsTr("Patches")
                        onClicked: patchDialog.open()
                    }

                    Rectangle {
                        Layout.preferredWidth: 2
                        Layout.preferredHeight: 30
                        color: theme.foreground
                    }

                    IndustrialButton {
                        objectName: "addRowButton"
                        text: qsTr("+ Row")
                        onClicked: backend.addRackRow()
                    }

                    IndustrialButton {
                        objectName: "removeRowButton"
                        text: qsTr("- Row")
                        onClicked: backend.removeRackRow()
                    }

                    IndustrialButton {
                        objectName: "clearCablesButton"
                        text: qsTr("Clear Cables")
                        onClicked: backend.clearCables()
                    }

                    IndustrialButton {
                        id: dimCablesButton
                        objectName: "dimCablesButton"
                        text: backend.cablesDimmed ? qsTr("Cables: Dim") : qsTr("Cables: Full")
                        active: !backend.cablesDimmed
                        onClicked: backend.cablesDimmed = !backend.cablesDimmed
                    }

                    Rectangle {
                        Layout.preferredWidth: 2
                        Layout.preferredHeight: 30
                        color: theme.foreground
                    }

                    IndustrialButton {
                        objectName: "midiButton"
                        text: qsTr("MIDI")
                        active: backend.midiConnectedPort !== ""
                        onClicked: {
                            backend.refreshMidiPorts()
                            midiDialog.open()
                        }
                    }

                    IndustrialButton {
                        objectName: "midiLearnButton"
                        text: qsTr("Learn")
                        active: backend.midiLearnActive
                        onClicked: backend.midiLearnActive = !backend.midiLearnActive
                    }

                    Item { Layout.fillWidth: true }

                    // Compact stereo master waveform + L/R meters
                    Rectangle {
                        Layout.preferredWidth: 118
                        Layout.preferredHeight: 30
                        color: theme.light ? "#151813" : "#070a07"
                        border.width: 2
                        border.color: theme.foreground

                        RowLayout {
                            anchors.fill: parent
                            anchors.margins: 3
                            spacing: 4

                            Canvas {
                                id: waveCanvas
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                property var waveSamples: backend.masterWave
                                property color lineColor: theme.accent
                                property bool activeTrace: backend.playing
                                onWaveSamplesChanged: requestPaint()
                                onLineColorChanged: requestPaint()
                                onActiveTraceChanged: requestPaint()
                                onPaint: {
                                    const ctx = getContext("2d")
                                    ctx.clearRect(0, 0, width, height)
                                    const midY = height * 0.5
                                    ctx.strokeStyle = "rgba(184, 255, 155, 0.2)"
                                    ctx.lineWidth = 1
                                    ctx.beginPath()
                                    ctx.moveTo(0, midY)
                                    ctx.lineTo(width, midY)
                                    ctx.stroke()

                                    ctx.save()
                                    ctx.globalAlpha = activeTrace ? 1.0 : 0.45
                                    ctx.strokeStyle = "#b8ff9b"
                                    ctx.lineWidth = 1.5
                                    ctx.beginPath()
                                    const count = waveSamples ? waveSamples.length : 0
                                    if (count < 2) {
                                        ctx.moveTo(0, midY)
                                        ctx.lineTo(width, midY)
                                    } else {
                                        const amp = midY - 2
                                        for (let i = 0; i < count; ++i) {
                                            const x = (i / (count - 1)) * width
                                            const s = Math.max(-1, Math.min(1, waveSamples[i]))
                                            const y = midY - s * amp
                                            if (i === 0)
                                                ctx.moveTo(x, y)
                                            else
                                                ctx.lineTo(x, y)
                                        }
                                    }
                                    ctx.stroke()
                                    ctx.restore()
                                }
                            }

                            Row {
                                Layout.preferredWidth: 10
                                Layout.fillHeight: true
                                spacing: 2

                                Rectangle {
                                    width: 4
                                    height: parent.height
                                    color: "#222922"
                                    Rectangle {
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        height: Math.max(0, Math.min(parent.height, parent.height * backend.masterPeakL))
                                        color: backend.masterPeakL > 0.9 ? theme.accent : "#b8ff9b"
                                    }
                                }

                                Rectangle {
                                    width: 4
                                    height: parent.height
                                    color: "#222922"
                                    Rectangle {
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        height: Math.max(0, Math.min(parent.height, parent.height * backend.masterPeakR))
                                        color: backend.masterPeakR > 0.9 ? theme.accent : "#b8ff9b"
                                    }
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.preferredWidth: 2
                        Layout.preferredHeight: 30
                        color: theme.foreground
                    }

                    IndustrialButton {
                        id: codeToggleButton
                        objectName: "codeButton"
                        text: qsTr("Code")
                        active: win.codeDrawerOpen
                        onClicked: win.toggleCodeDrawer()
                    }

                    IndustrialButton {
                        objectName: "pluginsButton"
                        text: qsTr("Plugins")
                        onClicked: pluginsDialog.open()
                    }

                    IndustrialButton {
                        objectName: "helpButton"
                        text: "?"
                        onClicked: help.open()
                    }
                }

                // 3px solid ink bottom toolbar border
                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 3
                    color: theme.foreground
                }
            }

            // Dismissible error strip
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: backend.errorMessage !== "" ? 32 : 0
                visible: backend.errorMessage !== ""
                color: theme.colors.red || theme.accent

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 8
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        text: backend.errorMessage
                        color: "white"
                        font.family: "monospace"
                        font.pixelSize: 11
                        font.bold: true
                        elide: Text.ElideRight
                    }

                    Button {
                        id: dismissErrorButton
                        text: qsTr("Dismiss")
                        flat: true
                        Material.roundedScale: theme.radius
                        focusPolicy: Qt.NoFocus
                        onClicked: backend.clearError()
                        contentItem: Label {
                            text: dismissErrorButton.text
                            color: "white"
                            font.family: "monospace"
                            font.pixelSize: 10
                            font.bold: true
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
            }

            // Main app container: left 180px sidebar + multi-row rack area (matches eurorack-js .app-container)
            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                // Left module sidebar with signature 18px accent stripe + 3px ink divider
                Rectangle {
                    id: sidebar
                    objectName: "sidebar"
                    Layout.preferredWidth: 184
                    Layout.fillHeight: true
                    color: theme.background

                    // Signature 18px vertical accent stripe on the left edge
                    Rectangle {
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        width: 18
                        color: theme.accent
                    }

                    // 3px solid ink right border
                    Rectangle {
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        width: 3
                        color: theme.foreground
                    }

                    ListView {
                        anchors.fill: parent
                        anchors.leftMargin: 18
                        anchors.rightMargin: 3
                        clip: true
                        model: win.sidebarItems()

                        delegate: Item {
                            required property var modelData
                            width: ListView.view.width
                            height: modelData.kind === "header" ? 28 : 34

                            // Category header
                            Rectangle {
                                anchors.fill: parent
                                visible: modelData.kind === "header"
                                color: theme.background

                                Label {
                                    anchors.left: parent.left
                                    anchors.leftMargin: 10
                                    anchors.bottom: parent.bottom
                                    anchors.bottomMargin: 4
                                    text: modelData.kind === "header" ? modelData.title : ""
                                    font.family: "monospace"
                                    font.pixelSize: 10
                                    font.weight: Font.Black
                                    font.letterSpacing: 1.0
                                    color: theme.foreground
                                }

                                Rectangle {
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.bottom: parent.bottom
                                    height: 1
                                    color: theme.foreground
                                }
                            }

                            // Module button row
                            Rectangle {
                                anchors.fill: parent
                                visible: modelData.kind === "module"
                                color: sideMouse.containsMouse ? theme.accent : theme.background

                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    spacing: 8

                                    Rectangle {
                                        Layout.preferredWidth: 12
                                        Layout.preferredHeight: 12
                                        color: modelData.kind === "module" ? win.swatchColor(modelData.data.colorToken) : "transparent"
                                        border.width: 2
                                        border.color: theme.foreground
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        text: modelData.kind === "module" ? modelData.data.name : ""
                                        font.family: "monospace"
                                        font.pixelSize: 11
                                        font.weight: Font.Black
                                        color: sideMouse.containsMouse ? theme.accentForeground : theme.foreground
                                        elide: Text.ElideRight
                                    }

                                    Label {
                                        text: modelData.kind === "module" ? (modelData.data.hp + "HP") : ""
                                        font.family: "monospace"
                                        font.pixelSize: 9
                                        font.weight: Font.Black
                                        color: sideMouse.containsMouse ? theme.accentForeground : theme.foreground
                                    }
                                }

                                Rectangle {
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.bottom: parent.bottom
                                    height: 1
                                    color: theme.foreground
                                }

                                MouseArea {
                                    id: sideMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        if (modelData.kind === "module")
                                            backend.addModule(modelData.data.id, 0)
                                    }
                                }
                            }
                        }
                    }
                }

                // Right rack container (paper background, stacked 84HP rack rows + cables)
                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    color: theme.background

                    Flickable {
                        id: rackFlick
                        anchors.fill: parent
                        anchors.margins: 14
                        clip: true
                        contentWidth: Math.max(width, rackRowsColumn.implicitWidth + 8)
                        contentHeight: Math.max(height, rackRowsColumn.implicitHeight + 48)
                        boundsBehavior: Flickable.StopAtBounds

                        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        Item {
                            id: rackStage
                            width: rackFlick.contentWidth
                            height: rackFlick.contentHeight

                            // Clicking outside all modules deselects any active selection & cancels pending cable
                            MouseArea {
                                objectName: "rackStageBackground"
                                anchors.fill: parent
                                z: -5
                                onClicked: {
                                    backend.clearSelection()
                                    if (win.pendingModuleId !== "")
                                        win.cancelPendingCable()
                                }
                            }

                            Column {
                                id: rackRowsColumn
                                anchors.top: parent.top
                                anchors.left: parent.left
                                spacing: 14
                                // Keep hardware skiff rows left-to-right across all languages.
                                LayoutMirroring.enabled: false
                                LayoutMirroring.childrenInherit: true

                                Repeater {
                                    model: backend.rowCount
                                    delegate: Rectangle {
                                        id: rackRowFrame
                                        objectName: "rack-row-" + rowNumber
                                        required property int index
                                        readonly property int rowNumber: index + 1
                                        readonly property var rowModules: win.modulesInRow(rowNumber)

                                        width: Math.max(rackFlick.width - 12, rowPanels.width + 48, 860)
                                        height: 376
                                        color: theme.light
                                            ? Qt.darker(theme.background, 1.03)
                                            : Qt.lighter(theme.background, 1.08)
                                        border.width: 3
                                        border.color: theme.foreground

                                        // Clicking empty space in a row deselects modules and targets this row for Ctrl+V paste
                                        MouseArea {
                                            anchors.fill: parent
                                            z: -2
                                            onClicked: {
                                                backend.clearSelection(rackRowFrame.rowNumber)
                                                if (win.pendingModuleId !== "")
                                                    win.cancelPendingCable()
                                            }
                                        }

                                        // Top 6px solid ink rack rail
                                        Rectangle {
                                            anchors.top: parent.top
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            height: 6
                                            color: theme.foreground
                                        }

                                        // Bottom 6px solid ink rack rail
                                        Rectangle {
                                            anchors.bottom: parent.bottom
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            height: 6
                                            color: theme.foreground
                                        }

                                        Item {
                                            id: rowPanels
                                            anchors.left: parent.left
                                            anchors.leftMargin: 2
                                            anchors.verticalCenter: parent.verticalCenter
                                            width: win.rowDisplayWidth(rackRowFrame.rowNumber)
                                            height: 364

                                            Repeater {
                                                model: rackRowFrame.rowModules
                                                delegate: RackModulePanel {
                                                    required property var modelData
                                                    readonly property bool isBeingDragged: win.moduleDragActive && win.draggedModuleId === modelData.id
                                                    moduleData: modelData
                                                    x: isBeingDragged ? 0 : win.moduleSlotX(rackRowFrame.rowNumber, modelData.id)
                                                    y: 0
                                                    opacity: isBeingDragged ? 0.0 : 1.0
                                                    z: isBeingDragged ? -2 : 1
                                                    Behavior on x {
                                                        enabled: win.moduleDragActive && !isBeingDragged
                                                        NumberAnimation { duration: 110; easing.type: Easing.OutCubic }
                                                    }
                                                    onXChanged: win.jackLayoutRevision += 1
                                                    liveParams: backend.moduleParams[modelData.id] || ({})
                                                    moduleLeds: backend.leds[modelData.id] || ({})
                                                    connectedPorts: win.connectedPortMap()
                                                    selected: backend.selectedModuleIds.indexOf(modelData.id) !== -1
                                                    pendingKey: win.pendingKey
                                                    dropTargetKey: win.dropTargetKey
                                                    pendingIsOutput: win.pendingIsOutput
                                                    midiLearnActive: backend.midiLearnActive
                                                    midiLearnTarget: backend.midiLearnTarget
                                                    midiMappedParams: win.midiMappedParamSet()

                                                    onSelectRequested: function(id, sh, ct) { backend.selectModule(id, sh, ct) }
                                                    onRemoveRequested: function(id) { backend.removeModule(id) }
                                                    onModuleDragStarted: function(md, item, gx, gy, cx, cy) { win.beginModuleDrag(md, item, gx, gy, cx, cy) }
                                                    onModuleDragMoved: function(item, cx, cy) { win.updateModuleDrag(item, cx, cy) }
                                                    onModuleDragEnded: function() { win.finishModuleDrag() }
                                                    onModuleDragCanceled: win.cancelModuleDrag()
                                                    onParamEdited: function(id, param, value, commit) { backend.setModuleParam(id, param, value, commit) }
                                                    onParamDragFinished: backend.commitHistory()
                                                    onMidiLearnSelected: function(id, param) { backend.midiLearnTarget = id + "." + param }
                                                    onClickedJack: function(id, port, isOut) { win.handleJackClick(id, port, isOut) }
                                                    onJackDragStarted: function(id, port, isOut, sh, ct, item, lx, ly) { win.beginJackDrag(id, port, isOut, sh, ct, item, lx, ly) }
                                                    onJackDragMoved: function(item, lx, ly) { win.updateJackDrag(item, lx, ly) }
                                                    onJackDragEnded: function(item, lx, ly) { win.finishJackDrag(item, lx, ly) }
                                                    onDisconnectRequested: function(id, port, isOut) { backend.disconnectPort(id, port, isOut) }
                                                    onHoveredJack: function(id, port, label, sig, isOut, entered) {
                                                        if (entered) {
                                                            win.hoveredJackInfo = id + "." + port + " (" + sig + (isOut ? " out" : " in") + ")"
                                                        } else {
                                                            win.hoveredJackInfo = ""
                                                        }
                                                    }
                                                    onJackRegistered: function(k, item) { win.registerJackItem(k, item) }
                                                    onJackUnregistered: function(k, item) { win.unregisterJackItem(k, item) }
                                                }
                                            }

                                            // Rack-aligned module ghost placeholder that shifts neighbors over
                                            Loader {
                                                active: win.moduleDragActive && win.dragGhostRow === rackRowFrame.rowNumber && win.draggedModuleData !== null
                                                x: win.ghostSlotX(rackRowFrame.rowNumber)
                                                y: 0
                                                z: 5
                                                Behavior on x {
                                                    enabled: win.moduleDragActive
                                                    NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
                                                }
                                                onXChanged: win.jackLayoutRevision += 1
                                                sourceComponent: RackModulePanel {
                                                    moduleData: win.draggedModuleData
                                                    isGhost: true
                                                    opacity: 0.55
                                                    liveParams: win.draggedModuleData ? (backend.moduleParams[win.draggedModuleData.id] || ({})) : ({})
                                                    moduleLeds: win.draggedModuleData ? (backend.leds[win.draggedModuleData.id] || ({})) : ({})
                                                    connectedPorts: win.connectedPortMap()
                                                    onJackRegistered: function(k, item) { win.registerGhostJackItem(k, item) }
                                                    onJackUnregistered: function(k, item) { win.unregisterGhostJackItem(k, item) }
                                                }
                                            }
                                        }

                                        Label {
                                            anchors.left: parent.left
                                            anchors.leftMargin: 18
                                            anchors.verticalCenter: parent.verticalCenter
                                            visible: rackRowFrame.rowModules.length === 0 && !(win.moduleDragActive && win.dragGhostRow === rackRowFrame.rowNumber)
                                            font.family: "monospace"
                                            font.pixelSize: 11
                                            color: theme.colors.muted || theme.foreground
                                            opacity: 0.75
                                            text: qsTr("Row %1 — click a module in the sidebar or press A").arg(rackRowFrame.rowNumber)
                                        }
                                    }
                                }

                                // Helper text instructions below the racks to the left (matches eurorack-js .cable-hints)
                                Column {
                                    objectName: "cableHintsBlock"
                                    spacing: 3
                                    topPadding: 4
                                    leftPadding: 2

                                    Label {
                                        font.family: "monospace"
                                        font.pixelSize: 10
                                        color: theme.colors.muted || theme.foreground
                                        opacity: 0.85
                                        text: qsTr("Drag a panel to reorder it or move it between rows. Drag sockets to add or move cable ends.")
                                    }
                                    Label {
                                        font.family: "monospace"
                                        font.pixelSize: 10
                                        color: theme.colors.muted || theme.foreground
                                        opacity: 0.85
                                        text: qsTr("Shift-drag to add another cable. Ctrl-drag to cycle cables on a busy jack.")
                                    }
                                    Label {
                                        font.family: "monospace"
                                        font.pixelSize: 10
                                        color: theme.colors.muted || theme.foreground
                                        opacity: 0.85
                                        text: qsTr("Right-click a socket or drop a cable on empty space to remove it.")
                                    }
                                    Label {
                                        font.family: "monospace"
                                        font.pixelSize: 10
                                        color: theme.colors.muted || theme.foreground
                                        opacity: 0.85
                                        text: qsTr("Click a panel to select it. Shift-click for a range or Ctrl-click to toggle individual panels.")
                                    }
                                    Label {
                                        font.family: "monospace"
                                        font.pixelSize: 10
                                        color: theme.colors.muted || theme.foreground
                                        opacity: 0.85
                                        text: qsTr("Ctrl+C copies modules with their internal cables. Ctrl+V pastes them. Click an empty row to paste there.")
                                    }
                                    Label {
                                        font.family: "monospace"
                                        font.pixelSize: 10
                                        color: theme.colors.muted || theme.foreground
                                        opacity: 0.85
                                        text: qsTr("Press C to dim cables · Ctrl+` for Patch Code · M for MIDI Setup · ? for shortcuts.")
                                    }
                                }
                            }

                            HoverHandler { id: stageHover }

                            CableOverlay {
                                id: cableOverlay
                                anchors.fill: parent
                                z: 50
                                cables: backend.cables
                                jackItems: win.jackItems
                                ghostJackItems: win.ghostJackItems
                                moduleDragActive: win.moduleDragActive
                                layoutRevision: win.jackLayoutRevision
                                dimmed: backend.cablesDimmed
                                pendingKey: win.pendingKey
                                detachedCableId: win.detachedCableId
                                detachedColorIndex: win.detachedColorIndex
                                pointerX: win.cableDragActive ? win.dragPointerX : stageHover.point.position.x
                                pointerY: win.cableDragActive ? win.dragPointerY : stageHover.point.position.y
                                pointerActive: win.cableDragActive || stageHover.hovered
                            }

                            // Floating lifted module preview following the cursor during module drag
                            Loader {
                                active: win.moduleDragActive && win.draggedModuleData !== null
                                x: win.moduleDragPointerX - win.moduleDragGrabX
                                y: win.moduleDragPointerY - win.moduleDragGrabY
                                z: 90
                                sourceComponent: RackModulePanel {
                                    moduleData: win.draggedModuleData
                                    isPreview: true
                                    opacity: 0.86
                                    liveParams: win.draggedModuleData ? (backend.moduleParams[win.draggedModuleData.id] || ({})) : ({})
                                    moduleLeds: win.draggedModuleData ? (backend.leds[win.draggedModuleData.id] || ({})) : ({})
                                    connectedPorts: win.connectedPortMap()
                                }
                            }
                        }
                    }
                }
            }

            // Patch Script Code Workbench Drawer (matches eurorack-js .patch-workbench)
            Rectangle {
                id: codeWorkbench
                objectName: "codeWorkbench"
                Layout.fillWidth: true
                Layout.preferredHeight: win.codeDrawerOpen ? 236 : 0
                visible: win.codeDrawerOpen
                color: theme.background

                Rectangle {
                    anchors.top: parent.top
                    anchors.left: parent.left
                    anchors.right: parent.right
                    height: 3
                    color: theme.foreground
                }

                ColumnLayout {
                    anchors.fill: parent
                    anchors.topMargin: 3
                    spacing: 0

                    // Workbench tab & action toolbar
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 36
                        color: theme.background

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 6

                            Rectangle {
                                Layout.preferredWidth: tabLbl.implicitWidth + 20
                                Layout.fillHeight: true
                                color: theme.accent
                                Label {
                                    id: tabLbl
                                    anchors.centerIn: parent
                                    text: qsTr("Patch Code").toUpperCase()
                                    font.family: "monospace"
                                    font.pixelSize: 10
                                    font.weight: Font.Black
                                    color: theme.accentForeground
                                }
                            }

                            IndustrialButton {
                                objectName: "applyCodeButton"
                                text: qsTr("Apply")
                                primary: true
                                onClicked: backend.applyPatchScript(codeEditor.text)
                            }

                            IndustrialButton {
                                objectName: "syncCodeButton"
                                text: qsTr("Sync")
                                onClicked: win.syncCodeFromRack()
                            }

                            IndustrialButton {
                                objectName: "copyCodeButton"
                                text: qsTr("Copy")
                                onClicked: backend.copyPatchCodeToClipboard()
                            }

                            IndustrialButton {
                                objectName: "pasteCodeButton"
                                text: qsTr("Paste & Apply")
                                onClicked: {
                                    const clip = backend.clipboardText()
                                    if (clip.trim() !== "") {
                                        codeEditor.text = clip
                                        backend.applyPatchScript(clip)
                                    }
                                }
                            }

                            Item { Layout.fillWidth: true }

                            Label {
                                text: backend.scriptStatus
                                font.family: "monospace"
                                font.pixelSize: 10
                                font.bold: true
                                color: backend.scriptHasError
                                    ? (theme.colors.red || theme.accent)
                                    : (theme.colors.green || theme.foreground)
                                elide: Text.ElideRight
                            }

                            IndustrialButton {
                                text: qsTr("Close")
                                onClicked: win.codeDrawerOpen = false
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

                    // 3:2 split: JS Patch Script editor + Diagnostics console
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        spacing: 0

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.preferredWidth: 3
                            color: "#15191c"

                            Flickable {
                                id: editorFlick
                                anchors.fill: parent
                                clip: true
                                contentWidth: Math.max(width, codeEditor.implicitWidth)
                                contentHeight: Math.max(height, codeEditor.implicitHeight)
                                ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                                TextArea {
                                    id: codeEditor
                                    objectName: "codeEditor"
                                    width: editorFlick.contentWidth
                                    height: Math.max(editorFlick.height, implicitHeight)
                                    padding: 10
                                    font.family: "monospace"
                                    font.pixelSize: 12
                                    color: "#d6e1e8"
                                    selectionColor: "#31516a"
                                    selectedTextColor: "#ffffff"
                                    wrapMode: TextEdit.NoWrap
                                    background: Rectangle { color: "transparent" }
                                }
                            }
                        }

                        Rectangle {
                            Layout.preferredWidth: 2
                            Layout.fillHeight: true
                            color: theme.foreground
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.preferredWidth: 2
                            color: theme.background

                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 10
                                spacing: 6

                                Label {
                                    text: qsTr("Diagnostics & Compatibility").toUpperCase()
                                    font.family: "monospace"
                                    font.pixelSize: 10
                                    font.weight: Font.Black
                                    color: theme.foreground
                                }

                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    font.family: "monospace"
                                    font.pixelSize: 11
                                    color: backend.scriptHasError
                                        ? (theme.colors.red || theme.accent)
                                        : (theme.colors.muted || theme.foreground)
                                    text: backend.scriptDiagnostics !== ""
                                        ? backend.scriptDiagnostics
                                        : qsTr("Compatible with eurorackjs.orderandchaos.xyz Patch Script. Press Ctrl+Enter to apply.")
                                }

                                Item { Layout.fillHeight: true }
                            }
                        }
                    }
                }
            }

            // Bottom status & hints bar
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                color: theme.background

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    height: 2
                    color: theme.foreground
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    spacing: 16

                    Label {
                        objectName: "statusText"
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        font.family: "monospace"
                        font.pixelSize: 10
                        font.bold: win.pendingModuleId !== ""
                        color: win.pendingModuleId !== "" ? theme.accent : (theme.colors.muted || theme.foreground)
                        text: {
                            if (backend.midiLearnActive) {
                                return backend.midiLearnTarget !== ""
                                    ? qsTr("MIDI Learn: move a CC controller to map %1").arg(backend.midiLearnTarget)
                                    : qsTr("MIDI Learn: click any knob to map it to a MIDI CC")
                            }
                            if (win.pendingModuleId !== "") {
                                return win.pendingIsOutput
                                    ? qsTr("Patching %1.%2 — click an input jack (Esc to cancel)").arg(win.pendingModuleId).arg(win.pendingPortId)
                                    : qsTr("Patching %1.%2 — click an output jack (Esc to cancel)").arg(win.pendingModuleId).arg(win.pendingPortId)
                            }
                            if (win.hoveredJackInfo !== "")
                                return win.hoveredJackInfo
                            if (backend.lastMidiActivity !== "")
                                return backend.lastMidiActivity
                            return qsTr("Drag jacks to patch (Shift: stack · Ctrl: cycle · Right-click: unplug) · Drag panels to reorder · C: dim cables · ? for shortcuts")
                        }
                    }

                    // Studio audio quality & RT DSP load readout (click to toggle 48 kHz / 96 kHz)
                    Rectangle {
                        objectName: "audioRateBadge"
                        implicitWidth: audioRateLabel.implicitWidth + 12
                        implicitHeight: 18
                        color: audioRateMouse.containsMouse ? theme.accent : "transparent"
                        border.width: 1
                        border.color: backend.xrunCount > 0 ? (theme.colors.red || theme.accent) : theme.foreground

                        Label {
                            id: audioRateLabel
                            anchors.centerIn: parent
                            font.family: "monospace"
                            font.pixelSize: 9
                            font.weight: Font.Bold
                            color: audioRateMouse.containsMouse ? theme.accentForeground : theme.foreground
                            text: {
                                const khz = (backend.sampleRate / 1000).toFixed(0) + " kHz"
                                if (!backend.playing)
                                    return khz
                                const drv = backend.audioBackendName !== "" ? (backend.audioBackendName + " · ") : ""
                                return drv + khz + " · " + backend.renderLoadPercent + "%"
                            }
                        }

                        MouseArea {
                            id: audioRateMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: backend.setSampleRate(backend.sampleRate === 48000 ? 96000 : 48000)
                        }
                    }

                    Label {
                        objectName: "moduleCountLabel"
                        font.family: "monospace"
                        font.pixelSize: 10
                        font.bold: true
                        color: theme.foreground
                        text: qsTr("%Ln modules", "", backend.moduleCount)
                    }

                    Label {
                        objectName: "cableCountLabel"
                        font.family: "monospace"
                        font.pixelSize: 10
                        font.bold: true
                        color: theme.foreground
                        text: qsTr("%Ln cables", "", backend.cableCount)
                    }
                }
            }
        }
    }

    // Add Module Dialog (keyboard quick-add from PluginRegistry)
    Dialog {
        id: addDialog
        objectName: "addDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("Add Module")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            radius: theme.radius
        }
        header: Rectangle {
            implicitHeight: 42
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                text: addDialog.title.toUpperCase()
                font.family: "monospace"
                font.pixelSize: 12
                font.weight: Font.Black
                color: theme.foreground
            }
        }

        ColumnLayout {
            implicitWidth: 380
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            ListView {
                Layout.fillWidth: true
                Layout.preferredHeight: 300
                clip: true
                model: backend.catalog
                spacing: 4

                delegate: Rectangle {
                    required property var modelData
                    width: ListView.view.width
                    height: 44
                    color: rowArea.containsMouse ? theme.accent : "transparent"
                    border.width: 1
                    border.color: theme.foreground

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 10

                        Label {
                            text: modelData.name
                            font.family: "monospace"
                            font.pixelSize: 12
                            font.weight: Font.Black
                            color: rowArea.containsMouse ? theme.accentForeground : theme.foreground
                            Layout.preferredWidth: 56
                        }

                        Label {
                            Layout.fillWidth: true
                            text: modelData.category.toUpperCase() + " · " + modelData.hp + "HP"
                            font.family: "monospace"
                            font.pixelSize: 11
                            color: rowArea.containsMouse ? theme.accentForeground : (theme.colors.muted || theme.foreground)
                            elide: Text.ElideRight
                        }

                        Label {
                            text: modelData.pluginId
                            font.family: "monospace"
                            font.pixelSize: 10
                            font.bold: true
                            color: rowArea.containsMouse ? theme.accentForeground : theme.accent
                        }
                    }

                    MouseArea {
                        id: rowArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            backend.addModule(modelData.id, 0)
                            addDialog.close()
                        }
                    }
                }
            }
        }
    }

    // Patch Selector & File I/O Dialog
    Dialog {
        id: patchDialog
        objectName: "patchDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("Patches")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            radius: theme.radius
        }
        header: Rectangle {
            implicitHeight: 42
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                text: patchDialog.title.toUpperCase()
                font.family: "monospace"
                font.pixelSize: 12
                font.weight: Font.Black
                color: theme.foreground
            }
        }

        ColumnLayout {
            implicitWidth: 420
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: backend.factoryPatches
                delegate: Rectangle {
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredHeight: 52
                    color: patchArea.containsMouse ? theme.accent : "transparent"
                    border.width: 1
                    border.color: theme.foreground

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        anchors.topMargin: 6
                        anchors.bottomMargin: 6
                        spacing: 2

                        Label {
                            Layout.fillWidth: true
                            text: modelData.name
                            font.family: "monospace"
                            font.pixelSize: 12
                            font.weight: Font.Black
                            color: patchArea.containsMouse ? theme.accentForeground : theme.foreground
                            elide: Text.ElideRight
                        }

                        Label {
                            Layout.fillWidth: true
                            text: modelData.description
                            font.family: "monospace"
                            font.pixelSize: 10
                            color: patchArea.containsMouse ? theme.accentForeground : (theme.colors.muted || theme.foreground)
                            elide: Text.ElideRight
                        }
                    }

                    MouseArea {
                        id: patchArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            backend.loadFactoryPatch(modelData.index)
                            patchDialog.close()
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                IndustrialButton {
                    text: qsTr("Open File...")
                    onClicked: {
                        patchDialog.close()
                        backend.requestOpenPatch()
                    }
                }

                IndustrialButton {
                    text: qsTr("Save File...")
                    onClicked: {
                        patchDialog.close()
                        backend.requestSavePatch()
                    }
                }

                Item { Layout.fillWidth: true }

                IndustrialButton {
                    text: qsTr("Copy Code")
                    onClicked: {
                        backend.copyPatchCodeToClipboard()
                        patchDialog.close()
                    }
                }
            }
        }
    }

    // MIDI Setup & Virtual Test Keys Dialog
    Dialog {
        id: midiDialog
        objectName: "midiDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("MIDI Setup")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            radius: theme.radius
        }
        header: Rectangle {
            implicitHeight: 42
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                text: midiDialog.title.toUpperCase()
                font.family: "monospace"
                font.pixelSize: 12
                font.weight: Font.Black
                color: theme.foreground
            }
        }

        ColumnLayout {
            implicitWidth: 440
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    font.family: "monospace"
                    font.pixelSize: 11
                    font.bold: true
                    text: backend.midiAvailable
                        ? (backend.midiConnectedPort !== "" ? qsTr("Connected: %1").arg(backend.midiConnectedPort) : qsTr("Select an ALSA MIDI input port"))
                        : qsTr("ALSA MIDI sequencer unavailable")
                }

                IndustrialButton {
                    text: qsTr("Refresh")
                    onClicked: backend.refreshMidiPorts()
                }

                IndustrialButton {
                    text: qsTr("Disconnect")
                    visible: backend.midiConnectedPort !== ""
                    onClicked: backend.connectMidiPort("")
                }
            }

            ListView {
                Layout.fillWidth: true
                Layout.preferredHeight: 130
                clip: true
                model: backend.midiPorts
                spacing: 4

                delegate: Rectangle {
                    required property var modelData
                    readonly property bool isSelected: backend.midiConnectedPort === modelData.id
                    width: ListView.view.width
                    height: 36
                    color: isSelected || portArea.containsMouse ? theme.accent : "transparent"
                    border.width: 1
                    border.color: theme.foreground

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        Label {
                            Layout.fillWidth: true
                            text: modelData.name
                            font.family: "monospace"
                            font.pixelSize: 11
                            font.bold: true
                            color: isSelected || portArea.containsMouse ? theme.accentForeground : theme.foreground
                            elide: Text.ElideRight
                        }
                        Label {
                            text: modelData.id
                            font.family: "monospace"
                            font.pixelSize: 10
                            color: isSelected || portArea.containsMouse ? theme.accentForeground : (theme.colors.muted || theme.foreground)
                        }
                    }

                    MouseArea {
                        id: portArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: backend.connectMidiPort(modelData.id)
                    }
                }

                Label {
                    anchors.centerIn: parent
                    visible: backend.midiPorts.length === 0
                    font.family: "monospace"
                    font.pixelSize: 11
                    color: theme.colors.muted || theme.foreground
                    text: qsTr("No external MIDI input ports detected")
                }
            }

            Label {
                Layout.fillWidth: true
                font.family: "monospace"
                font.pixelSize: 10
                font.bold: true
                text: qsTr("Test Keys (Channel 1)").toUpperCase()
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Repeater {
                    model: [
                        { label: "C4", note: 60 },
                        { label: "D4", note: 62 },
                        { label: "E4", note: 64 },
                        { label: "F4", note: 65 },
                        { label: "G4", note: 67 },
                        { label: "A4", note: 69 },
                        { label: "B4", note: 71 },
                        { label: "C5", note: 72 }
                    ]
                    delegate: Rectangle {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.preferredHeight: 40
                        color: keyArea.pressed ? theme.accent : theme.background
                        border.width: 2
                        border.color: theme.foreground

                        Label {
                            anchors.centerIn: parent
                            text: modelData.label
                            font.family: "monospace"
                            font.pixelSize: 10
                            font.weight: Font.Black
                            color: keyArea.pressed ? theme.accentForeground : theme.foreground
                        }

                        MouseArea {
                            id: keyArea
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onPressed: backend.triggerTestNote(modelData.note, true)
                            onReleased: backend.triggerTestNote(modelData.note, false)
                            onCanceled: backend.triggerTestNote(modelData.note, false)
                        }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                font.family: "monospace"
                font.pixelSize: 10
                color: theme.colors.muted || theme.foreground
                text: backend.lastMidiActivity !== "" ? backend.lastMidiActivity : qsTr("Waiting for MIDI input...")
            }
        }
    }

    // Registered Plugins Inspector Dialog
    Dialog {
        id: pluginsDialog
        objectName: "pluginsDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("Loaded Plugins")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            radius: theme.radius
        }
        header: Rectangle {
            implicitHeight: 42
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                text: pluginsDialog.title.toUpperCase()
                font.family: "monospace"
                font.pixelSize: 12
                font.weight: Font.Black
                color: theme.foreground
            }
        }

        ColumnLayout {
            implicitWidth: 420
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: backend.plugins
                delegate: Rectangle {
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredHeight: 62
                    color: theme.background
                    border.width: 1
                    border.color: theme.foreground

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 3

                        RowLayout {
                            Layout.fillWidth: true
                            Label {
                                text: modelData.name
                                font.family: "monospace"
                                font.pixelSize: 12
                                font.weight: Font.Black
                            }
                            Label {
                                text: "v" + modelData.version + " · " + modelData.id
                                font.family: "monospace"
                                font.pixelSize: 10
                                font.bold: true
                                color: theme.accent
                            }
                            Item { Layout.fillWidth: true }
                            Label {
                                text: qsTr("%Ln modules", "", modelData.moduleCount)
                                font.family: "monospace"
                                font.pixelSize: 10
                                color: theme.colors.muted || theme.foreground
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            text: modelData.modules.join(" · ")
                            font.family: "monospace"
                            font.pixelSize: 11
                            color: theme.colors.muted || theme.foreground
                            elide: Text.ElideRight
                        }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.family: "monospace"
                font.pixelSize: 10
                color: theme.colors.muted || theme.foreground
                text: qsTr("External shared-library plugins are loaded from ~/.local/share/eurorack/plugins")
            }
        }
    }

    // Unsaved Changes Dialog on Quit
    Dialog {
        id: quitDialog
        objectName: "quitDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("Unsaved Patch Changes")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            radius: theme.radius
        }
        header: Rectangle {
            implicitHeight: 42
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                text: quitDialog.title.toUpperCase()
                font.family: "monospace"
                font.pixelSize: 12
                font.weight: Font.Black
                color: theme.foreground
            }
        }

        ColumnLayout {
            implicitWidth: 360
            spacing: 16
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.family: "monospace"
                text: qsTr("Discard unsaved changes to this patch and quit?")
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Item { Layout.fillWidth: true }

                IndustrialButton {
                    text: qsTr("Cancel")
                    onClicked: quitDialog.close()
                }

                IndustrialButton {
                    text: qsTr("Discard & Quit")
                    primary: true
                    onClicked: {
                        win.forceQuit = true
                        Qt.quit()
                    }
                }
            }
        }
    }

    // Keyboard Shortcuts Overlay
    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.width: 2
            border.color: theme.foreground
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "Space", action: qsTr("Start or stop audio") },
                    { keys: "R", action: qsTr("Reset clocks and envelopes") },
                    { keys: "A", action: qsTr("Add a module") },
                    { keys: "P", action: qsTr("Switch or save patch") },
                    { keys: "M", action: qsTr("Open MIDI setup") },
                    { keys: "G", action: qsTr("Show loaded plugins") },
                    { keys: "C", action: qsTr("Dim or show patch cables") },
                    { keys: "Shift+Drag", action: qsTr("Stack a new cable on a connected jack") },
                    { keys: "Ctrl+Drag", action: qsTr("Cycle through cables on a busy jack") },
                    { keys: "Right-Click", action: qsTr("Unplug a cable from a jack") },
                    { keys: "Drag Panel", action: qsTr("Reorder or move module across rows") },
                    { keys: "Esc", action: qsTr("Cancel active cable or module drag") },
                    { keys: "Ctrl+`", action: qsTr("Toggle patch code workbench") },
                    { keys: "Ctrl+Enter", action: qsTr("Apply patch code") },
                    { keys: "[ / ]", action: qsTr("Move selected module") },
                    { keys: "Del", action: qsTr("Remove selected module") },
                    { keys: "Ctrl+C / V", action: qsTr("Copy or paste selected modules") },
                    { keys: "Ctrl+Z", action: qsTr("Undo") },
                    { keys: "Ctrl+Shift+Z", action: qsTr("Redo") },
                    { keys: "Ctrl+O / S", action: qsTr("Open or save patch file") },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 100
                        text: modelData.keys
                        font.family: "monospace"
                        color: theme.accent
                        font.bold: true
                    }
                    Label {
                        font.family: "monospace"
                        text: modelData.action
                    }
                }
            }
        }
    }
}
