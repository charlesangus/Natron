/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "NetworkLayout.h"

#include <algorithm>
#include <deque>
#include <memory>
#include <utility>

NATRON_NAMESPACE_ENTER

namespace NetworkLayout {

namespace {

    const int kMaxSweeps = 8;
    const int kMaxSwapPasses = 16;

    // Two edges cross when their sources and their target ends are in opposite orders.
    bool
    crosses(const Edge& a,
            const Edge& b,
            const std::vector<int>& pos)
    {
        const int sourceOrder = pos[a.source] - pos[b.source];
        int targetOrder = pos[a.target] - pos[b.target];
        if (targetOrder == 0) {
            targetOrder = a.port - b.port;
        }

        return ((sourceOrder < 0) && (targetOrder > 0)) || ((sourceOrder > 0) && (targetOrder < 0));
    }

    // The crossings of edges between one pair of adjacent columns, as the inversions of their
    // target ends when walked in source order, in O(E log E).
    int
    countCrossings(std::vector<const Edge*> edges,
                   const std::vector<int>& pos)
    {
        if (edges.size() < 2) {
            return 0;
        }
        std::vector<std::pair<int, int>> keys;
        keys.reserve(edges.size());
        for (const Edge* edge : edges) {
            keys.emplace_back(pos[edge->target], edge->port);
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        const auto rankOf = [&keys, &pos](const Edge* edge) {
            return (int)(std::lower_bound(keys.begin(), keys.end(), std::make_pair(pos[edge->target], edge->port)) - keys.begin());
        };
        std::sort(edges.begin(), edges.end(), [&pos](const Edge* a, const Edge* b) {
            return pos[a->source] < pos[b->source];
        });

        std::vector<int> tree(keys.size() + 1, 0);
        int inserted = 0;
        int count = 0;
        std::size_t groupStart = 0;
        while (groupStart < edges.size()) {
            std::size_t groupEnd = groupStart;
            while ((groupEnd < edges.size()) && (pos[edges[groupEnd]->source] == pos[edges[groupStart]->source])) {
                ++groupEnd;
            }
            // Edges from one source never cross each other, so a group is counted before any of it goes in.
            for (std::size_t i = groupStart; i < groupEnd; ++i) {
                int atMost = 0;
                for (int r = rankOf(edges[i]) + 1; r > 0; r -= r & -r) {
                    atMost += tree[r];
                }
                count += inserted - atMost;
            }
            for (std::size_t i = groupStart; i < groupEnd; ++i) {
                for (int r = rankOf(edges[i]) + 1; r < (int)tree.size(); r += r & -r) {
                    ++tree[r];
                }
                ++inserted;
            }
            groupStart = groupEnd;
        }

        return count;
    }

    struct Vertex {
        // The node in the input; -1 for a dummy on a long edge.
        int node = -1;
        int layer = 0;
        double width = 0.;
        double height = 0.;
    };

    class Block {
    public:
        Block(const Input& input,
              const std::vector<int>& nodes,
              const std::vector<Edge>& edges,
              const std::vector<int>& leftRank,
              const std::vector<int>& rightRank)
            : _input(input)
            , _nodes(nodes)
            , _edges(edges)
            , _leftRank(leftRank)
            , _rightRank(rightRank)
        {
        }

        // minLayer, by input node, is the column each node must at least reach.
        void assignLayers(const std::vector<int>& minLayer);

        int layerOfNode(int node) const
        {
            return _realLayer[_localIndex[node]];
        }

        void arrange();

        int layerCount() const
        {
            return (int)_layers.size();
        }

        double layerWidth(int layer) const
        {
            double width = 0.;
            for (int v : _layers[layer]) {
                width = std::max(width, _vertices[v].width);
            }

            return width;
        }

        // Places the block with its top at top, each column's right edge at right; returns its bottom.
        double place(double top,
                     int blockIndex,
                     const std::vector<double>& right,
                     Result* result) const;

        int crossingCount() const
        {
            return totalCrossings(positions());
        }

    private:
        void buildLayeredGraph();
        void initialOrder();
        void reduceCrossings();

        // The crossings among the edges at u and at v, the only ones swapping adjacent u and v changes.
        int swapCrossings(int u,
                          int v,
                          const std::vector<int>& pos) const
        {
            int count = 0;
            for (int a : _ins[u]) {
                for (int b : _ins[v]) {
                    count += crosses(_layered[a], _layered[b], pos) ? 1 : 0;
                }
            }
            for (int a : _outs[u]) {
                for (int b : _outs[v]) {
                    count += crosses(_layered[a], _layered[b], pos) ? 1 : 0;
                }
            }

            return count;
        }

        int pairCrossings(int layer,
                          const std::vector<int>& pos) const
        {
            return countCrossings(_edgesInto[layer], pos);
        }

        int totalCrossings(const std::vector<int>& pos) const
        {
            int total = 0;
            for (std::size_t l = 0; l < _edgesInto.size(); ++l) {
                total += pairCrossings((int)l, pos);
            }

            return total;
        }

        std::vector<int> positions() const
        {
            std::vector<int> pos(_vertices.size(), 0);
            for (const std::vector<int>& layer : _layers) {
                for (std::size_t i = 0; i < layer.size(); ++i) {
                    pos[layer[i]] = (int)i;
                }
            }

            return pos;
        }

        void sortLayer(int layer,
                       bool byTargets,
                       std::vector<int>* pos);

        const Input& _input;
        const std::vector<int>& _nodes;
        const std::vector<Edge>& _edges;
        const std::vector<int>& _leftRank;
        const std::vector<int>& _rightRank;

        // Local edges, between indices into _nodes.
        std::vector<Edge> _local;
        std::vector<int> _localIndex;
        std::vector<int> _realLayer;
        std::vector<Vertex> _vertices;
        std::vector<Edge> _layered;
        std::vector<std::vector<int>> _outs;
        std::vector<std::vector<int>> _ins;
        std::vector<int> _maxPort;
        std::vector<std::vector<int>> _layers;
        std::vector<bool> _fixed;
        // By target layer, the layered edges into it.
        std::vector<std::vector<const Edge*>> _edgesInto;
    };

    void
    Block::assignLayers(const std::vector<int>& minLayer)
    {
        const int count = (int)_nodes.size();
        std::vector<int>& local = _localIndex;
        local.assign(_input.widths.size(), -1);
        for (int i = 0; i < count; ++i) {
            local[_nodes[i]] = i;
        }
        std::vector<std::vector<int>> outs(count);
        std::vector<std::vector<int>> ins(count);
        for (const Edge& edge : _edges) {
            Edge e;
            e.source = local[edge.source];
            e.target = local[edge.target];
            e.port = edge.port;
            outs[e.source].push_back((int)_local.size());
            ins[e.target].push_back((int)_local.size());
            _local.push_back(e);
        }

        _realLayer.assign(count, 0);
        for (int i = 0; i < count; ++i) {
            _realLayer[i] = minLayer[_nodes[i]];
        }
        std::vector<int> outDegree(count, 0);
        std::deque<int> queue;
        for (int i = 0; i < count; ++i) {
            outDegree[i] = (int)outs[i].size();
            if (outDegree[i] == 0) {
                queue.push_back(i);
            }
        }
        while (!queue.empty()) {
            const int v = queue.front();
            queue.pop_front();
            for (int e : ins[v]) {
                const int s = _local[e].source;
                _realLayer[s] = std::max(_realLayer[s], _realLayer[v] + 1);
                if (--outDegree[s] == 0) {
                    queue.push_back(s);
                }
            }
        }

        int leftLayer = 0;
        bool anyLeft = false;
        for (int i = 0; i < count; ++i) {
            if (_rightRank[_nodes[i]] >= 0) {
                _realLayer[i] = 0;
            }
            if (_leftRank[_nodes[i]] >= 0) {
                anyLeft = true;
                leftLayer = std::max(leftLayer, minLayer[_nodes[i]]);
            } else {
                leftLayer = std::max(leftLayer, _realLayer[i] + 1);
            }
        }
        if (anyLeft) {
            for (int i = 0; i < count; ++i) {
                if (_leftRank[_nodes[i]] >= 0) {
                    _realLayer[i] = leftLayer;
                }
            }
        }
    }

    void
    Block::arrange()
    {
        buildLayeredGraph();
        initialOrder();
        reduceCrossings();
    }

    void
    Block::buildLayeredGraph()
    {
        const int count = (int)_nodes.size();
        int layerCount = 0;
        for (int i = 0; i < count; ++i) {
            Vertex v;
            v.node = _nodes[i];
            v.layer = _realLayer[i];
            v.width = _input.widths[v.node];
            v.height = _input.heights[v.node];
            _vertices.push_back(v);
            layerCount = std::max(layerCount, v.layer + 1);
        }
        for (const Edge& edge : _local) {
            const int sourceLayer = _realLayer[edge.source];
            const int targetLayer = _realLayer[edge.target];
            int previous = edge.target;
            int previousPort = edge.port;
            for (int l = targetLayer + 1; l < sourceLayer; ++l) {
                Vertex dummy;
                dummy.layer = l;
                const int id = (int)_vertices.size();
                _vertices.push_back(dummy);
                Edge e;
                e.source = id;
                e.target = previous;
                e.port = previousPort;
                _layered.push_back(e);
                previous = id;
                previousPort = 0;
            }
            Edge e;
            e.source = edge.source;
            e.target = previous;
            e.port = previousPort;
            _layered.push_back(e);
        }

        _outs.assign(_vertices.size(), std::vector<int>());
        _ins.assign(_vertices.size(), std::vector<int>());
        _maxPort.assign(_vertices.size(), 0);
        for (std::size_t e = 0; e < _layered.size(); ++e) {
            const Edge& edge = _layered[e];
            _outs[edge.source].push_back((int)e);
            _ins[edge.target].push_back((int)e);
            _maxPort[edge.target] = std::max(_maxPort[edge.target], edge.port);
        }
        for (std::vector<int>& ins : _ins) {
            std::stable_sort(ins.begin(), ins.end(), [this](int a, int b) {
                const Edge& ea = _layered[a];
                const Edge& eb = _layered[b];
                if (ea.port != eb.port) {
                    return ea.port < eb.port;
                }

                return ea.source < eb.source;
            });
        }

        _layers.assign(layerCount, std::vector<int>());
        _fixed.assign(layerCount, false);
        _edgesInto.assign(layerCount, std::vector<const Edge*>());
        for (const Edge& edge : _layered) {
            _edgesInto[_vertices[edge.target].layer].push_back(&edge);
        }
    }

    void
    Block::initialOrder()
    {
        const int count = (int)_nodes.size();
        std::vector<int> starts;
        std::vector<std::pair<int, int>> pinned;
        for (int i = 0; i < count; ++i) {
            if (_rightRank[_nodes[i]] >= 0) {
                pinned.emplace_back(_rightRank[_nodes[i]], i);
            }
        }
        std::sort(pinned.begin(), pinned.end());
        for (const std::pair<int, int>& entry : pinned) {
            starts.push_back(entry.second);
        }
        for (int i = 0; i < count; ++i) {
            if ((_realLayer[i] == 0) && (_rightRank[_nodes[i]] < 0)) {
                starts.push_back(i);
            }
        }
        for (int i = 0; i < (int)_vertices.size(); ++i) {
            starts.push_back(i);
        }

        // Depth first from the sinks, each node's inputs in port order.
        std::vector<bool> visited(_vertices.size(), false);
        std::vector<std::pair<int, std::size_t>> stack;
        for (int start : starts) {
            if (visited[start]) {
                continue;
            }
            visited[start] = true;
            _layers[_vertices[start].layer].push_back(start);
            stack.emplace_back(start, 0);
            while (!stack.empty()) {
                std::pair<int, std::size_t>& frame = stack.back();
                const std::vector<int>& ins = _ins[frame.first];
                if (frame.second >= ins.size()) {
                    stack.pop_back();
                    continue;
                }
                const int source = _layered[ins[frame.second]].source;
                ++frame.second;
                if (!visited[source]) {
                    visited[source] = true;
                    _layers[_vertices[source].layer].push_back(source);
                    stack.emplace_back(source, 0);
                }
            }
        }

        for (std::size_t l = 0; l < _layers.size(); ++l) {
            std::vector<int>& layer = _layers[l];
            bool anyLeft = false;
            bool anyRight = false;
            for (int v : layer) {
                const int node = _vertices[v].node;
                anyLeft = anyLeft || ((node >= 0) && (_leftRank[node] >= 0));
                anyRight = anyRight || ((node >= 0) && (_rightRank[node] >= 0));
            }
            if (anyLeft) {
                std::stable_sort(layer.begin(), layer.end(), [this](int a, int b) {
                    const int ra = (_vertices[a].node >= 0) ? _leftRank[_vertices[a].node] : -1;
                    const int rb = (_vertices[b].node >= 0) ? _leftRank[_vertices[b].node] : -1;
                    if ((ra < 0) != (rb < 0)) {
                        return rb < 0;
                    }

                    return ra < rb;
                });
            }
            _fixed[l] = anyLeft || anyRight;
        }
    }

    void
    Block::sortLayer(int layer,
                     bool byTargets,
                     std::vector<int>* positionsOut)
    {
        std::vector<int>& pos = *positionsOut;
        std::vector<int>& order = _layers[layer];
        std::vector<std::pair<double, int>> keys;
        keys.reserve(order.size());
        for (int v : order) {
            double sum = 0.;
            int n = 0;
            if (byTargets) {
                for (int e : _outs[v]) {
                    const Edge& edge = _layered[e];
                    sum += pos[edge.target] + (edge.port + 1.) / (_maxPort[edge.target] + 2.);
                    ++n;
                }
            } else {
                for (int e : _ins[v]) {
                    sum += pos[_layered[e].source];
                    ++n;
                }
            }
            keys.emplace_back((n > 0) ? (sum / n) : (double)pos[v], pos[v]);
        }
        std::vector<int> index(order.size());
        for (std::size_t i = 0; i < index.size(); ++i) {
            index[i] = (int)i;
        }
        std::stable_sort(index.begin(), index.end(), [&keys](int a, int b) {
            return keys[a] < keys[b];
        });
        std::vector<int> sorted;
        sorted.reserve(order.size());
        for (int i : index) {
            sorted.push_back(order[i]);
        }
        order.swap(sorted);
        for (std::size_t i = 0; i < order.size(); ++i) {
            pos[order[i]] = (int)i;
        }
    }

    void
    Block::reduceCrossings()
    {
        const int layerCount = (int)_layers.size();
        std::vector<std::vector<int>> best = _layers;
        std::vector<int> sweepPos = positions();
        int bestCrossings = totalCrossings(sweepPos);
        for (int sweep = 0; (sweep < kMaxSweeps) && (bestCrossings > 0); ++sweep) {
            if ((sweep % 2) == 0) {
                for (int l = 1; l < layerCount; ++l) {
                    if (!_fixed[l]) {
                        sortLayer(l, true, &sweepPos);
                    }
                }
            } else {
                for (int l = layerCount - 2; l >= 0; --l) {
                    if (!_fixed[l]) {
                        sortLayer(l, false, &sweepPos);
                    }
                }
            }
            const int crossingCount = totalCrossings(sweepPos);
            if (crossingCount < bestCrossings) {
                bestCrossings = crossingCount;
                best = _layers;
            }
        }
        _layers = best;

        std::vector<int> pos = positions();
        bool improved = true;
        for (int pass = 0; improved && (pass < kMaxSwapPasses) && (bestCrossings > 0); ++pass) {
            improved = false;
            for (int l = 0; l < layerCount; ++l) {
                if (_fixed[l]) {
                    continue;
                }
                std::vector<int>& order = _layers[l];
                for (std::size_t i = 0; i + 1 < order.size(); ++i) {
                    const int before = swapCrossings(order[i], order[i + 1], pos);
                    std::swap(order[i], order[i + 1]);
                    pos[order[i]] = (int)i;
                    pos[order[i + 1]] = (int)i + 1;
                    const int after = swapCrossings(order[i], order[i + 1], pos);
                    if (after < before) {
                        bestCrossings -= before - after;
                        improved = true;
                    } else {
                        std::swap(order[i], order[i + 1]);
                        pos[order[i]] = (int)i;
                        pos[order[i + 1]] = (int)i + 1;
                    }
                }
            }
        }
    }

    double
    Block::place(double top,
                 int blockIndex,
                 const std::vector<double>& right,
                 Result* result) const
    {
        const int layerCount = (int)_layers.size();
        std::vector<double> y(_vertices.size(), top);
        double bottom = top;
        for (int l = 0; l < layerCount; ++l) {
            double cursor = top;
            for (int v : _layers[l]) {
                double wanted = cursor;
                if (!_outs[v].empty()) {
                    double sum = 0.;
                    for (int e : _outs[v]) {
                        sum += y[_layered[e].target];
                    }
                    wanted = sum / (double)_outs[v].size();
                }
                y[v] = std::max(wanted, cursor);
                // Wires are drawn straight, so the dummy of a long edge keeps the order but needs no room.
                const bool dummy = _vertices[v].node < 0;
                cursor = y[v] + _vertices[v].height + (dummy ? 0. : _input.rowGap);
                bottom = std::max(bottom, y[v] + _vertices[v].height);
            }
        }

        for (std::size_t i = 0; i < _vertices.size(); ++i) {
            const Vertex& v = _vertices[i];
            if (v.node < 0) {
                continue;
            }
            result->x[v.node] = right[v.layer] - v.width;
            result->y[v.node] = y[i];
            result->layer[v.node] = v.layer;
            result->block[v.node] = blockIndex;
        }

        return bottom;
    }

    // Reverses the edges a depth-first walk finds closing a cycle.
    std::vector<Edge>
    acyclic(int count,
            const std::vector<Edge>& edges)
    {
        std::vector<std::vector<int>> outs(count);
        for (std::size_t e = 0; e < edges.size(); ++e) {
            outs[edges[e].source].push_back((int)e);
        }
        std::vector<Edge> ret = edges;
        std::vector<int> state(count, 0);
        std::vector<std::pair<int, std::size_t>> stack;
        for (int start = 0; start < count; ++start) {
            if (state[start] != 0) {
                continue;
            }
            state[start] = 1;
            stack.emplace_back(start, 0);
            while (!stack.empty()) {
                std::pair<int, std::size_t>& frame = stack.back();
                if (frame.second >= outs[frame.first].size()) {
                    state[frame.first] = 2;
                    stack.pop_back();
                    continue;
                }
                const int e = outs[frame.first][frame.second];
                ++frame.second;
                const int target = edges[e].target;
                if (state[target] == 1) {
                    ret[e].source = edges[e].target;
                    ret[e].target = edges[e].source;
                    ret[e].port = 0;
                } else if (state[target] == 0) {
                    state[target] = 1;
                    stack.emplace_back(target, 0);
                }
            }
        }

        return ret;
    }

} // anonymous namespace

Result
layout(const Input& input)
{
    const int count = (int)std::min(input.widths.size(), input.heights.size());
    Result result;
    result.x.assign(count, input.anchorX);
    result.y.assign(count, input.anchorY);
    result.layer.assign(count, 0);
    result.block.assign(count, 0);
    if (count == 0) {
        return result;
    }

    std::vector<int> rightRank(count, -1);
    std::vector<int> leftRank(count, -1);
    bool anyRight = false;
    for (std::size_t i = 0; i < input.pinnedRight.size(); ++i) {
        const int node = input.pinnedRight[i];
        if ((node >= 0) && (node < count) && (rightRank[node] < 0)) {
            rightRank[node] = (int)i;
            anyRight = true;
        }
    }
    for (std::size_t i = 0; i < input.pinnedLeft.size(); ++i) {
        const int node = input.pinnedLeft[i];
        if ((node >= 0) && (node < count) && (rightRank[node] < 0) && (leftRank[node] < 0)) {
            leftRank[node] = (int)i;
        }
    }

    std::vector<Edge> edges;
    for (const Edge& edge : input.edges) {
        if ((edge.source < 0) || (edge.source >= count) || (edge.target < 0) || (edge.target >= count) || (edge.source == edge.target)) {
            continue;
        }
        if ((rightRank[edge.source] >= 0) || (leftRank[edge.target] >= 0)) {
            continue;
        }
        edges.push_back(edge);
    }

    std::vector<int> block(count, anyRight ? 1 : 0);
    if (anyRight) {
        std::vector<std::vector<int>> ins(count);
        for (const Edge& edge : edges) {
            ins[edge.target].push_back(edge.source);
        }
        std::deque<int> queue;
        for (int i = 0; i < count; ++i) {
            if ((rightRank[i] >= 0) || (leftRank[i] >= 0)) {
                block[i] = 0;
            }
            if (rightRank[i] >= 0) {
                queue.push_back(i);
            }
        }
        while (!queue.empty()) {
            const int v = queue.front();
            queue.pop_front();
            for (int s : ins[v]) {
                if (block[s] != 0) {
                    block[s] = 0;
                    queue.push_back(s);
                }
            }
        }
    }
    edges = acyclic(count, edges);

    std::vector<int> nodesOf[2];
    std::vector<Edge> edgesOf[2];
    for (int i = 0; i < count; ++i) {
        nodesOf[block[i]].push_back(i);
    }
    for (const Edge& edge : edges) {
        if (block[edge.source] == block[edge.target]) {
            edgesOf[block[edge.source]].push_back(edge);
        }
    }
    std::unique_ptr<Block> blocks[2];
    for (int b = 0; b < 2; ++b) {
        if (!nodesOf[b].empty()) {
            blocks[b].reset(new Block(input, nodesOf[b], edgesOf[b], leftRank, rightRank));
        }
    }

    // Edges between the blocks only run from the main block into the other, so the other is
    // layered first and every main-block source of one is held left of the node it feeds.
    std::vector<int> minLayer(count, 0);
    if (blocks[1]) {
        blocks[1]->assignLayers(minLayer);
        for (const Edge& edge : edges) {
            if ((block[edge.source] == 0) && (block[edge.target] == 1)) {
                minLayer[edge.source] = std::max(minLayer[edge.source], blocks[1]->layerOfNode(edge.target) + 1);
            }
        }
    }
    if (blocks[0]) {
        blocks[0]->assignLayers(minLayer);
    }

    int layerCount = 0;
    for (int b = 0; b < 2; ++b) {
        if (blocks[b]) {
            blocks[b]->arrange();
            layerCount = std::max(layerCount, blocks[b]->layerCount());
        }
    }
    // Both blocks share the columns, so a wire between them still runs left to right.
    std::vector<double> right(layerCount, input.anchorX);
    for (int l = 1; l < layerCount; ++l) {
        double width = 0.;
        for (int b = 0; b < 2; ++b) {
            if (blocks[b] && (l - 1 < blocks[b]->layerCount())) {
                width = std::max(width, blocks[b]->layerWidth(l - 1));
            }
        }
        right[l] = right[l - 1] - width - input.columnGap;
    }

    double top = input.anchorY;
    bool placedAny = false;
    for (int b = 0; b < 2; ++b) {
        if (!blocks[b]) {
            continue;
        }
        if (placedAny) {
            top += input.blockGap;
        }
        top = blocks[b]->place(top, b, right, &result);
        result.crossings += blocks[b]->crossingCount();
        placedAny = true;
    }

    return result;
}

int
crossings(const std::vector<std::vector<int>>& layers,
          const std::vector<Edge>& edges)
{
    int maxId = -1;
    for (const std::vector<int>& layer : layers) {
        for (int v : layer) {
            maxId = std::max(maxId, v);
        }
    }
    if (maxId < 0) {
        return 0;
    }
    std::vector<int> pos(maxId + 1, 0);
    std::vector<int> layerOf(maxId + 1, -1);
    for (std::size_t l = 0; l < layers.size(); ++l) {
        for (std::size_t i = 0; i < layers[l].size(); ++i) {
            const int v = layers[l][i];
            if (v >= 0) {
                pos[v] = (int)i;
                layerOf[v] = (int)l;
            }
        }
    }
    std::vector<std::vector<const Edge*>> byLayer(layers.size());
    for (const Edge& edge : edges) {
        if ((edge.source < 0) || (edge.source > maxId) || (edge.target < 0) || (edge.target > maxId)) {
            continue;
        }
        const int targetLayer = layerOf[edge.target];
        if ((targetLayer >= 0) && (layerOf[edge.source] == targetLayer + 1)) {
            byLayer[targetLayer].push_back(&edge);
        }
    }
    int total = 0;
    for (const std::vector<const Edge*>& group : byLayer) {
        total += countCrossings(group, pos);
    }

    return total;
}

} // namespace NetworkLayout

NATRON_NAMESPACE_EXIT
