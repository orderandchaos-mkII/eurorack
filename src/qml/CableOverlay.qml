import QtQuick

Canvas {
    id: canvas
    antialiasing: true
    smooth: true

    property var cables: []
    property var jackItems: ({})
    property var ghostJackItems: ({})
    property bool moduleDragActive: false
    property int layoutRevision: 0
    property bool dimmed: false
    property string pendingKey: ""
    property string detachedCableId: ""
    property int detachedColorIndex: 0
    property real pointerX: 0
    property real pointerY: 0
    property bool pointerActive: false

    // Vivid industrial cable palette harmonized with Omarchy's theme
    property color c0: theme.accent
    property color c1: theme.colors.cyan || "#0984e3"
    property color c2: theme.colors.green || "#00b894"
    property color c3: theme.colors.magenta || "#e84393"
    property color c4: theme.colors.yellow || "#fdcb6e"
    property color c5: theme.colors.blue || "#6c5ce7"

    onCablesChanged: requestPaint()
    onLayoutRevisionChanged: requestPaint()
    onModuleDragActiveChanged: requestPaint()
    onDimmedChanged: requestPaint()
    onPendingKeyChanged: requestPaint()
    onDetachedCableIdChanged: requestPaint()
    onPointerXChanged: if (pendingKey !== "") requestPaint()
    onPointerYChanged: if (pendingKey !== "") requestPaint()
    onC0Changed: requestPaint()
    onC1Changed: requestPaint()
    onWidthChanged: requestPaint()
    onHeightChanged: requestPaint()

    function cableColor(idx) {
        const palette = [c0, c1, c2, c3, c4, c5]
        return palette[idx % palette.length]
    }

    function jackCenter(key) {
        let item = null
        if (moduleDragActive && ghostJackItems && ghostJackItems[key])
            item = ghostJackItems[key]
        else
            item = jackItems[key]
        if (!item)
            return null
        return item.mapToItem(canvas, item.width * 0.5, item.height * 0.5)
    }

    function drawCatenary(ctx, x1, y1, x2, y2, color, isPreview) {
        const sag = Math.min(96.0, Math.abs(x2 - x1) * 0.28 + 28.0)
        const cp1y = y1 + sag
        const cp2y = y2 + sag

        ctx.save()
        ctx.lineCap = "round"

        if (!isPreview) {
            // Subtle drop shadow for hardware depth
            ctx.beginPath()
            ctx.moveTo(x1, y1 + 2)
            ctx.bezierCurveTo(x1, cp1y + 3, x2, cp2y + 3, x2, y2 + 2)
            ctx.strokeStyle = "rgba(0, 0, 0, 0.28)"
            ctx.lineWidth = 5.5
            ctx.stroke()
        }

        ctx.beginPath()
        ctx.moveTo(x1, y1)
        ctx.bezierCurveTo(x1, cp1y, x2, cp2y, x2, y2)
        if (isPreview)
            ctx.setLineDash([7, 4])
        ctx.strokeStyle = color
        ctx.lineWidth = isPreview ? 3.2 : 4.2
        ctx.stroke()
        ctx.setLineDash([])

        // Subtle plug collars at jack ends
        ctx.fillStyle = color
        ctx.beginPath()
        ctx.arc(x1, y1, 3.8, 0, Math.PI * 2)
        ctx.fill()
        if (!isPreview) {
            ctx.beginPath()
            ctx.arc(x2, y2, 3.8, 0, Math.PI * 2)
            ctx.fill()
        }
        ctx.restore()
    }

    onPaint: {
        const ctx = getContext("2d")
        ctx.clearRect(0, 0, width, height)

        const baseAlpha = (dimmed || pendingKey !== "") ? 0.22 : 0.92
        ctx.save()
        ctx.globalAlpha = baseAlpha
        for (let i = 0; i < cables.length; ++i) {
            const cable = cables[i]
            if (detachedCableId !== "" && cable.id === detachedCableId)
                continue
            const fromPt = jackCenter("out:" + cable.fromModule + "." + cable.fromPort)
            const toPt = jackCenter("in:" + cable.toModule + "." + cable.toPort)
            if (!fromPt || !toPt)
                continue
            drawCatenary(ctx, fromPt.x, fromPt.y, toPt.x, toPt.y, cableColor(cable.colorIndex), false)
        }
        ctx.restore()

        if (pendingKey !== "" && pointerActive) {
            const startPt = jackCenter(pendingKey)
            if (startPt) {
                const previewCol = detachedCableId !== "" ? cableColor(detachedColorIndex) : c0
                drawCatenary(ctx, startPt.x, startPt.y, pointerX, pointerY, previewCol, true)
            }
        }
    }
}
