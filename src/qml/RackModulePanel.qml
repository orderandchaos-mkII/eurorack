import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Shapes

Rectangle {
    id: panel

    required property var moduleData
    property var liveParams: ({})
    property var moduleLeds: ({})
    property var moduleTrace: []
    property var connectedPorts: ({})
    property bool selected: false
    property string pendingKey: ""
    property string dropTargetKey: ""
    property bool pendingIsOutput: false
    property bool midiLearnActive: false
    property string midiLearnTarget: ""
    property var midiMappedParams: ({})
    property int hpUnit: 20
    property int panelHeight: 380
    property bool isGhost: false
    property bool isPreview: false

    objectName: isGhost ? "module-ghost" : (isPreview ? "module-preview" : ("module-" + moduleData.id))

    signal selectRequested(string moduleId, bool shiftHeld, bool ctrlHeld)
    signal removeRequested(string moduleId)
    signal moduleDragStarted(var modData, Item sourceItem, real grabX, real grabY, real curX, real curY)
    signal moduleDragMoved(Item sourceItem, real curX, real curY)
    signal moduleDragEnded(Item sourceItem, real curX, real curY)
    signal moduleDragCanceled()
    signal paramEdited(string moduleId, string paramId, real value, bool commit)
    signal paramDragFinished()
    signal midiLearnSelected(string moduleId, string paramId)
    signal clickedJack(string moduleId, string portId, bool isOutput)
    signal jackDragStarted(string moduleId, string portId, bool isOutput, bool shiftHeld, bool ctrlHeld, Item jackItem, real localX, real localY)
    signal jackDragMoved(Item jackItem, real localX, real localY)
    signal jackDragEnded(Item jackItem, real localX, real localY)
    signal disconnectRequested(string moduleId, string portId, bool isOutput)
    signal hoveredJack(string moduleId, string portId, string label, string signalType, bool isOutput, bool entered)
    signal jackRegistered(string key, Item jackItem)
    signal jackUnregistered(string key, Item jackItem)

    // True proportional Eurorack HP widths (1 HP = hpUnit, 3U height = panelHeight)
    readonly property int effectiveHp: moduleData.type === "spacer"
        ? Math.max(1, Math.round(paramValue("hp", moduleData.hp)))
        : Math.max(2, moduleData.hp)
    readonly property int panelWidth: effectiveHp * hpUnit
    readonly property int innerWidth: Math.max(24, panelWidth - 6)

    readonly property bool hasAnalyzerDisplay: moduleData.type === "scope"
        || moduleData.type === "spectrum"
        || moduleData.type === "spectrogram"
        || moduleData.type === "plot"

    // Adaptive density rules guaranteeing zero cropping or overflow across all 94 modules
    readonly property bool compactKnobs: (effectiveHp <= 4 && moduleData.knobs.length >= 4)
        || (effectiveHp === 3 && moduleData.knobs.length >= 3)
        || (effectiveHp <= 6 && moduleData.knobs.length >= 7)
        || moduleData.knobs.length >= 10
        || (moduleData.type === "slice-sampler")
    readonly property bool smallKnobs: compactKnobs || effectiveHp <= 3
        || (effectiveHp === 4 && moduleData.knobs.length >= 3)
        || moduleData.knobs.length >= 6
    readonly property int knobStepWidth: compactKnobs ? 25 : (smallKnobs ? 29 : 38)
    readonly property int knobColumns: {
        const n = moduleData.knobs.length
        if (n <= 1) return 1
        if (moduleData.type === "matrix") return 4
        const maxFit = Math.max(1, Math.floor((innerWidth + 2) / knobStepWidth))
        return Math.min(n, maxFit)
    }

    readonly property bool compactSockets: (effectiveHp <= 4 && (moduleData.inputs.length >= 3 || moduleData.outputs.length >= 3))
        || (effectiveHp <= 3 && (moduleData.inputs.length >= 2 || moduleData.outputs.length >= 2))
        || (moduleData.inputs.length + moduleData.outputs.length >= 10)
    readonly property int jackStepWidth: compactSockets ? 24 : 28
    readonly property int outputColumns: {
        const n = moduleData.outputs.length
        if (n <= 1) return 1
        const maxFit = Math.max(1, Math.floor((innerWidth + 2) / jackStepWidth))
        return Math.min(n, maxFit)
    }
    readonly property int inputColumns: {
        const n = moduleData.inputs.length
        if (n <= 1) return 1
        const maxFit = Math.max(1, Math.floor((innerWidth + 2) / jackStepWidth))
        return Math.min(n, maxFit)
    }

    readonly property int switchColumns: {
        const n = moduleData.switches.length
        if (n <= 1) return 1
        const maxFit = Math.max(1, Math.floor((innerWidth + 4) / 26))
        return Math.min(n, maxFit)
    }

    readonly property int buttonItemWidth: {
        const n = moduleData.buttons.length
        if (effectiveHp <= 2) return Math.min(30, innerWidth - 2)
        if (n >= 10 && effectiveHp >= 10) return 30
        if (effectiveHp <= 4) return Math.min(32, Math.floor((innerWidth - 2) / Math.min(n, 2)))
        return 34
    }
    readonly property int buttonColumns: {
        const n = moduleData.buttons.length
        if (n <= 1) return 1
        const maxFit = Math.max(1, Math.floor((innerWidth + 2) / (buttonItemWidth + 2)))
        return Math.min(n, maxFit)
    }

    width: panelWidth
    height: panelHeight
    radius: 0
    clip: true
    color: panelSurfaceColor()
    border.width: 0

    function toneStep() {
        const tok = moduleData.colorToken
        if (tok === "module-color-one") return 0
        if (tok === "module-color-two") return 1
        if (tok === "module-color-three") return 2
        if (tok === "module-color-four") return 3
        if (tok === "module-color-five") return 4
        if (tok === "module-color-six") return 5
        if (tok === "module-color-seven") return 5
        if (tok === "module-color-eight") return 6
        if (tok === "module-color-nine") return 3
        if (tok === "module-color-ten") return 4
        if (tok === "module-color-eleven") return 7
        if (tok === "module-color-twelve") return 6
        return 2
    }

    function panelSurfaceColor() {
        const s = toneStep()
        if (theme.light)
            return Qt.darker(theme.background, 1.0 + s * 0.018)
        return Qt.lighter(theme.background, 1.05 + s * 0.036)
    }

    function headerSurfaceColor() {
        if (theme.light)
            return Qt.darker(panelSurfaceColor(), 1.05)
        return Qt.lighter(panelSurfaceColor(), 1.22)
    }

    function ledLevel(ledId) {
        if (!moduleLeds || moduleLeds[ledId] === undefined)
            return 0.0
        return Math.max(0.0, Math.min(1.0, moduleLeds[ledId]))
    }

    function paramValue(paramId, fallback) {
        if (liveParams && liveParams[paramId] !== undefined)
            return liveParams[paramId]
        if (moduleData.params && moduleData.params[paramId] !== undefined)
            return moduleData.params[paramId]
        return fallback
    }

    function isConnected(portId, isOutput) {
        const key = (isOutput ? "out:" : "in:") + moduleData.id + "." + portId
        return !!connectedPorts[key]
    }

    function isActiveSource(portId, isOutput) {
        const key = (isOutput ? "out:" : "in:") + moduleData.id + "." + portId
        return pendingKey === key
    }

    function isCompatibleTarget(portId, isOutput) {
        if (pendingKey === "")
            return false
        return isOutput !== pendingIsOutput
    }

    function isDropTarget(portId, isOutput) {
        if (dropTargetKey === "")
            return false
        return dropTargetKey === ((isOutput ? "out:" : "in:") + moduleData.id + "." + portId)
    }

    function isMidiLearning(paramId) {
        return midiLearnActive && midiLearnTarget === (moduleData.id + "." + paramId)
    }

    function isMidiMapped(paramId) {
        return !!(midiMappedParams && midiMappedParams[moduleData.id + "." + paramId])
    }

    MouseArea {
        id: panelHoverArea
        anchors.fill: parent
        enabled: !panel.isGhost && !panel.isPreview
        hoverEnabled: true
        preventStealing: true
        acceptedButtons: Qt.LeftButton
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
        z: -1

        property real pressX: 0
        property real pressY: 0
        property bool leftPressed: false
        property bool didDrag: false
        property bool canDrag: false

        onPressed: function(mouse) {
            const sh = (mouse.modifiers & Qt.ShiftModifier) !== 0
            const ct = (mouse.modifiers & (Qt.ControlModifier | Qt.MetaModifier)) !== 0
            panel.selectRequested(panel.moduleData.id, sh, ct)
            pressX = mouse.x
            pressY = mouse.y
            leftPressed = true
            didDrag = false
            canDrag = !sh && !ct
            mouse.accepted = true
        }

        onPositionChanged: function(mouse) {
            if (!pressed || !leftPressed || !canDrag)
                return
            if (!didDrag) {
                const dx = mouse.x - pressX
                const dy = mouse.y - pressY
                if (dx * dx + dy * dy >= 16) {
                    didDrag = true
                    panel.moduleDragStarted(panel.moduleData, panelHoverArea, pressX, pressY, mouse.x, mouse.y)
                }
            }
            if (didDrag)
                panel.moduleDragMoved(panelHoverArea, mouse.x, mouse.y)
        }

        onReleased: function(mouse) {
            if (!leftPressed)
                return
            leftPressed = false
            if (didDrag) {
                didDrag = false
                panel.moduleDragEnded(panelHoverArea, mouse.x, mouse.y)
            }
            mouse.accepted = true
        }

        onCanceled: {
            if (didDrag)
                panel.moduleDragCanceled()
            leftPressed = false
            didDrag = false
        }
    }

    // Subtle hardware hairline panel seams (flush side-by-side in a Eurorack skiff)
    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: Qt.alpha(theme.background, 0.78)
        z: 10
    }
    Rectangle {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: Qt.alpha(theme.foreground, 0.14)
        z: 10
    }

    // Top 20px printed aluminum faceplate header bar
    Rectangle {
        id: headerStrip
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 20
        color: panel.headerSurfaceColor()

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: Qt.alpha(theme.foreground, 0.45)
        }

        // Subtle left & right Eurorack mounting screws on wider faceplates (>= 4HP)
        Shape {
            visible: panel.effectiveHp >= 4
            width: 6
            height: 6
            anchors.left: parent.left
            anchors.leftMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            preferredRendererType: Shape.CurveRenderer
            antialiasing: true
            ShapePath {
                fillColor: Qt.alpha(theme.background, 0.35)
                strokeColor: Qt.alpha(theme.foreground, 0.38)
                strokeWidth: 0.9
                PathAngleArc { centerX: 3; centerY: 3; radiusX: 2.2; radiusY: 2.2; startAngle: 0; sweepAngle: 360 }
            }
        }
        Shape {
            visible: panel.effectiveHp >= 4 && !closeBadge.visible
            width: 6
            height: 6
            anchors.right: parent.right
            anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            preferredRendererType: Shape.CurveRenderer
            antialiasing: true
            ShapePath {
                fillColor: Qt.alpha(theme.background, 0.35)
                strokeColor: Qt.alpha(theme.foreground, 0.38)
                strokeWidth: 0.9
                PathAngleArc { centerX: 3; centerY: 3; radiusX: 2.2; radiusY: 2.2; startAngle: 0; sweepAngle: 360 }
            }
        }

        Label {
            anchors.verticalCenter: parent.verticalCenter
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.horizontalCenterOffset: (panel.effectiveHp <= 2 && closeBadge.visible) ? -5 : 0
            width: Math.max(16, parent.width - (panel.effectiveHp >= 4 ? 24 : (closeBadge.visible ? 16 : 6)))
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            visible: !(panel.moduleData.type === "spacer" && panel.effectiveHp < 4)
            text: panel.moduleData.name.toUpperCase()
            font.family: "sans-serif"
            font.pixelSize: panel.effectiveHp <= 2 ? 8 : 9
            font.weight: Font.Bold
            font.letterSpacing: panel.effectiveHp <= 2 ? 0.3 : 0.85
            color: theme.foreground
        }

        // Hover / selected close badge
        Rectangle {
            id: closeBadge
            objectName: "closeBadge-" + panel.moduleData.id
            width: panel.effectiveHp <= 2 ? 10 : 12
            height: panel.effectiveHp <= 2 ? 10 : 12
            radius: width * 0.5
            anchors.right: parent.right
            anchors.rightMargin: panel.effectiveHp <= 2 ? 2 : 3
            anchors.verticalCenter: parent.verticalCenter
            visible: !panel.isGhost && !panel.isPreview && (panel.selected || panelHoverArea.containsMouse || removeArea.containsMouse)
            color: theme.colors.red || "#c44"

            Label {
                anchors.centerIn: parent
                text: "×"
                font.pixelSize: panel.effectiveHp <= 2 ? 8 : 9
                font.bold: true
                color: "white"
            }

            MouseArea {
                id: removeArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: panel.removeRequested(panel.moduleData.id)
            }
        }
    }

    // Bottom Eurorack rail mounting screws on wider faceplates (>= 4HP)
    Shape {
        visible: panel.effectiveHp >= 4
        width: 6
        height: 6
        anchors.left: parent.left
        anchors.leftMargin: 4
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 4
        z: 12
        preferredRendererType: Shape.CurveRenderer
        antialiasing: true
        ShapePath {
            fillColor: Qt.alpha(theme.background, 0.35)
            strokeColor: Qt.alpha(theme.foreground, 0.35)
            strokeWidth: 0.9
            PathAngleArc { centerX: 3; centerY: 3; radiusX: 2.2; radiusY: 2.2; startAngle: 0; sweepAngle: 360 }
        }
    }
    Shape {
        visible: panel.effectiveHp >= 4
        width: 6
        height: 6
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 4
        z: 12
        preferredRendererType: Shape.CurveRenderer
        antialiasing: true
        ShapePath {
            fillColor: Qt.alpha(theme.background, 0.35)
            strokeColor: Qt.alpha(theme.foreground, 0.35)
            strokeWidth: 0.9
            PathAngleArc { centerX: 3; centerY: 3; radiusX: 2.2; radiusY: 2.2; startAngle: 0; sweepAngle: 360 }
        }
    }

    // 2px accent selection ring / ghost outline over the whole panel (non-intercepting)
    Rectangle {
        anchors.fill: parent
        z: 20
        color: panel.isGhost ? Qt.alpha(theme.accent, 0.14) : "transparent"
        border.width: (panel.selected || panel.isGhost || panel.isPreview) ? 2 : 0
        border.color: theme.accent
    }

    // Authentic eurorack-js decorative blind-panel artwork for Spacer module (all 6 prints, full height)
    Item {
        id: spacerPanelBody
        anchors.top: headerStrip.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 1
        anchors.rightMargin: 1
        visible: panel.moduleData.type === "spacer"
        z: 1

        readonly property int styleMode: Math.max(0, Math.min(5, Math.round(panel.paramValue("style", 0))))
        readonly property var styleNames: ["CONTOUR", "ORBIT", "WEAVE", "DUNES", "PRISM", "PULSE"]
        readonly property string styleName: styleNames[styleMode] || "CONTOUR"

        Canvas {
            id: spacerArtCanvas
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: spacerLegend.top
            antialiasing: true
            smooth: true

            property int pStyle: spacerPanelBody.styleMode
            property color pBg: panel.panelSurfaceColor()
            property color pFg: theme.foreground
            property color pAccent: theme.accent
            onPStyleChanged: requestPaint()
            onPBgChanged: requestPaint()
            onPFgChanged: requestPaint()
            onPAccentChanged: requestPaint()
            onWidthChanged: requestPaint()
            onHeightChanged: requestPaint()

            onPaint: {
                const ctx = getContext("2d")
                const w = width
                const h = height
                if (w <= 1 || h <= 1) return
                ctx.save()
                ctx.clearRect(0, 0, w, h)

                const tau = Math.PI * 2
                const paper = pBg
                const ink = Qt.alpha(pFg, 0.72)
                const muted = Qt.alpha(pFg, 0.28)
                const rule = Qt.alpha(pFg, 0.42)
                const gridCol = Qt.alpha(pFg, 0.14)
                const accent = pAccent

                function drawLine(x1, y1, x2, y2, col, lw) {
                    ctx.beginPath()
                    ctx.moveTo(x1, y1)
                    ctx.lineTo(x2, y2)
                    ctx.strokeStyle = col
                    ctx.lineWidth = lw
                    ctx.stroke()
                }
                function drawDisc(x, y, r, col) {
                    ctx.beginPath()
                    ctx.arc(x, y, r, 0, tau)
                    ctx.fillStyle = col
                    ctx.fill()
                }
                function drawPoly(pts, col) {
                    ctx.beginPath()
                    ctx.moveTo(pts[0][0], pts[0][1])
                    for (let i = 1; i < pts.length; ++i)
                        ctx.lineTo(pts[i][0], pts[i][1])
                    ctx.closePath()
                    ctx.fillStyle = col
                    ctx.fill()
                }

                if (pStyle === 0) {
                    // CONTOUR: marching-squares topographic field + datum crosshairs
                    const step = 6
                    const cols = Math.ceil(w / step) + 1
                    const rows = Math.ceil(h / step) + 1
                    const field = new Array(cols * rows)
                    for (let r = 0; r < rows; ++r) {
                        for (let c = 0; c < cols; ++c) {
                            const x = c * step - w * 0.5 + 38
                            const y = r * step
                            field[r * cols + c] = Math.sin(x / 48 + 0.8 * Math.sin(y / 69))
                                + 0.83 * Math.cos(y / 40 + 0.7 * Math.cos(x / 51))
                                + 0.3 * Math.sin((x + y) / 29)
                        }
                    }
                    for (let level = -14; level <= 14; ++level) {
                        const elev = level * 0.14
                        ctx.beginPath()
                        for (let r = 0; r < rows - 1; ++r) {
                            for (let c = 0; c < cols - 1; ++c) {
                                const i = r * cols + c
                                const a = field[i], b = field[i + 1], cc = field[i + cols + 1], d = field[i + cols]
                                const x = c * step, y = r * step
                                let hits = 0
                                const vxFn = function(vx, vy) {
                                    if (hits++ % 2 === 0) ctx.moveTo(vx, vy)
                                    else ctx.lineTo(vx, vy)
                                }
                                if ((a < elev) !== (b < elev)) vxFn(x + step * (elev - a) / (b - a), y)
                                if ((b < elev) !== (cc < elev)) vxFn(x + step, y + step * (elev - b) / (cc - b))
                                if ((d < elev) !== (cc < elev)) vxFn(x + step * (elev - d) / (cc - d), y + step)
                                if ((a < elev) !== (d < elev)) vxFn(x, y + step * (elev - a) / (d - a))
                            }
                        }
                        ctx.strokeStyle = level === 0 ? accent : (level % 4 === 0 ? ink : muted)
                        ctx.lineWidth = level % 4 === 0 ? 1.45 : 0.85
                        ctx.stroke()
                    }
                    for (let x = (w * 0.5) % 128; x < w; x += 128) {
                        const y = h * 0.39
                        drawDisc(x, y, 5.5, paper)
                        drawLine(x - 3.5, y, x + 3.5, y, accent, 1.8)
                        drawLine(x, y - 3.5, x, y + 3.5, accent, 1.8)
                    }
                } else if (pStyle === 1) {
                    // ORBIT: starfield + tilted elliptical orbits + accent sun
                    const stars = Math.min(260, Math.floor((w * h) / 420))
                    for (let i = 1; i <= stars; ++i) {
                        const sx = (i * 77.31) % w
                        const sy = (i * i * 17.27) % h
                        drawDisc(sx, sy, i % 6 === 0 ? 1.4 : 0.7, i % 6 === 0 ? accent : muted)
                    }
                    const pitch = 220
                    for (let cx = (w * 0.5) % pitch - pitch; cx < w + pitch; cx += pitch) {
                        const cy = h * 0.49
                        const track = function(rx, ry, t) {
                            return [
                                cx + rx * Math.cos(t) * 0.76 + ry * Math.sin(t) * 0.65,
                                cy - rx * Math.cos(t) * 0.65 + ry * Math.sin(t) * 0.76
                            ]
                        }
                        for (let i = 0; i < 9; ++i) {
                            const rx = 34 + i * 17, ry = 9 + i * 6.0
                            ctx.beginPath()
                            for (let s = 0; s <= 96; ++s) {
                                const pt = track(rx, ry, tau * s / 96)
                                if (s === 0) ctx.moveTo(pt[0], pt[1])
                                else ctx.lineTo(pt[0], pt[1])
                            }
                            ctx.strokeStyle = i % 3 === 0 ? ink : muted
                            ctx.lineWidth = i % 3 === 0 ? 1.45 : 0.85
                            ctx.stroke()
                            if (i === 2 || i === 6) {
                                const pt = track(rx, ry, i === 2 ? 1.27 : 4.45)
                                drawDisc(pt[0], pt[1], 5.0, paper)
                                drawDisc(pt[0], pt[1], 3.2, ink)
                            }
                        }
                        drawDisc(cx, cy, 15.5, paper)
                        drawDisc(cx, cy, 13, accent)
                        drawDisc(cx - 4, cy - 5, 2.0, paper)
                    }
                } else if (pStyle === 2) {
                    // WEAVE: interlaced diagonal woven ribbons
                    const pitch = 52
                    const ribbon = function(rx, ry, dir, len, col, thread) {
                        const dx = len * dir
                        drawLine(rx - dx, ry - len, rx + dx, ry + len, paper, 18)
                        drawLine(rx - dx, ry - len, rx + dx, ry + len, col, 14)
                        const offs = [-5, -1.7, 1.7, 5]
                        for (let k = 0; k < offs.length; ++k)
                            drawLine(rx - dx + offs[k], ry - len, rx + dx + offs[k], ry + len, thread, 0.8)
                    }
                    const iMin = -Math.ceil(h / pitch) - 1
                    const iMax = Math.ceil((w + h) / pitch)
                    for (let i = iMin; i <= iMax; ++i) {
                        ribbon(i * pitch, 0, 1, h, ink, rule)
                        ribbon(i * pitch, 0, -1, h, accent, paper)
                    }
                    for (let r = 0; r <= Math.ceil(h * 2 / pitch); ++r) {
                        for (let c = r % 2; c <= Math.ceil(w * 2 / pitch); c += 2) {
                            const over = r % 2 === 0
                            ribbon(c * pitch * 0.5, r * pitch * 0.5, over ? 1 : -1, 13,
                                   over ? ink : accent, over ? rule : paper)
                        }
                    }
                } else if (pStyle === 3) {
                    // DUNES: retro sliced sun over layered desert ridges
                    const horizon = h * 0.49
                    const sunX = w < 80 ? w * 0.46 : w * 0.61
                    const sunY = horizon - 38
                    drawDisc(sunX, sunY, 31, accent)
                    for (let y = 4; y < 30; y += 5) {
                        const hw = Math.sqrt(31 * 31 - y * y)
                        drawLine(sunX - hw, sunY + y, sunX + hw, sunY + y, paper, y / 14)
                    }
                    const ridge = function(x, layer) {
                        const dx = x - w * 0.5
                        return horizon + 14 + layer * 28 + 16 * Math.sin(dx / (82 - layer * 6) + layer * 1.6)
                            + 10 * Math.cos(dx / 43 - layer * 0.8)
                    }
                    const cols = [rule, muted, ink, muted]
                    for (let layer = 0; layer < cols.length; ++layer) {
                        const skyline = []
                        for (let x = 0; x < w + 5; x += 4)
                            skyline.push([x, ridge(x, layer)])
                        const poly = skyline.slice()
                        poly.push([w + 5, h], [0, h])
                        drawPoly(poly, cols[layer])
                        const bands = layer === 3 ? 7 : 3
                        for (let b = 1; b <= bands; ++b) {
                            ctx.beginPath()
                            for (let k = 0; k < skyline.length; ++k) {
                                const sx = skyline[k][0], sy = skyline[k][1]
                                const depth = sy + 3 + b * (4 + layer) + b * 0.9 * Math.sin(sx / 71 + layer)
                                if (k === 0) ctx.moveTo(sx, depth)
                                else ctx.lineTo(sx, depth)
                            }
                            ctx.strokeStyle = layer === 3 ? ink : paper
                            ctx.lineWidth = 0.75
                            ctx.stroke()
                        }
                    }
                } else if (pStyle === 4) {
                    // PRISM: isometric faceted triangular pyramids
                    const pitch = 110
                    for (let r = -1; r * 84 < h; ++r) {
                        const y = r * 84 + 12
                        for (let x = (w * 0.5) % pitch - pitch + (r % 2) * 32; x < w; x += pitch) {
                            const tip = [x + 56, y + 68]
                            drawPoly([[x - 10, y + 7], [x + 36, y - 12], tip], muted)
                            drawPoly([[x + 36, y - 12], [x + 86, y + 17], tip], (r % 2 !== 0) ? accent : rule)
                            drawPoly([[x + 86, y + 17], [x + 98, y + 37], tip], ink)
                            for (let i = 1; i < 8; ++i) {
                                const t = i / 8
                                drawLine(x - 10 + 46 * t, y + 7 - 19 * t, tip[0], tip[1], paper, 0.8)
                            }
                        }
                    }
                } else {
                    // PULSE: stacked spectral ridgelines over fine technical grid
                    for (let x = (w * 0.5) % 24; x < w; x += 24)
                        drawLine(x, 0, x, h, gridCol, 0.7)
                    for (let y = 0; y <= h; y += 24)
                        drawLine(0, y, w, y, gridCol, 0.7)
                    for (let r = 0; r < 38; ++r) {
                        const baseline = h * 0.16 + r * h * 0.020
                        ctx.beginPath()
                        for (let x = -2; x <= w + 3; x += 2) {
                            const phase = (x - w * 0.5) / 36
                            const c1 = 0.5 + 0.5 * Math.cos(phase + r * 0.049)
                            const env = c1 * c1 * c1
                            const c2 = 0.5 + 0.5 * Math.cos(phase * 3.3 - r * 0.17)
                            const peak = 14 + 32 * c2 * c2
                            const py = baseline - env * peak - 2 * Math.sin(phase * 7 + r / 5)
                            if (x === -2) ctx.moveTo(x, py)
                            else ctx.lineTo(x, py)
                        }
                        ctx.lineTo(w + 3, h + 4)
                        ctx.lineTo(-2, h + 4)
                        ctx.closePath()
                        ctx.fillStyle = paper
                        ctx.fill()
                        ctx.strokeStyle = (r % 11 === 3) ? accent : ink
                        ctx.lineWidth = (r % 11 === 3) ? 1.8 : 1.15
                        ctx.stroke()
                    }
                }
                ctx.restore()
            }
        }

        // Bottom legend strip: click to cycle print artwork, scroll wheel to adjust HP (1..84)
        Rectangle {
            id: spacerLegend
            objectName: "spacer-legend-" + panel.moduleData.id
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 22
            color: panel.headerSurfaceColor()

            Rectangle {
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                height: 1
                color: Qt.alpha(theme.foreground, 0.35)
            }

            Label {
                anchors.centerIn: parent
                width: Math.max(12, parent.width - (panel.effectiveHp >= 4 ? 22 : 4))
                horizontalAlignment: Text.AlignHCenter
                elide: Text.ElideRight
                text: panel.effectiveHp >= 4
                    ? (spacerPanelBody.styleName + " · " + panel.effectiveHp + "HP")
                    : (panel.effectiveHp + "H")
                font.family: "sans-serif"
                font.pixelSize: 7
                font.weight: Font.Bold
                font.letterSpacing: 0.4
                color: legendMouse.containsMouse ? theme.accent : Qt.alpha(theme.foreground, 0.82)
            }

            MouseArea {
                id: legendMouse
                anchors.fill: parent
                hoverEnabled: true
                preventStealing: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    const nextStyle = (spacerPanelBody.styleMode + 1) % 6
                    panel.paramEdited(panel.moduleData.id, "style", nextStyle, true)
                }
                onWheel: function(wheel) {
                    const delta = wheel.angleDelta.y > 0 ? 1 : -1
                    const nextHp = Math.max(1, Math.min(84, panel.effectiveHp + delta))
                    if (nextHp !== panel.effectiveHp)
                        panel.paramEdited(panel.moduleData.id, "hp", nextHp, true)
                    wheel.accepted = true
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.topMargin: 24
        anchors.bottomMargin: 5
        anchors.leftMargin: 3
        anchors.rightMargin: 3
        spacing: 3
        visible: panel.moduleData.type !== "spacer"

        // Centered LED indicator strip (for non-SEQ, non-DB modules)
        Grid {
            id: ledStrip
            Layout.alignment: Qt.AlignHCenter
            columns: {
                const n = panel.moduleData.leds.length
                if (n <= 1) return 1
                const maxFit = Math.max(1, Math.floor((panel.innerWidth + 3) / 11))
                return Math.min(n, maxFit)
            }
            columnSpacing: 3
            rowSpacing: 3
            horizontalItemAlignment: Grid.AlignHCenter
            visible: panel.moduleData.type !== "seq" && panel.moduleData.type !== "db" && panel.moduleData.leds.length > 0

            Repeater {
                model: (panel.moduleData.type === "seq" || panel.moduleData.type === "db") ? [] : panel.moduleData.leds
                delegate: Item {
                    id: ledDot
                    required property string modelData
                    readonly property real level: panel.ledLevel(modelData)
                    readonly property bool lit: level > 0.08
                    width: 8
                    height: 8

                    Shape {
                        anchors.centerIn: parent
                        width: 11
                        height: 11
                        preferredRendererType: Shape.CurveRenderer
                        antialiasing: true

                        // Soft diffused LED glow when lit
                        ShapePath {
                            fillColor: ledDot.lit ? Qt.alpha(theme.accent, 0.34 * ledDot.level) : "transparent"
                            strokeColor: "transparent"
                            strokeWidth: 0
                            PathAngleArc { centerX: 5.5; centerY: 5.5; radiusX: 5.0; radiusY: 5.0; startAngle: 0; sweepAngle: 360 }
                        }

                        // LED bezel + glass lens
                        ShapePath {
                            fillColor: ledDot.lit ? theme.accent : Qt.darker(theme.background, 1.35)
                            strokeColor: ledDot.lit ? theme.accent : Qt.alpha(theme.foreground, 0.65)
                            strokeWidth: 0.95
                            PathAngleArc { centerX: 5.5; centerY: 5.5; radiusX: 2.7; radiusY: 2.7; startAngle: 0; sweepAngle: 360 }
                        }
                    }
                }
            }
        }

        // Live Analyzer CRT display (SCOPE dual/XY, SPECTRUM bars, SPECTRO waterfall, PLOT)
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 68
            visible: panel.hasAnalyzerDisplay
            color: "#0b0f0e"
            border.width: 1
            border.color: Qt.alpha(theme.foreground, 0.65)
            radius: Math.min(2, theme.radius)

            Canvas {
                id: analyzerCanvas
                anchors.fill: parent
                anchors.margins: 2
                antialiasing: true
                property var traceRef: panel.moduleTrace
                property var spectroHistory: []
                onTraceRefChanged: {
                    if (panel.moduleData.type === "spectrogram" && traceRef && traceRef.length > 0) {
                        const next = spectroHistory.slice(-27)
                        next.push(traceRef.slice())
                        spectroHistory = next
                    }
                    requestPaint()
                }
                onPaint: {
                    const ctx = getContext("2d")
                    const w = width
                    const h = height
                    ctx.clearRect(0, 0, w, h)
                    ctx.strokeStyle = Qt.alpha(theme.foreground, 0.16)
                    ctx.lineWidth = 1
                    ctx.beginPath()
                    ctx.moveTo(0, h * 0.5); ctx.lineTo(w, h * 0.5)
                    ctx.moveTo(w * 0.5, 0); ctx.lineTo(w * 0.5, h)
                    ctx.stroke()

                    const tr = panel.moduleTrace
                    if (!tr || tr.length < 2)
                        return

                    if (panel.moduleData.type === "spectrogram") {
                        const cols = spectroHistory.length
                        if (cols === 0) return
                        const colW = Math.max(2, w / 28)
                        for (let c = 0; c < cols; ++c) {
                            const bins = spectroHistory[c]
                            const binH = h / Math.max(1, bins.length)
                            for (let b = 0; b < bins.length; ++b) {
                                const mag = Math.max(0.0, Math.min(1.0, bins[b]))
                                if (mag < 0.04) continue
                                ctx.fillStyle = Qt.alpha(theme.accent, 0.15 + mag * 0.85)
                                ctx.fillRect(c * colW, h - (b + 1) * binH, colW, Math.ceil(binH))
                            }
                        }
                    } else if (panel.moduleData.type === "spectrum") {
                        const barW = Math.max(2, w / tr.length - 1)
                        ctx.fillStyle = theme.accent
                        for (let i = 0; i < tr.length; ++i) {
                            const mag = Math.max(0.0, Math.min(1.0, tr[i]))
                            const bh = mag * (h - 2)
                            ctx.fillRect(i * (w / tr.length), h - bh, barW, bh)
                        }
                    } else if (panel.moduleData.type === "scope" && tr.length >= 64) {
                        const half = 32
                        const scopeMode = Math.round(panel.paramValue("mode", 0))
                        if (scopeMode === 1) {
                            ctx.strokeStyle = theme.accent
                            ctx.lineWidth = 1.5
                            ctx.beginPath()
                            for (let i = 0; i < half; ++i) {
                                const px = (0.5 + Math.max(-1.0, Math.min(1.0, tr[i])) * 0.45) * w
                                const py = (0.5 - Math.max(-1.0, Math.min(1.0, tr[half + i])) * 0.45) * h
                                if (i === 0) ctx.moveTo(px, py)
                                else ctx.lineTo(px, py)
                            }
                            ctx.stroke()
                        } else {
                            const split = (scopeMode === 2)
                            ctx.strokeStyle = theme.accent
                            ctx.lineWidth = 1.5
                            ctx.beginPath()
                            for (let i = 0; i < half; ++i) {
                                const px = (i / (half - 1)) * w
                                const v1 = Math.max(-1.0, Math.min(1.0, tr[i]))
                                const py = split ? (0.25 - v1 * 0.22) * h : (0.5 - v1 * 0.44) * h
                                if (i === 0) ctx.moveTo(px, py)
                                else ctx.lineTo(px, py)
                            }
                            ctx.stroke()
                            ctx.strokeStyle = theme.colors.yellow || "#e9c46a"
                            ctx.lineWidth = 1.2
                            ctx.beginPath()
                            for (let i = 0; i < half; ++i) {
                                const px = (i / (half - 1)) * w
                                const v2 = Math.max(-1.0, Math.min(1.0, tr[half + i]))
                                const py = split ? (0.75 - v2 * 0.22) * h : (0.5 - v2 * 0.44) * h
                                if (i === 0) ctx.moveTo(px, py)
                                else ctx.lineTo(px, py)
                            }
                            ctx.stroke()
                        }
                    } else {
                        ctx.strokeStyle = theme.accent
                        ctx.lineWidth = 1.6
                        ctx.beginPath()
                        for (let i = 0; i < tr.length; ++i) {
                            const px = (i / (tr.length - 1)) * w
                            const py = (0.5 - Math.max(-1.0, Math.min(1.0, tr[i])) * 0.45) * h
                            if (i === 0) ctx.moveTo(px, py)
                            else ctx.lineTo(px, py)
                        }
                        ctx.stroke()
                    }
                }
            }
        }

        // Interactive 4x16 clickable step grid for GATE SEQ (live-bound to pattern state!)
        Column {
            id: gateSeqGrid
            objectName: "gateSeqGrid-" + panel.moduleData.id
            Layout.alignment: Qt.AlignHCenter
            spacing: 3
            visible: panel.moduleData.type === "gate-seq"

            function patternData() {
                const p = panel.liveParams ? panel.liveParams["pattern"] : null
                if (p && p.length >= 4)
                    return p
                return null
            }

            function cellActive(trackIdx, stepIdx) {
                const pat = patternData()
                if (!pat || !pat[trackIdx] || !pat[trackIdx].cells)
                    return false
                return Number(pat[trackIdx].cells[stepIdx]) > 0
            }

            function toggleCell(trackIdx, stepIdx) {
                const pat = patternData()
                if (!pat || !pat[trackIdx])
                    return
                const nextPat = []
                for (let t = 0; t < pat.length; ++t) {
                    const trk = Object.assign({}, pat[t])
                    const cells = trk.cells ? trk.cells.slice() : []
                    while (cells.length < 64)
                        cells.push(-1)
                    if (t === trackIdx) {
                        const cur = Number(cells[stepIdx])
                        cells[stepIdx] = cur > 0 ? -Math.max(1, cur) : Math.max(1, Math.abs(cur || 1))
                    }
                    trk.cells = cells
                    nextPat.push(trk)
                }
                backend.setModuleStateParam(panel.moduleData.id, "pattern", JSON.stringify(nextPat), true)
            }

            Repeater {
                model: panel.moduleData.type === "gate-seq" ? 4 : 0
                delegate: Row {
                    required property int index
                    readonly property int trackIdx: index
                    spacing: 2
                    Label {
                        width: 11
                        anchors.verticalCenter: parent.verticalCenter
                        text: ["A", "B", "C", "D"][trackIdx]
                        font.family: "sans-serif"
                        font.pixelSize: 8
                        font.weight: Font.Bold
                        color: theme.foreground
                    }
                    Repeater {
                        model: 16
                        delegate: Rectangle {
                            required property int index
                            readonly property int stepIdx: index
                            readonly property bool active: gateSeqGrid.cellActive(trackIdx, stepIdx)
                            objectName: "gateseq-cell-" + panel.moduleData.id + "-" + trackIdx + "-" + stepIdx
                            width: 16
                            height: 16
                            radius: Math.min(2, theme.radius)
                            color: active ? theme.accent : (stepIdx % 4 === 0 ? Qt.alpha(theme.foreground, 0.14) : theme.background)
                            border.width: 1
                            border.color: Qt.alpha(theme.foreground, 0.65)
                            MouseArea {
                                anchors.fill: parent
                                preventStealing: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: gateSeqGrid.toggleCell(trackIdx, stepIdx)
                            }
                        }
                    }
                }
            }
        }

        // Interactive 8-step probability & ratchet strip for PROB SEQ (live-bound to steps state!)
        Row {
            id: probSeqGrid
            objectName: "probSeqGrid-" + panel.moduleData.id
            Layout.alignment: Qt.AlignHCenter
            spacing: 4
            visible: panel.moduleData.type === "prob-seq"

            function stepsData() {
                const s = panel.liveParams ? panel.liveParams["steps"] : null
                return (s && s.length > 0) ? s : []
            }

            function updateStep(stepIdx, field, val) {
                const src = stepsData()
                const next = []
                for (let i = 0; i < Math.max(8, src.length); ++i) {
                    const st = i < src.length
                        ? Object.assign({}, src[i])
                        : { enabled: 1, probability: 100, ratchets: 1, condition: 0 }
                    if (i === stepIdx)
                        st[field] = val
                    next.push(st)
                }
                backend.setModuleStateParam(panel.moduleData.id, "steps", JSON.stringify(next), true)
            }

            Repeater {
                model: panel.moduleData.type === "prob-seq" ? 8 : 0
                delegate: Column {
                    required property int index
                    readonly property int stepIdx: index
                    readonly property var stepObj: {
                        const s = probSeqGrid.stepsData()
                        return stepIdx < s.length ? s[stepIdx] : { enabled: 1, probability: 100, ratchets: 1, condition: 0 }
                    }
                    readonly property bool stepEnabled: Number(stepObj.enabled) !== 0
                    readonly property int stepProb: Math.max(0, Math.min(100, Math.round(Number(stepObj.probability !== undefined ? stepObj.probability : 100))))
                    readonly property int stepRatchets: Math.max(1, Math.min(8, Math.round(Number(stepObj.ratchets || 1))))
                    width: 28
                    spacing: 2

                    // Probability vertical fill bar (click or wheel adjusts 0..100%)
                    Rectangle {
                        objectName: "probseq-prob-" + panel.moduleData.id + "-" + stepIdx
                        width: 26
                        height: 36
                        anchors.horizontalCenter: parent.horizontalCenter
                        radius: Math.min(2, theme.radius)
                        color: theme.background
                        border.width: 1
                        border.color: Qt.alpha(theme.foreground, 0.55)

                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 1
                            height: Math.round((parent.height - 2) * (stepProb / 100.0))
                            color: stepEnabled ? Qt.alpha(theme.accent, 0.78) : Qt.alpha(theme.foreground, 0.22)
                        }

                        Label {
                            anchors.centerIn: parent
                            text: stepProb + "%"
                            font.family: "monospace"
                            font.pixelSize: 7
                            font.weight: Font.Bold
                            color: (stepEnabled && stepProb >= 55) ? theme.accentForeground : theme.foreground
                        }

                        MouseArea {
                            anchors.fill: parent
                            preventStealing: true
                            cursorShape: Qt.SizeVerCursor
                            function setFromY(my) {
                                const pct = Math.max(0, Math.min(100, Math.round((1.0 - my / height) * 20) * 5))
                                probSeqGrid.updateStep(stepIdx, "probability", pct)
                            }
                            onClicked: function(mouse) { setFromY(mouse.y) }
                            onPositionChanged: function(mouse) { if (pressed) setFromY(mouse.y) }
                            onWheel: function(wheel) {
                                const delta = wheel.angleDelta.y > 0 ? 5 : -5
                                probSeqGrid.updateStep(stepIdx, "probability", Math.max(0, Math.min(100, stepProb + delta)))
                                wheel.accepted = true
                            }
                        }
                    }

                    // Step enable toggle button (1..8)
                    Rectangle {
                        objectName: "probseq-enable-" + panel.moduleData.id + "-" + stepIdx
                        width: 26
                        height: 15
                        anchors.horizontalCenter: parent.horizontalCenter
                        radius: Math.min(2, theme.radius)
                        color: stepEnabled ? theme.accent : theme.background
                        border.width: 1
                        border.color: Qt.alpha(theme.foreground, 0.7)

                        Label {
                            anchors.centerIn: parent
                            text: String(stepIdx + 1)
                            font.family: "sans-serif"
                            font.pixelSize: 7
                            font.weight: Font.Bold
                            color: stepEnabled ? theme.accentForeground : theme.foreground
                        }

                        MouseArea {
                            anchors.fill: parent
                            preventStealing: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: probSeqGrid.updateStep(stepIdx, "enabled", stepEnabled ? 0 : 1)
                        }
                    }

                    // Ratchet count cycler (x1..x8)
                    Rectangle {
                        objectName: "probseq-ratchet-" + panel.moduleData.id + "-" + stepIdx
                        width: 26
                        height: 13
                        anchors.horizontalCenter: parent.horizontalCenter
                        radius: Math.min(2, theme.radius)
                        color: stepRatchets > 1 ? Qt.alpha(theme.accent, 0.25) : theme.background
                        border.width: 1
                        border.color: Qt.alpha(theme.foreground, 0.45)

                        Label {
                            anchors.centerIn: parent
                            text: "×" + stepRatchets
                            font.family: "monospace"
                            font.pixelSize: 7
                            color: theme.foreground
                        }

                        MouseArea {
                            anchors.fill: parent
                            preventStealing: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: probSeqGrid.updateStep(stepIdx, "ratchets", (stepRatchets % 8) + 1)
                        }
                    }
                }
            }
        }

        // Live 12-segment vertical stereo VU/Peak meter for DB module
        Row {
            Layout.alignment: Qt.AlignHCenter
            spacing: 8
            visible: panel.moduleData.type === "db"

            Repeater {
                model: panel.moduleData.type === "db" ? ["L", "R"] : []
                delegate: Column {
                    required property string modelData
                    readonly property string chanPrefix: modelData
                    spacing: 2

                    Repeater {
                        model: 12
                        delegate: Rectangle {
                            required property int index
                            readonly property int segIdx: 11 - index
                            readonly property bool lit: panel.ledLevel(chanPrefix + String(segIdx)) > 0.5
                            width: 14
                            height: 6
                            color: !lit
                                ? theme.background
                                : (segIdx >= 10 ? (theme.colors.red || "#e55")
                                    : (segIdx >= 8 ? (theme.colors.yellow || "#e9c46a") : theme.accent))
                            border.width: 1
                            border.color: Qt.alpha(theme.foreground, 0.7)
                        }
                    }
                }
            }
        }

        // Interactive 2D X/Y drag pad for JOY module
        Rectangle {
            id: joyPad
            objectName: "joypad-" + panel.moduleData.id
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 64
            Layout.preferredHeight: 64
            visible: panel.moduleData.type === "joystick"
            color: theme.background
            border.width: 1.5
            border.color: Qt.alpha(theme.foreground, 0.8)
            radius: Math.min(2, theme.radius)

            readonly property real joyX: panel.paramValue("x", 0.0)
            readonly property real joyY: panel.paramValue("y", 0.0)

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                height: 1
                color: theme.foreground
                opacity: 0.22
            }
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 1
                color: theme.foreground
                opacity: 0.22
            }
            Rectangle {
                width: 12
                height: 12
                radius: 6
                antialiasing: true
                x: Math.round(((joyPad.joyX + 1.0) * 0.5) * (joyPad.width - 12))
                y: Math.round(((1.0 - (joyPad.joyY + 1.0) * 0.5)) * (joyPad.height - 12))
                color: theme.accent
                border.width: 1.5
                border.color: theme.foreground
            }
            MouseArea {
                anchors.fill: parent
                preventStealing: true
                cursorShape: Qt.CrossCursor
                function updateFromMouse(mx, my, commit) {
                    const nx = Math.max(-1.0, Math.min(1.0, (mx / width) * 2.0 - 1.0))
                    const ny = Math.max(-1.0, Math.min(1.0, 1.0 - (my / height) * 2.0))
                    panel.paramEdited(panel.moduleData.id, "x", nx, commit)
                    panel.paramEdited(panel.moduleData.id, "y", ny, commit)
                }
                onPressed: function(mouse) { updateFromMouse(mouse.x, mouse.y, false) }
                onPositionChanged: function(mouse) { if (pressed) updateFromMouse(mouse.x, mouse.y, false) }
                onReleased: function(mouse) { updateFromMouse(mouse.x, mouse.y, true); panel.paramDragFinished() }
            }
        }

        // Exact 2x4 SEQ step grid fitting cleanly inside true 4HP (80px)
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            visible: panel.moduleData.type === "seq"

            GridLayout {
                Layout.alignment: Qt.AlignHCenter
                columns: 2
                columnSpacing: 6
                rowSpacing: 2

                Repeater {
                    model: panel.moduleData.type === "seq" ? 8 : 0
                    delegate: Column {
                        required property int index
                        readonly property int stepNum: index + 1
                        readonly property string stepKey: "step" + stepNum
                        readonly property string gateKey: "gate" + stepNum
                        readonly property bool gateOn: panel.paramValue(gateKey, 1.0) >= 0.5
                        readonly property bool stepActive: panel.ledLevel(stepKey) > 0.5
                        spacing: 1

                        RackKnob {
                            objectName: "knob-" + panel.moduleData.id + "-" + stepKey
                            anchors.horizontalCenter: parent.horizontalCenter
                            label: stepNum.toString()
                            compact: true
                            minValue: 0.0
                            maxValue: 1.0
                            defaultValue: 0.0
                            value: panel.paramValue(stepKey, 0.0)
                            midiLearnMode: panel.midiLearnActive
                            midiLearning: panel.isMidiLearning(stepKey)
                            midiMapped: panel.isMidiMapped(stepKey)
                            onValueEdited: function(v, c) { panel.paramEdited(panel.moduleData.id, stepKey, v, c) }
                            onDragFinished: panel.paramDragFinished()
                            onLearnSelected: panel.midiLearnSelected(panel.moduleData.id, stepKey)
                        }

                        Row {
                            anchors.horizontalCenter: parent.horizontalCenter
                            spacing: 4

                            Rectangle {
                                width: 6
                                height: 6
                                radius: 3
                                antialiasing: true
                                anchors.verticalCenter: parent.verticalCenter
                                color: stepActive ? theme.accent : theme.background
                                border.width: 1
                                border.color: stepActive ? theme.accent : Qt.alpha(theme.foreground, 0.75)
                            }

                            Rectangle {
                                objectName: "button-" + panel.moduleData.id + "-" + gateKey
                                width: 11
                                height: 11
                                radius: Math.min(2, theme.radius)
                                color: gateOn ? theme.accent : theme.background
                                border.width: 1
                                border.color: Qt.alpha(theme.foreground, 0.8)

                                MouseArea {
                                    anchors.fill: parent
                                    anchors.margins: -3
                                    preventStealing: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: panel.paramEdited(panel.moduleData.id, gateKey, gateOn ? 0.0 : 1.0, true)
                                }
                            }
                        }
                    }
                }
            }

            // Len, Rng, Dir compact trimmers (3 * 24 + 2 = 74px fits true 4HP)
            Row {
                Layout.alignment: Qt.AlignHCenter
                spacing: 1

                Repeater {
                    model: panel.moduleData.type === "seq" ? panel.moduleData.knobs.slice(8) : []
                    delegate: RackKnob {
                        required property var modelData
                        objectName: "knob-" + panel.moduleData.id + "-" + modelData.param
                        label: modelData.label
                        compact: true
                        minValue: modelData.min
                        maxValue: modelData.max
                        defaultValue: modelData.defaultValue
                        stepSize: modelData.step
                        positions: modelData.positions
                        value: panel.paramValue(modelData.param, modelData.defaultValue)
                        midiLearnMode: panel.midiLearnActive
                        midiLearning: panel.isMidiLearning(modelData.param)
                        midiMapped: panel.isMidiMapped(modelData.param)
                        onValueEdited: function(v, c) { panel.paramEdited(panel.moduleData.id, modelData.param, v, c) }
                        onDragFinished: panel.paramDragFinished()
                        onLearnSelected: panel.midiLearnSelected(panel.moduleData.id, modelData.param)
                    }
                }
            }
        }

        // Standard declarative controls for built-in and plugin modules
        ColumnLayout {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignHCenter
            spacing: panel.compactKnobs ? 2 : 3
            visible: panel.moduleData.type !== "seq" && panel.moduleData.type !== "spacer"

            Grid {
                Layout.alignment: Qt.AlignHCenter
                columns: panel.knobColumns
                columnSpacing: panel.compactKnobs ? 1 : 2
                rowSpacing: panel.compactKnobs ? 1 : 2
                horizontalItemAlignment: Grid.AlignHCenter
                visible: panel.moduleData.knobs.length > 0

                Repeater {
                    model: (panel.moduleData.type === "seq" || panel.moduleData.type === "spacer") ? [] : panel.moduleData.knobs
                    delegate: RackKnob {
                        required property var modelData
                        required property int index
                        objectName: "knob-" + panel.moduleData.id + "-" + modelData.param
                        label: modelData.label
                        compact: panel.compactKnobs
                        small: panel.smallKnobs || modelData.small
                        minValue: modelData.min
                        maxValue: modelData.max
                        defaultValue: modelData.defaultValue
                        stepSize: modelData.step
                        positions: modelData.positions
                        value: panel.paramValue(modelData.param, modelData.defaultValue)
                        midiLearnMode: panel.midiLearnActive
                        midiLearning: panel.isMidiLearning(modelData.param)
                        midiMapped: panel.isMidiMapped(modelData.param)
                        onValueEdited: function(v, c) { panel.paramEdited(panel.moduleData.id, modelData.param, v, c) }
                        onDragFinished: panel.paramDragFinished()
                        onLearnSelected: panel.midiLearnSelected(panel.moduleData.id, modelData.param)
                    }
                }
            }

            // Hardware rocker switches (wrapped cleanly inside panel width)
            Grid {
                Layout.alignment: Qt.AlignHCenter
                columns: panel.switchColumns
                columnSpacing: 4
                rowSpacing: 2
                horizontalItemAlignment: Grid.AlignHCenter
                visible: panel.moduleData.switches.length > 0

                Repeater {
                    model: (panel.moduleData.type === "seq" || panel.moduleData.type === "spacer") ? [] : panel.moduleData.switches
                    delegate: Item {
                        id: swRoot
                        required property var modelData
                        readonly property real curVal: panel.paramValue(modelData.param, modelData.defaultValue)
                        readonly property var vals: (modelData.values && modelData.values.length > 0) ? modelData.values : [0.0, 1.0]
                        readonly property int valIndex: {
                            let best = 0
                            let bestDiff = 1e9
                            for (let i = 0; i < vals.length; ++i) {
                                const d = Math.abs(vals[i] - curVal)
                                if (d < bestDiff) { bestDiff = d; best = i }
                            }
                            return best
                        }
                        readonly property bool isOn: valIndex > 0

                        objectName: "switch-" + panel.moduleData.id + "-" + modelData.param
                        implicitWidth: Math.min(panel.innerWidth, Math.max(22, swCol.implicitWidth))
                        implicitHeight: swCol.implicitHeight

                        Column {
                            id: swCol
                            anchors.centerIn: parent
                            spacing: 1

                            Rectangle {
                                width: 12
                                height: 20
                                radius: Math.min(2, theme.radius)
                                anchors.horizontalCenter: parent.horizontalCenter
                                color: swRoot.isOn ? theme.accent : theme.background
                                border.width: 1
                                border.color: Qt.alpha(theme.foreground, 0.85)

                                Rectangle {
                                    width: 8
                                    height: 7
                                    radius: 1
                                    x: 2
                                    y: swRoot.vals.length <= 1 ? 2 : Math.round(2 + (swRoot.valIndex / (swRoot.vals.length - 1)) * 9)
                                    color: swRoot.isOn ? theme.accentForeground : theme.foreground
                                }
                            }

                            Label {
                                width: Math.min(panel.innerWidth, 26)
                                anchors.horizontalCenter: parent.horizontalCenter
                                horizontalAlignment: Text.AlignHCenter
                                elide: Text.ElideRight
                                text: swRoot.modelData.label.toUpperCase()
                                font.family: "sans-serif"
                                font.pixelSize: 7
                                font.weight: Font.DemiBold
                                font.letterSpacing: 0.2
                                color: Qt.alpha(theme.foreground, 0.88)
                            }
                        }

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -3
                            preventStealing: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                const nextIdx = (swRoot.valIndex + 1) % swRoot.vals.length
                                panel.paramEdited(panel.moduleData.id, swRoot.modelData.param, swRoot.vals[nextIdx], true)
                            }
                        }
                    }
                }
            }

            // Generic toggle and momentary action buttons
            Grid {
                Layout.alignment: Qt.AlignHCenter
                columns: panel.buttonColumns
                columnSpacing: 2
                rowSpacing: 2
                horizontalItemAlignment: Grid.AlignHCenter
                visible: panel.moduleData.type !== "seq" && panel.moduleData.buttons.length > 0

                Repeater {
                    model: panel.moduleData.type === "seq" ? [] : panel.moduleData.buttons
                    delegate: Rectangle {
                        id: btnRect
                        required property var modelData
                        readonly property real curVal: panel.paramValue(modelData.param, modelData.defaultValue)
                        readonly property var vals: (modelData.values && modelData.values.length > 0) ? modelData.values : [0.0, 1.0]
                        readonly property int valIdx: {
                            let best = 0
                            let bestDiff = 1e9
                            for (let i = 0; i < vals.length; ++i) {
                                const d = Math.abs(vals[i] - curVal)
                                if (d < bestDiff) { bestDiff = d; best = i }
                            }
                            return best
                        }
                        readonly property bool activeBtn: vals.length > 2 ? true : (valIdx > 0)
                        readonly property bool isMomentary: !!modelData.momentary
                        readonly property string displayLabel: (modelData.positions && modelData.positions.length > valIdx)
                            ? modelData.positions[valIdx]
                            : modelData.label
                        objectName: "button-" + panel.moduleData.id + "-" + modelData.param
                        width: panel.buttonItemWidth
                        height: 15
                        radius: Math.min(2, theme.radius)
                        color: activeBtn ? theme.accent : theme.background
                        border.width: 1
                        border.color: Qt.alpha(theme.foreground, 0.85)

                        Label {
                            anchors.centerIn: parent
                            width: parent.width - 2
                            horizontalAlignment: Text.AlignHCenter
                            elide: Text.ElideRight
                            text: btnRect.displayLabel.toUpperCase()
                            font.family: "sans-serif"
                            font.pixelSize: 7
                            font.weight: Font.Bold
                            color: btnRect.activeBtn ? theme.accentForeground : theme.foreground
                        }

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -2
                            preventStealing: true
                            cursorShape: Qt.PointingHandCursor
                            onPressed: {
                                if (btnRect.isMomentary)
                                    panel.paramEdited(panel.moduleData.id, modelData.param, 1.0, false)
                            }
                            onReleased: {
                                if (btnRect.isMomentary)
                                    panel.paramEdited(panel.moduleData.id, modelData.param, 0.0, true)
                            }
                            onCanceled: {
                                if (btnRect.isMomentary)
                                    panel.paramEdited(panel.moduleData.id, modelData.param, 0.0, false)
                            }
                            onClicked: {
                                if (!btnRect.isMomentary) {
                                    const nextIdx = (btnRect.valIdx + 1) % btnRect.vals.length
                                    panel.paramEdited(panel.moduleData.id, modelData.param, btnRect.vals[nextIdx], true)
                                }
                            }
                        }
                    }
                }
            }
        }

        Item { Layout.fillHeight: true; visible: panel.moduleData.type !== "spacer" }

        // Patchbay section (clean hairline rules + mathematically fitted OUT / IN socket grids)
        ColumnLayout {
            id: patchbayCol
            Layout.fillWidth: true
            spacing: 2
            onYChanged: panel.jackRegistered("__layout__", patchbayCol)
            onXChanged: panel.jackRegistered("__layout__", patchbayCol)

            // OUT section
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1
                visible: panel.moduleData.outputs.length > 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: Qt.alpha(theme.foreground, 0.35)
                }

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: "OUT"
                    font.family: "sans-serif"
                    font.pixelSize: 7
                    font.weight: Font.Bold
                    font.letterSpacing: 0.8
                    color: Qt.alpha(theme.foreground, 0.68)
                }

                Grid {
                    Layout.alignment: Qt.AlignHCenter
                    columns: panel.outputColumns
                    columnSpacing: panel.compactSockets ? 1 : 2
                    rowSpacing: 1
                    horizontalItemAlignment: Grid.AlignHCenter

                    Repeater {
                        model: panel.moduleData.outputs
                        delegate: RackJack {
                            required property var modelData
                            required property int index
                            moduleId: panel.moduleData.id
                            portId: modelData.port
                            label: modelData.label
                            signalType: modelData.signal
                            isOutput: true
                            compact: panel.compactSockets
                            connected: panel.isConnected(modelData.port, true)
                            activeSource: panel.isActiveSource(modelData.port, true)
                            compatibleTarget: panel.isCompatibleTarget(modelData.port, true)
                            dropTarget: panel.isDropTarget(modelData.port, true)
                            onClickedJack: function(m, p, o) { panel.clickedJack(m, p, o) }
                            onDragStarted: function(m, p, o, sh, ct, item, lx, ly) { panel.jackDragStarted(m, p, o, sh, ct, item, lx, ly) }
                            onDragMoved: function(item, lx, ly) { panel.jackDragMoved(item, lx, ly) }
                            onDragEnded: function(item, lx, ly) { panel.jackDragEnded(item, lx, ly) }
                            onDisconnectRequested: function(m, p, o) { panel.disconnectRequested(m, p, o) }
                            onHoveredJack: function(m, p, l, s, o, e) { panel.hoveredJack(m, p, l, s, o, e) }
                            onJackPositionChanged: function(k, item) { panel.jackRegistered(k, item) }
                            onJackUnregistered: function(k, item) { panel.jackUnregistered(k, item) }
                        }
                    }
                }
            }

            // IN section
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1
                visible: panel.moduleData.inputs.length > 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: Qt.alpha(theme.foreground, 0.35)
                }

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: "IN"
                    font.family: "sans-serif"
                    font.pixelSize: 7
                    font.weight: Font.Bold
                    font.letterSpacing: 0.8
                    color: Qt.alpha(theme.foreground, 0.68)
                }

                Grid {
                    Layout.alignment: Qt.AlignHCenter
                    columns: panel.inputColumns
                    columnSpacing: panel.compactSockets ? 1 : 2
                    rowSpacing: 1
                    horizontalItemAlignment: Grid.AlignHCenter

                    Repeater {
                        model: panel.moduleData.inputs
                        delegate: RackJack {
                            required property var modelData
                            required property int index
                            moduleId: panel.moduleData.id
                            portId: modelData.port
                            label: modelData.label
                            signalType: modelData.signal
                            isOutput: false
                            compact: panel.compactSockets
                            connected: panel.isConnected(modelData.port, false)
                            activeSource: panel.isActiveSource(modelData.port, false)
                            compatibleTarget: panel.isCompatibleTarget(modelData.port, false)
                            dropTarget: panel.isDropTarget(modelData.port, false)
                            onClickedJack: function(m, p, o) { panel.clickedJack(m, p, o) }
                            onDragStarted: function(m, p, o, sh, ct, item, lx, ly) { panel.jackDragStarted(m, p, o, sh, ct, item, lx, ly) }
                            onDragMoved: function(item, lx, ly) { panel.jackDragMoved(item, lx, ly) }
                            onDragEnded: function(item, lx, ly) { panel.jackDragEnded(item, lx, ly) }
                            onDisconnectRequested: function(m, p, o) { panel.disconnectRequested(m, p, o) }
                            onHoveredJack: function(m, p, l, s, o, e) { panel.hoveredJack(m, p, l, s, o, e) }
                            onJackPositionChanged: function(k, item) { panel.jackRegistered(k, item) }
                            onJackUnregistered: function(k, item) { panel.jackUnregistered(k, item) }
                        }
                    }
                }
            }
        }
    }
}
