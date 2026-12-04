#include "dsp.h"
#include "midiservice.h"

#include <QSet>

#include <cstring>

namespace eurorack {

RackEngine::RackEngine(PluginRegistry *registry, MidiService *midi, int sampleRate, int blockSize)
    : m_registry(registry),
      m_midi(midi),
      m_sampleRate(sampleRate > 0 ? sampleRate : 44100),
      m_blockSize(blockSize > 0 ? blockSize : kBlockSize),
      m_graph(std::make_unique<Graph>()),
      m_mixL(static_cast<size_t>(m_blockSize), 0.0f),
      m_mixR(static_cast<size_t>(m_blockSize), 0.0f),
      m_blockReadPos(m_blockSize) {}

bool RackEngine::applyTopology(const RackTopology &topology, QString *error) {
    if (!m_registry) {
        if (error)
            *error = QStringLiteral("Plugin registry is not initialized.");
        return false;
    }

    // Deterministic tie-breaking: plugin module order, rack row/index, instance id.
    QList<ModulePlacement> sortedModules = topology.modules;
    std::sort(sortedModules.begin(), sortedModules.end(),
              [this](const ModulePlacement &a, const ModulePlacement &b) {
                  int orderA = m_registry->moduleOrder(a.type);
                  int orderB = m_registry->moduleOrder(b.type);
                  if (orderA != orderB)
                      return orderA < orderB;
                  if (a.row != b.row)
                      return a.row < b.row;
                  if (a.index != b.index)
                      return a.index < b.index;
                  return a.id < b.id;
              });

    // Validate the entire topology before touching the live graph so failures
    // leave the previous audio graph untouched and running.
    QStringList moduleIds;
    QHash<QString, int> moduleRank;
    QHash<QString, QString> moduleTypes;
    QSet<QString> seenModuleIds;

    for (const ModulePlacement &spec : sortedModules) {
        if (spec.id.isEmpty()) {
            if (error)
                *error = QStringLiteral("Module ID cannot be empty.");
            return false;
        }
        if (seenModuleIds.contains(spec.id)) {
            if (error)
                *error = QStringLiteral("Duplicate module ID: %1").arg(spec.id);
            return false;
        }
        if (!m_registry->moduleDefinition(spec.type)) {
            if (error)
                *error = QStringLiteral("Unregistered module type: %1").arg(spec.type);
            return false;
        }
        for (auto it = spec.params.constBegin(); it != spec.params.constEnd(); ++it) {
            if (!m_registry->validateModuleParam(spec.type, it.key(), it.value(), error))
                return false;
        }
        seenModuleIds.insert(spec.id);
        moduleRank.insert(spec.id, moduleIds.size());
        moduleTypes.insert(spec.id, spec.type);
        moduleIds.append(spec.id);
    }

    QSet<QString> uniqueDestinations;
    for (const CableConnection &cable : topology.cables) {
        if (!moduleTypes.contains(cable.fromModule) || !moduleTypes.contains(cable.toModule)) {
            if (error)
                *error = QStringLiteral("Cable references missing module.");
            return false;
        }
        if (!m_registry->validateCablePorts(moduleTypes.value(cable.fromModule), cable.fromPort,
                                            moduleTypes.value(cable.toModule), cable.toPort, nullptr, error)) {
            return false;
        }
        const QString destKey = cable.toModule + QChar('\0') + cable.toPort;
        if (uniqueDestinations.contains(destKey)) {
            if (error)
                *error = QStringLiteral("Input %1.%2 already has a cable.").arg(cable.toModule, cable.toPort);
            return false;
        }
        uniqueDestinations.insert(destKey);
    }

    QMutexLocker locker(&m_mutex);

    auto nextGraph = std::make_unique<Graph>();

    // Pre-create DSP instances for newly added modules so we only move surviving
    // instances out of m_graph after every factory call succeeds.
    std::map<QString, std::unique_ptr<DspModule>> newlyCreated;
    for (const ModulePlacement &spec : sortedModules) {
        bool reuseExisting = false;
        if (m_graph) {
            auto existingIt = m_graph->instances.find(spec.id);
            if (existingIt != m_graph->instances.end() && existingIt->second
                && existingIt->second->typeId() == spec.type) {
                reuseExisting = true;
            }
        }
        if (!reuseExisting) {
            const ModuleDefinition *def = m_registry->moduleDefinition(spec.type);
            auto mod = def->createDsp(m_sampleRate, m_blockSize);
            if (!mod) {
                if (error)
                    *error = QStringLiteral("Failed to create module DSP: %1").arg(spec.type);
                return false;
            }
            newlyCreated.emplace(spec.id, std::move(mod));
        }
    }

    // Move surviving instances and install newly created ones.
    for (const ModulePlacement &spec : sortedModules) {
        std::unique_ptr<DspModule> mod;
        auto newIt = newlyCreated.find(spec.id);
        if (newIt != newlyCreated.end()) {
            mod = std::move(newIt->second);
        } else {
            auto existingIt = m_graph->instances.find(spec.id);
            mod = std::move(existingIt->second);
        }
        for (auto it = spec.params.constBegin(); it != spec.params.constEnd(); ++it)
            mod->setParam(it.key(), it.value());
        mod->setMidiService(m_midi);

        const ModuleDefinition *def = m_registry->moduleDefinition(spec.type);
        if (def && def->role == ModuleRole::AudioOutput) {
            nextGraph->audioOutputs.append(spec.id);
            nextGraph->audioOutputSet.insert(spec.id);
        }
        nextGraph->instances.emplace(spec.id, std::move(mod));
    }

    QHash<QString, QSet<QString>> connectedInputs;
    QHash<QString, QSet<QString>> adjacency;
    for (const QString &id : moduleIds)
        adjacency.insert(id, {});

    for (const CableConnection &cable : topology.cables) {
        auto srcIt = nextGraph->instances.find(cable.fromModule);
        auto dstIt = nextGraph->instances.find(cable.toModule);
        const float *srcBuf = srcIt->second->outputBuffer(cable.fromPort);
        float *dstBuf = dstIt->second->inputBuffer(cable.toPort);
        connectedInputs[cable.toModule].insert(cable.toPort);

        Route route;
        route.fromModule = cable.fromModule;
        route.fromPort = cable.fromPort;
        route.toModule = cable.toModule;
        route.toPort = cable.toPort;
        route.source = srcBuf;
        route.destination = dstBuf;
        nextGraph->routes.push_back(std::move(route));
        adjacency[cable.fromModule].insert(cable.toModule);
    }

    // Notify modules of connection state and restore normals on disconnected inputs.
    for (auto &entry : nextGraph->instances) {
        const QString &modId = entry.first;
        DspModule *mod = entry.second.get();
        const ModuleDefinition *def = m_registry->moduleDefinition(mod->typeId());
        if (!def)
            continue;
        const QSet<QString> &conn = connectedInputs[modId];
        for (const PortDef &rawPort : def->ui.inputs) {
            const PortDef port = PluginRegistry::normalizePort(rawPort, true);
            if (conn.contains(port.port)) {
                mod->onInputConnected(port.port);
            } else {
                mod->onInputDisconnected(port.port);
                if (float *buf = mod->inputBuffer(port.port))
                    std::fill(buf, buf + m_blockSize, static_cast<float>(port.normalVoltage));
            }
        }
    }

    // Tarjan's SCC for feedback detection and topological sorting.
    int nextIndex = 0;
    QHash<QString, int> indices;
    QHash<QString, int> lowLinks;
    QStringList stack;
    QSet<QString> onStack;
    QList<QStringList> components;

    auto visit = [&](auto &self, const QString &id) -> void {
        indices[id] = nextIndex;
        lowLinks[id] = nextIndex;
        ++nextIndex;
        stack.append(id);
        onStack.insert(id);

        for (const QString &next : adjacency.value(id)) {
            if (!indices.contains(next)) {
                self(self, next);
                lowLinks[id] = std::min(lowLinks[id], lowLinks[next]);
            } else if (onStack.contains(next)) {
                lowLinks[id] = std::min(lowLinks[id], indices[next]);
            }
        }

        if (lowLinks[id] != indices[id])
            return;
        QStringList component;
        while (true) {
            QString current = stack.takeLast();
            onStack.remove(current);
            component.append(current);
            if (current == id)
                break;
        }
        std::sort(component.begin(), component.end(), [&](const QString &a, const QString &b) {
            return moduleRank.value(a) < moduleRank.value(b);
        });
        components.append(component);
    };

    for (const QString &id : moduleIds) {
        if (!indices.contains(id))
            visit(visit, id);
    }

    QHash<QString, int> componentByModule;
    for (int ci = 0; ci < components.size(); ++ci) {
        for (const QString &id : components[ci])
            componentByModule.insert(id, ci);
    }

    // Preserve previous feedback buffers for unchanged feedback edges across live edits.
    QHash<const float *, const Route *> previousFeedback;
    if (m_graph) {
        for (const Route &r : m_graph->routes) {
            if (r.isFeedback)
                previousFeedback.insert(r.destination, &r);
        }
    }

    for (int ri = 0; ri < static_cast<int>(nextGraph->routes.size()); ++ri) {
        Route &route = nextGraph->routes[static_cast<size_t>(ri)];
        if (componentByModule.value(route.fromModule) == componentByModule.value(route.toModule)) {
            route.isFeedback = true;
            const Route *prev = previousFeedback.value(route.destination, nullptr);
            if (prev && prev->source == route.source
                && static_cast<int>(prev->feedbackDelay.size()) == m_blockSize) {
                route.feedbackDelay = prev->feedbackDelay;
            } else {
                route.feedbackDelay.assign(static_cast<size_t>(m_blockSize), 0.0f);
            }
        }
        nextGraph->routesByDest[route.toModule].append(ri);
    }

    // Topological sort of the SCC DAG.
    QVector<QSet<int>> compAdj(components.size());
    QVector<int> inDegree(components.size(), 0);
    for (const Route &route : nextGraph->routes) {
        int fromC = componentByModule.value(route.fromModule);
        int toC = componentByModule.value(route.toModule);
        if (fromC != toC && !compAdj[fromC].contains(toC)) {
            compAdj[fromC].insert(toC);
            inDegree[toC] += 1;
        }
    }

    QList<int> ready;
    for (int ci = 0; ci < components.size(); ++ci) {
        if (inDegree[ci] == 0)
            ready.append(ci);
    }
    auto sortReady = [&]() {
        std::sort(ready.begin(), ready.end(), [&](int a, int b) {
            return moduleRank.value(components[a].first()) < moduleRank.value(components[b].first());
        });
    };
    sortReady();

    while (!ready.isEmpty()) {
        int ci = ready.takeFirst();
        for (const QString &modId : components[ci])
            nextGraph->order.append(modId);
        for (int nextC : compAdj[ci]) {
            inDegree[nextC] -= 1;
            if (inDegree[nextC] == 0)
                ready.append(nextC);
        }
        sortReady();
    }

    m_graph = std::move(nextGraph);
    return true;
}

void RackEngine::setParam(const QString &moduleId, const QString &paramId, double value) {
    QMutexLocker locker(&m_mutex);
    if (!m_graph)
        return;
    auto it = m_graph->instances.find(moduleId);
    if (it != m_graph->instances.end() && it->second)
        it->second->setParam(paramId, value);
}

void RackEngine::resetAll() {
    QMutexLocker locker(&m_mutex);
    if (!m_graph)
        return;
    for (auto &entry : m_graph->instances) {
        if (entry.second)
            entry.second->reset();
    }
    for (Route &r : m_graph->routes) {
        if (r.isFeedback)
            std::fill(r.feedbackDelay.begin(), r.feedbackDelay.end(), 0.0f);
    }
    std::fill(m_mixL.begin(), m_mixL.end(), 0.0f);
    std::fill(m_mixR.begin(), m_mixR.end(), 0.0f);
    m_blockReadPos = m_blockSize;
    m_peakL = 0.0;
    m_peakR = 0.0;
    m_wave.fill(0.0f);
}

void RackEngine::processBlock() {
    std::fill(m_mixL.begin(), m_mixL.end(), 0.0f);
    std::fill(m_mixR.begin(), m_mixR.end(), 0.0f);

    if (!m_graph)
        return;

    if (m_midi)
        m_midi->beginBlock();

    for (const QString &modId : m_graph->order) {
        if (m_graph->audioOutputSet.contains(modId))
            continue;
        auto modIt = m_graph->instances.find(modId);
        if (modIt == m_graph->instances.end() || !modIt->second)
            continue;
        DspModule *mod = modIt->second.get();

        const QList<int> &destRoutes = m_graph->routesByDest.value(modId);
        for (int ri : destRoutes) {
            const Route &route = m_graph->routes[static_cast<size_t>(ri)];
            const float *src = route.isFeedback ? route.feedbackDelay.data() : route.source;
            std::memcpy(route.destination, src, static_cast<size_t>(m_blockSize) * sizeof(float));
        }

        mod->process();
    }

    double peakL = 0.0;
    double peakR = 0.0;
    for (const QString &outId : m_graph->audioOutputs) {
        auto outIt = m_graph->instances.find(outId);
        if (outIt == m_graph->instances.end() || !outIt->second)
            continue;
        DspModule *sink = outIt->second.get();
        const QList<int> &destRoutes = m_graph->routesByDest.value(outId);
        for (int ri : destRoutes) {
            const Route &route = m_graph->routes[static_cast<size_t>(ri)];
            const float *src = route.isFeedback ? route.feedbackDelay.data() : route.source;
            std::memcpy(route.destination, src, static_cast<size_t>(m_blockSize) * sizeof(float));
        }
        sink->process();

        const double vol = clampVal(sink->param(QStringLiteral("volume")), 0.0, 1.0);
        const float *inL = sink->inputBuffer(QStringLiteral("L"));
        const float *inR = sink->inputBuffer(QStringLiteral("R"));
        for (int i = 0; i < m_blockSize; ++i) {
            double l = inL && std::isfinite(inL[i]) ? static_cast<double>(inL[i]) : 0.0;
            double r = inR && std::isfinite(inR[i]) ? static_cast<double>(inR[i]) : 0.0;
            m_mixL[static_cast<size_t>(i)] += static_cast<float>((l / 5.0) * vol);
            m_mixR[static_cast<size_t>(i)] += static_cast<float>((r / 5.0) * vol);
        }
    }

    for (Route &route : m_graph->routes) {
        if (route.isFeedback) {
            std::memcpy(route.feedbackDelay.data(), route.source,
                        static_cast<size_t>(m_blockSize) * sizeof(float));
        }
    }

    if (m_midi)
        m_midi->endBlock();

    for (int i = 0; i < m_blockSize; ++i) {
        float l = std::clamp(m_mixL[static_cast<size_t>(i)], -1.0f, 1.0f);
        float r = std::clamp(m_mixR[static_cast<size_t>(i)], -1.0f, 1.0f);
        m_mixL[static_cast<size_t>(i)] = l;
        m_mixR[static_cast<size_t>(i)] = r;
        peakL = std::max(peakL, static_cast<double>(std::abs(l)));
        peakR = std::max(peakR, static_cast<double>(std::abs(r)));
    }
    m_peakL = std::max(peakL, m_peakL * 0.75);
    m_peakR = std::max(peakR, m_peakR * 0.75);

    const int step = std::max(1, m_blockSize / static_cast<int>(m_wave.size()));
    for (size_t i = 0; i < m_wave.size(); ++i) {
        int idx = std::min(m_blockSize - 1, static_cast<int>(i) * step);
        m_wave[i] = 0.5f * (m_mixL[static_cast<size_t>(idx)] + m_mixR[static_cast<size_t>(idx)]);
    }
}

void RackEngine::renderInterleaved(float *outStereo, int frameCount) {
    QMutexLocker locker(&m_mutex);
    int written = 0;
    while (written < frameCount) {
        if (m_blockReadPos >= m_blockSize) {
            processBlock();
            m_blockReadPos = 0;
        }
        int avail = m_blockSize - m_blockReadPos;
        int chunk = std::min(avail, frameCount - written);
        for (int i = 0; i < chunk; ++i) {
            outStereo[(written + i) * 2] = m_mixL[static_cast<size_t>(m_blockReadPos + i)];
            outStereo[(written + i) * 2 + 1] = m_mixR[static_cast<size_t>(m_blockReadPos + i)];
        }
        m_blockReadPos += chunk;
        written += chunk;
    }
}

TelemetrySnapshot RackEngine::telemetry() const {
    QMutexLocker locker(&m_mutex);
    TelemetrySnapshot snap;
    snap.masterPeakL = m_peakL;
    snap.masterPeakR = m_peakR;
    snap.masterWave = m_wave;
    if (!m_graph)
        return snap;
    for (const auto &entry : m_graph->instances) {
        if (!entry.second)
            continue;
        QHash<QString, double> modLeds = entry.second->leds();
        if (!modLeds.isEmpty())
            snap.leds.insert(entry.first, modLeds);
    }
    return snap;
}

QStringList RackEngine::processOrder() const {
    QMutexLocker locker(&m_mutex);
    return m_graph ? m_graph->order : QStringList();
}

} // namespace eurorack
