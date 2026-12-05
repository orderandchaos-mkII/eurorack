#pragma once

#include <QColor>
#include <QHash>
#include <QPointF>
#include <QPointer>
#include <QQuickItem>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

namespace eurorack {

void registerRackQmlTypes();

// Single-node batched GPU knob dial (replaces Shape.CurveRenderer + nested Rectangles).
class RackDialItem : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(qreal norm READ norm WRITE setNorm NOTIFY visualChanged)
    Q_PROPERTY(bool compact READ compact WRITE setCompact NOTIFY visualChanged)
    Q_PROPERTY(bool small READ small WRITE setSmall NOTIFY visualChanged)
    Q_PROPERTY(bool hovered READ hovered WRITE setHovered NOTIFY visualChanged)
    Q_PROPERTY(bool midiLearning READ midiLearning WRITE setMidiLearning NOTIFY visualChanged)
    Q_PROPERTY(bool midiMapped READ midiMapped WRITE setMidiMapped NOTIFY visualChanged)
    Q_PROPERTY(bool lightTheme READ lightTheme WRITE setLightTheme NOTIFY visualChanged)
    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY visualChanged)
    Q_PROPERTY(QColor foregroundColor READ foregroundColor WRITE setForegroundColor NOTIFY visualChanged)
    Q_PROPERTY(QColor accentColor READ accentColor WRITE setAccentColor NOTIFY visualChanged)
    Q_PROPERTY(QColor learnColor READ learnColor WRITE setLearnColor NOTIFY visualChanged)

public:
    explicit RackDialItem(QQuickItem *parent = nullptr);

    qreal norm() const { return m_norm; }
    void setNorm(qreal v);

    bool compact() const { return m_compact; }
    void setCompact(bool v);

    bool small() const { return m_small; }
    void setSmall(bool v);

    bool hovered() const { return m_hovered; }
    void setHovered(bool v);

    bool midiLearning() const { return m_midiLearning; }
    void setMidiLearning(bool v);

    bool midiMapped() const { return m_midiMapped; }
    void setMidiMapped(bool v);

    bool lightTheme() const { return m_lightTheme; }
    void setLightTheme(bool v);

    QColor backgroundColor() const { return m_backgroundColor; }
    void setBackgroundColor(const QColor &c);

    QColor foregroundColor() const { return m_foregroundColor; }
    void setForegroundColor(const QColor &c);

    QColor accentColor() const { return m_accentColor; }
    void setAccentColor(const QColor &c);

    QColor learnColor() const { return m_learnColor; }
    void setLearnColor(const QColor &c);

signals:
    void visualChanged();

protected:
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *data) override;

private:
    void markDirty();

    qreal m_norm = 0.5;
    bool m_compact = false;
    bool m_small = false;
    bool m_hovered = false;
    bool m_midiLearning = false;
    bool m_midiMapped = false;
    bool m_lightTheme = false;
    QColor m_backgroundColor = QColor(QStringLiteral("#1a1b26"));
    QColor m_foregroundColor = QColor(QStringLiteral("#c0caf5"));
    QColor m_accentColor = QColor(QStringLiteral("#ffd60a"));
    QColor m_learnColor = QColor(QStringLiteral("#c9a227"));
    bool m_dirty = true;
};

// Single-node batched GPU 3.5mm Eurorack jack visual (replaces 3 nested Rectangles per jack).
class RackJackItem : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(bool isOutput READ isOutput WRITE setIsOutput NOTIFY visualChanged)
    Q_PROPERTY(bool connected READ connected WRITE setConnected NOTIFY visualChanged)
    Q_PROPERTY(bool activeSource READ activeSource WRITE setActiveSource NOTIFY visualChanged)
    Q_PROPERTY(bool compatibleTarget READ compatibleTarget WRITE setCompatibleTarget NOTIFY visualChanged)
    Q_PROPERTY(bool dropTarget READ dropTarget WRITE setDropTarget NOTIFY visualChanged)
    Q_PROPERTY(bool hovered READ hovered WRITE setHovered NOTIFY visualChanged)
    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY visualChanged)
    Q_PROPERTY(QColor foregroundColor READ foregroundColor WRITE setForegroundColor NOTIFY visualChanged)
    Q_PROPERTY(QColor accentColor READ accentColor WRITE setAccentColor NOTIFY visualChanged)
    Q_PROPERTY(QColor okColor READ okColor WRITE setOkColor NOTIFY visualChanged)

public:
    explicit RackJackItem(QQuickItem *parent = nullptr);

    bool isOutput() const { return m_isOutput; }
    void setIsOutput(bool v);
    bool connected() const { return m_connected; }
    void setConnected(bool v);
    bool activeSource() const { return m_activeSource; }
    void setActiveSource(bool v);
    bool compatibleTarget() const { return m_compatibleTarget; }
    void setCompatibleTarget(bool v);
    bool dropTarget() const { return m_dropTarget; }
    void setDropTarget(bool v);
    bool hovered() const { return m_hovered; }
    void setHovered(bool v);
    QColor backgroundColor() const { return m_backgroundColor; }
    void setBackgroundColor(const QColor &c);
    QColor foregroundColor() const { return m_foregroundColor; }
    void setForegroundColor(const QColor &c);
    QColor accentColor() const { return m_accentColor; }
    void setAccentColor(const QColor &c);
    QColor okColor() const { return m_okColor; }
    void setOkColor(const QColor &c);

signals:
    void visualChanged();

protected:
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *data) override;

private:
    void markDirty();

    bool m_isOutput = false;
    bool m_connected = false;
    bool m_activeSource = false;
    bool m_compatibleTarget = false;
    bool m_dropTarget = false;
    bool m_hovered = false;
    QColor m_backgroundColor = QColor(QStringLiteral("#1a1b26"));
    QColor m_foregroundColor = QColor(QStringLiteral("#c0caf5"));
    QColor m_accentColor = QColor(QStringLiteral("#ffd60a"));
    QColor m_okColor = QColor(QStringLiteral("#00b894"));
    bool m_dirty = true;
};

// Single-node batched GPU cable overlay (renders 500+ anti-aliased catenary cables
// + plug collars + dashed preview cable in one SceneGraph draw call with zero texture limits).
class CableOverlayItem : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(QVariantList cables READ cables WRITE setCables NOTIFY cablesChanged)
    Q_PROPERTY(bool moduleDragActive READ moduleDragActive WRITE setModuleDragActive NOTIFY visualChanged)
    Q_PROPERTY(int layoutRevision READ layoutRevision WRITE setLayoutRevision NOTIFY visualChanged)
    Q_PROPERTY(qreal cableOpacity READ cableOpacity WRITE setCableOpacity NOTIFY visualChanged)
    Q_PROPERTY(QString pendingKey READ pendingKey WRITE setPendingKey NOTIFY visualChanged)
    Q_PROPERTY(QString detachedCableId READ detachedCableId WRITE setDetachedCableId NOTIFY visualChanged)
    Q_PROPERTY(int detachedColorIndex READ detachedColorIndex WRITE setDetachedColorIndex NOTIFY visualChanged)
    Q_PROPERTY(qreal pointerX READ pointerX WRITE setPointerX NOTIFY visualChanged)
    Q_PROPERTY(qreal pointerY READ pointerY WRITE setPointerY NOTIFY visualChanged)
    Q_PROPERTY(bool pointerActive READ pointerActive WRITE setPointerActive NOTIFY visualChanged)
    Q_PROPERTY(QColor c0 READ c0 WRITE setC0 NOTIFY visualChanged)
    Q_PROPERTY(QColor c1 READ c1 WRITE setC1 NOTIFY visualChanged)
    Q_PROPERTY(QColor c2 READ c2 WRITE setC2 NOTIFY visualChanged)
    Q_PROPERTY(QColor c3 READ c3 WRITE setC3 NOTIFY visualChanged)
    Q_PROPERTY(QColor c4 READ c4 WRITE setC4 NOTIFY visualChanged)
    Q_PROPERTY(QColor c5 READ c5 WRITE setC5 NOTIFY visualChanged)

public:
    explicit CableOverlayItem(QQuickItem *parent = nullptr);

    QVariantList cables() const { return m_cables; }
    void setCables(const QVariantList &list);

    bool moduleDragActive() const { return m_moduleDragActive; }
    void setModuleDragActive(bool v);

    int layoutRevision() const { return m_layoutRevision; }
    void setLayoutRevision(int v);

    qreal cableOpacity() const { return m_cableOpacity; }
    void setCableOpacity(qreal v);

    QString pendingKey() const { return m_pendingKey; }
    void setPendingKey(const QString &v);

    QString detachedCableId() const { return m_detachedCableId; }
    void setDetachedCableId(const QString &v);

    int detachedColorIndex() const { return m_detachedColorIndex; }
    void setDetachedColorIndex(int v);

    qreal pointerX() const { return m_pointerX; }
    void setPointerX(qreal v);

    qreal pointerY() const { return m_pointerY; }
    void setPointerY(qreal v);

    bool pointerActive() const { return m_pointerActive; }
    void setPointerActive(bool v);

    QColor c0() const { return m_palette[0]; }
    void setC0(const QColor &c);
    QColor c1() const { return m_palette[1]; }
    void setC1(const QColor &c);
    QColor c2() const { return m_palette[2]; }
    void setC2(const QColor &c);
    QColor c3() const { return m_palette[3]; }
    void setC3(const QColor &c);
    QColor c4() const { return m_palette[4]; }
    void setC4(const QColor &c);
    QColor c5() const { return m_palette[5]; }
    void setC5(const QColor &c);

    Q_INVOKABLE void registerJack(const QString &key, QQuickItem *item);
    Q_INVOKABLE void unregisterJack(const QString &key, QQuickItem *item);
    Q_INVOKABLE void clearJacks();
    Q_INVOKABLE void registerGhostJack(const QString &key, QQuickItem *item);
    Q_INVOKABLE void unregisterGhostJack(const QString &key, QQuickItem *item);
    Q_INVOKABLE void clearGhostJacks();
    Q_INVOKABLE void requestPaint();

    // Fast C++ spatial hit test in overlay coordinates (replaces JS Object.keys loop).
    Q_INVOKABLE QVariantMap findJackNear(qreal sx, qreal sy, bool wantOutput) const;

    // Diagnostic / test query returning resolved cable endpoints {valid, x1, y1, x2, y2, opacity}.
    Q_INVOKABLE QVariantMap cableEndpoints(const QString &fromModule, const QString &fromPort,
                                           const QString &toModule, const QString &toPort) const;
    Q_INVOKABLE int renderedCableCount() const;

signals:
    void cablesChanged();
    void visualChanged();

protected:
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void updatePolish() override;
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *data) override;

private:
    struct CableSpec {
        QString id;
        QString outKey;
        QString inKey;
        int colorIndex = 0;
    };

    struct ResolvedCable {
        QPointF p1;
        QPointF p2;
        QColor color;
    };

    QColor paletteColor(int idx) const;
    bool resolveJackCenter(const QString &key, QPointF *outPt) const;
    void scheduleRebuild();
    void rebuildResolvedCables();

    QVariantList m_cables;
    QVector<CableSpec> m_parsedCables;
    QHash<QString, QPointer<QQuickItem>> m_jacks;
    QHash<QString, QPointer<QQuickItem>> m_ghostJacks;

    QVector<ResolvedCable> m_resolved;
    bool m_previewValid = false;
    QPointF m_previewStart;
    QPointF m_previewEnd;
    QColor m_previewColor;

    bool m_moduleDragActive = false;
    int m_layoutRevision = 0;
    qreal m_cableOpacity = 1.0;
    QString m_pendingKey;
    QString m_detachedCableId;
    int m_detachedColorIndex = 0;
    qreal m_pointerX = 0.0;
    qreal m_pointerY = 0.0;
    bool m_pointerActive = false;
    QColor m_palette[6] = {
        QColor(QStringLiteral("#ffd60a")),
        QColor(QStringLiteral("#0984e3")),
        QColor(QStringLiteral("#00b894")),
        QColor(QStringLiteral("#e84393")),
        QColor(QStringLiteral("#fdcb6e")),
        QColor(QStringLiteral("#6c5ce7"))
    };

    bool m_geometryDirty = true;
};

} // namespace eurorack
