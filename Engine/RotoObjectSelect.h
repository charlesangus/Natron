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

#ifndef Engine_RotoObjectSelect_h
#define Engine_RotoObjectSelect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QPointF>

#include "Engine/Ai/MaskTrace.h"
#include "Engine/Ai/ModelKnob.h"
#include "Engine/Ai/Segmentation.h"
#include "Engine/EngineFwd.h"
#include "Engine/RectD.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

class ContentHasher;
class OverlayDrawListPen;
class RotoCurveInteract;
// What a commit leaves behind: its prompts, the mask they gave at the inference resolution and where it sits.
struct RotoObjectSelectSession;

// The knobs of the object select tool, by script name.
#define kRotoUIParamObjectThreshold "objectThreshold"
#define kRotoUIParamObjectThresholdLabel "Object Threshold"
#define kRotoUIParamObjectThresholdHint "The probability above which a pixel belongs to the object."

#define kRotoUIParamObjectDensity "objectDensity"
#define kRotoUIParamObjectDensityLabel "Object Density"
#define kRotoUIParamObjectDensityHint "How many control points the shapes get. Higher values follow the mask's outline more closely with more points; " \
                                      "lower values give fewer points that stray further from it. The outline shown before the commit is the shape it makes."

#define kRotoUIParamObjectMinArea "objectMinArea"
#define kRotoUIParamObjectMinAreaLabel "Object Min Area"
#define kRotoUIParamObjectMinAreaHint "Outlines and holes enclosing fewer square pixels than this are dropped."

#define kRotoUIParamObjectHoles "objectHoles"
#define kRotoUIParamObjectHolesLabel "Object Holes"
#define kRotoUIParamObjectHolesHint "Holes in the mask become shapes that subtract from the object's shape."

#define kRotoUIParamObjectSmooth "objectSmooth"
#define kRotoUIParamObjectSmoothLabel "Object Smooth"
#define kRotoUIParamObjectSmoothHint "Fits smooth curves through the outline. Off keeps straight segments between its corners."

#define kRotoUIParamObjectFeather "objectFeather"
#define kRotoUIParamObjectFeatherLabel "Object Feather"
#define kRotoUIParamObjectFeatherHint "The feather distance the committed shapes get."

#define kRotoUIParamObjectInferenceResolution "objectInferenceResolution"
#define kRotoUIParamObjectInferenceResolutionLabel "Object Inference Resolution"
#define kRotoUIParamObjectInferenceResolutionHint "The size of the image the model segments. Smaller sizes segment large images faster, with coarser edges. " \
                                                  "The viewer, the clicks and the shapes stay at full resolution; a smaller image is never enlarged. "        \
                                                  "Full uses the image as it is, 50% and 25% scale it down, 1K, 2K and 4K cap its long edge at 1024, 2048 and 4096 pixels."

#define kRotoUIParamObjectClearPrompts "objectClearPrompts"
#define kRotoUIParamObjectClearPromptsLabel "Object Clear Prompts"
#define kRotoUIParamObjectClearPromptsHint "Removes every click and box of the current selection (Esc)."

/**
 * @brief The object select tool of the Roto node: clicks and boxes on the viewer prompt a
 * segmentation model run on the Source input, the mask it returns is traced into outlines shown
 * as a preview, and committing turns the outlines into Beziers.
 *
 * Prompts are kept in canonical coordinates. The Source is rendered at full resolution, resampled
 * to square pixels at the inference resolution, converted to the project's default display and
 * view as 8-bit sRGB and encoded, on a worker thread; prompts made meanwhile wait for the
 * encoding. The mask is upsampled back to full resolution before it is traced. Everything else
 * runs on the main thread.
 **/
class RotoObjectSelect {
public:
    struct Prompt {
        enum Kind {
            ePositive,
            eNegative,
            eBox,
        };
        Kind kind = ePositive;
        // A point, or a box's two opposite corners.
        QPointF a;
        QPointF b;
    };

    explicit RotoObjectSelect(RotoCurveInteract* roto);
    ~RotoObjectSelect();

    RotoObjectSelect(const RotoObjectSelect&) = delete;
    RotoObjectSelect& operator=(const RotoObjectSelect&) = delete;

    /**
     * @brief Creates the model picker and the tool's settings on page and adds them to the viewer
     * UI, hidden until the tool's role is selected. Call from the host's initializeKnobs().
     **/
    void createKnobs(const KnobPagePtr& page);

    /**
     * @brief Shows or hides the tool's viewer knobs. Picking the tool the first time lists which
     * models are installed. Leaving it stops any encoding, drops the prompts and frees the
     * segmenter, its encodings and the mask: picking it again encodes the Source again.
     **/
    void setActive(bool active);
    bool isActive() const
    {
        return _active;
    }

    // Handles a change of one of the tool's knobs; returns false for any other knob.
    // Changes do nothing while the tool is not picked.
    bool onKnobChanged(KnobI* k);

    // Selects the user's default model on a node the user creates.
    void onEffectCreated(const CreateNodeArgs& args);

    // Enables the tool's toolbar button only while the Source input is connected.
    void refreshSourceState();
    void setToolButton(const KnobButtonPtr& button);

    // The prompts are for one frame: moving to another drops them.
    void onTimeChanged(double time);

    // Text pinned to the viewport goes to viewportPen, which is drawn without the overlay's path
    // transform.
    void buildOverlay(OverlayDrawListPen& pen, OverlayDrawListPen& viewportPen);
    // Appends to hasher everything buildOverlay() draws from.
    void appendOverlaySignature(ContentHasher* hasher) const;
    bool penDown(double time, const QPointF& pos, bool negative);
    bool penMotion(const QPointF& pos);
    bool penUp();
    bool removeLastPrompt();
    bool clearPrompts();
    // Turns the previewed outlines into Beziers, as one undo step. Returns false if there are none.
    bool commit();

    // The prompts and mask of the selection being made, for a commit to hand back on undo.
    std::shared_ptr<const RotoObjectSelectSession> session() const;
    // Picks the tool and brings back a selection session() returned, re-traced at the current settings.
    void restoreSession(const RotoObjectSelectSession& session);
    // Drops the selection being made, as a commit does.
    void endSession();

    /**
     * @brief Stops the encoding running, if any, and with wait returns only once its thread is
     * done with the node graph. For project close and node destruction; any thread.
     **/
    void abortEncoding(bool wait);
    // Whether an encoding thread is still at work. Any thread.
    bool isEncoding() const;

    // The fitting tolerance, in full-resolution pixels, of a density knob value.
    static double toleranceForDensity(double density);

    const std::vector<Prompt>& prompts() const
    {
        return _prompts;
    }

    // The previewed outlines, in canonical coordinates, enclosing shapes first.
    const std::vector<MaskTrace::Contour>& previewContours() const
    {
        return _contours;
    }

private:
    friend struct RotoObjectSelectSession;

    // Where the image sits in canonical coordinates. Its pixels are square, with y down.
    struct Frame {
        SegmentationKey key;
        // The canonical rectangle the image covers.
        RectD canonical;
        // The full-resolution image, which masks and outlines are at.
        int width = 0;
        int height = 0;
        // The image the model sees.
        int inferenceWidth = 0;
        int inferenceHeight = 0;
    };

    struct Job;
    struct Shared;

    static void runJob(Job* job);

    MaskTrace::Options traceOptions() const;
    SegmentationResolution inferenceResolution() const;
    QPointF toEncoded(const QPointF& canonical) const;
    MaskTrace::Point toCanonical(const MaskTrace::Point& encoded) const;
    NodePtr sourceNode() const;
    // The key of the Source at time under the selected model; sets the viewer message if none.
    bool currentKey(double time, SegmentationKey* key, std::optional<ModelKnob::Resolved>* model);
    void addPrompt(double time, const Prompt& prompt);
    void requestEncoding(double time, const SegmentationKey& key, const ModelKnob::Resolved& model);
    // Whether the kept segmenter runs model's graphs with the options Preferences give them now.
    bool segmenterServes(const SegmentationKey& key, const ModelKnob::Resolved& model) const;
    void onJobFinished(const std::shared_ptr<Job>& job);
    // Segments the prompts again, encoding the Source first when it has to.
    void refreshMask();
    // Traces the current mask again.
    void retrace();
    void dropPrompts();
    void clearMask();
    // Aborts the running encoding and joins its thread. Main thread.
    void stopJob();
    void setMessage(const std::string& message);
    void redraw();
    void joinWorker();

    RotoCurveInteract* const _roto;
    std::unique_ptr<ModelKnob> _model;
    KnobDoubleWPtr _threshold;
    KnobDoubleWPtr _density;
    KnobDoubleWPtr _minArea;
    KnobBoolWPtr _holes;
    KnobBoolWPtr _smooth;
    KnobDoubleWPtr _feather;
    KnobChoiceWPtr _inferenceResolution;
    KnobButtonWPtr _clearPrompts;
    KnobButtonWPtr _toolButton;
    // Identity only, never dereferenced: knob changes on the host test against these without locking.
    std::vector<const KnobI*> _ownKnobs;
    bool _active = false;

    std::vector<Prompt> _prompts;
    double _promptsTime = 0.;
    // The press of a click or box being made.
    bool _pressed = false;
    bool _dragging = false;
    bool _pressNegative = false;
    double _pressTime = 0.;
    QPointF _pressPos;
    QPointF _dragPos;

    std::shared_ptr<Segmenter> _segmenter;
    std::string _segmenterModelId;
    // The geometry of the encodings the segmenter caches, most recent first.
    std::list<Frame> _frames;
    // The frame the mask belongs to.
    Frame _frame;
    // The decoder's mask at the inference resolution, which an undo step keeps, and the full-resolution one traced.
    std::vector<float> _inferenceMask;
    std::vector<float> _mask;
    // Canonical coordinates.
    std::vector<MaskTrace::Contour> _contours;
    // Advanced on every change to _contours.
    U64 _contoursGeneration = 0;
    std::string _message;
    // An encoding that failed is not retried until the prompts change.
    bool _hasFailed = false;
    SegmentationKey _failedKey;

    // Queued callbacks from the worker hold this weakly, so that none runs after destruction.
    std::shared_ptr<Shared> _shared;
    std::thread _worker;
    // Written on the main thread under _runningMutex, which other threads read it under.
    mutable std::mutex _runningMutex;
    std::shared_ptr<Job> _running;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RotoObjectSelect_h
