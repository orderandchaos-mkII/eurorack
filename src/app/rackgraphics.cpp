#include "rackgraphics.h"

#include <QQmlEngine>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGVertexColorMaterial>

#include <algorithm>
#include <cmath>
#include <vector>

namespace eurorack {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kDegToRad = kPi / 180.0f;

struct Rgba {
    unsigned char r = 0;
    unsigned char g = 0;
    unsigned char b = 0;
    unsigned char a = 0;
};

inline Rgba premul(const QColor &c, float alphaScale = 1.0f) {
    const float a = std::clamp(static_cast<float>(c.alphaF()) * alphaScale, 0.0f, 1.0f);
    const auto ch = [a](float v) -> unsigned char {
        return static_cast<unsigned char>(std::clamp(std::lround(v * a * 255.0f), 0L, 255L));
    };
    return {
        ch(static_cast<float>(c.redF())),
        ch(static_cast<float>(c.greenF())),
        ch(static_cast<float>(c.blueF())),
        static_cast<unsigned char>(std::clamp(std::lround(a * 255.0f), 0L, 255L))
    };
}

constexpr Rgba kTransparent{0, 0, 0, 0};

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

using VertList = std::vector<QSGGeometry::ColoredPoint2D>;

inline QSGGeometry::ColoredPoint2D makeVert(float x, float y, Rgba c) {
    QSGGeometry::ColoredPoint2D v;
    v.set(x, y, c.r, c.g, c.b, c.a);
    return v;
}

inline void pushTri(VertList &verts, float x0, float y0, Rgba c0,
                    float x1, float y1, Rgba c1,
                    float x2, float y2, Rgba c2) {
    verts.push_back(makeVert(x0, y0, c0));
    verts.push_back(makeVert(x1, y1, c1));
    verts.push_back(makeVert(x2, y2, c2));
}

inline void pushQuad(VertList &verts,
                     float x0, float y0, Rgba c0,
                     float x1, float y1, Rgba c1,
                     float x2, float y2, Rgba c2,
                     float x3, float y3, Rgba c3) {
    pushTri(verts, x0, y0, c0, x1, y1, c1, x2, y2, c2);
    pushTri(verts, x0, y0, c0, x2, y2, c2, x3, y3, c3);
}

void appendFilledCircle(VertList &verts, float cx, float cy, float radius,
                        const QColor &color, int segments = 24, float feather = 0.7f) {
    if (radius <= 0.05f || color.alphaF() <= 0.001)
        return;
    const Rgba col = premul(color);
    const float rIn = std::max(0.0f, radius - feather * 0.5f);
    const float rOut = radius + feather * 0.5f;

    float prevCos = 1.0f;
    float prevSin = 0.0f;
    for (int i = 1; i <= segments; ++i) {
        const float ang = kTwoPi * static_cast<float>(i) / static_cast<float>(segments);
        const float cs = std::cos(ang);
        const float sn = std::sin(ang);

        if (rIn > 0.01f) {
            pushTri(verts,
                    cx, cy, col,
                    cx + prevCos * rIn, cy + prevSin * rIn, col,
                    cx + cs * rIn, cy + sn * rIn, col);
        }
        pushQuad(verts,
                 cx + prevCos * rIn, cy + prevSin * rIn, col,
                 cx + prevCos * rOut, cy + prevSin * rOut, kTransparent,
                 cx + cs * rOut, cy + sn * rOut, kTransparent,
                 cx + cs * rIn, cy + sn * rIn, col);

        prevCos = cs;
        prevSin = sn;
    }
}

void appendRing(VertList &verts, float cx, float cy, float radius, float thickness,
                const QColor &color, int segments = 24, float feather = 0.65f) {
    if (radius <= 0.1f || thickness <= 0.05f || color.alphaF() <= 0.001)
        return;
    const Rgba col = premul(color);
    const float half = thickness * 0.5f;
    const float rInSolid = std::max(0.0f, radius - half);
    const float rOutSolid = radius + half;
    const float rInAA = std::max(0.0f, rInSolid - feather);
    const float rOutAA = rOutSolid + feather;

    float prevCos = 1.0f;
    float prevSin = 0.0f;
    for (int i = 1; i <= segments; ++i) {
        const float ang = kTwoPi * static_cast<float>(i) / static_cast<float>(segments);
        const float cs = std::cos(ang);
        const float sn = std::sin(ang);

        // Inner AA feather
        if (rInSolid > rInAA + 0.01f) {
            pushQuad(verts,
                     cx + prevCos * rInAA, cy + prevSin * rInAA, kTransparent,
                     cx + prevCos * rInSolid, cy + prevSin * rInSolid, col,
                     cx + cs * rInSolid, cy + sn * rInSolid, col,
                     cx + cs * rInAA, cy + sn * rInAA, kTransparent);
        }
        // Core solid ring
        pushQuad(verts,
                 cx + prevCos * rInSolid, cy + prevSin * rInSolid, col,
                 cx + prevCos * rOutSolid, cy + prevSin * rOutSolid, col,
                 cx + cs * rOutSolid, cy + sn * rOutSolid, col,
                 cx + cs * rInSolid, cy + sn * rInSolid, col);
        // Outer AA feather
        pushQuad(verts,
                 cx + prevCos * rOutSolid, cy + prevSin * rOutSolid, col,
                 cx + prevCos * rOutAA, cy + prevSin * rOutAA, kTransparent,
                 cx + cs * rOutAA, cy + sn * rOutAA, kTransparent,
                 cx + cs * rOutSolid, cy + sn * rOutSolid, col);

        prevCos = cs;
        prevSin = sn;
    }
}

void appendPolylineRibbon(VertList &verts, const Vec2 *pts, int count, float width,
                          const QColor &color, bool roundCaps = true, float feather = 0.65f) {
    if (count < 2 || width <= 0.05f || color.alphaF() <= 0.001)
        return;

    const Rgba col = premul(color);
    const float halfCore = std::max(0.15f, (width - feather) * 0.5f);
    const float halfOuter = halfCore + feather;

    auto segNormal = [](const Vec2 &a, const Vec2 &b) -> Vec2 {
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float len = std::hypot(dx, dy);
        if (len < 1e-5f)
            return {0.0f, -1.0f};
        return {-dy / len, dx / len};
    };

    Vec2 prevN = segNormal(pts[0], pts[1]);
    for (int i = 0; i < count; ++i) {
        Vec2 n = prevN;
        if (i == 0) {
            n = segNormal(pts[0], pts[1]);
        } else if (i == count - 1) {
            n = segNormal(pts[count - 2], pts[count - 1]);
        } else {
            const Vec2 n0 = segNormal(pts[i - 1], pts[i]);
            const Vec2 n1 = segNormal(pts[i], pts[i + 1]);
            const float mx = n0.x + n1.x;
            const float my = n0.y + n1.y;
            const float mlen = std::hypot(mx, my);
            if (mlen > 1e-4f) {
                n = {mx / mlen, my / mlen};
            } else {
                n = n1;
            }
        }

        if (i > 0) {
            const Vec2 &p0 = pts[i - 1];
            const Vec2 &p1 = pts[i];
            const Vec2 &na = prevN;
            const Vec2 &nb = n;

            const float aLOutX = p0.x - na.x * halfOuter;
            const float aLOutY = p0.y - na.y * halfOuter;
            const float aLInX  = p0.x - na.x * halfCore;
            const float aLInY  = p0.y - na.y * halfCore;
            const float aRInX  = p0.x + na.x * halfCore;
            const float aRInY  = p0.y + na.y * halfCore;
            const float aROutX = p0.x + na.x * halfOuter;
            const float aROutY = p0.y + na.y * halfOuter;

            const float bLOutX = p1.x - nb.x * halfOuter;
            const float bLOutY = p1.y - nb.y * halfOuter;
            const float bLInX  = p1.x - nb.x * halfCore;
            const float bLInY  = p1.y - nb.y * halfCore;
            const float bRInX  = p1.x + nb.x * halfCore;
            const float bRInY  = p1.y + nb.y * halfCore;
            const float bROutX = p1.x + nb.x * halfOuter;
            const float bROutY = p1.y + nb.y * halfOuter;

            // Left AA edge
            pushQuad(verts,
                     aLOutX, aLOutY, kTransparent,
                     aLInX, aLInY, col,
                     bLInX, bLInY, col,
                     bLOutX, bLOutY, kTransparent);
            // Solid core
            pushQuad(verts,
                     aLInX, aLInY, col,
                     aRInX, aRInY, col,
                     bRInX, bRInY, col,
                     bLInX, bLInY, col);
            // Right AA edge
            pushQuad(verts,
                     aRInX, aRInY, col,
                     aROutX, aROutY, kTransparent,
                     bROutX, bROutY, kTransparent,
                     bRInX, bRInY, col);
        }
        prevN = n;
    }

    if (roundCaps) {
        const float capR = width * 0.5f;
        const int capSegs = width >= 3.0f ? 10 : 8;
        appendFilledCircle(verts, pts[0].x, pts[0].y, capR, color, capSegs, feather);
        appendFilledCircle(verts, pts[count - 1].x, pts[count - 1].y, capR, color, capSegs, feather);
    }
}

void appendArc(VertList &verts, float cx, float cy, float radius, float width,
               float startDeg, float sweepDeg, const QColor &color, int segments) {
    if (radius <= 0.1f || width <= 0.05f || std::abs(sweepDeg) <= 0.01f || color.alphaF() <= 0.001)
        return;
    const int steps = std::max(2, segments);
    std::vector<Vec2> pts;
    pts.reserve(static_cast<size_t>(steps + 1));
    for (int i = 0; i <= steps; ++i) {
        const float ang = (startDeg + sweepDeg * (static_cast<float>(i) / static_cast<float>(steps))) * kDegToRad;
        pts.push_back({cx + std::cos(ang) * radius, cy + std::sin(ang) * radius});
    }
    appendPolylineRibbon(verts, pts.data(), static_cast<int>(pts.size()), width, color, true, 0.65f);
}

void sampleCubicBezier(float x0, float y0, float c1x, float c1y,
                       float c2x, float c2y, float x1, float y1,
                       int segments, Vec2 *outPts) {
    for (int i = 0; i <= segments; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(segments);
        const float u = 1.0f - t;
        const float u2 = u * u;
        const float u3 = u2 * u;
        const float t2 = t * t;
        const float t3 = t2 * t;
        outPts[i] = {
            u3 * x0 + 3.0f * u2 * t * c1x + 3.0f * u * t2 * c2x + t3 * x1,
            u3 * y0 + 3.0f * u2 * t * c1y + 3.0f * u * t2 * c2y + t3 * y1
        };
    }
}

QSGGeometryNode *uploadVertices(QSGNode *oldNode, const VertList &verts) {
    auto *node = static_cast<QSGGeometryNode *>(oldNode);
    if (!node) {
        node = new QSGGeometryNode();
        auto *geom = new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(),
                                     static_cast<int>(verts.size()));
        geom->setDrawingMode(QSGGeometry::DrawTriangles);
        node->setGeometry(geom);
        node->setFlag(QSGNode::OwnsGeometry);

        auto *mat = new QSGVertexColorMaterial();
        mat->setFlag(QSGMaterial::Blending, true);
        node->setMaterial(mat);
        node->setFlag(QSGNode::OwnsMaterial);
    }

    QSGGeometry *geom = node->geometry();
    if (geom->vertexCount() != static_cast<int>(verts.size()))
        geom->allocate(static_cast<int>(verts.size()));
    if (!verts.empty()) {
        std::copy(verts.begin(), verts.end(), geom->vertexDataAsColoredPoint2D());
    }
    node->markDirty(QSGNode::DirtyGeometry);
    return node;
}

// Qt Scene Graph's batcher uses 16-bit indices (65,535 max vertices per QSGGeometryNode).
// Splitting large meshes (e.g., 40-600 patch cables) into chunks of <= 45,000 vertices
// (exact multiple of 3 for DrawTriangles) ensures every single cable renders on all GPUs.
QSGNode *uploadChunkedVertices(QSGNode *oldRoot, const VertList &verts) {
    constexpr int kMaxVertsPerChunk = 45000; // multiple of 3, safely < 65535
    QSGNode *root = oldRoot;
    if (!root)
        root = new QSGNode();

    const int total = static_cast<int>(verts.size());
    const int neededChunks = total > 0 ? (total + kMaxVertsPerChunk - 1) / kMaxVertsPerChunk : 0;

    // Update or create chunks
    QSGNode *child = root->firstChild();
    for (int ci = 0; ci < neededChunks; ++ci) {
        const int begin = ci * kMaxVertsPerChunk;
        const int count = std::min(kMaxVertsPerChunk, total - begin);

        auto *geoNode = static_cast<QSGGeometryNode *>(child);
        if (!geoNode) {
            geoNode = new QSGGeometryNode();
            auto *geom = new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(), count);
            geom->setDrawingMode(QSGGeometry::DrawTriangles);
            geoNode->setGeometry(geom);
            geoNode->setFlag(QSGNode::OwnsGeometry);

            auto *mat = new QSGVertexColorMaterial();
            mat->setFlag(QSGMaterial::Blending, true);
            geoNode->setMaterial(mat);
            geoNode->setFlag(QSGNode::OwnsMaterial);
            root->appendChildNode(geoNode);
        }

        QSGGeometry *geom = geoNode->geometry();
        if (geom->vertexCount() != count)
            geom->allocate(count);
        std::copy(verts.begin() + begin, verts.begin() + begin + count,
                  geom->vertexDataAsColoredPoint2D());
        geoNode->markDirty(QSGNode::DirtyGeometry);
        child = geoNode->nextSibling();
    }

    // Remove surplus chunks from previous larger racks
    while (child) {
        QSGNode *next = child->nextSibling();
        root->removeChildNode(child);
        delete child;
        child = next;
    }

    return root;
}

} // namespace

void registerRackQmlTypes() {
    static bool registered = false;
    if (registered)
        return;
    registered = true;
    qmlRegisterType<RackDialItem>("Eurorack", 1, 0, "RackDialItem");
    qmlRegisterType<RackJackItem>("Eurorack", 1, 0, "RackJackItem");
    qmlRegisterType<CableOverlayItem>("Eurorack", 1, 0, "CableOverlayItem");
}

// ============================================================================
// RackDialItem
// ============================================================================

RackDialItem::RackDialItem(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
    setAntialiasing(true);
}

void RackDialItem::markDirty() {
    m_dirty = true;
    update();
}

void RackDialItem::setNorm(qreal v) {
    const qreal clamped = std::clamp(v, 0.0, 1.0);
    if (std::abs(m_norm - clamped) < 1e-5)
        return;
    m_norm = clamped;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setCompact(bool v) {
    if (m_compact == v)
        return;
    m_compact = v;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setSmall(bool v) {
    if (m_small == v)
        return;
    m_small = v;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setHovered(bool v) {
    if (m_hovered == v)
        return;
    m_hovered = v;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setMidiLearning(bool v) {
    if (m_midiLearning == v)
        return;
    m_midiLearning = v;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setMidiMapped(bool v) {
    if (m_midiMapped == v)
        return;
    m_midiMapped = v;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setLightTheme(bool v) {
    if (m_lightTheme == v)
        return;
    m_lightTheme = v;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setBackgroundColor(const QColor &c) {
    if (m_backgroundColor == c)
        return;
    m_backgroundColor = c;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setForegroundColor(const QColor &c) {
    if (m_foregroundColor == c)
        return;
    m_foregroundColor = c;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setAccentColor(const QColor &c) {
    if (m_accentColor == c)
        return;
    m_accentColor = c;
    emit visualChanged();
    markDirty();
}

void RackDialItem::setLearnColor(const QColor &c) {
    if (m_learnColor == c)
        return;
    m_learnColor = c;
    emit visualChanged();
    markDirty();
}

void RackDialItem::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size())
        markDirty();
}

QSGNode *RackDialItem::updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) {
    if (!m_dirty && oldNode)
        return oldNode;
    m_dirty = false;

    const float w = static_cast<float>(width());
    const float h = static_cast<float>(height());
    VertList verts;
    if (w <= 2.0f || h <= 2.0f)
        return uploadVertices(oldNode, verts);

    verts.reserve(1024);

    const float cx = w * 0.5f;
    const float cy = h * 0.5f;
    const float rArc = std::min(w, h) * 0.5f - 1.35f;
    const float rCap = std::max(4.0f, rArc - (m_compact ? 2.7f : 3.2f));

    // 1. Matte anodized hardware knob body + machined top sheen + rim border
    const QColor capColor = m_lightTheme
                                ? m_foregroundColor.lighter(125)
                                : m_backgroundColor.darker(145);
    appendFilledCircle(verts, cx, cy, rCap, capColor, 24, 0.7f);

    QColor sheen = m_lightTheme ? QColor(255, 255, 255, 20) : m_foregroundColor;
    sheen.setAlphaF(0.08);
    if (rCap > 2.5f)
        appendFilledCircle(verts, cx, cy - 0.4f, std::max(2.0f, rCap - 2.0f), sheen, 20, 0.6f);

    QColor rimCol = m_midiLearning ? m_learnColor : (m_hovered ? m_accentColor : m_foregroundColor);
    if (!m_midiLearning && !m_hovered)
        rimCol.setAlphaF(0.62);
    const float rimWidth = m_hovered ? 1.35f : 1.1f;
    appendRing(verts, cx, cy, rCap - rimWidth * 0.4f, rimWidth, rimCol, 24, 0.6f);

    // 2. Background 270-degree track arc
    QColor trackCol = m_foregroundColor;
    trackCol.setAlphaF(0.24);
    const float trackW = m_compact ? 1.55f : 1.85f;
    appendArc(verts, cx, cy, rArc, trackW, 135.0f, 270.0f, trackCol, 24);

    // 3. Active value sweep arc
    if (m_norm > 0.002 || m_hovered || m_midiLearning) {
        const QColor sweepCol = m_midiLearning ? m_learnColor : m_accentColor;
        const float sweepW = (m_hovered || m_midiLearning)
                                 ? (m_compact ? 2.0f : 2.3f)
                                 : (m_compact ? 1.65f : 1.95f);
        const float sweepDeg = std::max(1.0f, static_cast<float>(m_norm) * 270.0f);
        const int segs = std::max(4, static_cast<int>(std::ceil(sweepDeg / 12.0f)));
        appendArc(verts, cx, cy, rArc, sweepW, 135.0f, sweepDeg, sweepCol, segs);
    }

    // 4. Crisp high-contrast pointer notch
    const float angRad = (135.0f + static_cast<float>(m_norm) * 270.0f) * kDegToRad;
    const float dx = std::cos(angRad);
    const float dy = std::sin(angRad);
    const QColor ptrCol = m_hovered
                              ? m_accentColor
                              : (m_lightTheme ? m_backgroundColor : m_foregroundColor);
    const float ptrW = m_compact ? 1.7f : (m_small ? 1.95f : 2.2f);
    const Vec2 ptrPts[2] = {
        {cx + dx * (rCap * 0.22f), cy + dy * (rCap * 0.22f)},
        {cx + dx * (rCap * 0.88f), cy + dy * (rCap * 0.88f)}
    };
    appendPolylineRibbon(verts, ptrPts, 2, ptrW, ptrCol, true, 0.6f);

    // 5. Optional MIDI-mapped corner indicator dot
    if (m_midiMapped) {
        const float dotCx = w - 2.5f;
        const float dotCy = 2.5f;
        appendFilledCircle(verts, dotCx, dotCy, 2.5f, m_learnColor, 12, 0.55f);
        appendRing(verts, dotCx, dotCy, 2.5f, 0.8f, m_backgroundColor, 12, 0.5f);
    }

    return uploadChunkedVertices(oldNode, verts);
}

// ============================================================================
// RackJackItem
// ============================================================================

RackJackItem::RackJackItem(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
    setAntialiasing(true);
}

void RackJackItem::markDirty() {
    m_dirty = true;
    update();
}

void RackJackItem::setIsOutput(bool v) { if (m_isOutput != v) { m_isOutput = v; emit visualChanged(); markDirty(); } }
void RackJackItem::setConnected(bool v) { if (m_connected != v) { m_connected = v; emit visualChanged(); markDirty(); } }
void RackJackItem::setActiveSource(bool v) { if (m_activeSource != v) { m_activeSource = v; emit visualChanged(); markDirty(); } }
void RackJackItem::setCompatibleTarget(bool v) { if (m_compatibleTarget != v) { m_compatibleTarget = v; emit visualChanged(); markDirty(); } }
void RackJackItem::setDropTarget(bool v) { if (m_dropTarget != v) { m_dropTarget = v; emit visualChanged(); markDirty(); } }
void RackJackItem::setHovered(bool v) { if (m_hovered != v) { m_hovered = v; emit visualChanged(); markDirty(); } }
void RackJackItem::setBackgroundColor(const QColor &c) { if (m_backgroundColor != c) { m_backgroundColor = c; emit visualChanged(); markDirty(); } }
void RackJackItem::setForegroundColor(const QColor &c) { if (m_foregroundColor != c) { m_foregroundColor = c; emit visualChanged(); markDirty(); } }
void RackJackItem::setAccentColor(const QColor &c) { if (m_accentColor != c) { m_accentColor = c; emit visualChanged(); markDirty(); } }
void RackJackItem::setOkColor(const QColor &c) { if (m_okColor != c) { m_okColor = c; emit visualChanged(); markDirty(); } }

void RackJackItem::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size())
        markDirty();
}

QSGNode *RackJackItem::updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) {
    if (!m_dirty && oldNode)
        return oldNode;
    m_dirty = false;

    const float w = static_cast<float>(width());
    const float h = static_cast<float>(height());
    VertList verts;
    if (w <= 2.0f || h <= 2.0f)
        return uploadVertices(oldNode, verts);

    verts.reserve(512);
    const float cx = w * 0.5f;
    const float cy = h * 0.5f;
    const float rOuter = std::min(w, h) * 0.5f;

    // 1. Drop-target translucent fill & outer halo ring
    const bool showHalo = m_isOutput || m_activeSource || m_compatibleTarget || m_dropTarget || m_hovered;
    if (m_dropTarget) {
        QColor dropFill = m_okColor;
        dropFill.setAlphaF(0.28);
        appendFilledCircle(verts, cx, cy, rOuter - 0.5f, dropFill, 20, 0.6f);
    }
    if (showHalo) {
        const float haloW = (m_dropTarget || m_activeSource || m_hovered) ? 1.7f : 1.25f;
        const QColor haloCol = (m_compatibleTarget || m_dropTarget) ? m_okColor : m_accentColor;
        appendRing(verts, cx, cy, rOuter - haloW * 0.5f, haloW, haloCol, 20, 0.55f);
    }

    // 2. Socket sleeve / hex-nut face
    const float rSleeve = std::max(3.0f, rOuter - 2.0f);
    const QColor sleeveCol = (m_connected || m_activeSource) ? m_accentColor : m_backgroundColor;
    appendFilledCircle(verts, cx, cy, rSleeve, sleeveCol, 20, 0.6f);

    QColor sleeveBorder = m_foregroundColor;
    sleeveBorder.setAlphaF(0.88);
    appendRing(verts, cx, cy, rSleeve - 0.55f, 1.3f, sleeveBorder, 20, 0.55f);

    // 3. Center 3.5mm jack bore
    const float rBore = std::max(2.0f, rSleeve * 0.48f);
    appendFilledCircle(verts, cx, cy, rBore, m_foregroundColor, 16, 0.55f);

    return uploadChunkedVertices(oldNode, verts);
}

// ============================================================================
// CableOverlayItem
// ============================================================================

CableOverlayItem::CableOverlayItem(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
    setAntialiasing(true);
}

void CableOverlayItem::scheduleRebuild() {
    m_geometryDirty = true;
    polish();
}

void CableOverlayItem::setCables(const QVariantList &list) {
    m_cables = list;
    m_parsedCables.clear();
    m_parsedCables.reserve(list.size());
    for (const QVariant &v : list) {
        const QVariantMap m = v.toMap();
        CableSpec spec;
        spec.id = m.value(QStringLiteral("id")).toString();
        spec.outKey = QStringLiteral("out:") + m.value(QStringLiteral("fromModule")).toString()
                      + QLatin1Char('.') + m.value(QStringLiteral("fromPort")).toString();
        spec.inKey = QStringLiteral("in:") + m.value(QStringLiteral("toModule")).toString()
                     + QLatin1Char('.') + m.value(QStringLiteral("toPort")).toString();
        spec.colorIndex = m.value(QStringLiteral("colorIndex")).toInt();
        m_parsedCables.append(std::move(spec));
    }
    emit cablesChanged();
    scheduleRebuild();
}

void CableOverlayItem::setModuleDragActive(bool v) {
    if (m_moduleDragActive == v)
        return;
    m_moduleDragActive = v;
    emit visualChanged();
    scheduleRebuild();
}

void CableOverlayItem::setLayoutRevision(int v) {
    if (m_layoutRevision == v)
        return;
    m_layoutRevision = v;
    emit visualChanged();
    scheduleRebuild();
}

void CableOverlayItem::setCableOpacity(qreal v) {
    const qreal clamped = std::clamp(v, 0.0, 1.0);
    if (std::abs(m_cableOpacity - clamped) < 1e-4)
        return;
    m_cableOpacity = clamped;
    emit visualChanged();
    m_geometryDirty = true;
    update();
}

void CableOverlayItem::setPendingKey(const QString &v) {
    if (m_pendingKey == v)
        return;
    m_pendingKey = v;
    emit visualChanged();
    scheduleRebuild();
}

void CableOverlayItem::setDetachedCableId(const QString &v) {
    if (m_detachedCableId == v)
        return;
    m_detachedCableId = v;
    emit visualChanged();
    scheduleRebuild();
}

void CableOverlayItem::setDetachedColorIndex(int v) {
    if (m_detachedColorIndex == v)
        return;
    m_detachedColorIndex = v;
    emit visualChanged();
    scheduleRebuild();
}

void CableOverlayItem::setPointerX(qreal v) {
    if (std::abs(m_pointerX - v) < 0.1)
        return;
    m_pointerX = v;
    emit visualChanged();
    if (!m_pendingKey.isEmpty() && m_pointerActive)
        scheduleRebuild();
}

void CableOverlayItem::setPointerY(qreal v) {
    if (std::abs(m_pointerY - v) < 0.1)
        return;
    m_pointerY = v;
    emit visualChanged();
    if (!m_pendingKey.isEmpty() && m_pointerActive)
        scheduleRebuild();
}

void CableOverlayItem::setPointerActive(bool v) {
    if (m_pointerActive == v)
        return;
    m_pointerActive = v;
    emit visualChanged();
    if (!m_pendingKey.isEmpty())
        scheduleRebuild();
}

void CableOverlayItem::setC0(const QColor &c) { if (m_palette[0] != c) { m_palette[0] = c; emit visualChanged(); scheduleRebuild(); } }
void CableOverlayItem::setC1(const QColor &c) { if (m_palette[1] != c) { m_palette[1] = c; emit visualChanged(); scheduleRebuild(); } }
void CableOverlayItem::setC2(const QColor &c) { if (m_palette[2] != c) { m_palette[2] = c; emit visualChanged(); scheduleRebuild(); } }
void CableOverlayItem::setC3(const QColor &c) { if (m_palette[3] != c) { m_palette[3] = c; emit visualChanged(); scheduleRebuild(); } }
void CableOverlayItem::setC4(const QColor &c) { if (m_palette[4] != c) { m_palette[4] = c; emit visualChanged(); scheduleRebuild(); } }
void CableOverlayItem::setC5(const QColor &c) { if (m_palette[5] != c) { m_palette[5] = c; emit visualChanged(); scheduleRebuild(); } }

QColor CableOverlayItem::paletteColor(int idx) const {
    return m_palette[std::abs(idx) % 6];
}

void CableOverlayItem::registerJack(const QString &key, QQuickItem *item) {
    if (!key.isEmpty() && key != QLatin1String("__layout__") && item)
        m_jacks.insert(key, item);
    scheduleRebuild();
}

void CableOverlayItem::unregisterJack(const QString &key, QQuickItem *item) {
    auto it = m_jacks.find(key);
    if (it != m_jacks.end() && (it.value().isNull() || it.value().data() == item)) {
        m_jacks.erase(it);
        scheduleRebuild();
    }
}

void CableOverlayItem::clearJacks() {
    m_jacks.clear();
    scheduleRebuild();
}

void CableOverlayItem::registerGhostJack(const QString &key, QQuickItem *item) {
    if (!key.isEmpty() && item)
        m_ghostJacks.insert(key, item);
    scheduleRebuild();
}

void CableOverlayItem::unregisterGhostJack(const QString &key, QQuickItem *item) {
    auto it = m_ghostJacks.find(key);
    if (it != m_ghostJacks.end() && (it.value().isNull() || it.value().data() == item)) {
        m_ghostJacks.erase(it);
        scheduleRebuild();
    }
}

void CableOverlayItem::clearGhostJacks() {
    m_ghostJacks.clear();
    scheduleRebuild();
}

void CableOverlayItem::requestPaint() {
    scheduleRebuild();
}

bool CableOverlayItem::resolveJackCenter(const QString &key, QPointF *outPt) const {
    if (!parentItem() || !outPt)
        return false;
    QQuickItem *item = nullptr;
    if (m_moduleDragActive) {
        const auto git = m_ghostJacks.constFind(key);
        if (git != m_ghostJacks.constEnd() && !git.value().isNull())
            item = git.value().data();
    }
    if (!item) {
        const auto it = m_jacks.constFind(key);
        if (it != m_jacks.constEnd() && !it.value().isNull())
            item = it.value().data();
    }
    if (!item || !item->parentItem())
        return false;
    *outPt = item->mapToItem(this, QPointF(item->width() * 0.5, item->height() * 0.5));
    return true;
}

QVariantMap CableOverlayItem::findJackNear(qreal sx, qreal sy, bool wantOutput) const {
    QVariantMap best;
    qreal bestDistSq = 26.0 * 26.0;
    const QString prefix = wantOutput ? QStringLiteral("out:") : QStringLiteral("in:");
    for (auto it = m_jacks.constBegin(); it != m_jacks.constEnd(); ++it) {
        const QString &k = it.key();
        if (!k.startsWith(prefix))
            continue;
        QQuickItem *item = it.value().data();
        if (!item || !item->parentItem())
            continue;
        const QPointF pt = item->mapToItem(this, QPointF(item->width() * 0.5, item->height() * 0.5));
        const qreal dx = pt.x() - sx;
        const qreal dy = pt.y() - sy;
        const qreal d2 = dx * dx + dy * dy;
        if (d2 <= bestDistSq) {
            bestDistSq = d2;
            const QString body = k.mid(prefix.size());
            const qsizetype dot = body.lastIndexOf(QLatin1Char('.'));
            if (dot > 0) {
                best.insert(QStringLiteral("key"), k);
                best.insert(QStringLiteral("moduleId"), body.left(dot));
                best.insert(QStringLiteral("portId"), body.mid(dot + 1));
                best.insert(QStringLiteral("isOutput"), wantOutput);
            }
        }
    }
    return best;
}

QVariantMap CableOverlayItem::cableEndpoints(const QString &fromModule, const QString &fromPort,
                                             const QString &toModule, const QString &toPort) const {
    QVariantMap out;
    out.insert(QStringLiteral("valid"), false);
    const QString outKey = QStringLiteral("out:") + fromModule + QLatin1Char('.') + fromPort;
    const QString inKey = QStringLiteral("in:") + toModule + QLatin1Char('.') + toPort;
    for (const CableSpec &spec : m_parsedCables) {
        if (spec.outKey == outKey && spec.inKey == inKey) {
            if (!m_detachedCableId.isEmpty() && spec.id == m_detachedCableId)
                return out;
            QPointF p1, p2;
            if (resolveJackCenter(spec.outKey, &p1) && resolveJackCenter(spec.inKey, &p2)) {
                out.insert(QStringLiteral("valid"), true);
                out.insert(QStringLiteral("x1"), p1.x());
                out.insert(QStringLiteral("y1"), p1.y());
                out.insert(QStringLiteral("x2"), p2.x());
                out.insert(QStringLiteral("y2"), p2.y());
                out.insert(QStringLiteral("opacity"), m_cableOpacity);
            }
            return out;
        }
    }
    return out;
}

int CableOverlayItem::renderedCableCount() const {
    return static_cast<int>(m_resolved.size());
}

void CableOverlayItem::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size())
        scheduleRebuild();
}

void CableOverlayItem::rebuildResolvedCables() {
    // Prune any null QPointer entries opportunistically.
    for (auto it = m_jacks.begin(); it != m_jacks.end();) {
        if (it.value().isNull())
            it = m_jacks.erase(it);
        else
            ++it;
    }

    m_resolved.clear();
    m_resolved.reserve(m_parsedCables.size());
    for (const CableSpec &spec : m_parsedCables) {
        if (!m_detachedCableId.isEmpty() && spec.id == m_detachedCableId)
            continue;
        QPointF p1, p2;
        if (!resolveJackCenter(spec.outKey, &p1) || !resolveJackCenter(spec.inKey, &p2))
            continue;
        m_resolved.push_back({p1, p2, paletteColor(spec.colorIndex)});
    }

    m_previewValid = false;
    if (!m_pendingKey.isEmpty() && m_pointerActive) {
        QPointF sp;
        if (resolveJackCenter(m_pendingKey, &sp)) {
            m_previewValid = true;
            m_previewStart = sp;
            m_previewEnd = QPointF(m_pointerX, m_pointerY);
            m_previewColor = m_detachedCableId.isEmpty()
                                 ? m_palette[0]
                                 : paletteColor(m_detachedColorIndex);
        }
    }
}

void CableOverlayItem::updatePolish() {
    rebuildResolvedCables();
    m_geometryDirty = true;
    update();
}

QSGNode *CableOverlayItem::updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) {
    if (!m_geometryDirty && oldNode)
        return oldNode;
    m_geometryDirty = false;

    VertList verts;
    const int cableCount = static_cast<int>(m_resolved.size());
    if (cableCount == 0 && !m_previewValid)
        return uploadChunkedVertices(oldNode, verts);

    constexpr int kSegs = 18;
    verts.reserve(static_cast<size_t>(cableCount) * 1400 + (m_previewValid ? 1200 : 0));

    Vec2 curvePts[kSegs + 1];
    const float alpha = static_cast<float>(m_cableOpacity);

    QColor shadowCol(0, 0, 0);
    shadowCol.setAlphaF(0.30 * alpha);
    QColor specCol(255, 255, 255);
    specCol.setAlphaF(0.22 * alpha);
    QColor collarBorder(0, 0, 0);
    collarBorder.setAlphaF(0.45 * alpha);

    for (const ResolvedCable &c : m_resolved) {
        const float x1 = static_cast<float>(c.p1.x());
        const float y1 = static_cast<float>(c.p1.y());
        const float x2 = static_cast<float>(c.p2.x());
        const float y2 = static_cast<float>(c.p2.y());
        const float sag = std::min(96.0f, std::abs(x2 - x1) * 0.28f + 28.0f);

        QColor bodyCol = c.color;
        bodyCol.setAlphaF(bodyCol.alphaF() * alpha);

        // 1. Soft drop shadow (plug collars cap the endpoints cleanly)
        sampleCubicBezier(x1, y1 + 2.2f, x1, y1 + sag + 3.2f, x2, y2 + sag + 3.2f, x2, y2 + 2.2f, kSegs, curvePts);
        appendPolylineRibbon(verts, curvePts, kSegs + 1, 5.4f, shadowCol, false, 0.9f);

        // 2. Silicone patch cable body
        sampleCubicBezier(x1, y1, x1, y1 + sag, x2, y2 + sag, x2, y2, kSegs, curvePts);
        appendPolylineRibbon(verts, curvePts, kSegs + 1, 3.8f, bodyCol, false, 0.7f);

        // 3. Subtle specular jacket highlight
        sampleCubicBezier(x1, y1 - 0.8f, x1, y1 + sag - 0.9f, x2, y2 + sag - 0.9f, x2, y2 - 0.8f, kSegs, curvePts);
        appendPolylineRibbon(verts, curvePts, kSegs + 1, 1.0f, specCol, false, 0.55f);

        // 4. Output & input plug collars
        appendFilledCircle(verts, x1, y1, 4.0f, bodyCol, 12, 0.6f);
        appendRing(verts, x1, y1, 4.0f, 0.9f, collarBorder, 12, 0.55f);
        appendFilledCircle(verts, x2, y2, 4.0f, bodyCol, 12, 0.6f);
        appendRing(verts, x2, y2, 4.0f, 0.9f, collarBorder, 12, 0.55f);
    }

    // Active drag / click-to-patch dashed preview cable (always full opacity)
    if (m_previewValid) {
        const float x1 = static_cast<float>(m_previewStart.x());
        const float y1 = static_cast<float>(m_previewStart.y());
        const float x2 = static_cast<float>(m_previewEnd.x());
        const float y2 = static_cast<float>(m_previewEnd.y());
        const float sag = std::min(96.0f, std::abs(x2 - x1) * 0.28f + 28.0f);

        constexpr int kDashSamples = 48;
        Vec2 dense[kDashSamples + 1];
        sampleCubicBezier(x1, y1, x1, y1 + sag, x2, y2 + sag, x2, y2, kDashSamples, dense);

        constexpr float kDashOn = 10.0f;
        constexpr float kDashOff = 6.5f;
        constexpr float kDashPeriod = kDashOn + kDashOff;
        float dist = 0.0f;
        std::vector<Vec2> dashRun;
        dashRun.reserve(16);
        bool wasOn = true;
        dashRun.push_back(dense[0]);

        for (int i = 1; i <= kDashSamples; ++i) {
            dist += std::hypot(dense[i].x - dense[i - 1].x, dense[i].y - dense[i - 1].y);
            const bool isOn = std::fmod(dist, kDashPeriod) < kDashOn;
            if (isOn) {
                if (!wasOn)
                    dashRun.clear();
                dashRun.push_back(dense[i]);
            } else if (wasOn && dashRun.size() >= 2) {
                appendPolylineRibbon(verts, dashRun.data(), static_cast<int>(dashRun.size()),
                                     3.2f, m_previewColor, true, 0.65f);
                dashRun.clear();
            }
            wasOn = isOn;
        }
        if (wasOn && dashRun.size() >= 2) {
            appendPolylineRibbon(verts, dashRun.data(), static_cast<int>(dashRun.size()),
                                 3.2f, m_previewColor, true, 0.65f);
        }

        QColor prevBorder(0, 0, 0);
        prevBorder.setAlphaF(0.40);
        appendFilledCircle(verts, x1, y1, 4.0f, m_previewColor, 14, 0.6f);
        appendRing(verts, x1, y1, 4.0f, 0.9f, prevBorder, 14, 0.55f);
    }

    return uploadChunkedVertices(oldNode, verts);
}

} // namespace eurorack
