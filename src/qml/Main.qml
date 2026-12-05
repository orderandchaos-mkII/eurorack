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
    readonly property bool modalOpen: addDialog.opened || patchDialog.opened || pluginsDialog.opened || midiDialog.opened || newRackDialog.opened || quitDialog.opened || help.opened
    readonly property bool typing: modalOpen || patchNameInput.activeFocus || codeEditor.activeFocus || sidebar.searchFocused

    // Authentic 3U Eurorack proportions (1 HP = 20px, 3U height = 380px -> 19:1 ratio)
    // Edge-to-edge full-width 84HP rack scaling; touching stacked rows; modules sit OVER the rack rails.
    readonly property int hpUnit: 20
    readonly property int rackMaxHp: 84
    readonly property int panelHeight: 380
    readonly property int rackRowHeight: panelHeight
    readonly property int rackRowWidth: rackMaxHp * hpUnit
    readonly property real rackScale: Math.max(0.58, Math.max(100, rackFlick.width) / rackRowWidth)

    Timer {
        id: jackSyncTimer
        interval: 120
        repeat: false
        running: true
        onTriggered: win.jackLayoutRevision += 1
    }

    onRackScaleChanged: jackSyncTimer.restart()

    property bool codeDrawerOpen: false
    property bool debugDrawerOpen: false
    property bool analysisDrawerOpen: false
    property bool codeDirtyFromRack: false
    property bool pendingNewAfterSave: false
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
    property int jackLayoutRevision: 0
    property bool jackLayoutSyncQueued: false
    property bool forceQuit: false
    readonly property var emptyMap: ({})
    readonly property var emptyList: []

    // Cached per-patch lookup tables (computed once per rack/cable/MIDI change, not per module)
    readonly property var connectedPortsCache: {
        const map = ({})
        const list = backend.cables
        for (let i = 0; i < list.length; ++i) {
            const c = list[i]
            map["out:" + c.fromModule + "." + c.fromPort] = true
            map["in:" + c.toModule + "." + c.toPort] = true
        }
        return map
    }
    readonly property var midiMappedParamsCache: {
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
    readonly property var rowModulesCache: {
        const byRow = ({})
        const all = backend.modules
        for (let i = 0; i < all.length; ++i) {
            const m = all[i]
            if (!byRow[m.row])
                byRow[m.row] = []
            byRow[m.row].push(m)
        }
        return byRow
    }

    function scheduleJackLayoutSync() {
        if (jackLayoutSyncQueued)
            return
        jackLayoutSyncQueued = true
        Qt.callLater(function() {
            win.jackLayoutSyncQueued = false
            win.jackLayoutRevision += 1
        })
    }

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

    function syncWindowActive() {
        backend.windowActive = active && visible && visibility !== Window.Minimized
    }
    onActiveChanged: syncWindowActive()
    onVisibleChanged: syncWindowActive()
    onVisibilityChanged: syncWindowActive()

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

    function requestNewRack() {
        if (backend.dirty) {
            newRackDialog.open()
        } else {
            cancelPendingCable()
            backend.newRack()
        }
    }

    function clearTextFocus() {
        workspaceRoot.forceActiveFocus()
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
            return hpUnit * 3
        if (mod.type === "spacer") {
            const p = backend.moduleParams[mod.id]
            const hpVal = (p && p.hp !== undefined) ? Math.max(1, Math.round(p.hp)) : Math.max(1, mod.hp)
            return hpVal * hpUnit
        }
        return Math.max(2, mod.hp) * hpUnit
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
        const rawRow = Math.floor(stageY / rackRowHeight) + 1
        const candidateRow = Math.max(1, Math.min(backend.rowCount, rawRow))
        const modHp = draggedModuleData ? draggedModuleData.hp : 0
        let targetRow = dragGhostRow
        if (backend.rowUsedHp(candidateRow, draggedModuleId) + modHp <= rackMaxHp)
            targetRow = candidateRow

        const list = modulesInRow(targetRow)
        let x = 0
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
        cableOverlay.clearGhostJacks()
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
        cableOverlay.clearGhostJacks()
        jackLayoutRevision += 1
    }

    function registerGhostJackItem(key, item) {
        cableOverlay.registerGhostJack(key, item)
        jackLayoutRevision += 1
    }

    function unregisterGhostJackItem(key, item) {
        cableOverlay.unregisterGhostJack(key, item)
        jackLayoutRevision += 1
    }

    function findJackNearStagePoint(sx, sy, wantOutput) {
        const hit = cableOverlay.findJackNear(sx, sy, wantOutput)
        return (hit && hit.key) ? hit : null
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
        return midiMappedParamsCache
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
        return connectedPortsCache
    }

    function modulesInRow(rowNum) {
        return rowModulesCache[rowNum] || []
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
        cableOverlay.registerJack(key, item)
    }

    function unregisterJackItem(key, item) {
        cableOverlay.unregisterJack(key, item)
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

    Connections {
        target: backend
        function onRackChanged() {
            win.cancelPendingCable()
            win.hoveredJackInfo = ""
            win.jackLayoutRevision += 1
            repositionTimer.restart()
            jackSyncTimer.restart()
        }
        function onPatchCodeChanged() {
            if (!win.codeDrawerOpen)
                return
            if (!codeEditor.activeFocus)
                win.syncCodeFromRack()
            else
                win.codeDirtyFromRack = true
        }
        function onDirtyChanged() {
            if (!backend.dirty && win.pendingNewAfterSave) {
                win.pendingNewAfterSave = false
                win.cancelPendingCable()
                backend.newRack()
            }
        }
        function onStatusChanged() {
            if (backend.errorMessage !== "")
                errorToastTimer.restart()
            else
                errorToastTimer.stop()
        }
    }

    Timer {
        id: errorToastTimer
        interval: 7000
        repeat: false
        onTriggered: {
            if (!errorToastHover.hovered)
                backend.clearError()
        }
    }

    Timer {
        id: repositionTimer
        interval: 24
        repeat: false
        onTriggered: win.jackLayoutRevision += 1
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
    Shortcut { sequences: [StandardKey.New]; enabled: !win.modalOpen; onActivated: win.requestNewRack() }
    Shortcut { sequence: "D"; enabled: !win.typing; onActivated: { win.debugDrawerOpen = !win.debugDrawerOpen; if (win.debugDrawerOpen) win.analysisDrawerOpen = false } }
    Shortcut { sequence: "I"; enabled: !win.typing; onActivated: { win.analysisDrawerOpen = !win.analysisDrawerOpen; if (win.analysisDrawerOpen) win.debugDrawerOpen = false } }
    Shortcut { sequence: "Ctrl+`"; onActivated: win.toggleCodeDrawer() }
    Shortcut { sequence: "Ctrl+Return"; enabled: win.codeDrawerOpen; onActivated: backend.applyPatchScript(codeEditor.text) }
    Shortcut { sequence: "["; enabled: !win.typing && backend.selectedModuleId !== ""; onActivated: backend.moveModule(backend.selectedModuleId, -1) }
    Shortcut { sequence: "]"; enabled: !win.typing && backend.selectedModuleId !== ""; onActivated: backend.moveModule(backend.selectedModuleId, 1) }
    Shortcut { sequence: "Delete"; enabled: !win.typing && backend.selectedModuleIds.length > 0; onActivated: backend.removeSelectedModules() }
    Shortcut { sequence: "Backspace"; enabled: !win.typing && backend.selectedModuleIds.length > 0; onActivated: backend.removeSelectedModules() }
    Shortcut { sequences: [StandardKey.Copy]; enabled: !win.typing && backend.selectedModuleIds.length > 0; onActivated: backend.copySelectedModules() }
    Shortcut { sequences: [StandardKey.Paste]; enabled: !win.typing; onActivated: backend.pasteModules() }
    Shortcut { sequence: "Escape"; enabled: !win.modalOpen && (sidebar.searchFocused || patchNameInput.activeFocus || win.moduleDragActive || win.pendingModuleId !== "" || win.codeDrawerOpen || win.debugDrawerOpen || win.analysisDrawerOpen || backend.selectedModuleIds.length > 0); onActivated: {
        if (sidebar.searchFocused || patchNameInput.activeFocus)
            win.clearTextFocus()
        else if (win.moduleDragActive)
            win.cancelModuleDrag()
        else if (win.pendingModuleId !== "")
            win.cancelPendingCable()
        else if (win.debugDrawerOpen)
            win.debugDrawerOpen = false
        else if (win.analysisDrawerOpen)
            win.analysisDrawerOpen = false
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
        id: workspaceRoot
        anchors.fill: parent
        focus: true
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // Top industrial toolbar harmonized with Omarchy OS theme
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 46
                color: theme.light ? Qt.darker(theme.background, 1.02) : Qt.lighter(theme.background, 1.05)

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 5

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
                        Layout.preferredWidth: 1
                        Layout.preferredHeight: 22
                        color: Qt.alpha(theme.foreground, 0.25)
                    }

                    // Inline patch name field
                    Rectangle {
                        Layout.minimumWidth: 96
                        Layout.preferredWidth: 128
                        Layout.maximumWidth: 180
                        Layout.fillWidth: true
                        Layout.preferredHeight: 28
                        radius: Math.min(4, theme.radius)
                        color: patchNameInput.activeFocus ? theme.accent : theme.background
                        border.width: 1.5
                        border.color: patchNameInput.activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.55)

                        TextInput {
                            id: patchNameInput
                            objectName: "patchNameInput"
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            verticalAlignment: TextInput.AlignVCenter
                            clip: true
                            selectByMouse: true
                            text: backend.patchName
                            font.family: "monospace"
                            font.pixelSize: 11
                            font.weight: Font.Bold
                            color: activeFocus ? theme.accentForeground : theme.foreground
                            onEditingFinished: {
                                backend.patchName = text
                                win.clearTextFocus()
                            }
                            Keys.onEscapePressed: win.clearTextFocus()
                        }
                    }

                    IndustrialButton {
                        objectName: "newRackButton"
                        text: qsTr("New")
                        onClicked: win.requestNewRack()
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
                        Layout.preferredWidth: 1
                        Layout.preferredHeight: 22
                        color: Qt.alpha(theme.foreground, 0.25)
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
                        Layout.preferredWidth: 1
                        Layout.preferredHeight: 22
                        color: Qt.alpha(theme.foreground, 0.25)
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

                    Item { Layout.fillWidth: true; Layout.minimumWidth: 4 }

                    IndustrialButton {
                        id: codeToggleButton
                        objectName: "codeButton"
                        text: qsTr("Code")
                        active: win.codeDrawerOpen
                        onClicked: win.toggleCodeDrawer()
                    }

                    IndustrialButton {
                        objectName: "debugButton"
                        text: backend.debugIssueCount > 0 ? qsTr("Debug (%1)").arg(backend.debugIssueCount) : qsTr("Debug")
                        active: win.debugDrawerOpen
                        onClicked: {
                            win.debugDrawerOpen = !win.debugDrawerOpen
                            if (win.debugDrawerOpen)
                                win.analysisDrawerOpen = false
                        }
                    }

                    IndustrialButton {
                        objectName: "analysisButton"
                        text: qsTr("Analysis")
                        active: win.analysisDrawerOpen
                        onClicked: {
                            win.analysisDrawerOpen = !win.analysisDrawerOpen
                            if (win.analysisDrawerOpen)
                                win.debugDrawerOpen = false
                        }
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

                // Crisp bottom toolbar divider
                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: Qt.alpha(theme.foreground, 0.35)
                }
            }

            // Main app container: left 172px sidebar + proportionally scaled 84HP rack area
            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                // Left module sidebar with sleek Omarchy accent edge + live search filter
                ModuleSidebar {
                    id: sidebar
                    objectName: "sidebar"
                    Layout.preferredWidth: 172
                    Layout.fillHeight: true
                    catalog: backend.catalog
                    onModuleAddRequested: function(typeId) {
                        win.clearTextFocus()
                        backend.addModule(typeId, 0)
                    }
                }

                // Right rack container (stacked 84HP Eurorack skiff rows scaled to fit viewport width)
                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    color: theme.background

                    Flickable {
                        id: rackFlick
                        anchors.fill: parent
                        anchors.margins: 0
                        clip: true
                        contentWidth: Math.max(width, rackScaledHost.width)
                        contentHeight: Math.max(height, rackScaledHost.height)
                        boundsBehavior: Flickable.StopAtBounds

                        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        Item {
                            id: rackScaledHost
                            width: Math.ceil(rackStage.width * win.rackScale)
                            height: Math.ceil(rackStage.height * win.rackScale)

                            Item {
                                id: rackStage
                                width: Math.max(win.rackRowWidth, rackRowsColumn.implicitWidth)
                                height: Math.max(Math.ceil(rackFlick.height / win.rackScale), rackRowsColumn.implicitHeight)
                                scale: win.rackScale
                                transformOrigin: Item.TopLeft

                                // Clicking outside all modules deselects any active selection & cancels pending cable
                                MouseArea {
                                    objectName: "rackStageBackground"
                                    anchors.fill: parent
                                    z: -5
                                    onClicked: {
                                        win.clearTextFocus()
                                        backend.clearSelection()
                                        if (win.pendingModuleId !== "")
                                            win.cancelPendingCable()
                                    }
                                }

                                Column {
                                    id: rackRowsColumn
                                    anchors.top: parent.top
                                    anchors.left: parent.left
                                    spacing: 0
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

                                            width: Math.max(win.rackRowWidth, rowPanels.width)
                                            height: win.rackRowHeight
                                            onYChanged: win.scheduleJackLayoutSync()
                                            onHeightChanged: win.scheduleJackLayoutSync()
                                            radius: 0
                                            color: theme.light
                                                ? Qt.darker(theme.background, 1.07)
                                                : Qt.darker(theme.background, 1.24)
                                            border.width: 0

                                            // Clicking empty space in a row deselects modules and targets this row for Ctrl+V paste
                                            MouseArea {
                                                anchors.fill: parent
                                                z: -2
                                                onClicked: {
                                                    win.clearTextFocus()
                                                    backend.clearSelection(rackRowFrame.rowNumber)
                                                    if (win.pendingModuleId !== "")
                                                        win.cancelPendingCable()
                                                }
                                            }

                                            // Thick top anodized Eurorack mounting rail (sits BEHIND modules; exposed in empty slots)
                                            Rectangle {
                                                anchors.top: parent.top
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                height: 16
                                                z: 0
                                                color: Qt.alpha(theme.foreground, 0.78)
                                                Rectangle {
                                                    anchors.left: parent.left
                                                    anchors.right: parent.right
                                                    anchors.verticalCenter: parent.verticalCenter
                                                    height: 4
                                                    color: Qt.alpha(theme.background, 0.42)
                                                }
                                                Rectangle {
                                                    anchors.left: parent.left
                                                    anchors.right: parent.right
                                                    anchors.bottom: parent.bottom
                                                    height: 1
                                                    color: Qt.alpha(theme.background, 0.55)
                                                }
                                            }

                                            // Thick bottom anodized Eurorack mounting rail (sits BEHIND modules; exposed in empty slots)
                                            Rectangle {
                                                anchors.bottom: parent.bottom
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                height: 16
                                                z: 0
                                                color: Qt.alpha(theme.foreground, 0.78)
                                                Rectangle {
                                                    anchors.left: parent.left
                                                    anchors.right: parent.right
                                                    anchors.verticalCenter: parent.verticalCenter
                                                    height: 4
                                                    color: Qt.alpha(theme.background, 0.42)
                                                }
                                                Rectangle {
                                                    anchors.left: parent.left
                                                    anchors.right: parent.right
                                                    anchors.top: parent.top
                                                    height: 1
                                                    color: Qt.alpha(theme.background, 0.55)
                                                }
                                            }

                                            // Crisp seam separating touching stacked 3U rows
                                            Rectangle {
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                anchors.bottom: parent.bottom
                                                height: 1
                                                z: 4
                                                color: Qt.alpha(theme.background, 0.75)
                                            }

                                            // Subtle HP capacity readout on right edge of empty skiff space
                                            Label {
                                                anchors.right: parent.right
                                                anchors.rightMargin: 12
                                                anchors.bottom: parent.bottom
                                                anchors.bottomMargin: 22
                                                z: 1
                                                visible: rowPanels.width < parent.width - 72
                                                font.family: "monospace"
                                                font.pixelSize: 10
                                                font.bold: true
                                                color: Qt.alpha(theme.foreground, 0.38)
                                                text: backend.rowUsedHp(rackRowFrame.rowNumber) + " / " + win.rackMaxHp + " HP"
                                            }

                                            Item {
                                                id: rowPanels
                                                anchors.left: parent.left
                                                anchors.leftMargin: 0
                                                anchors.top: parent.top
                                                anchors.bottom: parent.bottom
                                                z: 2
                                                width: win.rowDisplayWidth(rackRowFrame.rowNumber)
                                                height: win.panelHeight

                                                Repeater {
                                                    model: rackRowFrame.rowModules
                                                    delegate: RackModulePanel {
                                                        required property var modelData
                                                        readonly property bool isBeingDragged: win.moduleDragActive && win.draggedModuleId === modelData.id
                                                        moduleData: modelData
                                                        hpUnit: win.hpUnit
                                                        panelHeight: win.panelHeight
                                                        x: isBeingDragged ? 0 : win.moduleSlotX(rackRowFrame.rowNumber, modelData.id)
                                                        y: 0
                                                        opacity: isBeingDragged ? 0.0 : 1.0
                                                        z: isBeingDragged ? -2 : 1
                                                        Behavior on x {
                                                            enabled: win.moduleDragActive && !isBeingDragged
                                                            NumberAnimation { duration: 110; easing.type: Easing.OutCubic }
                                                        }
                                                        onXChanged: win.scheduleJackLayoutSync()
                                                        liveParams: backend.moduleParams[modelData.id] || win.emptyMap
                                                        moduleLeds: (modelData.leds.length > 0 || modelData.type === "db" || modelData.type === "seq")
                                                            ? (backend.leds[modelData.id] || win.emptyMap)
                                                            : win.emptyMap
                                                        moduleTrace: (modelData.type === "scope" || modelData.type === "spectrum"
                                                                      || modelData.type === "spectrogram" || modelData.type === "plot")
                                                            ? (backend.moduleTraces[modelData.id] || win.emptyList)
                                                            : win.emptyList
                                                        connectedPorts: win.connectedPortsCache
                                                        selected: backend.selectedModuleIds.indexOf(modelData.id) !== -1
                                                        pendingKey: win.pendingKey
                                                        dropTargetKey: win.dropTargetKey
                                                        pendingIsOutput: win.pendingIsOutput
                                                        midiLearnActive: backend.midiLearnActive
                                                        midiLearnTarget: backend.midiLearnTarget
                                                        midiMappedParams: win.midiMappedParamsCache

                                                        onSelectRequested: function(id, sh, ct) {
                                                            win.clearTextFocus()
                                                            backend.selectModule(id, sh, ct)
                                                        }
                                                        onRemoveRequested: function(id) {
                                                            win.clearTextFocus()
                                                            if (win.pendingModuleId === id)
                                                                win.cancelPendingCable()
                                                            backend.removeModule(id)
                                                        }
                                                        onModuleDragStarted: function(md, item, gx, gy, cx, cy) {
                                                            win.clearTextFocus()
                                                            win.beginModuleDrag(md, item, gx, gy, cx, cy)
                                                        }
                                                        onModuleDragMoved: function(item, cx, cy) { win.updateModuleDrag(item, cx, cy) }
                                                        onModuleDragEnded: function() { win.finishModuleDrag() }
                                                        onModuleDragCanceled: win.cancelModuleDrag()
                                                        onParamEdited: function(id, param, value, commit) {
                                                            win.clearTextFocus()
                                                            backend.setModuleParam(id, param, value, commit)
                                                        }
                                                        onParamDragFinished: backend.commitHistory()
                                                        onMidiLearnSelected: function(id, param) {
                                                            win.clearTextFocus()
                                                            backend.midiLearnTarget = id + "." + param
                                                        }
                                                        onClickedJack: function(id, port, isOut) {
                                                            win.clearTextFocus()
                                                            win.handleJackClick(id, port, isOut)
                                                        }
                                                        onJackDragStarted: function(id, port, isOut, sh, ct, item, lx, ly) {
                                                            win.clearTextFocus()
                                                            win.beginJackDrag(id, port, isOut, sh, ct, item, lx, ly)
                                                        }
                                                        onJackDragMoved: function(item, lx, ly) { win.updateJackDrag(item, lx, ly) }
                                                        onJackDragEnded: function(item, lx, ly) { win.finishJackDrag(item, lx, ly) }
                                                        onDisconnectRequested: function(id, port, isOut) { backend.disconnectPort(id, port, isOut) }
                                                        onHoveredJack: function(id, port, label, sig, isOut, entered) {
                                                            if (entered) {
                                                                win.hoveredJackInfo = id + "." + port + " (" + sig + (isOut ? " out" : " in") + ")"
                                                                backend.setHoveredJack(id, port, isOut)
                                                            } else {
                                                                win.hoveredJackInfo = ""
                                                                backend.clearHoveredJack()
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
                                                        hpUnit: win.hpUnit
                                                        panelHeight: win.panelHeight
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
                                                font.pixelSize: 12
                                                color: theme.colors.muted || theme.foreground
                                                opacity: 0.65
                                                text: qsTr("Row %1 — click a module in the sidebar or press A to quick-add").arg(rackRowFrame.rowNumber)
                                            }
                                        }
                                    }
                                }

                                HoverHandler { id: stageHover }

                                CableOverlay {
                                    id: cableOverlay
                                    anchors.fill: parent
                                    z: 50
                                    cables: backend.cables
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
                                        hpUnit: win.hpUnit
                                        panelHeight: win.panelHeight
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

                    // Agent walkthrough caption overlay (for MCP present_step & perform_controls)
                    Rectangle {
                        objectName: "agentCaptionOverlay"
                        visible: backend.agentCaption !== ""
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 14
                        width: Math.min(parent.width - 40, captionCol.implicitWidth + 28)
                        implicitHeight: captionCol.implicitHeight + 16
                        color: theme.background
                        border.width: 3
                        border.color: theme.accent
                        z: 100

                        Column {
                            id: captionCol
                            anchors.centerIn: parent
                            spacing: 2

                            Label {
                                text: qsTr("Agent Walkthrough").toUpperCase()
                                font.family: "monospace"
                                font.pixelSize: 9
                                font.weight: Font.Black
                                color: theme.accent
                            }
                            Label {
                                width: Math.min(520, implicitWidth)
                                wrapMode: Text.Wrap
                                font.family: "monospace"
                                font.pixelSize: 11
                                color: theme.foreground
                                text: backend.agentCaption
                            }
                        }
                    }
                }

                // Right-side Connection Debugger drawer
                DebugDrawer {
                    id: debugDrawer
                    objectName: "debugDrawer"
                    Layout.preferredWidth: win.debugDrawerOpen ? 290 : 0
                    Layout.fillHeight: true
                    visible: win.debugDrawerOpen
                    issues: win.debugDrawerOpen ? backend.debugIssues : win.emptyList
                    moduleCount: backend.moduleCount
                    onCloseRequested: win.debugDrawerOpen = false
                    onFocusModuleRequested: function(modId) { backend.selectModule(modId, false, false) }
                }

                // Right-side Native C++ Audio Analysis & MCP Activity drawer
                AnalysisDrawer {
                    id: analysisDrawer
                    objectName: "analysisDrawer"
                    Layout.preferredWidth: win.analysisDrawerOpen ? 310 : 0
                    Layout.fillHeight: true
                    visible: win.analysisDrawerOpen
                    running: backend.analysisRunning
                    progress: backend.analysisProgress
                    report: backend.analysisReport
                    reportJson: backend.analysisJson
                    statusText: backend.analysisStatus
                    activityEntries: backend.agentActivity
                    audioPlaying: backend.playing
                    onCloseRequested: win.analysisDrawerOpen = false
                    onMeasureRequested: function(dur) { backend.startAudioAnalysis(dur) }
                    onCancelRequested: backend.cancelAudioAnalysis()
                    onCopyJsonRequested: backend.copyAnalysisJsonToClipboard()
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

                            IndustrialButton {
                                objectName: "scanSocketsButton"
                                text: backend.socketScanRunning ? qsTr("Scanning...") : qsTr("Scan Sockets")
                                enabled: !backend.socketScanRunning
                                onClicked: backend.runSocketDiagnostics(4.0)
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
                                    font.pixelSize: 10
                                    color: backend.scriptHasError
                                        ? (theme.colors.red || theme.accent)
                                        : (theme.colors.muted || theme.foreground)
                                    text: backend.scriptDiagnostics !== ""
                                        ? backend.scriptDiagnostics
                                        : qsTr("Compatible with eurorackjs.orderandchaos.xyz Patch Script. Press Ctrl+Enter to apply.")
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 1
                                    color: Qt.alpha(theme.foreground, 0.35)
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    Label {
                                        Layout.fillWidth: true
                                        font.family: "monospace"
                                        font.pixelSize: 10
                                        font.weight: Font.Black
                                        color: backend.socketClippedCount > 0
                                            ? (theme.colors.red || theme.accent)
                                            : theme.foreground
                                        text: backend.socketDiagnosticCount > 0
                                            ? qsTr("Socket Signals (%1)").arg(backend.socketDiagnosticCount).toUpperCase()
                                            : qsTr("Socket Signals").toUpperCase()
                                    }

                                    Label {
                                        visible: backend.socketClippedCount > 0
                                        font.family: "monospace"
                                        font.pixelSize: 9
                                        font.weight: Font.Black
                                        color: theme.colors.red || theme.accent
                                        text: qsTr("%1 CLIP").arg(backend.socketClippedCount)
                                    }
                                }

                                Label {
                                    objectName: "socketDiagnosticsStatus"
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    font.family: "monospace"
                                    font.pixelSize: 9
                                    color: backend.socketClippedCount > 0
                                        ? (theme.colors.red || theme.accent)
                                        : (backend.socketScanStale
                                           ? (theme.colors.yellow || theme.accent)
                                           : (theme.colors.muted || theme.foreground))
                                    text: backend.socketScanStatus !== ""
                                        ? backend.socketScanStatus
                                        : qsTr("Click Scan Sockets to inspect every IN/OUT socket for rail clipping, wild pitch, or unrouted audio.")
                                }

                                ListView {
                                    objectName: "socketDiagnosticsList"
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    clip: true
                                    spacing: 4
                                    model: backend.socketDiagnostics
                                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                                    delegate: Rectangle {
                                        required property var modelData
                                        width: ListView.view.width
                                        implicitHeight: diagRow.implicitHeight + 8
                                        color: diagMouse.containsMouse ? theme.accent : theme.background
                                        border.width: 1
                                        border.color: modelData.severity === "error"
                                            ? (theme.colors.red || theme.foreground)
                                            : Qt.alpha(theme.foreground, 0.55)

                                        RowLayout {
                                            id: diagRow
                                            anchors.fill: parent
                                            anchors.margins: 4
                                            spacing: 6

                                            Label {
                                                Layout.preferredWidth: 36
                                                font.family: "monospace"
                                                font.pixelSize: 9
                                                font.weight: Font.Black
                                                color: diagMouse.containsMouse
                                                    ? theme.accentForeground
                                                    : (modelData.severity === "error"
                                                       ? (theme.colors.red || theme.accent)
                                                       : (modelData.severity === "warn"
                                                          ? (theme.colors.yellow || theme.accent)
                                                          : theme.foreground))
                                                text: String(modelData.tag)
                                            }

                                            Label {
                                                Layout.preferredWidth: 22
                                                font.family: "monospace"
                                                font.pixelSize: 9
                                                color: diagMouse.containsMouse
                                                    ? theme.accentForeground
                                                    : (theme.colors.muted || theme.foreground)
                                                text: String(modelData.direction)
                                            }

                                            Label {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                font.family: "monospace"
                                                font.pixelSize: 9
                                                font.bold: true
                                                color: diagMouse.containsMouse ? theme.accentForeground : theme.foreground
                                                text: String(modelData.socket) + "  " + String(modelData.range)
                                            }

                                            Label {
                                                elide: Text.ElideRight
                                                Layout.maximumWidth: 185
                                                font.family: "monospace"
                                                font.pixelSize: 9
                                                color: diagMouse.containsMouse
                                                    ? theme.accentForeground
                                                    : (theme.colors.muted || theme.foreground)
                                                text: String(modelData.detail)
                                            }
                                        }

                                        MouseArea {
                                            id: diagMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            enabled: String(modelData.moduleId) !== ""
                                            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                                            onClicked: backend.selectModule(String(modelData.moduleId), false, false)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // Bottom status & hints bar
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 26
                color: theme.light ? Qt.darker(theme.background, 1.02) : Qt.lighter(theme.background, 1.04)

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    height: 1
                    color: Qt.alpha(theme.foreground, 0.35)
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
                        font.bold: win.pendingModuleId !== "" || backend.socketProbeClipping
                        color: {
                            if (win.pendingModuleId !== "")
                                return theme.accent
                            if (backend.socketProbeClipping && backend.socketProbeText !== "")
                                return theme.colors.red || theme.accent
                            return theme.colors.muted || theme.foreground
                        }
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
                            if (backend.socketProbeText !== "")
                                return backend.socketProbeText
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

        // Floating dismissible error toast (generous padding, bottom-right above footer)
        Rectangle {
            id: errorToast
            objectName: "errorToast"
            readonly property bool shown: backend.errorMessage !== ""
            visible: opacity > 0.01
            opacity: shown ? 1.0 : 0.0
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.rightMargin: 16
            anchors.bottomMargin: shown ? 38 : 26
            width: Math.min(parent.width - 32, Math.max(260, toastRow.implicitWidth + 28))
            implicitHeight: Math.max(44, toastRow.implicitHeight + 22)
            radius: Math.min(6, theme.radius)
            color: theme.light ? Qt.darker(theme.background, 1.04) : Qt.lighter(theme.background, 1.12)
            border.width: 1.5
            border.color: theme.colors.red || theme.accent
            z: 220

            Behavior on opacity { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
            Behavior on anchors.bottomMargin { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }

            HoverHandler {
                id: errorToastHover
                onHoveredChanged: {
                    if (!hovered && backend.errorMessage !== "")
                        errorToastTimer.restart()
                }
            }

            // Left status stripe
            Rectangle {
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 4
                radius: Math.min(3, theme.radius)
                color: theme.colors.red || theme.accent
            }

            RowLayout {
                id: toastRow
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 12
                anchors.topMargin: 10
                anchors.bottomMargin: 10
                spacing: 12

                Label {
                    Layout.fillWidth: true
                    Layout.maximumWidth: 380
                    text: backend.errorMessage
                    color: theme.foreground
                    font.family: "monospace"
                    font.pixelSize: 11
                    font.weight: Font.Bold
                    wrapMode: Text.Wrap
                    lineHeight: 1.25
                }

                Rectangle {
                    id: dismissToastBtn
                    objectName: "dismissErrorButton"
                    Layout.preferredWidth: 22
                    Layout.preferredHeight: 22
                    Layout.alignment: Qt.AlignTop
                    radius: Math.min(4, theme.radius)
                    color: dismissToastMouse.containsMouse ? (theme.colors.red || theme.accent) : "transparent"
                    border.width: 1
                    border.color: Qt.alpha(theme.foreground, 0.35)

                    Label {
                        anchors.centerIn: parent
                        text: "×"
                        font.family: "monospace"
                        font.pixelSize: 12
                        font.bold: true
                        color: dismissToastMouse.containsMouse ? "white" : theme.foreground
                    }

                    MouseArea {
                        id: dismissToastMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: backend.clearError()
                    }
                }
            }
        }
    }

    // Quick Add Module Dialog (keyboard A — searchable, keyboard-navigable, zero clipping)
    Dialog {
        id: addDialog
        objectName: "addDialog"
        anchors.centerIn: Overlay.overlay
        Overlay.modal: Rectangle { color: Qt.alpha(theme.background, 0.72) }
        modal: true
        focus: true
        width: 440
        title: qsTr("Quick Add Module")
        Material.roundedScale: theme.radius

        function trDyn(s) {
            if (!s)
                return ""
            if (typeof translator !== "undefined" && translator)
                return translator.translateDynamic(s)
            return s
        }

        property string query: ""
        property var filteredCatalog: {
            const _lang = (typeof translator !== "undefined" && translator) ? translator.language : ""
            const q = query.trim().toLowerCase()
            const list = backend.catalog
            if (q === "")
                return list
            const out = []
            for (let i = 0; i < list.length; ++i) {
                const m = list[i]
                const tName = addDialog.trDyn(m.name)
                const tPlug = addDialog.trDyn(m.pluginName || "")
                if (m.name.toLowerCase().indexOf(q) !== -1
                    || tName.toLowerCase().indexOf(q) !== -1
                    || m.id.toLowerCase().indexOf(q) !== -1
                    || m.category.toLowerCase().indexOf(q) !== -1
                    || (m.pluginId || "").toLowerCase().indexOf(q) !== -1
                    || (m.pluginName || "").toLowerCase().indexOf(q) !== -1
                    || tPlug.toLowerCase().indexOf(q) !== -1
                    || (m.hp + "hp").indexOf(q) !== -1) {
                    out.push(m)
                }
            }
            return out
        }

        onOpened: {
            query = ""
            addSearchInput.text = ""
            addListView.currentIndex = 0
            addSearchInput.forceActiveFocus()
        }

        function acceptCurrent() {
            if (filteredCatalog.length === 0)
                return
            const idx = Math.max(0, Math.min(filteredCatalog.length - 1, addListView.currentIndex))
            backend.addModule(filteredCatalog[idx].id, 0)
            addDialog.close()
        }

        background: Rectangle {
            color: theme.background
            border.width: 2
            border.color: Qt.alpha(theme.foreground, 0.85)
            radius: Math.min(6, theme.radius)
        }
        header: Rectangle {
            implicitHeight: 40
            color: theme.light ? Qt.darker(theme.background, 1.03) : Qt.lighter(theme.background, 1.06)
            radius: Math.min(6, theme.radius)
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                text: addDialog.title.toUpperCase()
                font.family: "monospace"
                font.pixelSize: 11
                font.weight: Font.Black
                font.letterSpacing: 0.8
                color: theme.foreground
            }
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.right: parent.right
                anchors.rightMargin: 16
                text: qsTr("%1 / %2").arg(addDialog.filteredCatalog.length).arg(backend.catalog.length)
                font.family: "monospace"
                font.pixelSize: 10
                color: Qt.alpha(theme.foreground, 0.55)
            }
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Qt.alpha(theme.foreground, 0.35)
            }
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                radius: Math.min(4, theme.radius)
                color: theme.light ? Qt.darker(theme.background, 1.03) : Qt.lighter(theme.background, 1.08)
                border.width: 1.5
                border.color: addSearchInput.activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.45)

                TextInput {
                    id: addSearchInput
                    objectName: "addDialogSearchInput"
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    verticalAlignment: TextInput.AlignVCenter
                    font.family: "monospace"
                    font.pixelSize: 12
                    color: theme.foreground
                    selectionColor: theme.accent
                    selectedTextColor: theme.accentForeground
                    clip: true
                    onTextChanged: {
                        addDialog.query = text
                        addListView.currentIndex = 0
                    }
                    Keys.onDownPressed: {
                        if (addListView.count > 0)
                            addListView.currentIndex = Math.min(addListView.count - 1, addListView.currentIndex + 1)
                    }
                    Keys.onUpPressed: {
                        if (addListView.count > 0)
                            addListView.currentIndex = Math.max(0, addListView.currentIndex - 1)
                    }
                    Keys.onReturnPressed: addDialog.acceptCurrent()
                    Keys.onEnterPressed: addDialog.acceptCurrent()
                    Keys.onEscapePressed: addDialog.close()

                    Label {
                        anchors.fill: parent
                        verticalAlignment: Text.AlignVCenter
                        visible: addSearchInput.text === ""
                        text: qsTr("Type to filter modules (Enter to add, Esc to close)...")
                        font.family: "monospace"
                        font.pixelSize: 11
                        color: theme.colors.muted || theme.foreground
                        opacity: 0.65
                    }
                }
            }

            ListView {
                id: addListView
                Layout.fillWidth: true
                Layout.preferredHeight: 320
                clip: true
                model: addDialog.filteredCatalog
                spacing: 4
                highlightFollowsCurrentItem: true

                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    readonly property bool highlighted: rowArea.containsMouse || addListView.currentIndex === index
                    width: ListView.view.width
                    height: 36
                    radius: Math.min(4, theme.radius)
                    color: highlighted ? theme.accent : "transparent"
                    border.width: 1
                    border.color: highlighted ? theme.accent : Qt.alpha(theme.foreground, 0.25)

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 10

                        Label {
                            text: {
                                const _l = (typeof translator !== "undefined" && translator) ? translator.language : ""
                                return addDialog.trDyn(modelData.name)
                            }
                            font.family: "monospace"
                            font.pixelSize: 11
                            font.weight: Font.Black
                            color: highlighted ? theme.accentForeground : theme.foreground
                            Layout.preferredWidth: 148
                            elide: Text.ElideRight
                        }

                        Label {
                            Layout.fillWidth: true
                            text: {
                                const _l = (typeof translator !== "undefined" && translator) ? translator.language : ""
                                const base = modelData.category.toUpperCase()
                                return (modelData.pluginId && modelData.pluginId !== "core")
                                    ? base + " · " + addDialog.trDyn(modelData.pluginName || modelData.pluginId).toUpperCase()
                                    : base
                            }
                            font.family: "monospace"
                            font.pixelSize: 10
                            color: highlighted ? theme.accentForeground : (theme.colors.muted || theme.foreground)
                            elide: Text.ElideRight
                        }

                        Label {
                            text: modelData.hp + " HP"
                            font.family: "monospace"
                            font.pixelSize: 10
                            font.bold: true
                            color: highlighted ? theme.accentForeground : theme.accent
                        }
                    }

                    MouseArea {
                        id: rowArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onEntered: addListView.currentIndex = index
                        onClicked: {
                            backend.addModule(modelData.id, 0)
                            addDialog.close()
                        }
                    }
                }
            }
        }
    }

    // Patch Selector & File I/O Dialog (searchable, scrollable, keyboard-navigable)
    Dialog {
        id: patchDialog
        objectName: "patchDialog"
        anchors.centerIn: Overlay.overlay
        Overlay.modal: Rectangle { color: Qt.alpha(theme.background, 0.72) }
        modal: true
        focus: true
        width: 620
        title: qsTr("Patches")
        Material.roundedScale: theme.radius
        // Close instantaneously with zero fade-out lag so the dialog disappears before the rack swaps.
        exit: Transition {}

        property string query: ""
        // Scoped patch tabs keep user libraries completely separated from factory/test demos:
        // "library" | "featured" | "demos" | "all"
        property string activeTab: "featured"
        property string selectedLibraryDir: ""

        function isDemoPatch(p) {
            if (p.source === "library")
                return false
            const cat = (p.category || "").toLowerCase()
            const nm = (p.name || "").toLowerCase()
            return cat === "module demo" || cat === "drums" || cat === "midi" || nm.indexOf("test -") === 0
        }

        property var scopedPatches: {
            const list = backend.allPatches
            const out = []
            for (let i = 0; i < list.length; ++i) {
                const p = list[i]
                if (activeTab === "library") {
                    if (p.source !== "library")
                        continue
                    if (selectedLibraryDir !== "" && p.libraryDir !== selectedLibraryDir)
                        continue
                } else if (activeTab === "featured") {
                    if (p.source !== "factory" || isDemoPatch(p))
                        continue
                } else if (activeTab === "demos") {
                    if (p.source !== "factory" || !isDemoPatch(p))
                        continue
                }
                out.push(p)
            }
            return out
        }

        property var filteredPatches: {
            const q = query.trim().toLowerCase()
            const list = scopedPatches
            if (q === "")
                return list
            const out = []
            for (let i = 0; i < list.length; ++i) {
                const p = list[i]
                if (p.name.toLowerCase().indexOf(q) !== -1
                    || p.description.toLowerCase().indexOf(q) !== -1
                    || p.category.toLowerCase().indexOf(q) !== -1
                    || p.moduleTypes.toLowerCase().indexOf(q) !== -1) {
                    out.push(p)
                }
            }
            return out
        }

        function countForTab(tabId) {
            const list = backend.allPatches
            let n = 0
            for (let i = 0; i < list.length; ++i) {
                const p = list[i]
                if (tabId === "all") ++n
                else if (tabId === "library" && p.source === "library") ++n
                else if (tabId === "featured" && p.source === "factory" && !isDemoPatch(p)) ++n
                else if (tabId === "demos" && p.source === "factory" && isDemoPatch(p)) ++n
            }
            return n
        }

        property bool pendingLoadIsLib: false
        property string pendingLoadPath: ""
        property int pendingLoadIndex: -1

        Timer {
            id: pendingPatchLoadTimer
            interval: 20
            repeat: false
            onTriggered: {
                if (patchDialog.pendingLoadIsLib)
                    backend.loadPatchFromFile(patchDialog.pendingLoadPath)
                else if (patchDialog.pendingLoadIndex >= 0)
                    backend.loadFactoryPatch(patchDialog.pendingLoadIndex)
            }
        }

        function activatePatchItem(item) {
            if (!item)
                return
            pendingLoadIsLib = item.source === "library"
            pendingLoadPath = item.filePath || ""
            pendingLoadIndex = item.index
            patchDialog.close()
            pendingPatchLoadTimer.restart()
        }

        onOpened: {
            backend.refreshPatchLibraries()
            selectedLibraryDir = ""
            activeTab = backend.patchLibraryDirs.length > 0 ? "library" : "featured"
            query = ""
            patchSearchInput.text = ""
            patchList.currentIndex = 0
            patchSearchInput.forceActiveFocus()
        }

        background: Rectangle {
            color: theme.background
            border.width: 2
            border.color: Qt.alpha(theme.foreground, 0.85)
            radius: Math.min(6, theme.radius)
        }
        header: Rectangle {
            implicitHeight: 40
            color: theme.light ? Qt.darker(theme.background, 1.03) : Qt.lighter(theme.background, 1.06)
            radius: Math.min(6, theme.radius)
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                text: patchDialog.title.toUpperCase()
                font.family: "monospace"
                font.pixelSize: 11
                font.weight: Font.Black
                font.letterSpacing: 1.0
                color: theme.foreground
            }
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.right: parent.right
                anchors.rightMargin: 16
                text: qsTr("%1 / %2").arg(patchDialog.filteredPatches.length).arg(patchDialog.scopedPatches.length)
                font.family: "monospace"
                font.pixelSize: 10
                color: Qt.alpha(theme.foreground, 0.55)
            }
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Qt.alpha(theme.foreground, 0.35)
            }
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            // Scoped source tabs keep user libraries strictly separate from featured patches and module demos
            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Repeater {
                    model: [
                        { id: "library", label: qsTr("My Libraries") },
                        { id: "featured", label: qsTr("Featured") },
                        { id: "demos", label: qsTr("Module Demos") },
                        { id: "all", label: qsTr("All") }
                    ]
                    delegate: IndustrialButton {
                        required property var modelData
                        Layout.fillWidth: true
                        text: modelData.label + " (" + patchDialog.countForTab(modelData.id) + ")"
                        active: patchDialog.activeTab === modelData.id
                        onClicked: {
                            patchDialog.activeTab = modelData.id
                            patchDialog.selectedLibraryDir = ""
                            patchList.currentIndex = 0
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                radius: Math.min(4, theme.radius)
                color: theme.light ? Qt.darker(theme.background, 1.03) : Qt.lighter(theme.background, 1.08)
                border.width: 1.5
                border.color: patchSearchInput.activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.45)

                TextInput {
                    id: patchSearchInput
                    objectName: "patchSearchInput"
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    verticalAlignment: TextInput.AlignVCenter
                    font.family: "monospace"
                    font.pixelSize: 11
                    color: theme.foreground
                    selectionColor: theme.accent
                    selectedTextColor: theme.accentForeground
                    clip: true
                    onTextChanged: {
                        patchDialog.query = text
                        patchList.currentIndex = 0
                    }
                    Keys.onDownPressed: {
                        if (patchList.count > 0)
                            patchList.currentIndex = Math.min(patchList.count - 1, patchList.currentIndex + 1)
                    }
                    Keys.onUpPressed: {
                        if (patchList.count > 0)
                            patchList.currentIndex = Math.max(0, patchList.currentIndex - 1)
                    }
                    Keys.onReturnPressed: {
                        if (patchList.count > 0 && patchList.currentIndex >= 0 && patchList.currentIndex < patchDialog.filteredPatches.length)
                            patchDialog.activatePatchItem(patchDialog.filteredPatches[patchList.currentIndex])
                    }
                    Keys.onEnterPressed: {
                        if (patchList.count > 0 && patchList.currentIndex >= 0 && patchList.currentIndex < patchDialog.filteredPatches.length)
                            patchDialog.activatePatchItem(patchDialog.filteredPatches[patchList.currentIndex])
                    }
                    Keys.onEscapePressed: patchDialog.close()
                }

                Label {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    visible: patchSearchInput.text.length === 0
                    elide: Text.ElideRight
                    text: qsTr("Filter patches by name, category, or module (Enter to load)...")
                    font.family: "monospace"
                    font.pixelSize: 11
                    color: Qt.alpha(theme.foreground, 0.45)
                }
            }

            Flow {
                Layout.fillWidth: true
                visible: patchDialog.activeTab === "library" && backend.patchLibraryDirs.length > 0
                spacing: 6

                Repeater {
                    model: backend.patchLibraryDirs
                    delegate: Rectangle {
                        required property var modelData
                        readonly property bool selected: patchDialog.selectedLibraryDir === modelData.path
                        height: 24
                        width: dirChipRow.implicitWidth + 14
                        radius: Math.min(4, theme.radius)
                        color: selected
                            ? theme.accent
                            : (theme.light ? Qt.darker(theme.background, 1.04) : Qt.lighter(theme.background, 1.1))
                        border.width: 1
                        border.color: selected ? theme.accent : Qt.alpha(theme.accent, 0.55)

                        RowLayout {
                            id: dirChipRow
                            anchors.centerIn: parent
                            spacing: 6

                            Label {
                                text: modelData.name + " (" + modelData.patchCount + ")"
                                font.family: "monospace"
                                font.pixelSize: 10
                                font.bold: true
                                color: selected ? theme.accentForeground : theme.foreground

                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        patchDialog.selectedLibraryDir = selected ? "" : modelData.path
                                        patchList.currentIndex = 0
                                    }
                                }
                            }

                            Label {
                                text: "×"
                                font.family: "monospace"
                                font.pixelSize: 11
                                font.bold: true
                                color: selected ? theme.accentForeground : Qt.alpha(theme.foreground, 0.65)
                                MouseArea {
                                    anchors.fill: parent
                                    anchors.margins: -4
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        if (patchDialog.selectedLibraryDir === modelData.path)
                                            patchDialog.selectedLibraryDir = ""
                                        backend.removePatchLibraryDir(modelData.path)
                                    }
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 90
                visible: patchDialog.activeTab === "library" && backend.patchLibraryDirs.length === 0
                radius: Math.min(4, theme.radius)
                color: theme.light ? Qt.darker(theme.background, 1.03) : Qt.lighter(theme.background, 1.05)
                border.width: 1
                border.color: Qt.alpha(theme.foreground, 0.22)

                ColumnLayout {
                    anchors.centerIn: parent
                    spacing: 6
                    Label {
                        Layout.alignment: Qt.AlignHCenter
                        text: qsTr("No patch library folders added yet.")
                        font.family: "monospace"
                        font.pixelSize: 11
                        font.bold: true
                        color: theme.foreground
                    }
                    Label {
                        Layout.alignment: Qt.AlignHCenter
                        text: qsTr("Click Add Folder below to index your .json and .js patches.")
                        font.family: "monospace"
                        font.pixelSize: 10
                        color: Qt.alpha(theme.foreground, 0.65)
                    }
                }
            }

            ListView {
                id: patchList
                visible: !(patchDialog.activeTab === "library" && backend.patchLibraryDirs.length === 0)
                Layout.fillWidth: true
                Layout.preferredHeight: 350
                clip: true
                spacing: 3
                model: patchDialog.filteredPatches
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    readonly property bool highlighted: patchList.currentIndex === index || patchArea.containsMouse
                    width: patchList.width
                    height: 52
                    radius: Math.min(3, theme.radius)
                    color: highlighted ? theme.accent : "transparent"
                    border.width: 1
                    border.color: highlighted ? theme.accent : Qt.alpha(theme.foreground, 0.22)

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        anchors.topMargin: 5
                        anchors.bottomMargin: 5
                        spacing: 2

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            Label {
                                Layout.fillWidth: true
                                text: modelData.name
                                font.family: "monospace"
                                font.pixelSize: 11
                                font.weight: Font.Black
                                color: highlighted ? theme.accentForeground : theme.foreground
                                elide: Text.ElideRight
                            }

                            Label {
                                text: modelData.category.toUpperCase()
                                font.family: "monospace"
                                font.pixelSize: 9
                                font.bold: true
                                color: highlighted ? Qt.alpha(theme.accentForeground, 0.85) : Qt.alpha(theme.foreground, 0.52)
                            }

                            Label {
                                text: modelData.moduleCount + "m · " + modelData.cableCount + "c"
                                font.family: "monospace"
                                font.pixelSize: 9
                                color: highlighted ? Qt.alpha(theme.accentForeground, 0.85) : Qt.alpha(theme.foreground, 0.45)
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            text: modelData.description
                            font.family: "monospace"
                            font.pixelSize: 10
                            color: highlighted ? Qt.alpha(theme.accentForeground, 0.9) : Qt.alpha(theme.foreground, 0.65)
                            elide: Text.ElideRight
                        }
                    }

                    MouseArea {
                        id: patchArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onEntered: patchList.currentIndex = index
                        onClicked: patchDialog.activatePatchItem(modelData)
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

                IndustrialButton {
                    objectName: "addPatchLibraryButton"
                    text: qsTr("Add Folder...")
                    onClicked: backend.requestAddPatchLibraryDir()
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
        Overlay.modal: Rectangle { color: Qt.alpha(theme.background, 0.72) }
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
        Overlay.modal: Rectangle { color: Qt.alpha(theme.background, 0.72) }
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

    // Unsaved Changes Dialog on New Rack
    Dialog {
        id: newRackDialog
        objectName: "newRackDialog"
        anchors.centerIn: Overlay.overlay
        Overlay.modal: Rectangle { color: Qt.alpha(theme.background, 0.72) }
        modal: true
        focus: true
        title: qsTr("Save Changes?")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.width: 2
            border.color: Qt.alpha(theme.foreground, 0.85)
            radius: Math.min(6, theme.radius)
        }
        header: Rectangle {
            implicitHeight: 40
            color: theme.light ? Qt.darker(theme.background, 1.03) : Qt.lighter(theme.background, 1.06)
            radius: Math.min(6, theme.radius)
            Label {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                text: newRackDialog.title.toUpperCase()
                font.family: "monospace"
                font.pixelSize: 11
                font.weight: Font.Black
                color: theme.foreground
            }
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Qt.alpha(theme.foreground, 0.35)
            }
        }

        ColumnLayout {
            implicitWidth: 380
            spacing: 16
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.family: "monospace"
                font.pixelSize: 11
                text: qsTr("This rack has unsaved changes. Save before clearing into a new rack?")
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Item { Layout.fillWidth: true }

                IndustrialButton {
                    text: qsTr("Cancel")
                    onClicked: {
                        win.pendingNewAfterSave = false
                        newRackDialog.close()
                    }
                }

                IndustrialButton {
                    text: qsTr("Discard & New")
                    danger: true
                    onClicked: {
                        win.pendingNewAfterSave = false
                        newRackDialog.close()
                        win.cancelPendingCable()
                        backend.newRack()
                    }
                }

                IndustrialButton {
                    text: qsTr("Save & New")
                    primary: true
                    onClicked: {
                        win.pendingNewAfterSave = true
                        newRackDialog.close()
                        backend.requestSavePatch()
                    }
                }
            }
        }
    }

    // Unsaved Changes Dialog on Quit
    Dialog {
        id: quitDialog
        objectName: "quitDialog"
        anchors.centerIn: Overlay.overlay
        Overlay.modal: Rectangle { color: Qt.alpha(theme.background, 0.72) }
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
        Overlay.modal: Rectangle { color: Qt.alpha(theme.background, 0.72) }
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
                    { keys: "Ctrl+N", action: qsTr("Create a new empty rack") },
                    { keys: "D", action: qsTr("Toggle connection debugger") },
                    { keys: "I", action: qsTr("Toggle audio analysis panel") },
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
