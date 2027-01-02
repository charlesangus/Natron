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

#ifndef NATRON_ENGINE_KNOBFILE_H
#define NATRON_ENGINE_KNOBFILE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <set>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
#include <QObject>
CLANG_DIAG_ON(deprecated)
#include <QMutex>
#include <QString>

#include "Engine/KnobTypes.h"
#include "Engine/ViewIdx.h"

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/******************************KnobFile**************************************/

class KnobFile
    : public QObject, public AnimatingKnobStringHelper
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &description,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobFile(holder, description, dimension, declaredByPlugin);
    }

    KnobFile(KnobHolder* holder,
             const std::string &description,
             int dimension,
             bool declaredByPlugin);

    virtual ~KnobFile();

    static const std::string & typeNameStatic();

    void setAsInputImage(bool isInputImage = true)
    {
        _isInputImage = isInputImage;
    }

    bool isInputImageFile() const
    {
        return _isInputImage;
    }

    /**
     * @brief The extensions the file dialog filters on, such as "usda". An empty list shows every
     * file. Input-image knobs filter on the readers' formats instead.
     **/
    void setFileExtensions(const std::vector<std::string>& extensions)
    {
        _fileExtensions = extensions;
    }

    const std::vector<std::string>& getFileExtensions() const
    {
        return _fileExtensions;
    }

    /**
     * @brief Makes the file dialog the one Read uses, which lists a numbered sequence as one entry
     * and, when one is picked, limits the node's time domain knobs to its frames; with opens
     * false, the plain one, which picks single files.
     **/
    void setOpensSequences(bool opens = true)
    {
        _opensSequences = opens;
    }

    bool opensSequences() const
    {
        return _isInputImage || _opensSequences;
    }

    /**
     * @brief Whether the knob shows its own reload icon: every file knob does until a Reload button
     * takes over, so a panel never has both. The icon runs reloadFile(), which only suits a node
     * that needs nothing more. A node whose reload does more, such as rereading USD layers, gets
     * its button from createReloadButton(), never from a KnobButton of its own.
     **/
    bool showsReloadButton() const
    {
        return !_reloadButton.lock();
    }

    /**
     * @brief Creates the node's Reload button on the knob's row, in place of the reload icon. The
     * node adds it to a page and does its reload when the button reaches knobChanged().
     **/
    KnobButtonPtr createReloadButton(const std::string& scriptName,
                                     const QString& hint);

    /**
     * @brief Hands this knob to a button another file knob's createReloadButton() made, for a node
     * with one Reload over several files, or to the Reload button an OFX plugin declares on the
     * knob's row.
     **/
    void setReloadButton(const KnobButtonPtr& button)
    {
        _reloadButton = button;
    }

    /**
     * @brief The node's Reload button, null when the knob reloads through its icon.
     **/
    KnobButtonPtr getReloadButton() const
    {
        return _reloadButton.lock();
    }

    void open_file()
    {
        Q_EMIT openFile();
    }

    /**
     * @brief What a Reload does: stamps the file or sequence again, so the node re-keys when the
     * file on disk differs from its last stamp, and drops what the holder cached of it. A file is
     * otherwise only looked at the first time it is hashed in a session. A node's Reload button
     * may call it as part of its reload, so it never presses that button.
     **/
    void reloadFile();

    /**
     * @brief The file the knob names at the given frame and view, with project variables expanded
     * (and a relative path made relative to the project) before any frame or view pattern is
     * substituted. The stored value is left as written.
     */
    std::string getFileName(int time, ViewSpec view);

    /**
     * @brief Resolved path of the single file the knob currently names, or an empty string
     * when the value is empty or names a frame sequence.
     **/
    std::string getSingleFilePath();

    /**
     * @brief The knob's current value with project variables expanded: a single file or a
     * frame sequence pattern.
     **/
    std::string getResolvedPath();

    /**
     * @brief getResolvedPath() as the knob's node reads it at time and view: in a render, a
     * variable the render's context sets takes its value there (see Project::canonicalizePath()).
     **/
    std::string getResolvedPathAt(double time, ViewIdx view);

    /**
     * @brief Whether the knob's value or a keyframe of it spells a project variable as [name].
     **/
    bool spellsPathVariables() const;

    /**
     * @brief Adds to stamps, by path, the FileStampRegistry stamp of each file or sequence the
     * knob names under context, a node's restricted render context, that differs from what it
     * names without one: the value's, or every keyframe's of an animated value, each file then
     * being stamped again by a Reload as the resolved one is. A path whose expansion depends on
     * the time through a binding (see Project::canonicalizePathUnder()), or a value given by an
     * expression or a link, adds FileStampRegistry::sessionStamp() under the empty path instead.
     **/
    void appendContextFileStamps(const RenderContextPtr& context, std::map<std::string, U64>* stamps);

    /**
     * @brief Forces the file or sequence the knob names to be stamped again on the next
     * content hash, and marks the holder's hash dirty.
     **/
    void invalidateFileStamp();

    /**
     * @brief The part of a Reload that reaches the other nodes: every other node with a file knob
     * covering the same files has its stamps dropped and its caches purged, and is re-keyed. Both
     * the knob's own reload and a node's Reload button call it, after reloading their own node.
     **/
    void reloadOtherNodesReadingTheseFiles();

    /**
     * @brief reloadOtherNodesReadingTheseFiles() for files reloaded, their stamps already dropped,
     * reaching the nodes of every project in the process except reloader: those with a file knob
     * covering one of paths, as above, and those reading one through another file
     * (EffectInstance::refreshFileDependencies()). Main thread only.
     **/
    static void reloadNodesReadingFiles(const std::vector<std::string>& paths,
                                        const EffectInstance* reloader);

    /**
     * @brief For a new reader of the file the knob names: if a stamp is recorded for its resolved
     * path and the disk no longer matches it, reloads as the node's Reload does, which also
     * refreshes every other node reading the file. Nothing is invalidated or purged otherwise, so
     * a reader that was already reading the file is never refreshed by this alone. Returns
     * whether it reloaded. Main thread only; does nothing elsewhere.
     **/
    bool refreshStaleStamp();

    /**
     * @brief refreshStaleStamp() if the knob's resolved path is no longer previousResolvedPath:
     * for a path set on an existing node by the user, a script or a paste.
     **/
    bool refreshStaleStampOnNewPath(const std::string& previousResolvedPath);

    /**
     * @brief refreshStaleStamp() on every file knob of nodes and of the nodes inside any group
     * among them: for nodes created or pasted as new readers.
     **/
    static void refreshStaleStampsOfNodes(const NodesList& nodes);

    /**
     * @brief Adds to paths every file and sequence the file knobs of the nodes of every open
     * project but except name or have stamped under a render context, and every output pattern
     * of their output file knobs: the stamps a reset of except must keep.
     **/
    static void appendPathsReadByOtherProjects(const Project* except,
                                               std::vector<std::string>* paths);

Q_SIGNALS:

    void openFile();

private:
    virtual void appendUnmemoizedContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual bool hasUnmemoizedContentHash() const OVERRIDE FINAL
    {
        return true;
    }

    /**
     * @brief a KnobFile is never animated but it's value may change, indicate this to the plug-in
     **/
    virtual bool evaluateValueChangeOnTimeChange() const OVERRIDE FINAL { return true; }

    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;
    static const std::string _typeNameStr;
    // The value and every keyframe of it, as written.
    void getPathTexts(std::vector<std::string>* texts) const;

    int _isInputImage;
    bool _opensSequences;
    KnobButtonWPtr _reloadButton;
    std::vector<std::string> _fileExtensions;

    // appendContextFileStamps() results by context hash, valid for one read-sets generation, and
    // every path one named, which a Reload stamps again.
    mutable QMutex _contextStampsMutex;
    U64 _contextStampsGeneration;
    std::map<U64, std::vector<std::pair<std::string, U64>>> _contextStamps;
    std::set<std::string> _contextPaths;
};

/******************************KnobOutputFile**************************************/

class KnobOutputFile
    :  public QObject, public KnobStringBase
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &description,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobOutputFile(holder, description, dimension, declaredByPlugin);
    }

    KnobOutputFile(KnobHolder* holder,
                   const std::string &description,
                   int dimension,
                   bool declaredByPlugin);
    static const std::string & typeNameStatic();

    void setAsOutputImageFile(bool isOutputImage = true)
    {
        _isOutputImage = isOutputImage;
    }

    /**
     * @brief The extensions the save dialog offers, the first selected, such as "ngeo". An empty
     * list offers every file. Output-image knobs offer the writers' formats instead.
     **/
    void setFileExtensions(const std::vector<std::string>& extensions)
    {
        _fileExtensions = extensions;
    }

    const std::vector<std::string>& getFileExtensions() const
    {
        return _fileExtensions;
    }

    bool isOutputImageFile() const
    {
        return _isOutputImage;
    }

    void open_file()
    {
        Q_EMIT openFile(_sequenceDialog && _isOutputImage);
    }

    void rewriteFile();

    void turnOffSequences()
    {
        _sequenceDialog = false;
    }

    bool isSequencesDialogEnabled() const
    {
        return _sequenceDialog;
    }

    /**
     * @brief Whether the knob shows its rewrite icon beside the file field. Off for nodes whose
     * written files are not rewritten from the field, such as the Write.
     **/
    void setShowsRewriteButton(bool shows)
    {
        _showsRewriteButton = shows;
    }

    bool showsRewriteButton() const
    {
        return _showsRewriteButton;
    }

    /**
     * @brief The file written at the given frame and view, with project variables expanded (and a
     * relative path made relative to the project) before any frame or view pattern is
     * substituted. The stored value is left as written.
     */
    QString generateFileNameAtTime(SequenceTime time, ViewSpec view);

    /**
     * @brief The stored value with project variables expanded, any frame or view pattern left in.
     */
    std::string getResolvedPattern();

Q_SIGNALS:

    void openFile(bool);

private:

    virtual bool evaluateValueChangeOnTimeChange() const OVERRIDE FINAL { return false; }

    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;

private:
    static const std::string _typeNameStr;
    bool _isOutputImage;
    bool _sequenceDialog;
    bool _showsRewriteButton;
    std::vector<std::string> _fileExtensions;
};


/******************************KnobPath**************************************/


/**
 * @brief The string value is encoded the following way:
 * <Name>Lala</Name><Value>MyValue</Value>
 **/
class KnobPath
    : public KnobTable
{
public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &description,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobPath(holder, description, dimension, declaredByPlugin);
    }

    KnobPath(KnobHolder* holder,
             const std::string &description,
             int dimension,
             bool declaredByPlugin);
    static const std::string & typeNameStatic();

    void setMultiPath(bool b);

    bool isMultiPath() const;

    /*
       @brief same as setMultiPath except that there will be only variable names, no values
     */
    void setAsStringList(bool b);
    bool getIsStringList() const;

    void getPaths(std::list<std::string>* paths);
    void prependPath(const std::string& path);
    void appendPath(const std::string& path);


    virtual int getColumnsCount() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return _isStringList ? 1 : 2;
    }

    virtual std::string getColumnLabel(int col) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        switch (col) {
        case 0:

            return "Name";
        case 1:

            return "Value";
        default:

            return "";
        }
    }

    virtual bool isCellEnabled(int row, int col, const QStringList& values) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isCellBracketDecorated(int row, int col) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool useEditButton() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return _isMultiPath && !_isStringList;
    }

private:

    static std::string generateUniquePathID(const std::list<std::vector<std::string> >& paths);
    virtual const std::string & typeName() const OVERRIDE FINAL;

private:
    static const std::string _typeNameStr;
    bool _isMultiPath;
    bool _isStringList;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_KNOBFILE_H
