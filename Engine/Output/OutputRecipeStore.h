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

#ifndef Engine_Output_OutputRecipeStore_h
#define Engine_Output_OutputRecipeStore_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <mutex>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/Icc/IccProfile.h"
#include "Engine/Output/OutputRecipe.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The output recipes on disk: the shipped ones, the user's folder and the shared folders, and
 * the ICC profiles beside them in each folder's Profiles folder.
 *
 * What is loaded is an immutable snapshot that any thread can hold. Every member that touches the
 * disk is marked so and is for a worker thread; they are serialised among themselves and each one
 * that writes refreshes the snapshot before it returns. Nothing watches the folders: refresh() when
 * a window or menu that lists recipes opens.
 **/
class OutputRecipeStore {
public:
    enum Origin {
        eOriginShipped,
        eOriginUser,
        eOriginShared,
    };

    struct Folders {
        // Its Profiles folder holds the ICC files.
        QString user;
        // Searched in order, after the user's folder.
        QStringList shared;

        // <config>/OutputRecipes and the Recipe Folders preference. Reads the preferences, so
        // call it on the main thread.
        static Folders defaults();
    };

    struct Entry {
        OutputRecipe recipe;
        Origin origin = eOriginShipped;
        // Empty for a shipped recipe.
        QString path;
        bool readOnly = true;
        // Another entry with the same ID wins: a shipped one, or one earlier in the search order.
        bool shadowed = false;
        QString shadowedBy;
    };

    struct Unreadable {
        QString path;
        Origin origin;
        QString reason;
    };

    struct ProfileFile {
        QString path;
        QString fileName;
        Origin origin;
        // Null when the file cannot be read as a profile; error then says why.
        IccProfile::Ptr profile;
        QString error;
    };

    struct Snapshot {
        Folders folders;
        // Shipped first, then the user's folder, then each shared folder.
        std::vector<Entry> recipes;
        std::vector<Unreadable> unreadable;
        std::vector<ProfileFile> profiles;

        // The entry that wins for @p id, or null.
        const Entry* find(const QString& id) const;
    };

    typedef std::shared_ptr<const Snapshot> SnapshotPtr;

    enum ProfileRole {
        eRoleFile,
        eRoleProof,
    };

    struct ProfileResolution {
        enum Status {
            eStatusNone, ///< no profile is set
            eStatusPicture, ///< the picture's own space, no ICC
            eStatusResolved,
            eStatusChanged, ///< a file under the recorded name now has other bytes
            eStatusMissing,
            eStatusUnusable, ///< found, but cannot serve the role
        };

        Status status = eStatusNone;
        // The recorded bytes, when the store still has them.
        IccProfile::Ptr profile;
        QString path;
        // eStatusChanged: the profile now under the recorded name.
        IccProfile::Ptr changedTo;
        QString changedToPath;
        QString message;
    };

    struct Usability {
        bool exportUsable = false;
        bool proofUsable = false;
        QString exportMessage;
        QString proofMessage;
        ProfileResolution file;
        ProfileResolution proof;
    };

    explicit OutputRecipeStore(const Folders& folders);

    /**
     * @brief The application's store, made on first use with Folders::defaults(), so first use is on
     * the main thread. Its snapshot holds only the shipped recipes until a refresh.
     **/
    static std::shared_ptr<OutputRecipeStore> instance();

    Folders folders() const;
    // Applies on the next refresh.
    void setFolders(const Folders& folders);

    SnapshotPtr snapshot() const;

    // Disk. Rescans every folder and replaces the snapshot.
    SnapshotPtr refresh();

    /**
     * @brief Disk. Writes the recipe into its own file, or into the user's folder when it has none,
     * through a temporary file and a rename, with its revision raised. Refuses a shipped or
     * read-only recipe, a recipe with errors, and a path that holds an unreadable file.
     **/
    bool saveRecipe(const OutputRecipe& recipe, OutputRecipe* saved, QString* error);

    // Disk. Saves a copy of the recipe @p id in the user's folder, named "<name> copy".
    bool duplicateRecipe(const QString& id, OutputRecipe* copy, QString* error);

    // Disk. Deletes a recipe file the user can write; never a shipped or unreadable one.
    bool deleteRecipe(const QString& id, QString* error);

    /**
     * @brief Disk. Copies an ICC file into the user's Profiles folder once IccProfile accepts it,
     * under its own file name. When another profile already has that name, that one is kept as
     * "<name>-<first 8 hex of its hash>" so recipes that used it still find their bytes.
     **/
    bool importProfile(const QString& path, OutputRecipe::ProfileRef* ref, QString* error);

    /**
     * @brief Disk. Writes one recipe to @p path, with its ICC files as base64 when @p withProfiles.
     * Built-in profiles are never written.
     **/
    bool exportRecipe(const QString& id, const QString& path, bool withProfiles, QString* error);

    /**
     * @brief Disk. Reads a file exportRecipe() wrote, or a plain recipe file, and saves the recipe
     * in the user's folder with the profiles it carries. Keeps the recipe's ID unless that ID is
     * already in the store. A carried profile never replaces one already in the store: when its
     * name is taken by other bytes it is stored as "<name>-<first 8 hex of its hash>", and the
     * recipe is pointed at whatever name its bytes are stored under.
     **/
    bool importRecipe(const QString& path, OutputRecipe* imported, QString* error);

    // From the snapshot; no disk.
    ProfileResolution resolveProfile(const OutputRecipe::ProfileRef& ref, ProfileRole role, bool allowProofProfileAsFileProfile) const;
    Usability usability(const OutputRecipe& recipe) const;
    QString copyName(const QString& name) const;

    // Why @p profile cannot serve @p role; empty when it can.
    static QString unusableReason(const IccProfile& profile, ProfileRole role, bool allowProofProfileAsFileProfile);

    static QString profilesFolder(const QString& recipeFolder);

private:
    SnapshotPtr scan(const Folders& folders) const;
    SnapshotPtr rescanLocked();
    bool writeRecipeLocked(const OutputRecipe& recipe, const QString& path, OutputRecipe* saved, QString* error);
    enum NameClash {
        eNameClashKeepIncoming,
        eNameClashKeepExisting,
    };
    bool storeProfileBytesLocked(const IccProfile::Bytes& bytes, const QString& fileName, NameClash clash, OutputRecipe::ProfileRef* ref, QString* error);

    mutable std::mutex _stateMutex;
    std::mutex _diskMutex;
    Folders _folders;
    SnapshotPtr _snapshot;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Output_OutputRecipeStore_h
