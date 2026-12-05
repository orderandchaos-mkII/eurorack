#include "dsp.h"
#include "audio_analysis.h"
#include "midiservice.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace eurorack {

RackEngine::RackEngine(PluginRegistry *registry, MidiService *midi, int sampleRate, int blockSize)
    : m_registry(registry),
      m_midi(midi),
      m_sampleRate(sampleRate > 0 ? sampleRate : static_cast<int>(kDefaultSampleRate)),
      m_blockSize(blockSize > 0 ? blockSize : kBlockSize),
      m_graph(std::make_unique<Graph>()),
      m_mixL(static_cast<size_t>(m_blockSize), 0.0),
      m_mixR(static_cast<size_t>(m_blockSize), 0.0),
      m_blockReadPos(m_blockSize) {}

bool RackEngine::setSampleRate(int sampleRate, const RackTopology &topology, QString *error) {
    if (sampleRate != 44100 && sampleRate != 48000 && sampleRate != 96000 && sampleRate != 192000) {
        if (error)
            *error = QStringLiteral("Unsupported sample rate: %1 Hz.").arg(sampleRate);
        return false;
    }
    if (sampleRate == m_sampleRate)
        return true;

    const int prevRate = m_sampleRate;
    m_sampleRate = sampleRate;
    if (m_registry)
        m_registry->setSampleRate(sampleRate);

    if (!applyTopology(topology, error, true)) {
        m_sampleRate = prevRate;
        if (m_registry)
            m_registry->setSampleRate(prevRate);
        return false;
    }
    return true;
}

bool RackEngine::applyTopology(const RackTopology &topology, QString *error, bool forceRecreate) {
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

    // Lock only for structural topology swaps (never contended by knob drags or telemetry).
    QMutexLocker locker(&m_swapMutex);

    // Clear hover probe pointer and cancel any in-flight audio capture before mutating graph buffers.
    m_probeBuffer.store(nullptr, std::memory_order_release);
    if (m_captureState.load(std::memory_order_acquire) == static_cast<int>(CaptureState::Capturing))
        m_captureState.store(static_cast<int>(CaptureState::Idle), std::memory_order_release);

    // Flush any queued parameter edits into surviving modules before reusing them.
    if (m_graph)
        drainParamQueue(m_graph.get());

    auto nextGraph = std::make_unique<Graph>();
    nextGraph->generation = ++m_generation;

    // Pre-create DSP instances for newly added modules so we only move surviving
    // instances out of m_graph after every factory call succeeds.
    std::map<QString, std::unique_ptr<DspModule>> newlyCreated;
    for (const ModulePlacement &spec : sortedModules) {
        bool reuseExisting = false;
        if (!forceRecreate && m_graph) {
            auto existingIt = m_graph->instances.find(spec.id);
            if (existingIt != m_graph->instances.end() && existingIt->second
                && existingIt->second->typeId() == spec.type
                && existingIt->second->sampleRate() == m_sampleRate
                && existingIt->second->blockSize() == m_blockSize) {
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

    auto internParam = [&](const QString &name) -> int {
        auto it = nextGraph->paramSlotByName.constFind(name);
        if (it != nextGraph->paramSlotByName.constEnd())
            return it.value();
        const int idx = static_cast<int>(nextGraph->internedParams.size());
        nextGraph->internedParams.push_back(name);
        nextGraph->paramSlotByName.insert(name, idx);
        return idx;
    };

    // Move surviving instances and install newly created ones.
    QStringList audioOutputIds;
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
        for (auto it = spec.stateParams.constBegin(); it != spec.stateParams.constEnd(); ++it)
            mod->setStateParam(it.key(), it.value());
        mod->setMidiService(m_midi);

        const ModuleDefinition *def = m_registry->moduleDefinition(spec.type);
        if (def) {
            for (const ControlDef &c : def->ui.knobs)
                internParam(c.param);
            for (const ControlDef &c : def->ui.switches)
                internParam(c.param);
            for (const ControlDef &c : def->ui.buttons)
                internParam(c.param);
            for (const QString &ledId : def->ui.leds)
                nextGraph->ledSlots.push_back({mod.get(), mod->ledPointer(ledId), spec.id, ledId});
            if (def->role == ModuleRole::AudioOutput) {
                audioOutputIds.append(spec.id);
                nextGraph->audioOutputSet.insert(spec.id);
            }
        }

        const int modSlot = static_cast<int>(nextGraph->moduleSlots.size());
        nextGraph->moduleSlots.push_back(mod.get());
        nextGraph->slotByModuleId.insert(spec.id, modSlot);
        nextGraph->instances.emplace(spec.id, std::move(mod));
    }

    if (!nextGraph->ledSlots.empty()) {
        nextGraph->ledValues = std::make_unique<std::atomic<double>[]>(nextGraph->ledSlots.size());
        for (size_t i = 0; i < nextGraph->ledSlots.size(); ++i)
            nextGraph->ledValues[i].store(0.0, std::memory_order_relaxed);
    }

    QHash<QString, QSet<QString>> connectedInputs;
    QHash<QString, QSet<QString>> adjacency;
    for (const QString &id : moduleIds)
        adjacency.insert(id, {});

    nextGraph->zeroSilence.assign(static_cast<size_t>(m_blockSize), 0.0f);

    // Resolve OCTO 8-lane trunks (octo-send -> octo-receive via `link`) so consumers read directly
    // from the true upstream producer with zero added latency, matching eurorack-js octo-routing.js.
    QHash<QString, CableConnection> physicalInputMap;
    for (const CableConnection &cable : topology.cables) {
        physicalInputMap.insert(cable.toModule + QChar('\0') + cable.toPort, cable);
        connectedInputs[cable.toModule].insert(cable.toPort);
    }

    auto resolveOctoSource = [&](const QString &modId, const QString &portId) -> std::pair<QString, QString> {
        QString curMod = modId;
        QString curPort = portId;
        QSet<QString> visited;
        while (moduleTypes.value(curMod) == QStringLiteral("octo-receive")
               && curPort.startsWith(QStringLiteral("out"))) {
            const QString visitKey = curMod + QChar('\0') + curPort;
            if (visited.contains(visitKey))
                return {{}, {}}; // Driverless OCTO loop -> silence.
            visited.insert(visitKey);
            const QString laneNum = curPort.mid(3);
            const QString linkKey = curMod + QChar('\0') + QStringLiteral("link");
            if (!physicalInputMap.contains(linkKey))
                return {{}, {}};
            const QString sendMod = physicalInputMap.value(linkKey).fromModule;
            const QString sendInKey = sendMod + QChar('\0') + QStringLiteral("in") + laneNum;
            if (!physicalInputMap.contains(sendInKey))
                return {{}, {}};
            const CableConnection upstream = physicalInputMap.value(sendInKey);
            curMod = upstream.fromModule;
            curPort = upstream.fromPort;
        }
        return {curMod, curPort};
    };

    // Populate block-end mirrors for octo-receive out1..out8 so socket voltage probing sees live lane voltages.
    for (const ModulePlacement &spec : sortedModules) {
        if (spec.type != QStringLiteral("octo-receive"))
            continue;
        auto rxIt = nextGraph->instances.find(spec.id);
        if (rxIt == nextGraph->instances.end() || !rxIt->second)
            continue;
        for (int lane = 1; lane <= 8; ++lane) {
            const QString outPort = QStringLiteral("out%1").arg(lane);
            const auto resolved = resolveOctoSource(spec.id, outPort);
            const float *srcPtr = nextGraph->zeroSilence.data();
            if (!resolved.first.isEmpty()) {
                auto sIt = nextGraph->instances.find(resolved.first);
                if (sIt != nextGraph->instances.end() && sIt->second) {
                    if (const float *ob = sIt->second->outputBuffer(resolved.second))
                        srcPtr = ob;
                }
            }
            if (const float *rxOutConst = rxIt->second->outputBuffer(outPort)) {
                nextGraph->octoMirrors.push_back({srcPtr, const_cast<float *>(rxOutConst)});
            }
        }
    }

    for (const CableConnection &cable : topology.cables) {
        // Physical LINK trunk cables carry no scalar audio directly.
        if (moduleTypes.value(cable.toModule) == QStringLiteral("octo-receive")
            && cable.toPort == QStringLiteral("link")) {
            continue;
        }

        const auto resolved = resolveOctoSource(cable.fromModule, cable.fromPort);
        auto dstIt = nextGraph->instances.find(cable.toModule);
        if (dstIt == nextGraph->instances.end() || !dstIt->second)
            continue;
        float *dstBuf = dstIt->second->inputBuffer(cable.toPort);
        if (!dstBuf)
            continue;

        if (resolved.first.isEmpty()) {
            // Unconnected or looped OCTO lane feeds zero silence.
            std::fill(dstBuf, dstBuf + m_blockSize, 0.0f);
            continue;
        }

        auto srcIt = nextGraph->instances.find(resolved.first);
        if (srcIt == nextGraph->instances.end() || !srcIt->second)
            continue;
        const float *srcBuf = srcIt->second->outputBuffer(resolved.second);
        if (!srcBuf)
            continue;

        Route route;
        route.fromModule = resolved.first;
        route.fromPort = resolved.second;
        route.toModule = cable.toModule;
        route.toPort = cable.toPort;
        route.source = srcBuf;
        route.destination = dstBuf;
        nextGraph->routes.push_back(std::move(route));
        adjacency[resolved.first].insert(cable.toModule);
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

    // Tarjan's strongly connected components algorithm to identify feedback cycles.
    int tarjanIndex = 0;
    QHash<QString, int> indices;
    QHash<QString, int> lowlink;
    QStringList stack;
    QSet<QString> onStack;
    QList<QStringList> components;

    std::function<void(const QString &)> strongConnect = [&](const QString &v) {
        indices.insert(v, tarjanIndex);
        lowlink.insert(v, tarjanIndex);
        ++tarjanIndex;
        stack.append(v);
        onStack.insert(v);

        QStringList neighbors = adjacency.value(v).values();
        std::sort(neighbors.begin(), neighbors.end(), [&](const QString &a, const QString &b) {
            return moduleRank.value(a) < moduleRank.value(b);
        });
        for (const QString &w : neighbors) {
            if (!indices.contains(w)) {
                strongConnect(w);
                lowlink[v] = std::min(lowlink[v], lowlink[w]);
            } else if (onStack.contains(w)) {
                lowlink[v] = std::min(lowlink[v], indices[w]);
            }
        }

        if (lowlink[v] == indices[v]) {
            QStringList comp;
            while (!stack.isEmpty()) {
                QString w = stack.takeLast();
                onStack.remove(w);
                comp.append(w);
                if (w == v)
                    break;
            }
            std::sort(comp.begin(), comp.end(), [&](const QString &a, const QString &b) {
                return moduleRank.value(a) < moduleRank.value(b);
            });
            components.append(comp);
        }
    };

    for (const QString &id : moduleIds) {
        if (!indices.contains(id))
            strongConnect(id);
    }

    QHash<QString, int> compOf;
    QList<int> compMinRank;
    for (int ci = 0; ci < components.size(); ++ci) {
        int minR = INT_MAX;
        for (const QString &id : components[ci]) {
            compOf.insert(id, ci);
            minR = std::min(minR, moduleRank.value(id));
        }
        compMinRank.append(minR);
    }

    // Preserve previous feedback buffers for identical feedback edges across live edits.
    QHash<QString, std::vector<float>> prevFeedback;
    if (!forceRecreate && m_graph) {
        for (const Route &r : m_graph->routes) {
            if (r.isFeedback && static_cast<int>(r.feedbackDelay.size()) == m_blockSize) {
                const QString key = r.fromModule + ":" + r.fromPort + "->" + r.toModule + ":" + r.toPort;
                prevFeedback.insert(key, r.feedbackDelay);
            }
        }
    }

    // Identify feedback routes (self-loops or within an SCC when source ranks >= dest).
    QHash<QString, QList<int>> routesByDest;
    for (size_t ri = 0; ri < nextGraph->routes.size(); ++ri) {
        Route &r = nextGraph->routes[ri];
        bool sameComp = compOf.value(r.fromModule) == compOf.value(r.toModule);
        if (sameComp && (r.fromModule == r.toModule || moduleRank.value(r.fromModule) >= moduleRank.value(r.toModule))) {
            r.isFeedback = true;
            const QString key = r.fromModule + ":" + r.fromPort + "->" + r.toModule + ":" + r.toPort;
            if (prevFeedback.contains(key))
                r.feedbackDelay = prevFeedback.value(key);
            else
                r.feedbackDelay.assign(static_cast<size_t>(m_blockSize), 0.0f);
        }
        routesByDest[r.toModule].append(static_cast<int>(ri));
    }

    // Kahn topological sort over the component condensation DAG.
    QList<QSet<int>> compAdj(components.size());
    QList<int> inDegree(components.size(), 0);
    for (const Route &r : nextGraph->routes) {
        int fromC = compOf.value(r.fromModule);
        int toC = compOf.value(r.toModule);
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
            return compMinRank[a] < compMinRank[b];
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

    // Build flat, pointer-resolved RT execution tables (zero QHash lookups in processBlock).
    nextGraph->flatRoutes.reserve(nextGraph->routes.size());
    nextGraph->steps.reserve(static_cast<size_t>(nextGraph->order.size()));

    for (const QString &modId : nextGraph->order) {
        if (nextGraph->audioOutputSet.contains(modId))
            continue;
        auto modIt = nextGraph->instances.find(modId);
        if (modIt == nextGraph->instances.end() || !modIt->second)
            continue;
        const int routeStart = static_cast<int>(nextGraph->flatRoutes.size());
        const QList<int> &destRoutes = routesByDest.value(modId);
        for (int ri : destRoutes) {
            Route &r = nextGraph->routes[static_cast<size_t>(ri)];
            const float *src = r.isFeedback ? r.feedbackDelay.data() : r.source;
            nextGraph->flatRoutes.push_back({src, r.destination});
        }
        const int routeCount = static_cast<int>(nextGraph->flatRoutes.size()) - routeStart;
        nextGraph->steps.push_back({modIt->second.get(), routeStart, routeCount});
    }

    // Build flat OutputSteps (preserving lastVolume for clickless per-sample volume ramping).
    QHash<QString, double> prevOutVol;
    if (!forceRecreate && m_graph) {
        for (const OutputStep &os : m_graph->outputSteps) {
            if (os.sink)
                prevOutVol.insert(QString::number(reinterpret_cast<quintptr>(os.sink)), os.lastVolume);
        }
    }
    for (const QString &outId : audioOutputIds) {
        auto outIt = nextGraph->instances.find(outId);
        if (outIt == nextGraph->instances.end() || !outIt->second)
            continue;
        DspModule *sink = outIt->second.get();
        const int routeStart = static_cast<int>(nextGraph->flatRoutes.size());
        const QList<int> &destRoutes = routesByDest.value(outId);
        for (int ri : destRoutes) {
            Route &r = nextGraph->routes[static_cast<size_t>(ri)];
            const float *src = r.isFeedback ? r.feedbackDelay.data() : r.source;
            nextGraph->flatRoutes.push_back({src, r.destination});
        }
        const int routeCount = static_cast<int>(nextGraph->flatRoutes.size()) - routeStart;
        const double initVol = prevOutVol.value(
            QString::number(reinterpret_cast<quintptr>(sink)),
            clampVal(sink->param(QStringLiteral("volume")), 0.0, 1.0));
        nextGraph->outputSteps.push_back({
            sink,
            routeStart,
            routeCount,
            sink->inputBuffer(QStringLiteral("L")),
            sink->inputBuffer(QStringLiteral("R")),
            sink->paramPointer(QStringLiteral("volume")),
            initVol
        });
    }

    for (Route &r : nextGraph->routes) {
        if (r.isFeedback)
            nextGraph->feedbackCommits.push_back({r.source, r.feedbackDelay.data()});
    }

    // Publish GUI lookup caches (read only on GUI thread).
    m_guiGeneration = nextGraph->generation;
    m_guiSlotByModule = nextGraph->slotByModuleId;
    m_guiParamSlot = nextGraph->paramSlotByName;
    m_guiProcessOrder = nextGraph->order;

    m_graph = std::move(nextGraph);
    if (forceRecreate) {
        std::fill(m_mixL.begin(), m_mixL.end(), 0.0);
        std::fill(m_mixR.begin(), m_mixR.end(), 0.0);
        m_blockReadPos = m_blockSize;
        m_peakL = 0.0;
        m_peakR = 0.0;
        m_pubPeakL.store(0.0, std::memory_order_relaxed);
        m_pubPeakR.store(0.0, std::memory_order_relaxed);
    }
    return true;
}

void RackEngine::setParam(const QString &moduleId, const QString &paramId, double value) {
    // 100% lock-free SPSC push from GUI thread to RT audio thread!
    const auto modIt = m_guiSlotByModule.constFind(moduleId);
    const auto paramIt = m_guiParamSlot.constFind(paramId);
    if (modIt == m_guiSlotByModule.constEnd() || paramIt == m_guiParamSlot.constEnd())
        return;

    const uint32_t w = m_paramWrite.load(std::memory_order_relaxed);
    const uint32_t r = m_paramRead.load(std::memory_order_acquire);
    if (static_cast<uint32_t>(w - r) < kParamQueueCap) {
        m_paramQueue[w & kParamQueueMask] = {m_guiGeneration, modIt.value(), paramIt.value(), value};
        m_paramWrite.store(w + 1, std::memory_order_release);
    }
}

bool RackEngine::setStateParam(const QString &moduleId, const QString &paramId, const QJsonValue &value) {
    QMutexLocker locker(&m_swapMutex);
    if (!m_graph)
        return false;
    auto it = m_graph->instances.find(moduleId);
    if (it == m_graph->instances.end() || !it->second)
        return false;
    it->second->setStateParam(paramId, value);
    return true;
}

bool RackEngine::setGateVelocity(const QString &moduleId, int track, int step, double velocity) {
    QMutexLocker locker(&m_swapMutex);
    if (!m_graph)
        return false;
    auto it = m_graph->instances.find(moduleId);
    if (it == m_graph->instances.end() || !it->second)
        return false;
    return it->second->setGateVelocity(track, step, velocity);
}

void RackEngine::drainParamQueue(Graph *graph) {
    if (!graph)
        return;
    uint32_t r = m_paramRead.load(std::memory_order_relaxed);
    const uint32_t w = m_paramWrite.load(std::memory_order_acquire);
    while (r != w) {
        const ParamCmd &cmd = m_paramQueue[r & kParamQueueMask];
        if (cmd.gen == graph->generation
            && cmd.modSlot >= 0 && cmd.modSlot < static_cast<int>(graph->moduleSlots.size())
            && cmd.paramSlot >= 0 && cmd.paramSlot < static_cast<int>(graph->internedParams.size())) {
            graph->moduleSlots[static_cast<size_t>(cmd.modSlot)]->setParam(
                graph->internedParams[static_cast<size_t>(cmd.paramSlot)], cmd.value);
        }
        ++r;
    }
    m_paramRead.store(r, std::memory_order_release);
}

void RackEngine::resetAll() {
    QMutexLocker locker(&m_swapMutex);
    if (m_graph) {
        for (auto &entry : m_graph->instances) {
            if (entry.second)
                entry.second->reset();
        }
        for (Route &r : m_graph->routes) {
            if (r.isFeedback)
                std::fill(r.feedbackDelay.begin(), r.feedbackDelay.end(), 0.0f);
        }
        for (size_t i = 0; i < m_graph->ledSlots.size(); ++i)
            m_graph->ledValues[i].store(0.0, std::memory_order_relaxed);
    }
    std::fill(m_mixL.begin(), m_mixL.end(), 0.0);
    std::fill(m_mixR.begin(), m_mixR.end(), 0.0);
    m_blockReadPos = m_blockSize;
    m_peakL = 0.0;
    m_peakR = 0.0;
    m_pubPeakL.store(0.0, std::memory_order_relaxed);
    m_pubPeakR.store(0.0, std::memory_order_relaxed);
    m_waveBuffers[0].fill(0.0f);
    m_waveBuffers[1].fill(0.0f);
}

void RackEngine::processBlock(Graph *graph) {
    std::fill(m_mixL.begin(), m_mixL.end(), 0.0);
    std::fill(m_mixR.begin(), m_mixR.end(), 0.0);

    if (!graph)
        return;

    // Drain any lock-free GUI parameter changes before processing this block.
    drainParamQueue(graph);

    if (m_midi)
        m_midi->beginBlock();

    const size_t blockBytes = static_cast<size_t>(m_blockSize) * sizeof(float);

    // Flat linear step execution (zero QHash/map lookups, zero allocations).
    for (const Step &step : graph->steps) {
        const int end = step.routeStart + step.routeCount;
        for (int ri = step.routeStart; ri < end; ++ri) {
            const FlatRoute &fr = graph->flatRoutes[static_cast<size_t>(ri)];
            if (fr.dst && fr.src)
                std::memcpy(fr.dst, fr.src, blockBytes);
        }
        step.mod->process();
    }

    // Master stereo bus summing in 64-bit double precision with per-sample OUT volume ramp.
    const double invBlock = m_blockSize > 0 ? (1.0 / static_cast<double>(m_blockSize)) : 0.0;
    for (OutputStep &out : graph->outputSteps) {
        const int end = out.routeStart + out.routeCount;
        for (int ri = out.routeStart; ri < end; ++ri) {
            const FlatRoute &fr = graph->flatRoutes[static_cast<size_t>(ri)];
            if (fr.dst && fr.src)
                std::memcpy(fr.dst, fr.src, blockBytes);
        }
        out.sink->process();

        const double rawVol = out.volumePtr
                                  ? *out.volumePtr
                                  : out.sink->param(QStringLiteral("volume"));
        const double targetVol = clampVal(rawVol, 0.0, 1.0);
        const double startVol = out.lastVolume;
        const double volStep = (targetVol - startVol) * invBlock;
        double curVol = startVol;

        for (int i = 0; i < m_blockSize; ++i) {
            if (volStep != 0.0)
                curVol = startVol + volStep * static_cast<double>(i + 1);
            const double l = (out.inL && std::isfinite(out.inL[i])) ? static_cast<double>(out.inL[i]) : 0.0;
            const double r = (out.inR && std::isfinite(out.inR[i])) ? static_cast<double>(out.inR[i]) : 0.0;
            const double scale = curVol * 0.2; // ±5 V -> ±1.0 full-scale
            m_mixL[static_cast<size_t>(i)] += l * scale;
            m_mixR[static_cast<size_t>(i)] += r * scale;
        }
        out.lastVolume = targetVol;
    }

    // Commit 1-block feedback delay buffers and OCTO lane probe mirrors.
    for (const FeedbackCommit &fc : graph->feedbackCommits) {
        if (fc.dst && fc.src)
            std::memcpy(fc.dst, fc.src, blockBytes);
    }
    for (const FeedbackCommit &om : graph->octoMirrors) {
        if (om.dst && om.src)
            std::memcpy(om.dst, om.src, blockBytes);
    }

    if (m_midi)
        m_midi->endBlock();

    // Transparent soft-knee headroom protection (linear below 0.98, soft saturation above) + peak metering.
    double peakL = 0.0;
    double peakR = 0.0;
    for (int i = 0; i < m_blockSize; ++i) {
        const double l = softLimitVoltage(m_mixL[static_cast<size_t>(i)], 1.0, 0.98);
        const double r = softLimitVoltage(m_mixR[static_cast<size_t>(i)], 1.0, 0.98);
        m_mixL[static_cast<size_t>(i)] = l;
        m_mixR[static_cast<size_t>(i)] = r;
        peakL = std::max(peakL, std::abs(l));
        peakR = std::max(peakR, std::abs(r));
    }
    m_peakL = std::max(peakL, m_peakL * 0.80);
    m_peakR = std::max(peakR, m_peakR * 0.80);

    // Publish lock-free telemetry (double-buffered scope + atomic peaks & LEDs).
    m_pubPeakL.store(m_peakL, std::memory_order_relaxed);
    m_pubPeakR.store(m_peakR, std::memory_order_relaxed);

    const int writeIdx = 1 - m_pubWaveIdx.load(std::memory_order_relaxed);
    auto &wave = m_waveBuffers[static_cast<size_t>(writeIdx)];
    for (size_t i = 0; i < wave.size(); ++i) {
        const size_t srcIdx = (i * static_cast<size_t>(m_blockSize)) / wave.size();
        wave[i] = static_cast<float>(0.5 * (m_mixL[srcIdx] + m_mixR[srcIdx]));
    }
    m_pubWaveIdx.store(writeIdx, std::memory_order_release);

    for (size_t i = 0; i < graph->ledSlots.size(); ++i) {
        const LedSlot &slot = graph->ledSlots[i];
        const double v = slot.directPtr ? *slot.directPtr : slot.mod->ledValue(slot.ledId);
        graph->ledValues[i].store(v, std::memory_order_relaxed);
    }

    // Lock-free hovered-socket voltage probe accumulation.
    if (const float *probeBuf = m_probeBuffer.load(std::memory_order_acquire)) {
        SocketProbeReading rd;
        rd.valid = true;
        rd.samples = m_blockSize;
        double minV = 1e30, maxV = -1e30, sumV = 0.0, sumSq = 0.0;
        int finiteN = 0;
        for (int i = 0; i < m_blockSize; ++i) {
            const float v = probeBuf[i];
            if (std::isfinite(v)) {
                const double d = static_cast<double>(v);
                minV = std::min(minV, d);
                maxV = std::max(maxV, d);
                sumV += d;
                sumSq += d * d;
                ++finiteN;
            } else {
                ++rd.nonFiniteCount;
            }
        }
        const float last = probeBuf[m_blockSize - 1];
        rd.currentV = std::isfinite(last) ? static_cast<double>(last) : 0.0;
        if (finiteN > 0) {
            rd.minV = minV;
            rd.maxV = maxV;
            rd.dcOffsetV = sumV / static_cast<double>(finiteN);
            rd.rmsV = std::sqrt(sumSq / static_cast<double>(finiteN));
        }
        const int pWrite = 1 - m_pubProbeIdx.load(std::memory_order_relaxed);
        m_probeReadings[static_cast<size_t>(pWrite)] = rd;
        m_pubProbeIdx.store(pWrite, std::memory_order_release);
    }

    // Lock-free master stereo capture for native C++ Audio Analysis & MCP measure_audio.
    if (m_captureState.load(std::memory_order_acquire) == static_cast<int>(CaptureState::Capturing)) {
        int written = m_captureWritten.load(std::memory_order_relaxed);
        const int remain = m_captureTarget - written;
        const int take = std::min(remain, m_blockSize);
        for (int i = 0; i < take; ++i) {
            m_captureL[static_cast<size_t>(written + i)] = static_cast<float>(m_mixL[static_cast<size_t>(i)]);
            m_captureR[static_cast<size_t>(written + i)] = static_cast<float>(m_mixR[static_cast<size_t>(i)]);
        }
        written += take;
        m_captureWritten.store(written, std::memory_order_relaxed);
        if (written >= m_captureTarget)
            m_captureState.store(static_cast<int>(CaptureState::Ready), std::memory_order_release);
    }
}

void RackEngine::renderInterleaved(float *outStereo, int frameCount) {
    if (!outStereo || frameCount <= 0)
        return;

    ScopedDenormalFlush flushDenormals;

    // Non-blocking tryLock ensures PipeWire's RT thread can NEVER stall/priority-invert.
    if (!m_swapMutex.tryLock()) {
        std::memset(outStereo, 0, static_cast<size_t>(frameCount) * 2 * sizeof(float));
        return;
    }

    Graph *graph = m_graph.get();
    int written = 0;
    while (written < frameCount) {
        if (m_blockReadPos >= m_blockSize) {
            processBlock(graph);
            m_blockReadPos = 0;
        }
        const int avail = m_blockSize - m_blockReadPos;
        const int chunk = std::min(avail, frameCount - written);
        for (int i = 0; i < chunk; ++i) {
            outStereo[(written + i) * 2] = static_cast<float>(m_mixL[static_cast<size_t>(m_blockReadPos + i)]);
            outStereo[(written + i) * 2 + 1] = static_cast<float>(m_mixR[static_cast<size_t>(m_blockReadPos + i)]);
        }
        m_blockReadPos += chunk;
        written += chunk;
    }

    m_swapMutex.unlock();
}

TelemetrySnapshot RackEngine::telemetry() const {
    // Runs on the GUI thread; reads atomic peaks, double-buffered scope, and atomic LEDs.
    // Note: m_graph is only mutated on the GUI thread (inside applyTopology), so reading
    // m_graph->ledSlots here requires NO lock at all!
    TelemetrySnapshot snap;
    snap.masterPeakL = m_pubPeakL.load(std::memory_order_relaxed);
    snap.masterPeakR = m_pubPeakR.load(std::memory_order_relaxed);
    const int waveIdx = m_pubWaveIdx.load(std::memory_order_acquire);
    snap.masterWave = m_waveBuffers[static_cast<size_t>(waveIdx)];
    if (m_graph && m_graph->ledValues) {
        for (size_t i = 0; i < m_graph->ledSlots.size(); ++i) {
            const LedSlot &slot = m_graph->ledSlots[i];
            snap.leds[slot.modId].insert(slot.ledId, m_graph->ledValues[i].load(std::memory_order_relaxed));
        }
    }
    return snap;
}

QStringList RackEngine::processOrder() const {
    return m_guiProcessOrder;
}

QVariantMap RackEngine::moduleTraces() const {
    QVariantMap out;
    if (!m_graph)
        return out;
    std::array<float, 64> buf{};
    for (const auto &entry : m_graph->instances) {
        if (!entry.second)
            continue;
        const int n = entry.second->copyDisplayTrace(buf.data(), static_cast<int>(buf.size()));
        if (n > 0) {
            QVariantList list;
            list.reserve(n);
            for (int i = 0; i < n; ++i)
                list.append(static_cast<double>(buf[static_cast<size_t>(i)]));
            out.insert(entry.first, list);
        }
    }
    return out;
}

void RackEngine::flushBackgroundIo() {
    if (m_midi)
        m_midi->flushOutputQueue();
    if (!m_graph)
        return;
    for (const auto &entry : m_graph->instances) {
        if (entry.second)
            entry.second->flushBackgroundIo();
    }
}

void RackEngine::setHoverProbe(const QString &moduleId, const QString &portId, bool isOutput) {
    // Disarm the RT probe reader before touching m_probeReadings so the audio thread
    // never races on the double-buffered reading slots.
    m_probeBuffer.store(nullptr, std::memory_order_release);
    if (!m_graph || moduleId.isEmpty() || portId.isEmpty())
        return;
    auto it = m_graph->instances.find(moduleId);
    if (it == m_graph->instances.end() || !it->second)
        return;
    const float *buf = isOutput ? it->second->outputBuffer(portId) : it->second->inputBuffer(portId);
    if (!buf)
        return;
    m_probeReadings[0] = {};
    m_probeReadings[1] = {};
    m_probeBuffer.store(buf, std::memory_order_release);
}

void RackEngine::clearHoverProbe() {
    m_probeBuffer.store(nullptr, std::memory_order_release);
}

SocketProbeReading RackEngine::hoverProbeReading() const {
    if (!m_probeBuffer.load(std::memory_order_acquire))
        return {};
    const int idx = m_pubProbeIdx.load(std::memory_order_acquire);
    return m_probeReadings[static_cast<size_t>(idx)];
}

bool RackEngine::startCapture(int targetFrames) {
    if (targetFrames <= 0)
        return false;
    if (m_captureState.load(std::memory_order_acquire) == static_cast<int>(CaptureState::Capturing))
        return false;
    m_captureState.store(static_cast<int>(CaptureState::Idle), std::memory_order_release);
    m_captureL.assign(static_cast<size_t>(targetFrames), 0.0f);
    m_captureR.assign(static_cast<size_t>(targetFrames), 0.0f);
    m_captureTarget = targetFrames;
    m_captureWritten.store(0, std::memory_order_relaxed);
    m_captureState.store(static_cast<int>(CaptureState::Capturing), std::memory_order_release);
    return true;
}

void RackEngine::cancelCapture() {
    m_captureState.store(static_cast<int>(CaptureState::Idle), std::memory_order_release);
}

bool RackEngine::isCaptureActive() const {
    return m_captureState.load(std::memory_order_acquire) == static_cast<int>(CaptureState::Capturing);
}

bool RackEngine::isCaptureReady() const {
    return m_captureState.load(std::memory_order_acquire) == static_cast<int>(CaptureState::Ready);
}

double RackEngine::captureProgress() const {
    if (m_captureTarget <= 0)
        return 0.0;
    return clampVal(static_cast<double>(m_captureWritten.load(std::memory_order_relaxed))
                        / static_cast<double>(m_captureTarget),
                    0.0, 1.0);
}

bool RackEngine::takeCapture(std::vector<float> &outL, std::vector<float> &outR) {
    if (m_captureState.load(std::memory_order_acquire) != static_cast<int>(CaptureState::Ready))
        return false;
    outL = m_captureL;
    outR = m_captureR;
    m_captureState.store(static_cast<int>(CaptureState::Idle), std::memory_order_release);
    return true;
}

QJsonObject RackEngine::inspectAllModules(PluginRegistry *registry, MidiService *midi,
                                          const RackTopology &topology, int sampleRate,
                                          double durationSeconds, int windowCount) {
    const double clampedDur = clampVal(durationSeconds, 1.0, 30.0);
    const int nWin = std::clamp(windowCount, 1, 6);
    const int sr = sampleRate > 0 ? sampleRate : static_cast<int>(kDefaultSampleRate);

    RackEngine engine(registry, midi, sr, kBlockSize);
    QString err;
    if (!engine.applyTopology(topology, &err, true)) {
        return QJsonObject{
            {QStringLiteral("error"), QStringLiteral("topology-failed")},
            {QStringLiteral("message"), err}
        };
    }

    Graph *graph = engine.m_graph.get();
    if (!graph) {
        return QJsonObject{
            {QStringLiteral("error"), QStringLiteral("no-graph")},
            {QStringLiteral("message"), QStringLiteral("Empty rack graph.")}
        };
    }

    struct PortAcc {
        QString moduleId;
        QString typeId;
        QString portId;
        bool isOutput = true;
        const float *buf = nullptr;
        double minV = 1e30;
        double maxV = -1e30;
        double sumV = 0.0;
        double sumSq = 0.0;
        int64_t finiteN = 0;
        int64_t nonFiniteN = 0;
        std::vector<double> winMin;
        std::vector<double> winMax;
        std::vector<double> winSumSq;
        std::vector<int64_t> winN;
    };

    // Watch every connected output port + every audio-output module's L/R inputs.
    QSet<QString> seenPorts;
    std::vector<PortAcc> ports;
    auto addPort = [&](const QString &modId, const QString &portId, bool isOutput) {
        const QString key = (isOutput ? QStringLiteral("out:") : QStringLiteral("in:"))
                            + modId + QLatin1Char('.') + portId;
        if (seenPorts.contains(key))
            return;
        auto it = graph->instances.find(modId);
        if (it == graph->instances.end() || !it->second)
            return;
        const float *ptr = isOutput ? it->second->outputBuffer(portId)
                                    : it->second->inputBuffer(portId);
        if (!ptr)
            return;
        seenPorts.insert(key);
        PortAcc acc;
        acc.moduleId = modId;
        acc.typeId = it->second->typeId();
        acc.portId = portId;
        acc.isOutput = isOutput;
        acc.buf = ptr;
        acc.winMin.assign(static_cast<size_t>(nWin), 1e30);
        acc.winMax.assign(static_cast<size_t>(nWin), -1e30);
        acc.winSumSq.assign(static_cast<size_t>(nWin), 0.0);
        acc.winN.assign(static_cast<size_t>(nWin), 0);
        ports.push_back(std::move(acc));
    };

    for (const CableConnection &c : topology.cables)
        addPort(c.fromModule, c.fromPort, true);
    for (const ModulePlacement &m : topology.modules) {
        if (m.type == QLatin1String("out")) {
            addPort(m.id, QStringLiteral("L"), false);
            addPort(m.id, QStringLiteral("R"), false);
        }
    }

    const int bs = engine.m_blockSize;
    const int totalFrames = static_cast<int>(std::llround(clampedDur * sr));
    const int blocksPerWindow = std::max(1, (totalFrames / nWin + bs - 1) / bs);
    const int winFrames = blocksPerWindow * bs;

    std::vector<float> winL(static_cast<size_t>(winFrames), 0.0f);
    std::vector<float> winR(static_cast<size_t>(winFrames), 0.0f);
    std::vector<float> allL;
    std::vector<float> allR;
    allL.reserve(static_cast<size_t>(winFrames * nWin));
    allR.reserve(static_cast<size_t>(winFrames * nWin));

    QJsonArray windowsArr;
    for (int w = 0; w < nWin; ++w) {
        const size_t wu = static_cast<size_t>(w);
        int pos = 0;
        for (int b = 0; b < blocksPerWindow; ++b) {
            engine.processBlock(graph);
            for (int i = 0; i < bs; ++i) {
                const float l = static_cast<float>(engine.m_mixL[static_cast<size_t>(i)]);
                const float r = static_cast<float>(engine.m_mixR[static_cast<size_t>(i)]);
                winL[static_cast<size_t>(pos + i)] = l;
                winR[static_cast<size_t>(pos + i)] = r;
            }
            pos += bs;

            for (PortAcc &p : ports) {
                const float *buf = p.buf;
                double wMin = p.winMin[wu];
                double wMax = p.winMax[wu];
                double wSq = p.winSumSq[wu];
                int64_t wN = p.winN[wu];
                for (int i = 0; i < bs; ++i) {
                    const float v = buf[i];
                    if (std::isfinite(v)) {
                        const double d = static_cast<double>(v);
                        if (d < wMin) wMin = d;
                        if (d > wMax) wMax = d;
                        if (d < p.minV) p.minV = d;
                        if (d > p.maxV) p.maxV = d;
                        p.sumV += d;
                        const double sq = d * d;
                        p.sumSq += sq;
                        wSq += sq;
                        ++p.finiteN;
                        ++wN;
                    } else {
                        ++p.nonFiniteN;
                    }
                }
                p.winMin[wu] = wMin;
                p.winMax[wu] = wMax;
                p.winSumSq[wu] = wSq;
                p.winN[wu] = wN;
            }
        }
        allL.insert(allL.end(), winL.begin(), winL.end());
        allR.insert(allR.end(), winR.begin(), winR.end());

        const AudioAnalysisReport wRep = analyzeStereoAudio(winL.data(), winR.data(), winFrames, sr);
        QJsonObject wObj = wRep.toJson();
        wObj.insert(QStringLiteral("windowIndex"), w);
        wObj.insert(QStringLiteral("startSec"), static_cast<double>(w * winFrames) / sr);
        wObj.insert(QStringLiteral("endSec"), static_cast<double>((w + 1) * winFrames) / sr);
        windowsArr.append(wObj);
    }

    const AudioAnalysisReport fullRep =
        analyzeStereoAudio(allL.data(), allR.data(), static_cast<int>(allL.size()), sr);

    QJsonArray portsArr;
    QJsonArray deadPorts;
    QJsonArray stuckPorts;
    QJsonArray nonFinitePorts;

    for (const PortAcc &p : ports) {
        const double rms = p.finiteN > 0 ? std::sqrt(p.sumSq / static_cast<double>(p.finiteN)) : 0.0;
        const double dc = p.finiteN > 0 ? (p.sumV / static_cast<double>(p.finiteN)) : 0.0;
        const double mn = p.finiteN > 0 ? p.minV : 0.0;
        const double mx = p.finiteN > 0 ? p.maxV : 0.0;
        const double p2p = mx - mn;
        const double peakAbs = std::max(std::abs(mn), std::abs(mx));

        QJsonArray wRmsArr;
        int activeWins = 0;
        for (int w = 0; w < nWin; ++w) {
            const size_t wu = static_cast<size_t>(w);
            const double wRms = p.winN[wu] > 0 ? std::sqrt(p.winSumSq[wu] / static_cast<double>(p.winN[wu])) : 0.0;
            const double wP2p = p.winN[wu] > 0 ? (p.winMax[wu] - p.winMin[wu]) : 0.0;
            if (wRms > 0.002 || wP2p > 0.005)
                ++activeWins;
            wRmsArr.append(std::round(wRms * 10000.0) / 10000.0);
        }

        const QString label = p.moduleId + QLatin1Char('.') + p.portId;
        if (p.nonFiniteN > 0)
            nonFinitePorts.append(label);
        if (peakAbs < 0.002)
            deadPorts.append(label);
        else if (p2p < 0.005)
            stuckPorts.append(label);

        portsArr.append(QJsonObject{
            {QStringLiteral("moduleId"), p.moduleId},
            {QStringLiteral("type"), p.typeId},
            {QStringLiteral("port"), p.portId},
            {QStringLiteral("isOutput"), p.isOutput},
            {QStringLiteral("minV"), std::round(mn * 10000.0) / 10000.0},
            {QStringLiteral("maxV"), std::round(mx * 10000.0) / 10000.0},
            {QStringLiteral("rmsV"), std::round(rms * 10000.0) / 10000.0},
            {QStringLiteral("peakToPeakV"), std::round(p2p * 10000.0) / 10000.0},
            {QStringLiteral("dcV"), std::round(dc * 10000.0) / 10000.0},
            {QStringLiteral("nonFiniteCount"), static_cast<qint64>(p.nonFiniteN)},
            {QStringLiteral("activeWindows"), activeWins},
            {QStringLiteral("windowRms"), wRmsArr}
        });
    }

    return QJsonObject{
        {QStringLiteral("durationSeconds"), static_cast<double>(allL.size()) / sr},
        {QStringLiteral("windowCount"), nWin},
        {QStringLiteral("portCount"), static_cast<int>(ports.size())},
        {QStringLiteral("fullReport"), fullRep.toJson()},
        {QStringLiteral("windows"), windowsArr},
        {QStringLiteral("ports"), portsArr},
        {QStringLiteral("deadPorts"), deadPorts},
        {QStringLiteral("stuckPorts"), stuckPorts},
        {QStringLiteral("nonFinitePorts"), nonFinitePorts}
    };
}

} // namespace eurorack
