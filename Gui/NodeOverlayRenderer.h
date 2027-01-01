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

#ifndef NATRON_GUI_NODEOVERLAYRENDERER_H
#define NATRON_GUI_NODEOVERLAYRENDERER_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/OverlayDrawList.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Draws one node's overlay draw list in a viewer's OpenGL context. The list is uploaded in
 * one vertex buffer and drawn twice, a one-pixel shadow pass then the colour pass, as the host
 * interacts are. The buffer is kept between draws: while the list and the pen state are unchanged,
 * a draw reuses it without converting or uploading anything. A list with no pixel-sized geometry
 * (dashes, arrowheads, anchored shapes) is reused across every zoom and pan. One with some is
 * re-tessellated whenever the exact pixel scale changes, so those parts keep their size in
 * screen pixels at every zoom and match the hit-testing, which uses the live pixel scale;
 * panning leaves the scale alone and so reuses the buffer. One renderer belongs to one context
 * and one list.
 **/
class NodeOverlayRenderer {
public:
    NodeOverlayRenderer();

    ~NodeOverlayRenderer();

    /**
     * @brief The GL state set up once for a run of lists drawn back to back, and a record of the
     * per-batch state those draws have set, so a call that would set a value already set is
     * skipped. Between beginPass() and endPass() nothing but draw() with the pass may touch GL
     * state other than the modelview matrix.
     **/
    struct PassState {
        PassState();

        bool active;
        double pixelScaleX;
        double pixelScaleY;
        double screenPixelRatio;
        // How far to move GL_PROJECTION to shift the drawing by exactly one screen pixel.
        double shadowX;
        double shadowY;
        bool noSmooth;
        bool noShadow;

        // What the draws in the pass have left set, each valid only while its known flag is set.
        struct Current {
            bool lineSmoothKnown;
            bool lineSmooth;
            bool pointSmoothKnown;
            bool pointSmooth;
            bool lineWidthKnown;
            float lineWidth;
            bool pointSizeKnown;
            float pointSize;
            bool arraysEnabled;
            bool arrayBufferKnown;
            unsigned int arrayBuffer;
            bool vertexPointerKnown;
            unsigned int vertexPointerBuffer;
            bool colorPointerKnown;
            unsigned int colorPointerBuffer;
            std::size_t colorPointerOffset;

            void forget();
        };

        mutable Current current;
    };

    /**
     * @brief Reads the viewport's pixel scale, size and screen pixel ratio and the projection
     * once, saves the attribute and client-attribute state and sets the enables every list
     * shares. The context must be current.
     **/
    static void beginPass(PassState* pass, OverlaySupport* viewport);

    /**
     * @brief Restores the state beginPass() saved.
     **/
    static void endPass(PassState* pass);

    /**
     * @brief Draws list with the current matrices. The context must be current.
     **/
    void draw(const OverlayDrawList& list, const OverlayDrawState& state, OverlaySupport* viewport);

    /**
     * @brief Draws list inside pass, using its values and state instead of querying and setting
     * up its own. With no pass, or one not begun, the same as draw() without one.
     **/
    void draw(const OverlayDrawList& list, const OverlayDrawState& state, OverlaySupport* viewport, const PassState* pass);

    /**
     * @brief How many times any renderer has set up the GL state for drawing, once per pass or
     * once per draw outside one, for tests.
     **/
    static unsigned long long stateSetups();

    /**
     * @brief Deletes the vertex buffer. The context must be current.
     **/
    void releaseGLResources();

    /**
     * @brief How many times draw() has uploaded vertices, for tests.
     **/
    unsigned long long uploadCount() const
    {
        return _uploads;
    }

    /**
     * @brief The vertices and draw calls (glDrawArrays or glMultiDrawArrays) draw() has submitted
     * so far, shadow and colour passes both, for tests and the draw probe.
     **/
    unsigned long long drawnVertices() const
    {
        return _drawnVertices;
    }

    unsigned long long drawCalls() const
    {
        return _drawCalls;
    }

    struct Batch {
        unsigned int mode;
        int first;
        int count;
        float width;
        bool smooth;
        bool shadow;
        // GL_LINE_STRIP batches: their strips' firsts and counts, [runFirst, runFirst + runCount) of
        // the run arrays tessellate() fills.
        int runFirst;
        int runCount;
    };

    /**
     * @brief Turns list into vertices and the draw calls over them, merging neighbouring
     * primitives drawn with the same state into one call, for a view where one screen pixel is
     * pixelScaleX by pixelScaleY canonical units. Positions are xy pairs, colours rgba;
     * shadowColors are the colours black with the same alphas. Lines come out as GL_LINE_STRIP
     * batches, each one glMultiDrawArrays call over the strips in runFirsts and runCounts.
     **/
    static void tessellate(const OverlayDrawList& list,
                           const OverlayDrawState& state,
                           double pixelScaleX,
                           double pixelScaleY,
                           std::vector<float>* positions,
                           std::vector<float>* colors,
                           std::vector<float>* shadowColors,
                           std::vector<Batch>* batches,
                           std::vector<int>* runFirsts,
                           std::vector<int>* runCounts);

private:
    void drawInPass(const OverlayDrawList& list, const OverlayDrawState& state, OverlaySupport* viewport, const PassState& pass);

    bool isUploaded(const OverlayDrawList& list, const OverlayDrawState& state, double pixelScaleX, double pixelScaleY) const;

    unsigned int _vbo;
    unsigned long long _uploads;
    unsigned long long _drawnVertices;
    unsigned long long _drawCalls;
    bool _uploaded;
    unsigned long long _uploadedBuildId;
    OverlayDrawState _uploadedState;
    bool _uploadedScaleDependent;
    bool _uploadedHasText;
    double _uploadedPixelScaleX;
    double _uploadedPixelScaleY;
    std::size_t _uploadedPositionBytes;
    std::size_t _uploadedColorBytes;
    std::vector<float> _positions;
    std::vector<float> _colors;
    std::vector<float> _shadowColors;
    std::vector<Batch> _batches;
    std::vector<int> _runFirsts;
    std::vector<int> _runCounts;
};

/**
 * @brief The nesting of a viewport's draw list batches, and whether the outermost one opened a GL
 * pass. No pass is opened for a batch that begins while the viewport only collects its overlays,
 * as nothing in it is drawn; a pass that was opened is closed however collection starts or stops
 * in between. Makes no GL calls.
 **/
class DrawListBatchGate {
public:
    // True when the caller should open the pass: the outermost begin, outside collection.
    bool begin(bool collecting)
    {
        if (_depth++ > 0) {
            return false;
        }
        _opened = !collecting;

        return _opened;
    }

    // True when the caller should close the pass: the outermost end of a batch that opened one.
    bool end()
    {
        if (_depth <= 0) {
            return false;
        }
        if (--_depth > 0) {
            return false;
        }

        return takeOpened();
    }

    // Ends every open batch; true when the caller should close the pass.
    bool closeAll()
    {
        if (_depth <= 0) {
            return false;
        }
        _depth = 0;

        return takeOpened();
    }

    bool passOpen() const
    {
        return _opened;
    }

    int depth() const
    {
        return _depth;
    }

private:
    bool takeOpened()
    {
        const bool opened = _opened;
        _opened = false;

        return opened;
    }

    int _depth = 0;
    bool _opened = false;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_NODEOVERLAYRENDERER_H
