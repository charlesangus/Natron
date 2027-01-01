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

#ifndef NODEWRAPPER_H
#define NODEWRAPPER_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

/**
 * @brief Simple wrap for the EffectInstance and Node class that is the API we want to expose to the Python
 * Engine module.
 **/

#include <list>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Knob.h" // KnobI
#include "Engine/PyNodeGroup.h" // Group
#include "Engine/PyScene.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER;
NATRON_PYTHON_NAMESPACE_ENTER;

class ImageLayer
{
    QString _layerName;
    QStringList _componentsName;
    ImageLayerDescPtr _comps;

public:
    /**
     * @brief A colour view name (rgba, rgb, alpha, xy) with that view's channels names the view.
     **/
    ImageLayer(const QString& layerName,
               const QStringList& componentsName);

    ImageLayer(const ImageLayerDesc& comps);

    const ImageLayerDesc& getInternalComps() const
    {
        return *_comps;
    }

    ~ImageLayer() {}

    static int getHash(const ImageLayer& layer);

    bool isColorLayer() const;

    int getNumComponents() const;

    const QString& getLayerName() const;
    const QStringList& getComponentsNames() const;

    bool operator==(const ImageLayer& other) const;

    bool operator!=(const ImageLayer& other) const
    {
        return !(*this == other);
    }

    //For std::map
    bool operator<(const ImageLayer& other) const;

    /*
     * These are default presets image components
     */
    static ImageLayer getNoneComponents();
    static ImageLayer getRGBAComponents();
    static ImageLayer getRGBComponents();
    static ImageLayer getAlphaComponents();
    static ImageLayer getBackwardMotionComponents();
    static ImageLayer getForwardMotionComponents();
    static ImageLayer getDisparityLeftComponents();
    static ImageLayer getDisparityRightComponents();
};

class UserParamHolder
{
    KnobHolder* _holder;

protected:
    // Set when _holder is a node's effect, which is deleted with the node while the Python handle
    // can live on; unset for the project, which lives as long as the app.
    NodeWPtr _holderNode;

public:

    UserParamHolder();

    UserParamHolder(KnobHolder* holder);

    virtual ~UserParamHolder() {}

    void setHolder(KnobHolder* holder);

    /**
     * @brief Raises and returns false when the holder's node was deleted or the holder is read-only.
     **/
    bool checkIsEditable() const;

    /**
     * @brief checkIsEditable(), and for the project raises a ValueError and returns false when
     * name cannot be a project parameter's script name (see RFV::getProjectParamNameError()).
     **/
    bool checkNewParamName(const QString& name) const;

    /**
     * @brief Brings the app attributes of the project's parameters in step after one was created
     * or removed. Does nothing for another holder.
     **/
    void refreshProjectAttributes() const;

    /////////////Functions to create custom parameters//////////////////////////
    ///////////////////////////////////////////////////////////////////////////
    //////////// A parameter may have some properties set after creation, though most of them are not dynamic:
    //////////// they need to be set before calling refreshUserParamsGUI() which will create the GUI for these parameters.
    //////////// Here's a list of the properties and whether they must be set before refreshUserParamsGUI() or can be set
    //////////// dynamically after refreshUserParamsGUI() was called. A non-dynamic property can no longer be changed once
    //////////// refreshUserParamsGUI() has been called.
    //////////// If a Setter function contains a (*) that means it can only be called for user parameters,
    //////////// it has no effect on already declared non-user parameters.
    ////////////
    //////////// Name:              Type:           Dynamic:            Setter:                 Getter:               Default:
    ////////////
    //////////// name               string          no                  None                    getScriptName         ""
    //////////// label              string          no                  None                    getLabel              ""
    //////////// help               string          yes                 setHelp(*)              getHelp               ""
    //////////// addNewLine         bool            no                  setAddNewLine(*)        getAddNewLine         True
    //////////// persistent         bool            yes                 setPersistent(*)        getIsPersistent       True
    //////////// evaluatesOnChange  bool            yes                 setEvaluateOnChange(*)  getEvaluateOnChange   True
    //////////// animates           bool            no                  setAnimationEnabled(*)  getIsAnimationEnabled (1)
    //////////// visible            bool            yes                 setVisible              getIsVisible          True
    //////////// enabled            bool            yes                 setEnabled              getIsEnabled          True
    ////////////
    //////////// Properties on IntParam, Int2DParam, Int3DParam, DoubleParam, Double2DParam, Double3DParam, ColorParam only:
    ////////////
    //////////// min                int/double      yes                 setMinimum(*)            getMinimum            INT_MIN
    //////////// max                int/double      yes                 setMaximum(*)            getMaximum            INT_MAX
    //////////// displayMin         int/double      yes                 setDisplayMinimum(*)     getDisplayMinimum     INT_MIN
    //////////// displayMax         int/double      yes                 setDisplayMaximum(*)     getDisplayMaximum     INT_MAX
    ////////////
    //////////// Properties on ChoiceParam only:
    ////////////
    //////////// options            list<string>    yes                 setOptions/addOption(*)  getOption             empty list
    ////////////
    //////////// Properties on FileParam, OutputFileParam only:
    ////////////
    //////////// sequenceDialog     bool            yes                 setSequenceEnabled(*)    None                  False
    ////////////
    //////////// Properties on StringParam only:
    ////////////
    //////////// type               TypeEnum        no                  setType(*)               None                  eStringTypeDefault
    ////////////
    //////////// Properties on PathParam only:
    ////////////
    //////////// multiPathTable     bool            no                  setAsMultiPathTable(*)   None                  False
    ////////////
    ////////////
    //////////// Properties on GroupParam only:
    ////////////
    //////////// isTab              bool            no                  setAsTab(*)              None                   False
    ////////////
    ////////////
    ////////////  (1): animates is set to True by default only if it is one of the following parameters:
    ////////////  IntParam Int2DParam Int3DParam
    ////////////  DoubleParam Double2DParam Double3DParam
    ////////////  ColorParam
    ////////////
    ////////////  Note that ParametricParam , GroupParam, PageParam, ButtonParam, FileParam, OutputFileParam,
    ////////////  PathParam cannot animate at all.

    IntParam* createIntParam(const QString& name, const QString& label);
    Int2DParam* createInt2DParam(const QString& name, const QString& label);
    Int3DParam* createInt3DParam(const QString& name, const QString& label);
    DoubleParam* createDoubleParam(const QString& name, const QString& label);
    Double2DParam* createDouble2DParam(const QString& name, const QString& label);
    Double3DParam* createDouble3DParam(const QString& name, const QString& label);
    BooleanParam* createBooleanParam(const QString& name, const QString& label);
    ChoiceParam* createChoiceParam(const QString& name, const QString& label);
    ColorParam* createColorParam(const QString& name, const QString& label, bool useAlpha);
    StringParam* createStringParam(const QString& name, const QString& label);
    FileParam* createFileParam(const QString& name, const QString& label);
    OutputFileParam* createOutputFileParam(const QString& name, const QString& label);
    PathParam* createPathParam(const QString& name, const QString& label);
    ChannelSetParam* createChannelSetParam(const QString& name, const QString& label);
    LayerSelectParam* createLayerSelectParam(const QString& name, const QString& label, bool withChannelButtons);
    ChannelSelectParam* createChannelSelectParam(const QString& name, const QString& label);
    ButtonParam* createButtonParam(const QString& name, const QString& label);
    SeparatorParam* createSeparatorParam(const QString& name, const QString& label);
    GroupParam* createGroupParam(const QString& name, const QString& label);
    PageParam* createPageParam(const QString& name, const QString& label);
    ParametricParam* createParametricParam(const QString& name, const QString& label, int nbCurves);

    bool removeParam(Param* param);

    /**
     * @brief Replaces the user parameter param by one of type typeName, keeping its name and place:
     * one of Int, Int2D, Int3D, Double, Double2D, Double3D, Color (RGB), ColorRGBA, Boolean,
     * Choice, String, Label (a String shown as text), File, OutputFile, Path, ChannelSet,
     * LayerSelect, ChannelSelect, Button, Separator and Parametric (with as many curves as param
     * has, or one). A String and a Label change into each other in place. Between the Int, Double
     * and Color types the values, animation, expressions and links carry over, rounded for an
     * Int; any other change resets the parameter to the new type's defaults, done only when
     * allowReset is True. Returns the new parameter, which thisNode.<name> then is too, or None
     * when a reset is needed and allowReset is False. Raises ValueError for an unknown type or a
     * parameter that is not a user parameter of this holder.
     **/
    Param* changeParamType(Param* param, const QString& typeName, bool allowReset = false);

    /**
     * @brief Makes a parameter created with one of the functions above a Reverse-Flow Variable:
     * moves it into the variables group of this node, which must have one (a
     * RFVSet node), or of the project when called on the app, where it is then
     * declared as app.<name>. The variable's name is the parameter's script name. Raises
     * ValueError, moving nothing, when the parameter belongs elsewhere, is not a user parameter,
     * holds no value (a group, page, button or separator), is already a variable, or its name is
     * not a valid Python identifier, is shared by another parameter or, for the project, is an
     * attribute of the app object.
     **/
    void addRFVKnob(Param* param);

    /**
     * @brief To be called once you have added or removed any user parameter to update the GUI with the changes.
     * This may be expensive so try to minimize the number of calls to this function.
     **/
    void refreshUserParamsGUI();

    virtual bool onKnobValueChanged(KnobI* k,
                                    Natron::ValueChangedReasonEnum reason,
                                    double time,
                                    ViewSpec view,
                                    bool originatedFromMainThread)
    {
        Q_UNUSED(k);
        Q_UNUSED(reason);
        Q_UNUSED(time);
        Q_UNUSED(view);
        Q_UNUSED(originatedFromMainThread);

        return false;
    }
};

class Effect
    : public Group, public UserParamHolder
{
    NodeWPtr _node;

public:

    Effect(const NodePtr& node);

    ~Effect();

    NodePtr getInternalNode() const;

    /**
     * @brief getInternalNode() through lockOrRaise().
     **/
    NodePtr getLiveNode() const;

    bool isReaderNode();

    bool isWriterNode();

    bool isOutputNode();

    /**
     * @brief Removes the node from the project. It will no longer be possible to use it.
     * @param autoReconnect If set to true, outputs connected to this node will try to connect to the input of this node automatically.
     **/
    void destroy(bool autoReconnect = true);

    /**
     * @brief Creates a Linked Node of this node next to it: a copy whose parameters are linked two-way to
     * the ones of this node, and for a group the nodes inside it to the ones of this group. Raises ValueError
     * for a viewer, a multi-instance node or a node that stands in for a missing plug-in.
     **/
    Effect* createLinkedNode();

    /**
     * @brief Unlinks every parameter of the node from the parameters it is linked to, except alias links.
     * Each one keeps its value, animation and expression and can be linked back with Param.relink().
     * Returns False if no parameter was linked.
     **/
    bool unlinkAllParams();

    /**
     * @brief True if the node is a Linked Node of another node, or another node is a Linked Node of it.
     **/
    bool isLinkedNode() const;

    /**
     * @brief The nodes this node is a Linked Node of.
     **/
    std::list<Effect*> getLinkedNodes() const;

    /**
     * @brief Returns the maximum number of inputs that can be connected to the node.
     **/
    int getMaxInputCount() const;

    /**
     * @brief Determines whether a connection is possible for the given node at the given input number.
     **/
    bool canConnectInput(int inputNumber, const Effect* node) const;

    /**
     * @brief Attempts to connect the Effect 'input' to the given inputNumber.
     * This function uses canSetInput(int,Effect) to determine whether a connection is possible.
     * There's no auto-magic behind this function: you must explicitly disconnect any already connected Effect
     * to the given inputNumber otherwise this function will return false.
     **/
    bool connectInput(int inputNumber, const Effect* input);

    /**
     * @brief Disconnects any Effect connected to the given inputNumber.
     **/
    void disconnectInput(int inputNumber);

    /**
     * @brief Returns the Effect connected to the given inputNumber
     * @returns Pointer to an Effect, the caller is responsible for freeing it.
     **/
    Effect* getInput(int inputNumber) const;
    Effect* getInput(const QString& inputLabel) const;

    /**
     * @brief Returns the Group node that contains this Effect, or None when it sits at the project root.
     * @returns Pointer to an Effect, the caller is responsible for freeing it.
     **/
    Effect* getContainerGroup() const;

    /**
     * @brief Returns the name of the Effect as used internally
     **/
    QString getScriptName() const;

    /**
     * @brief Returns the node's persistent ID, 32 lowercase hex characters. It survives saving
     * and loading the project and renaming the node; a copy of the node gets a new one.
     **/
    QString getNodeId() const;

    /**
     * @brief Set the internal script name of the effect
     * @returns False upon failure, True upon success.
     **/
    bool setScriptName(const QString& scriptName);

    /**
     * @brief The script name, as displayed on the GUI.
     **/
    QString getLabel() const;

    /**
     * @brief Returns the ID of the plug-in embedded into the Effect
     **/
    QString getPluginID() const;

    /**
     * @brief Returns the node's content hash, the key its cached results are stored under. It changes when a
     * knob or an upstream node changes in a way that affects the output, so scripts can check that a rehash
     * happened and time it.
     **/
    unsigned long long getContentHash() const;

    /**
     * @brief Returns the label of the input at the given index
     **/
    QString getInputLabel(int inputNumber);

    /**
     * @brief Returns the attributes shown as ports of a network node (a shader, for one), in
     * input order. Empty for any other node.
     **/
    QStringList getPorts() const;

    /**
     * @brief Returns every attribute of a network node that can be a port, shown or not, in
     * the order of its pages. Empty for any other node.
     **/
    QStringList getPortAttributes() const;

    /**
     * @brief Makes the attribute of a network node a port, appended to its inputs; the attribute's
     * parameter is disabled while the port is connected. Returns false, changing nothing, when the
     * node is not a network node or the attribute cannot be a port. Undoable.
     **/
    bool showPort(const QString& attribute);

    /**
     * @brief Removes the port of the attribute of a network node, disconnecting it and enabling
     * its parameter again. Returns false, changing nothing, when the node is not a network node or
     * the attribute is always a port. Undoable.
     **/
    bool hidePort(const QString& attribute);

    /**
     * @brief Returns the output of the node connected to the input of a network node that the input
     * reads. Empty for the upstream node's first output.
     **/
    QString getOutputForInput(const QString& inputLabel) const;

    /**
     * @brief Makes the input of a network node read the named output of the node connected to it.
     * An empty name reads the first output. Returns false, changing nothing, when the node is not a
     * network node, the input is not a port, or the connected network node has no such output or
     * its type does not convert to the port's. Undoable.
     **/
    bool setOutputForInput(const QString& inputLabel,
                           const QString& outputName);

    /**
     * @brief Loads the material at Material Path of a USDEditMaterial from its input scene at the
     * current frame, before returning, keeping the edits made since the last load of the same
     * material. No payload is loaded. Loading another material over a network with edits is
     * refused unless replaceEdits is true. Returns false, changing nothing, when the node is not a
     * USDEditMaterial or the load is refused; getMaterialLoadReport() says why. Undoable.
     **/
    bool loadMaterial(bool replaceEdits = false);

    /**
     * @brief Replaces the whole network of a USDEditMaterial with its Material Path as the input
     * scene has it now, dropping every edit, as loadMaterial() reads it. Returns false, changing
     * nothing, when the node is not a USDEditMaterial or the load is refused;
     * getMaterialLoadReport() says why. Undoable.
     **/
    bool resetMaterialToScene();

    /**
     * @brief What the last load of a USDEditMaterial reported: why it was refused, or the edits it
     * could not keep. Empty for any other node.
     **/
    QString getMaterialLoadReport() const;

    /**
     * @brief Returns a list of all parameters for the Effect. These are the parameters located in the settings panel
     * on the GUI.
     **/
    std::list<Param*> getParams() const;

    /**
     * @brief Returns a pointer to the Param named after the given name or NULL if no parameter with the given name could be found.
     **/
    Param* getParam(const QString& name) const;

    /**
     * @brief When called, all parameter changes will not call the callback onParamChanged and will not attempt to trigger a new render.
     * A call to allowEvaluation() should be made to restore the state of the Effect
     **/
    void beginChanges();

    void endChanges();

    /**
     * @brief Get the current time on the timeline or the time of the frame being rendered by the caller thread if a render
     * is ongoing in that thread.
     **/
    int getCurrentTime() const;

    /**
     * @brief Set the position of the top left corner of the node in the nodegraph. This is ignored in background mode.
     **/
    void setPosition(double x, double y);
    void getPosition(double* x, double* y) const;

    /**
     * @brief Set the size of the bounding box of the node in the nodegraph. This is ignored in background mode.
     **/
    void setSize(double w, double h);
    void getSize(double* w, double* h) const;

    /**
     * @brief Get the colour of the node as it appears on the nodegraph: the colour set
     * by setColor() if any, otherwise the plug-in's default category colour. Ignored in
     * background mode, since there is then no nodegraph to display it on.
     **/
    void getColor(double* r, double *g, double* b) const;

    /**
     * @brief Set a colour on the node, drawn as a border around its plug-in category
     * colour in the nodegraph (left untouched). Ignored in background mode.
     **/
    void setColor(double r, double g, double b);

    /**
     * @brief Clear the colour set by setColor(), reverting to the plug-in category colour.
     * A Backdrop is reset to the default backdrop colour.
     **/
    void resetColor();

    /**
     * @brief Returns true if the node is selected in the nodegraph
     **/
    bool isNodeSelected() const;

    /**
     * @brief The error, warning or info message the node currently shows (without the label
     * prefix the viewer adds), or an empty string if it shows none.
     **/
    QString getPersistentMessage() const;

    /**
     * @brief The type of the message getPersistentMessage() returns; eMessageTypeInfo when the
     * node shows none.
     **/
    Natron::MessageTypeEnum getPersistentMessageType() const;

    /**
     * @brief Get the user page param. Note that user created params (with the function above) may only be added to user created pages,
     * that is, the page returned by getUserPageParam() or in any page created by createPageParam().
     * This function never returns NULL, it will ensure that the User page exists.
     **/
    PageParam* getUserPageParam() const;
    ////////////////////////////////////////////////////////////////////////////

    /**
     * @brief Get the roto context for this node if it has any. At the time of writing only the Roto node has a roto context.
     **/
    Roto* getRotoContext() const;

    /**
     * @brief Get the tracker context for this node if it has any. Currently only Tracker has one.
     **/
    Tracker* getTrackerContext() const;

    /**
     * @brief Get the links and boundaries of a SplineWarp node's curves, or None for any other node.
     **/
    SplineWarpCurves* getSplineWarp() const;

    RectD getRegionOfDefinition(double time, int /* Python API: do not use ViewIdx */ view) const;

    static Param* createParamWrapperForKnob(const KnobIPtr& knob);

    void setSubGraphEditable(bool editable);

    std::list<ImageLayer> getAvailableLayers(int inputNb) const;

    /**
     * @brief The format, frame rate, pixel aspect ratio and bit depth this node puts out at the
     * given frame and view. They can differ from one frame to the next.
     **/
    RectI getOutputFormat(double time, int /* Python API: do not use ViewIdx */ view) const;

    double getFrameRate(double time, int /* Python API: do not use ViewIdx */ view) const;

    /**
     * @brief The value of the metadata key this node puts out at the given frame and view, as an
     * int, float, str or list, or None if the node has no such key. The frame defaults to the one
     * the calling expression is evaluated at, or outside an expression to the current one.
     **/
    PyObject* metadata(const QString& key) const;
    PyObject* metadata(const QString& key, double frame, int view = 0) const;

    /**
     * @brief The sorted keys of the metadata this node puts out at the given frame and view.
     **/
    QStringList metadataKeys() const;
    QStringList metadataKeys(double frame, int view = 0) const;

    /**
     * @brief Records that the expression at fromExprDimension of param reads this node's metadata,
     * so that it is refreshed when the metadata changes. Called by the expression dependency scan.
     **/
    void addMetadataAsDependencyOf(int fromExprDimension, Param* param);

    /**
     * @brief The scene this node puts out at the given view, read through its prims. Raises a
     * ValueError if the node puts out no scene. Reads nothing by itself.
     **/
    Scene scene(int view = 0) const;

    double getPixelAspectRatio(double time, int /* Python API: do not use ViewIdx */ view) const;

    Natron::ImageBitDepthEnum getBitDepth(double time, int /* Python API: do not use ViewIdx */ view) const;

    void setPagesOrder(const QStringList& pages);
};

NATRON_PYTHON_NAMESPACE_EXIT
NATRON_NAMESPACE_EXIT

#endif // NODEWRAPPER_H
