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

#ifndef Gui_KernelSignaturePopup_h
#define Gui_KernelSignaturePopup_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <vector>

#include <QFrame>
#include <QString>

#include "Global/GlobalDefines.h"

class QLabel;

NATRON_NAMESPACE_ENTER

struct KernelCatalogueFunction;
struct KernelCatalogueOverload;

/**
 * @brief The signature help a kernel code editor shows while the cursor is inside a call: every
 * overload of the called function, one highlighted with the parameter being typed in bold, then the
 * function's summary and that parameter's description.
 *
 * It is a tool-tip window that never takes focus; the editor keeps every key and forwards only the
 * ones that cycle the highlighted overload.
 **/
class KernelSignaturePopup
    : public QFrame {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit KernelSignaturePopup(QWidget* parent);

    virtual ~KernelSignaturePopup();

    /**
     * @brief Shows overloads of function, best match first, for the argument at argIndex. The
     * overload the user cycled to stays highlighted while the same function is shown and still has it.
     **/
    void setCall(const KernelCatalogueFunction& function,
                 const std::vector<const KernelCatalogueOverload*>& overloads,
                 std::size_t argIndex);

    /**
     * @brief Forgets the call shown, so the next setCall() highlights its best match.
     **/
    void reset();

    /**
     * @brief Moves the highlight step overloads on, wrapping around.
     **/
    void cycle(int step);

    int overloadCount() const
    {
        return int(_overloads.size());
    }

    /**
     * @brief The rich text the popup shows.
     **/
    QString richText() const;

    /**
     * @brief The overload as rich text, result name(type name, ...), with parameter boldParam in
     * bold; -1 makes none bold, and an index past the parameters makes a variadic tail bold.
     **/
    static QString signatureHtml(const KernelCatalogueFunction& function,
                                 const KernelCatalogueOverload& overload,
                                 int boldParam);

private:
    void render();

private:
    QLabel* _label;
    const KernelCatalogueFunction* _function;
    std::vector<const KernelCatalogueOverload*> _overloads;
    std::size_t _argIndex;
    int _current;
    const KernelCatalogueOverload* _cycledTo;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KernelSignaturePopup_h
