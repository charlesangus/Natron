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

#include "Global/Macros.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <list>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/RotoWorkCounters.h"

#include "Serialization/RotoSerialization.h"

NATRON_NAMESPACE_USING

namespace {

struct Snapshot {
    unsigned long long values[RotoWorkCounters::eCounterCount];
    std::chrono::steady_clock::time_point when;

    static Snapshot take()
    {
        Snapshot s;
        for (int i = 0; i < RotoWorkCounters::eCounterCount; ++i) {
            s.values[i] = RotoWorkCounters::get((RotoWorkCounters::CounterEnum)i);
        }
        s.when = std::chrono::steady_clock::now();

        return s;
    }
};

const char*
counterLabel(int counter)
{
    switch (counter) {
    case RotoWorkCounters::eCounterTreeRefreshes:
        return "treeRefresh";
    case RotoWorkCounters::eCounterNodesConnectionRefreshes:
        return "connRefresh";
    case RotoWorkCounters::eCounterLayerItemListCopies:
        return "listCopies";
    case RotoWorkCounters::eCounterLayerItemsCopied:
        return "itemsCopied";
    case RotoWorkCounters::eCounterPreviousItemLookups:
        return "prevLookups";
    case RotoWorkCounters::eCounterPreviousItemsVisited:
        return "prevVisited";
    case RotoWorkCounters::eCounterItemByNameCalls:
        return "byNameCalls";
    case RotoWorkCounters::eCounterProxyKnobStateRefreshes:
        return "proxyRefresh";
    case RotoWorkCounters::eCounterTransformKnobTieRefreshes:
        return "tieRefresh";
    case RotoWorkCounters::eCounterItemMirrors:
        return "mirrors";
    case RotoWorkCounters::eCounterProxyShows:
        return "proxyShows";
    case RotoWorkCounters::eCounterPaintTreeFullFanOuts:
        return "fullFanOuts";
    case RotoWorkCounters::eCounterPaintTreeItemFanOuts:
        return "itemFanOuts";
    case RotoWorkCounters::eCounterPaintTreeNodesMarked:
        return "treeMarked";
    case RotoWorkCounters::eCounterPaintTreeNodeRehashes:
        return "treeRehashes";
    default:
        return "?";
    }
}

struct BlockGrowth {
    unsigned long long values[RotoWorkCounters::eCounterCount];
};

// The lookup RotoDrawableItem::findPreviousInHierarchy() made by copying each layer's list, kept
// to check the one that walks the list in place.
RotoDrawableItem*
referencePreviousOfItemInLayer(RotoLayer* layer,
                               RotoItem* item)
{
    std::list<RotoItemPtr> layerItems = layer->getItems_mt_safe();

    if (layerItems.empty()) {
        return 0;
    }
    std::list<RotoItemPtr>::iterator found = layerItems.end();
    if (item) {
        for (std::list<RotoItemPtr>::iterator it = layerItems.begin(); it != layerItems.end(); ++it) {
            if (it->get() == item) {
                found = it;
                break;
            }
        }
    }

    if (found != layerItems.end()) {
        ++found;
        for (; found != layerItems.end(); ++found) {
            RotoDrawableItem* isDrawable = dynamic_cast<RotoDrawableItem*>(found->get());
            if (isDrawable) {
                return isDrawable;
            }
            RotoLayer* isLayer = dynamic_cast<RotoLayer*>(found->get());
            if (isLayer) {
                RotoDrawableItem* si = referencePreviousOfItemInLayer(isLayer, 0);
                if (si) {
                    return si;
                }
            }
        }
    }

    {
        RotoCurveContextPtr context = layer->getContext();
        NodePtr host = context ? context->getNode() : NodePtr();
        EffectInstancePtr hostEffect = host ? host->getEffectInstance() : EffectInstancePtr();
        if (hostEffect && hostEffect->isPaintTreeRoot(*layer)) {
            return 0;
        }
    }

    RotoLayerPtr parentLayer = layer->getParentLayer();
    if (!parentLayer) {
        return 0;
    }

    return referencePreviousOfItemInLayer(parentLayer.get(), layer);
}

RotoDrawableItem*
referencePreviousInHierarchy(RotoDrawableItem* item)
{
    RotoLayerPtr layer = item->getParentLayer();

    return layer ? referencePreviousOfItemInLayer(layer.get(), item) : 0;
}

unsigned long long
growth(const Snapshot& before,
       const Snapshot& after,
       RotoWorkCounters::CounterEnum counter)
{
    return after.values[counter] - before.values[counter];
}

// The item names of layer and below, depth first, with a layer's items in brackets.
std::string
describeTree(const RotoLayerPtr& layer)
{
    std::string text = layer->getScriptName() + "[";
    const std::list<RotoItemPtr>& items = layer->getItems();
    for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
        text += isLayer ? describeTree(isLayer) : (*it)->getScriptName();
        text += " ";
    }

    return text + "]";
}

std::string
describeSelection(const RotoContextPtr& context)
{
    std::string text;
    const std::list<RotoItemPtr> selected = context->getSelectedItems();
    for (std::list<RotoItemPtr>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        text += (*it)->getScriptName() + " ";
    }

    return text;
}

typedef std::map<const Node*, std::string> NodeNames;

std::string
describeInputs(const NodePtr& node,
               const NodeNames& names)
{
    std::string text;
    for (int i = 0; i < node->getNInputs(); ++i) {
        NodePtr input = node->getInput(i);
        if (!input) {
            text += " -";
            continue;
        }
        NodeNames::const_iterator found = names.find(input.get());
        text += " " + ((found != names.end()) ? found->second : ("ext:" + input->getPluginID()));
    }

    return text;
}

// Every input of every render node of the context's items and of its global Merge chain, the
// nodes named after their item so that two contexts built alike compare equal.
std::vector<std::string>
describeWiring(const RotoContextPtr& context)
{
    const std::list<RotoDrawableItemPtr> items = context->getCurvesByRenderOrder(false);
    std::vector<std::pair<std::string, NodePtr>> nodes;
    for (std::list<RotoDrawableItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        const std::string name = (*it)->getScriptName();
        nodes.push_back(std::make_pair(name + "/merge", (*it)->getMergeNode()));
        nodes.push_back(std::make_pair(name + "/effect", (*it)->getEffectNode()));
        nodes.push_back(std::make_pair(name + "/timeOffset", (*it)->getTimeOffsetNode()));
        nodes.push_back(std::make_pair(name + "/frameHold", (*it)->getFrameHoldNode()));
    }
    const NodesList chain = context->getRotoPaintMergeChain(items);
    int index = 0;
    for (NodesList::const_iterator it = chain.begin(); it != chain.end(); ++it, ++index) {
        nodes.push_back(std::make_pair("global" + std::to_string(index), *it));
    }
    NodeNames names;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].second) {
            names[nodes[i].second.get()] = nodes[i].first;
        }
    }
    std::vector<std::string> lines;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].second) {
            lines.push_back(nodes[i].first + ":" + describeInputs(nodes[i].second, names));
        }
    }

    return lines;
}

// The wiring left by the context's own refreshes, then expected unchanged by a full refresh.
void
expectWiringMatchesFullRefresh(const RotoContextPtr& context,
                               const char* when)
{
    const std::vector<std::string> wiring = describeWiring(context);
    context->refreshRotoPaintTree();
    const std::vector<std::string> full = describeWiring(context);
    ASSERT_EQ(full.size(), wiring.size()) << when;
    for (std::size_t i = 0; i < full.size(); ++i) {
        EXPECT_EQ(full[i], wiring[i]) << when;
    }
}

void
collectDrawables(const RotoLayerPtr& layer,
                 std::vector<RotoDrawableItemPtr>* drawables)
{
    const std::list<RotoItemPtr>& items = layer->getItems();
    for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        RotoDrawableItemPtr isDrawable = std::dynamic_pointer_cast<RotoDrawableItem>(*it);
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
        if (isDrawable) {
            drawables->push_back(isDrawable);
        } else if (isLayer) {
            collectDrawables(isLayer, drawables);
        }
    }
}

} // namespace

// Prints, per block of shapes, the counters' growth and the wall time.
class RotoShapeCreationScalingTest
    : public BaseTest {
protected:
    static constexpr int kShapes = 200;
    static constexpr int kBlock = 20;

    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);

        _node = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
        ASSERT_NE(_node, nullptr);
        _context = _node->getRotoContext();
        ASSERT_NE(_context, nullptr);
        _time = _context->getTimelineCurrentTime();
    }

    void TearDown() OVERRIDE
    {
        _shapes.clear();
        _items.clear();
        _otherNodes.clear();
        _context.reset();
        _node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void printHeader(const char* title) const
    {
        std::printf("RotoShapeCreationScaling %s\n  %6s %9s", title, "shapes", "ms");
        for (int i = 0; i < RotoWorkCounters::eCounterCount; ++i) {
            std::printf(" %12s", counterLabel(i));
        }
        std::printf("\n");
    }

    void printRow(int shapes, const Snapshot& before, const Snapshot& after) const
    {
        const double ms = std::chrono::duration<double, std::milli>(after.when - before.when).count();
        std::printf("  %6d %9.2f", shapes, ms);
        for (int i = 0; i < RotoWorkCounters::eCounterCount; ++i) {
            std::printf(" %12llu", after.values[i] - before.values[i]);
        }
        std::printf("\n");
        std::fflush(stdout);
    }

    BezierPtr addSquare(int index)
    {
        return addSquareTo(_context, index);
    }

    BezierPtr addSquareTo(const RotoContextPtr& context,
                          int index) const
    {
        const double x = 5. + 40. * (index % 25);
        const double y = 995. - 40. * (index / 25);

        return context->makeSquare(x, y, 30., _time);
    }

    RotoContextPtr addRotoNode()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
        if (!node) {
            return RotoContextPtr();
        }
        _otherNodes.push_back(node);

        return node->getRotoContext();
    }

    // base gets Beziers, strokes and nested layers, built by inserts at the top and the bottom
    // of layers, moves across layers and removals, including of a layer's first item.
    bool buildMixedTree(const RotoContextPtr& context) const
    {
        RotoLayerPtr base = context->getBaseLayer();
        if (!base) {
            return false;
        }
        std::vector<BezierPtr> squares;
        std::vector<RotoStrokeItemPtr> strokes;
        std::vector<RotoLayerPtr> layers;
        for (int i = 0; i < 8; ++i) {
            context->clearSelection(RotoItem::eSelectionReasonOther);
            squares.push_back(addSquareTo(context, i));
            context->clearSelection(RotoItem::eSelectionReasonOther);
            strokes.push_back(context->makeStroke(eRotoStrokeTypeSolid, "stroke", false));
            if (i % 3 == 0) {
                context->clearSelection(RotoItem::eSelectionReasonOther);
                layers.push_back(context->addLayer());
            }
            if (!squares.back() || !strokes.back() || (layers.empty() || !layers.back())) {
                return false;
            }
        }
        layers[0]->insertItem(squares[1], 0);
        layers[0]->insertItem(strokes[1], 0);
        layers[0]->addItem(squares[2]);
        layers[1]->addItem(squares[3]);
        layers[0]->insertItem(layers[1], 2);
        layers[1]->addItem(strokes[3]);
        layers[2]->insertItem(squares[6], 0);
        layers[2]->insertItem(strokes[6], 0);
        layers[1]->insertItem(layers[2], 1);
        base->addItem(squares[7]);
        base->addItem(strokes[7]);
        base->insertItem(squares[4], 0);
        layers[1]->insertItem(strokes[4], 0);
        context->removeItem(strokes[1]);
        context->removeItem(squares[0]);
        context->removeItem(strokes[7]);
        layers[2]->insertItem(squares[5], 0);

        return true;
    }

    // Adds count Beziers, one row per block of kBlock.
    bool addShapes(int count)
    {
        Snapshot before = Snapshot::take();
        for (int i = 0; i < count; ++i) {
            BezierPtr shape = addSquare((int)_shapes.size());
            if (!shape) {
                return false;
            }
            _shapes.push_back(shape);
            _items.push_back(shape);
            readRenderedHashes();
            if (_shapes.size() % kBlock == 0) {
                const Snapshot after = Snapshot::take();
                printRow((int)_shapes.size(), before, after);
                BlockGrowth growth;
                for (int c = 0; c < RotoWorkCounters::eCounterCount; ++c) {
                    growth.values[c] = after.values[c] - before.values[c];
                }
                _blocks.push_back(growth);
                before = Snapshot::take();
            }
        }

        return true;
    }

    // What a render of the node reads first: the hashes of the node and of its paint tree, which
    // is when the marks left by edits reach the tree.
    void readRenderedHashes() const
    {
        (void)_node->getContentHash();
        NodePtr bottom = _context->getRotoPaintBottomMergeNode();
        if (bottom) {
            (void)bottom->getContentHash();
        }
    }

    // The content hash of every node of the paint tree items, by node.
    std::map<const Node*, U64> itemNodeHashes() const
    {
        std::map<const Node*, U64> hashes;
        std::list<RotoDrawableItemPtr> items = _context->getCurvesByRenderOrder(false);
        for (std::list<RotoDrawableItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
            const NodePtr nodes[] = { (*it)->getEffectNode(), (*it)->getMergeNode(), (*it)->getTimeOffsetNode(), (*it)->getFrameHoldNode() };
            for (const NodePtr& node : nodes) {
                if (node) {
                    hashes[node.get()] = node->getContentHash();
                }
            }
        }

        return hashes;
    }

    // Whether any node of item has a hash other than the one in before.
    bool itemNodesChanged(const RotoDrawableItemPtr& item,
                          const std::map<const Node*, U64>& before) const
    {
        const NodePtr nodes[] = { item->getEffectNode(), item->getMergeNode(), item->getTimeOffsetNode(), item->getFrameHoldNode() };
        bool changed = false;
        for (const NodePtr& node : nodes) {
            if (node) {
                std::map<const Node*, U64>::const_iterator found = before.find(node.get());
                changed |= (found == before.end()) || (found->second != node->getContentHash());
            }
        }

        return changed;
    }

    // The last block of inserts costs at most twice the first.
    void expectFlatPerBlock(RotoWorkCounters::CounterEnum counter) const
    {
        ASSERT_GE(_blocks.size(), 2u);
        const unsigned long long first = _blocks.front().values[counter];
        const unsigned long long last = _blocks.back().values[counter];
        EXPECT_LE(last, 2 * std::max(first, 1ull)) << counterLabel(counter) << ": first block " << first << ", last block " << last;
    }

    // Per unit of per, the last block costs at most twice the first.
    void expectFlatPerUnit(RotoWorkCounters::CounterEnum counter,
                           RotoWorkCounters::CounterEnum per) const
    {
        ASSERT_GE(_blocks.size(), 2u);
        const double first = (double)_blocks.front().values[counter] / (double)std::max(_blocks.front().values[per], 1ull);
        const double last = (double)_blocks.back().values[counter] / (double)std::max(_blocks.back().values[per], 1ull);
        EXPECT_LE(last, 2. * std::max(first, 1.)) << counterLabel(counter) << " per " << counterLabel(per) << ": first block " << first << ", last block " << last;
    }

    BezierPtr addSquareInBase(int index)
    {
        _context->clearSelection(RotoItem::eSelectionReasonOther);

        return addSquare(index);
    }

    RotoLayerPtr addLayerInBase()
    {
        _context->clearSelection(RotoItem::eSelectionReasonOther);

        return _context->addLayer();
    }

    NodePtr _node;
    RotoContextPtr _context;
    std::vector<NodePtr> _otherNodes;
    std::vector<BlockGrowth> _blocks;
    std::vector<BezierPtr> _shapes;
    std::list<RotoItemPtr> _items;
    double _time = 0.;
};

TEST_F(RotoShapeCreationScalingTest, CreateIsLinear)
{
    printHeader("CreateIsLinear (counter growth per block of inserts)");
    ASSERT_TRUE(addShapes(kShapes));
    EXPECT_EQ((std::size_t)kShapes, _shapes.size());

    // An insert at the top of the base layer wires the new shape when its nodes are made and
    // once more in the one tree refresh; no other shape links to it.
    expectFlatPerUnit(RotoWorkCounters::eCounterPreviousItemsVisited, RotoWorkCounters::eCounterPreviousItemLookups);
    expectFlatPerBlock(RotoWorkCounters::eCounterItemByNameCalls);
    expectFlatPerBlock(RotoWorkCounters::eCounterNodesConnectionRefreshes);
    expectFlatPerBlock(RotoWorkCounters::eCounterLayerItemListCopies);
    // An insert marks and rehashes the nodes of the new shape and the few it is wired to, not
    // those of every shape.
    expectFlatPerBlock(RotoWorkCounters::eCounterPaintTreeNodesMarked);
    expectFlatPerBlock(RotoWorkCounters::eCounterPaintTreeNodeRehashes);
    for (std::size_t i = 0; i < _blocks.size(); ++i) {
        EXPECT_LE(_blocks[i].values[RotoWorkCounters::eCounterNodesConnectionRefreshes], 2ull * kBlock) << "block " << i;
        EXPECT_EQ((unsigned long long)kBlock, _blocks[i].values[RotoWorkCounters::eCounterTreeRefreshes]) << "block " << i;
    }
    expectWiringMatchesFullRefresh(_context, "after the inserts");
}

// A change of one shape still reaches its own nodes and the bottom of the tree, and a change of
// a layer reaches the nodes of every shape below it.
TEST_F(RotoShapeCreationScalingTest, ItemChangesMarkTheirNodes)
{
    ASSERT_TRUE(addShapes(kBlock));
    RotoLayerPtr layer = addLayerInBase();
    ASSERT_NE(layer, nullptr);
    std::vector<BezierPtr> layered;
    for (int i = 0; i < 3; ++i) {
        BezierPtr shape = addSquareInBase(kBlock + i);
        ASSERT_NE(shape, nullptr);
        layer->addItem(shape);
        layered.push_back(shape);
    }
    readRenderedHashes();

    NodePtr bottom = _context->getRotoPaintBottomMergeNode();
    ASSERT_NE(bottom, nullptr);
    std::map<const Node*, U64> before = itemNodeHashes();
    U64 bottomBefore = bottom->getContentHash();
    _shapes[5]->getOpacityKnob()->setValue(0.3);
    EXPECT_NE(bottomBefore, bottom->getContentHash());
    EXPECT_TRUE(itemNodesChanged(_shapes[5], before));
    EXPECT_FALSE(itemNodesChanged(_shapes[4], before));

    before = itemNodeHashes();
    bottomBefore = bottom->getContentHash();
    KnobDoublePtr translate;
    const std::list<KnobIPtr>& layerKnobs = layer->getKnobs();
    for (std::list<KnobIPtr>::const_iterator it = layerKnobs.begin(); !translate && it != layerKnobs.end(); ++it) {
        translate = std::dynamic_pointer_cast<KnobDouble>(*it);
    }
    ASSERT_NE(translate, nullptr);
    translate->setValue(translate->getValue() + 10.);
    EXPECT_NE(bottomBefore, bottom->getContentHash());
    for (std::size_t i = 0; i < layered.size(); ++i) {
        EXPECT_TRUE(itemNodesChanged(layered[i], before)) << "shape " << i << " in the moved layer";
    }

    before = itemNodeHashes();
    bottomBefore = bottom->getContentHash();
    layer->setGloballyActivated(false, false);
    EXPECT_NE(bottomBefore, bottom->getContentHash());
    for (std::size_t i = 0; i < layered.size(); ++i) {
        EXPECT_TRUE(itemNodesChanged(layered[i], before)) << "shape " << i << " in the deactivated layer";
    }
}

// A change of a knob mirroring the selected items reaches only the items it pushes into; any
// other knob of the node may be read by every node of the tree, so it reaches them all.
TEST_F(RotoShapeCreationScalingTest, HostKnobChangesReachTheTree)
{
    ASSERT_TRUE(addShapes(kBlock));
    readRenderedHashes();
    const std::size_t itemNodes = itemNodeHashes().size();
    ASSERT_GE(itemNodes, (std::size_t)kBlock);

    KnobIPtr proxy = _node->getKnobByName("opacity");
    ASSERT_NE(proxy, nullptr);
    ASSERT_TRUE(_context->isItemProxyKnob(proxy));
    unsigned long long fullBefore = RotoWorkCounters::get(RotoWorkCounters::eCounterPaintTreeFullFanOuts);
    _node->onKnobContentChanged(proxy.get());
    readRenderedHashes();
    EXPECT_EQ(fullBefore, RotoWorkCounters::get(RotoWorkCounters::eCounterPaintTreeFullFanOuts));

    KnobBoolPtr disabled = _node->getDisabledKnob();
    ASSERT_NE(disabled, nullptr);
    ASSERT_FALSE(_context->isItemProxyKnob(disabled.get()));
    fullBefore = RotoWorkCounters::get(RotoWorkCounters::eCounterPaintTreeFullFanOuts);
    const unsigned long long markedBefore = RotoWorkCounters::get(RotoWorkCounters::eCounterPaintTreeNodesMarked);
    _node->onKnobContentChanged(disabled.get());
    readRenderedHashes();
    EXPECT_LT(fullBefore, RotoWorkCounters::get(RotoWorkCounters::eCounterPaintTreeFullFanOuts));
    EXPECT_LE(markedBefore + itemNodes, RotoWorkCounters::get(RotoWorkCounters::eCounterPaintTreeNodesMarked));
}

TEST_F(RotoShapeCreationScalingTest, PreviousInHierarchyMatchesReference)
{
    // base: B0, L1[B1, L2[B2, stroke, B3], B4], empty layer, L3[L4[B5], B6], B7
    BezierPtr b0 = addSquareInBase(0);
    RotoLayerPtr l1 = addLayerInBase();
    BezierPtr b1 = addSquareInBase(1);
    RotoLayerPtr l2 = addLayerInBase();
    BezierPtr b2 = addSquareInBase(2);
    _context->clearSelection(RotoItem::eSelectionReasonOther);
    RotoStrokeItemPtr stroke = _context->makeStroke(eRotoStrokeTypeSolid, "stroke", false);
    BezierPtr b3 = addSquareInBase(3);
    BezierPtr b4 = addSquareInBase(4);
    RotoLayerPtr empty = addLayerInBase();
    RotoLayerPtr l3 = addLayerInBase();
    RotoLayerPtr l4 = addLayerInBase();
    BezierPtr b5 = addSquareInBase(5);
    BezierPtr b6 = addSquareInBase(6);
    BezierPtr b7 = addSquareInBase(7);
    ASSERT_TRUE(b0 && l1 && b1 && l2 && b2 && stroke && b3 && b4 && empty && l3 && l4 && b5 && b6 && b7);
    RotoLayerPtr base = _context->getBaseLayer();
    ASSERT_NE(base, nullptr);

    l2->addItem(b2);
    l2->addItem(stroke);
    l2->addItem(b3);
    l1->addItem(b1);
    l1->addItem(l2);
    l1->addItem(b4);
    l4->addItem(b5);
    l3->addItem(l4);
    l3->addItem(b6);
    base->addItem(b0);
    base->addItem(l1);
    base->addItem(empty);
    base->addItem(l3);
    base->addItem(b7);
    ASSERT_EQ(5u, base->getItems().size());

    std::vector<RotoDrawableItemPtr> drawables;
    collectDrawables(base, &drawables);
    ASSERT_EQ(9u, drawables.size());
    for (std::size_t i = 0; i < drawables.size(); ++i) {
        EXPECT_EQ(referencePreviousInHierarchy(drawables[i].get()), drawables[i]->findPreviousInHierarchy()) << drawables[i]->getScriptName();
    }

    // Moving items within and across layers keeps the lookup in step with the lists.
    l2->insertItem(b3, 0);
    base->insertItem(b6, 0);
    l1->removeItem(b4);
    l4->addItem(b4);
    drawables.clear();
    collectDrawables(base, &drawables);
    ASSERT_EQ(9u, drawables.size());
    for (std::size_t i = 0; i < drawables.size(); ++i) {
        EXPECT_EQ(referencePreviousInHierarchy(drawables[i].get()), drawables[i]->findPreviousInHierarchy()) << drawables[i]->getScriptName();
    }
}

TEST_F(RotoShapeCreationScalingTest, SelectAllIsLinear)
{
    ASSERT_TRUE(addShapes(kShapes));
    _context->clearSelection(RotoItem::eSelectionReasonOther);

    printHeader("SelectAllIsLinear (select all of N shapes)");
    unsigned long long firstShows = 0;
    for (int n = kBlock; n <= kShapes; n += kBlock) {
        std::list<RotoItemPtr> subset;
        std::list<RotoItemPtr>::const_iterator it = _items.begin();
        for (int i = 0; i < n; ++i, ++it) {
            subset.push_back(*it);
        }
        const Snapshot before = Snapshot::take();
        _context->select(subset, RotoItem::eSelectionReasonSettingsPanel);
        const Snapshot after = Snapshot::take();
        printRow(n, before, after);
        EXPECT_EQ(1ull, after.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes] - before.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes]) << n << " shapes";
        EXPECT_EQ(1ull, after.values[RotoWorkCounters::eCounterTransformKnobTieRefreshes] - before.values[RotoWorkCounters::eCounterTransformKnobTieRefreshes]) << n << " shapes";
        // The node's item knobs are made to show the last shape only: the others' shows would
        // all be replaced by its own.
        EXPECT_EQ(1ull, after.values[RotoWorkCounters::eCounterItemMirrors] - before.values[RotoWorkCounters::eCounterItemMirrors]) << n << " shapes";
        const unsigned long long shows = after.values[RotoWorkCounters::eCounterProxyShows] - before.values[RotoWorkCounters::eCounterProxyShows];
        if (n == kBlock) {
            firstShows = shows;
        }
        EXPECT_LE(shows, 2 * std::max(firstShows, 1ull)) << n << " shapes";
        EXPECT_EQ((std::size_t)n, _context->getSelectedItems().size());
        _context->clearSelection(RotoItem::eSelectionReasonOther);
    }
}

// Selecting many items at once leaves the node's item knobs showing and following the last one,
// with edits on them reaching every item selected, as selecting them one by one would.
TEST_F(RotoShapeCreationScalingTest, SelectManyShowsTheLastItem)
{
    // base: L1[B1, B2], B3, B4
    RotoLayerPtr l1 = addLayerInBase();
    BezierPtr b1 = addSquareInBase(1);
    BezierPtr b2 = addSquareInBase(2);
    BezierPtr b3 = addSquareInBase(3);
    BezierPtr b4 = addSquareInBase(4);
    ASSERT_TRUE(l1 && b1 && b2 && b3 && b4);
    RotoLayerPtr base = _context->getBaseLayer();
    ASSERT_NE(base, nullptr);
    l1->addItem(b1);
    l1->addItem(b2);
    base->addItem(l1);
    b1->getOpacityKnob()->setValue(0.1);
    b2->getOpacityKnob()->setValue(0.2);
    b3->getOpacityKnob()->setValue(0.3);
    b4->getOpacityKnob()->setValue(0.4);
    KnobDoublePtr shown = std::dynamic_pointer_cast<KnobDouble>(_node->getKnobByName("opacity"));
    ASSERT_NE(shown, nullptr);

    _context->clearSelection(RotoItem::eSelectionReasonOther);
    _context->select(std::list<RotoItemPtr> { b3, b4 }, RotoItem::eSelectionReasonSettingsPanel);
    EXPECT_DOUBLE_EQ(0.4, shown->getValue());
    // Only the shown item's own edits reach the node's knob.
    b3->getOpacityKnob()->setValue(0.35);
    EXPECT_DOUBLE_EQ(0.4, shown->getValue());
    b4->getOpacityKnob()->setValue(0.45);
    EXPECT_DOUBLE_EQ(0.45, shown->getValue());
    shown->setValue(0.5);
    EXPECT_DOUBLE_EQ(0.5, b3->getOpacityKnob()->getValue());
    EXPECT_DOUBLE_EQ(0.5, b4->getOpacityKnob()->getValue());
    EXPECT_DOUBLE_EQ(0.1, b1->getOpacityKnob()->getValue());

    // A layer's children are shown in turn, the last of them staying.
    _context->clearSelection(RotoItem::eSelectionReasonOther);
    const unsigned long long mirrorsBefore = RotoWorkCounters::itemMirrors();
    _context->select(l1, RotoItem::eSelectionReasonSettingsPanel);
    EXPECT_EQ(1ull, RotoWorkCounters::itemMirrors() - mirrorsBefore);
    EXPECT_DOUBLE_EQ(0.2, shown->getValue());
    b2->getOpacityKnob()->setValue(0.25);
    EXPECT_DOUBLE_EQ(0.25, shown->getValue());
    _context->clearSelection(RotoItem::eSelectionReasonOther);
}

TEST_F(RotoShapeCreationScalingTest, LayeredSelection)
{
    // base: L1[B1, B2], B3
    RotoLayerPtr l1 = addLayerInBase();
    BezierPtr b1 = addSquareInBase(1);
    BezierPtr b2 = addSquareInBase(2);
    BezierPtr b3 = addSquareInBase(3);
    ASSERT_TRUE(l1 && b1 && b2 && b3);
    RotoLayerPtr base = _context->getBaseLayer();
    ASSERT_NE(base, nullptr);
    l1->addItem(b1);
    l1->addItem(b2);
    base->addItem(l1);
    base->addItem(b3);
    KnobIPtr opacity = _node->getKnobByName("opacity");
    ASSERT_NE(opacity, nullptr);
    ASSERT_TRUE(_context->isItemProxyKnob(opacity));

    _context->clearSelection(RotoItem::eSelectionReasonOther);
    EXPECT_FALSE(opacity->isEnabled(0));

    Snapshot before = Snapshot::take();
    _context->select(std::list<RotoItemPtr> { l1, b3 }, RotoItem::eSelectionReasonOther);
    Snapshot after = Snapshot::take();
    // A layer's children are selected before it.
    EXPECT_EQ((std::list<RotoItemPtr> { b1, b2, l1, b3 }), _context->getSelectedItems());
    EXPECT_EQ((std::list<RotoItemPtr> { b1, b2 }), _context->getItemsSelectedThroughLayer());
    EXPECT_TRUE(opacity->isEnabled(0));
    EXPECT_EQ(1ull, after.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes] - before.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes]);
    EXPECT_EQ(1ull, after.values[RotoWorkCounters::eCounterTransformKnobTieRefreshes] - before.values[RotoWorkCounters::eCounterTransformKnobTieRefreshes]);

    // Selecting what is already selected changes nothing and refreshes nothing.
    before = Snapshot::take();
    _context->select(b1, RotoItem::eSelectionReasonOther);
    after = Snapshot::take();
    EXPECT_EQ((std::list<RotoItemPtr> { b1, b2, l1, b3 }), _context->getSelectedItems());
    EXPECT_EQ(0ull, after.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes] - before.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes]);

    before = Snapshot::take();
    _context->deselect(l1, RotoItem::eSelectionReasonOther);
    after = Snapshot::take();
    EXPECT_EQ((std::list<RotoItemPtr> { b3 }), _context->getSelectedItems());
    EXPECT_TRUE(_context->getItemsSelectedThroughLayer().empty());
    EXPECT_TRUE(opacity->isEnabled(0));
    EXPECT_EQ(1ull, after.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes] - before.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes]);
    EXPECT_EQ(1ull, after.values[RotoWorkCounters::eCounterTransformKnobTieRefreshes] - before.values[RotoWorkCounters::eCounterTransformKnobTieRefreshes]);

    _context->selectFromLayer(b1, RotoItem::eSelectionReasonOther);
    EXPECT_EQ((std::list<RotoItemPtr> { b3, b1 }), _context->getSelectedItems());
    EXPECT_EQ((std::list<RotoItemPtr> { b1 }), _context->getItemsSelectedThroughLayer());

    before = Snapshot::take();
    _context->clearSelection(RotoItem::eSelectionReasonOther);
    after = Snapshot::take();
    EXPECT_TRUE(_context->getSelectedItems().empty());
    EXPECT_TRUE(_context->getItemsSelectedThroughLayer().empty());
    EXPECT_FALSE(opacity->isEnabled(0));
    EXPECT_EQ(1ull, after.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes] - before.values[RotoWorkCounters::eCounterProxyKnobStateRefreshes]);
    EXPECT_EQ(1ull, after.values[RotoWorkCounters::eCounterTransformKnobTieRefreshes] - before.values[RotoWorkCounters::eCounterTransformKnobTieRefreshes]);
}

TEST_F(RotoShapeCreationScalingTest, DeleteIsLinear)
{
    ASSERT_TRUE(addShapes(kShapes));
    _context->clearSelection(RotoItem::eSelectionReasonOther);
    _blocks.clear();

    printHeader("DeleteIsLinear (delete the first N/2 shapes, one removeItems call per 10)");
    const int perCall = 10;
    for (int done = 0; done < kShapes / 2; done += perCall) {
        std::list<RotoItemPtr> batch;
        for (int i = done; i < done + perCall; ++i) {
            batch.push_back(_shapes[i]);
        }
        const Snapshot before = Snapshot::take();
        _context->removeItems(batch, RotoItem::eSelectionReasonSettingsPanel);
        const Snapshot after = Snapshot::take();
        printRow(done + perCall, before, after);
        BlockGrowth block;
        for (int c = 0; c < RotoWorkCounters::eCounterCount; ++c) {
            block.values[c] = after.values[c] - before.values[c];
        }
        _blocks.push_back(block);
        EXPECT_EQ(1ull, growth(before, after, RotoWorkCounters::eCounterTreeRefreshes)) << done + perCall << " deleted";
        EXPECT_LE(growth(before, after, RotoWorkCounters::eCounterNodesConnectionRefreshes), 2ull * perCall) << done + perCall << " deleted";
    }
    expectFlatPerBlock(RotoWorkCounters::eCounterNodesConnectionRefreshes);
    expectFlatPerBlock(RotoWorkCounters::eCounterPreviousItemsVisited);
    expectFlatPerBlock(RotoWorkCounters::eCounterLayerItemsCopied);
    EXPECT_EQ((std::size_t)(kShapes - kShapes / 2), _context->getBaseLayer()->getItems().size());
    expectWiringMatchesFullRefresh(_context, "after the deletes");
}

TEST_F(RotoShapeCreationScalingTest, MixedBezierAndStroke)
{
    printHeader("MixedBezierAndStroke (a stroke after every Bezier)");
    const int pairs = 40;
    Snapshot before = Snapshot::take();
    for (int i = 0; i < pairs; ++i) {
        BezierPtr shape = addSquare(i);
        ASSERT_NE(shape, nullptr);
        RotoStrokeItemPtr stroke = _context->makeStroke(eRotoStrokeTypeSolid, "stroke", false);
        ASSERT_NE(stroke, nullptr);
        _shapes.push_back(shape);
        _items.push_back(shape);
        _items.push_back(stroke);
        if ((i + 1) % 10 == 0) {
            const Snapshot after = Snapshot::take();
            printRow(2 * (i + 1), before, after);
            BlockGrowth growth;
            for (int c = 0; c < RotoWorkCounters::eCounterCount; ++c) {
                growth.values[c] = after.values[c] - before.values[c];
            }
            _blocks.push_back(growth);
            before = Snapshot::take();
        }
    }
    std::vector<RotoDrawableItemPtr> drawables;
    collectDrawables(_context->getBaseLayer(), &drawables);
    EXPECT_EQ((std::size_t)(2 * pairs), drawables.size());
    expectFlatPerBlock(RotoWorkCounters::eCounterTreeRefreshes);
    expectFlatPerBlock(RotoWorkCounters::eCounterNodesConnectionRefreshes);
    expectFlatPerBlock(RotoWorkCounters::eCounterItemByNameCalls);
    expectWiringMatchesFullRefresh(_context, "after the mixed inserts");
}

TEST_F(RotoShapeCreationScalingTest, SingleAndBatchedInsertsWireLikeAFullRefresh)
{
    ASSERT_TRUE(buildMixedTree(_context));
    expectWiringMatchesFullRefresh(_context, "single inserts");

    RotoContextPtr batched = addRotoNode();
    ASSERT_NE(batched, nullptr);
    const Snapshot before = Snapshot::take();
    {
        RotoTreeRefreshScope scope(batched);
        ASSERT_TRUE(buildMixedTree(batched));
    }
    const Snapshot after = Snapshot::take();
    EXPECT_EQ(1ull, growth(before, after, RotoWorkCounters::eCounterTreeRefreshes));
    expectWiringMatchesFullRefresh(batched, "one batch");

    EXPECT_EQ(describeTree(_context->getBaseLayer()), describeTree(batched->getBaseLayer()));
    const std::vector<std::string> single = describeWiring(_context);
    const std::vector<std::string> batch = describeWiring(batched);
    ASSERT_EQ(single.size(), batch.size());
    for (std::size_t i = 0; i < single.size(); ++i) {
        EXPECT_EQ(single[i], batch[i]);
    }
}

TEST_F(RotoShapeCreationScalingTest, NestedAndThrowingScopesRefreshOnce)
{
    Snapshot before = Snapshot::take();
    {
        RotoTreeRefreshScope outer(_context);
        addSquareInBase(0);
        {
            RotoTreeRefreshScope inner(_context);
            addSquareInBase(1);
        }
        EXPECT_EQ(0ull, growth(before, Snapshot::take(), RotoWorkCounters::eCounterTreeRefreshes));
        addSquareInBase(2);
    }
    EXPECT_EQ(1ull, growth(before, Snapshot::take(), RotoWorkCounters::eCounterTreeRefreshes));

    before = Snapshot::take();
    bool caught = false;
    try {
        RotoTreeRefreshScope scope(_context);
        addSquareInBase(3);
        addSquareInBase(4);
        throw std::runtime_error("batch failed");
    } catch (const std::runtime_error&) {
        caught = true;
    }
    EXPECT_TRUE(caught);
    EXPECT_EQ(1ull, growth(before, Snapshot::take(), RotoWorkCounters::eCounterTreeRefreshes));
    expectWiringMatchesFullRefresh(_context, "after the scopes");

    // A scope with nothing to refresh refreshes nothing.
    before = Snapshot::take();
    {
        RotoTreeRefreshScope scope(_context);
    }
    EXPECT_EQ(0ull, growth(before, Snapshot::take(), RotoWorkCounters::eCounterTreeRefreshes));
}

TEST_F(RotoShapeCreationScalingTest, LoadingRefreshesOnce)
{
    ASSERT_TRUE(buildMixedTree(_context));
    Serialization::RotoContextSerialization saved;
    _context->toSerialization(&saved);

    RotoContextPtr loaded = addRotoNode();
    ASSERT_NE(loaded, nullptr);
    const Snapshot before = Snapshot::take();
    loaded->fromSerialization(saved);
    const Snapshot after = Snapshot::take();
    EXPECT_EQ(1ull, growth(before, after, RotoWorkCounters::eCounterTreeRefreshes));
    EXPECT_EQ(describeTree(_context->getBaseLayer()), describeTree(loaded->getBaseLayer()));
    expectWiringMatchesFullRefresh(loaded, "after loading");
}

TEST_F(RotoShapeCreationScalingTest, BatchedDeleteMatchesOneByOne)
{
    RotoContextPtr oneByOne = addRotoNode();
    ASSERT_NE(oneByOne, nullptr);
    std::vector<BezierPtr> others;
    ASSERT_TRUE(addShapes(kShapes));
    for (int i = 0; i < kShapes; ++i) {
        others.push_back(addSquareTo(oneByOne, i));
        ASSERT_NE(others.back(), nullptr);
    }
    // Every second shape selected, every fourth deleted: half the deleted ones are selected.
    std::list<RotoItemPtr> selected, otherSelected, deleted;
    for (int i = 0; i < kShapes; ++i) {
        if (i % 2 == 0) {
            selected.push_back(_shapes[i]);
            otherSelected.push_back(others[i]);
        }
        if (i % 4 == 0) {
            deleted.push_back(_shapes[i]);
        }
    }
    _context->clearSelection(RotoItem::eSelectionReasonOther);
    _context->select(selected, RotoItem::eSelectionReasonOther);
    oneByOne->clearSelection(RotoItem::eSelectionReasonOther);
    oneByOne->select(otherSelected, RotoItem::eSelectionReasonOther);

    printHeader("BatchedDeleteMatchesOneByOne (delete 50 of 200 in one removeItems call)");
    const Snapshot before = Snapshot::take();
    _context->removeItems(deleted, RotoItem::eSelectionReasonSettingsPanel);
    const Snapshot after = Snapshot::take();
    printRow((int)deleted.size(), before, after);
    EXPECT_EQ(1ull, growth(before, after, RotoWorkCounters::eCounterTreeRefreshes));
    EXPECT_LE(growth(before, after, RotoWorkCounters::eCounterNodesConnectionRefreshes), 2ull * deleted.size());
    EXPECT_EQ(1ull, growth(before, after, RotoWorkCounters::eCounterProxyKnobStateRefreshes));

    for (int i = 0; i < kShapes; i += 4) {
        oneByOne->removeItem(others[i], RotoItem::eSelectionReasonSettingsPanel);
    }
    EXPECT_EQ((std::size_t)(kShapes - deleted.size()), _context->getBaseLayer()->getItems().size());
    EXPECT_EQ(describeTree(oneByOne->getBaseLayer()), describeTree(_context->getBaseLayer()));
    EXPECT_EQ(describeSelection(oneByOne), describeSelection(_context));
    EXPECT_EQ(describeWiring(oneByOne), describeWiring(_context));
    expectWiringMatchesFullRefresh(_context, "after the batched delete");
}

TEST_F(RotoShapeCreationScalingTest, ReinsertInOneScopeRestoresTheTree)
{
    ASSERT_TRUE(buildMixedTree(_context));
    _context->clearSelection(RotoItem::eSelectionReasonOther);
    std::vector<RotoDrawableItemPtr> drawables;
    collectDrawables(_context->getBaseLayer(), &drawables);
    ASSERT_GE(drawables.size(), 6u);

    struct Removed {
        RotoItemPtr item;
        RotoLayerPtr layer;
        int index;
        std::string name;
    };
    std::vector<Removed> removed;
    std::list<RotoItemPtr> toRemove;
    for (std::size_t i = 0; i < drawables.size(); i += 2) {
        Removed r;
        r.item = drawables[i];
        r.layer = drawables[i]->getParentLayer();
        ASSERT_NE(r.layer, nullptr);
        r.index = r.layer->getChildIndex(r.item);
        r.name = r.item->getScriptName();
        removed.push_back(r);
        toRemove.push_back(r.item);
    }
    const std::string tree = describeTree(_context->getBaseLayer());
    const std::vector<std::string> wiring = describeWiring(_context);

    _context->removeItems(toRemove, RotoItem::eSelectionReasonSettingsPanel);
    for (std::size_t i = 0; i < removed.size(); ++i) {
        EXPECT_EQ(nullptr, _context->getItemByName(removed[i].name)) << removed[i].name;
    }
    expectWiringMatchesFullRefresh(_context, "after the removal");

    // As the undo of a removal: the indices were taken before it, so ascending order restores them.
    std::stable_sort(removed.begin(), removed.end(), [](const Removed& a, const Removed& b) {
        return a.index < b.index;
    });
    const Snapshot before = Snapshot::take();
    {
        RotoTreeRefreshScope scope(_context);
        for (std::size_t i = 0; i < removed.size(); ++i) {
            _context->addItem(removed[i].layer, removed[i].index, removed[i].item, RotoItem::eSelectionReasonSettingsPanel);
        }
    }
    const Snapshot after = Snapshot::take();
    EXPECT_EQ(1ull, growth(before, after, RotoWorkCounters::eCounterTreeRefreshes));
    EXPECT_EQ(tree, describeTree(_context->getBaseLayer()));
    for (std::size_t i = 0; i < removed.size(); ++i) {
        EXPECT_EQ(removed[i].name, removed[i].item->getScriptName());
        EXPECT_EQ(removed[i].item, _context->getItemByName(removed[i].name)) << removed[i].name;
    }
    EXPECT_EQ(wiring, describeWiring(_context));
    expectWiringMatchesFullRefresh(_context, "after the re-insert");
}
