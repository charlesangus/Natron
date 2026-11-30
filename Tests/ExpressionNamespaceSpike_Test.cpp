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

#include <iostream>
#include <string>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Project.h"
#include "Global/PythonUtils.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

namespace {

// Expression functions are built the way KnobHelper::executeExpression builds them, against a
// stand-in group whose siblings are plain Python objects, so that only name resolution differs
// between the forms.
const char* const kSpikeScript = R"PY(
import builtins as m266_builtins
import gc as m266_gc
import math as m266_math
import re as m266_re
import statistics as m266_statistics
import sys as m266_sys
import time as m266_time_mod
import __main__ as m266_main

M266_G = m266_main.__dict__
M266_MISS = object()
M266_SIZES = (10, 100, 1000, 5000)
M266_FORMS = ('prelude', 'shim', 'shimCached', 'referenced')
M266_EXPR = 'S0.gain * sin(frame) + max(1, 2) + m266_helper()'
M266_IDENT = m266_re.compile(r'[A-Za-z_][A-Za-z0-9_]*')

m266_reads = set()


class M266Knob(object):
    __slots__ = ('owner', 'name')

    def __init__(self, owner, name):
        self.owner = owner
        self.name = name

    def getValue(self, dimension=0):
        m266_reads.add((self.owner, self.name))
        return 1.0


class M266Node(object):
    def __init__(self, name):
        self.name = name
        self.gain = 0.5
        self.mix = M266Knob(name, 'mix')


class M266App(object):
    pass


def m266_make_app(n):
    app = M266App()
    for i in range(n):
        name = 'S%d' % i
        setattr(app, name, M266Node(name))
    return app


def m266_helper():
    return 1.0


class M266Namespace(dict):
    __slots__ = ('_group',)

    def __missing__(self, key):
        value = self._group.get(key, M266_MISS)
        if value is M266_MISS:
            value = M266_G.get(key, M266_MISS)
            if value is M266_MISS:
                raise KeyError(key)
        return value


class M266CachedNamespace(dict):
    __slots__ = ('_group',)

    def __missing__(self, key):
        value = self._group.get(key, M266_MISS)
        if value is M266_MISS:
            value = M266_G.get(key, M266_MISS)
            if value is M266_MISS:
                value = m266_builtins.__dict__.get(key, M266_MISS)
                if value is M266_MISS:
                    raise KeyError(key)
        dict.__setitem__(self, key, value)
        return value

    def m266_invalidate(self):
        self.clear()
        m266_seed(self)


def m266_seed(ns):
    ns['__builtins__'] = M266_G['__builtins__']
    ns['sin'] = M266_G.get('sin', m266_math.sin)
    ns['m266_helper'] = M266_G['m266_helper']


def m266_prelude(names):
    return ''.join('    if hasattr(m266_app,"%s"):\n        %s = m266_app.%s\n' % (s, s, s) for s in names)


def m266_build(form, app, body):
    siblings = sorted(vars(app).keys())
    if form == 'prelude':
        declarations = m266_prelude(siblings)
    elif form == 'referenced':
        used = set(M266_IDENT.findall(body))
        declarations = m266_prelude([s for s in siblings if s in used])
    else:
        declarations = ''
    lines = ''.join('    %s\n' % l for l in body.split('\n'))
    src = 'def m266_fn(frame, view):\n' + declarations + lines + '    return ret\n'
    code = compile(src, '<m266-%s>' % form, 'exec')
    if form in ('shim', 'shimCached'):
        ns = M266Namespace() if form == 'shim' else M266CachedNamespace()
        ns._group = vars(app)
        m266_seed(ns)
        exec(code, ns)
        fn = dict.__getitem__(ns, 'm266_fn')
        dict.__delitem__(ns, 'm266_fn')
        return fn, ns
    exec(code, M266_G)
    fn = M266_G.pop('m266_fn')
    return fn, None


def m266_graph_changed(ns):
    if isinstance(ns, M266CachedNamespace):
        ns.m266_invalidate()


def m266_time(fn, app):
    M266_G['m266_app'] = app
    fn(1.0, 0)
    gcWasEnabled = m266_gc.isenabled()
    m266_gc.disable()
    try:
        k = 1
        while True:
            t0 = m266_time_mod.perf_counter_ns()
            for _ in range(k):
                fn(1.0, 0)
            dt = m266_time_mod.perf_counter_ns() - t0
            if dt >= 50000000 or k >= (1 << 22):
                break
            k *= 2
        samples = []
        for _ in range(15):
            t0 = m266_time_mod.perf_counter_ns()
            for _ in range(k):
                fn(1.0, 0)
            samples.append((m266_time_mod.perf_counter_ns() - t0) / float(k))
    finally:
        if gcWasEnabled:
            m266_gc.enable()
    return m266_statistics.median(samples)


def m266_call(form, app, body, mutate=None):
    fn, ns = m266_build(form, app, body)
    M266_G['m266_app'] = app
    first = fn(1.0, 0)
    if mutate is not None:
        mutate(app)
        m266_graph_changed(ns)
    try:
        return ('ok', first, fn(1.0, 0))
    except Exception as e:
        return ('raise', first, isinstance(e, NameError), type(e).__name__, str(e))


def m266_check_helper(form):
    app = m266_make_app(20)
    fn, ns = m266_build(form, app, 'ret = m266_late() + m266_helper()')
    M266_G['m266_late'] = lambda: 2.0
    try:
        M266_G['m266_app'] = app
        return fn(1.0, 0) == 3.0, ''
    except Exception as e:
        return False, '%s: %s' % (type(e).__name__, e)
    finally:
        del M266_G['m266_late']


def m266_check_builtins(form):
    app = m266_make_app(20)
    fn, ns = m266_build(form, app, 'ret = sin(0.0) + max(1, 2) + abs(-1)')
    M266_G['m266_app'] = app
    try:
        return fn(1.0, 0) == 3.0, ''
    except Exception as e:
        return False, '%s: %s' % (type(e).__name__, e)


def m266_unknown_error(form):
    app = m266_make_app(20)
    fn, ns = m266_build(form, app, 'ret = M266Nope + 1')
    M266_G['m266_app'] = app
    try:
        fn(1.0, 0)
    except Exception as e:
        return type(e), str(e)
    return None, ''


def m266_check_unknown(form):
    baseType, baseText = m266_unknown_error('prelude')
    excType, text = m266_unknown_error(form)
    ok = excType is not None and issubclass(excType, NameError) and text == baseText
    return ok, '%s: %s' % (excType.__name__ if excType else 'none', text)


def m266_rename_s0(app):
    node = app.S0
    delattr(app, 'S0')
    setattr(app, 'S0r', node)


def m266_delete_s0(app):
    delattr(app, 'S0')


def m266_delete_s5(app):
    delattr(app, 'S5')


def m266_check_gone(form):
    notes = []
    ok = True
    for label, mutate in (('renamed', m266_rename_s0), ('deleted', m266_delete_s0)):
        r = m266_call(form, m266_make_app(20), 'ret = S0.gain', mutate)
        if r[0] == 'raise' and r[2]:
            notes.append('%s -> %s: %s' % (label, r[3], r[4]))
        else:
            ok = False
            notes.append('%s -> %r' % (label, r))
    return ok, '; '.join(notes)


def m266_check_unrelated(form):
    r = m266_call(form, m266_make_app(20), 'ret = S0.gain', m266_delete_s5)
    return r[0] == 'ok' and r[2] == 0.5, repr(r)


def m266_listeners(form):
    app = m266_make_app(20)
    fn, ns = m266_build(form, app, 'S0.mix.getValue(0)\nS1.mix.getValue(0)\nret = 0')
    M266_G['m266_app'] = app
    m266_reads.clear()
    fn(0, 0)
    return set(m266_reads)


def m266_check_listeners(form):
    expected = m266_listeners('prelude')
    got = m266_listeners(form)
    return got == expected and len(expected) == 2, repr(sorted(got))


M266_CHECKS = (
    ('helper defined in __main__ is visible', m266_check_helper),
    ('builtins sin/max/abs resolve', m266_check_builtins),
    ('unknown name: NameError, same text as prelude', m266_check_unknown),
    ('renamed or deleted sibling not found on 2nd call', m266_check_gone),
    ('unrelated deleted sibling does not affect it', m266_check_unrelated),
    ('listener pass registers the same reads', m266_check_listeners),
)

m266_out = []
m266_out.append('Python %s' % m266_sys.version.replace('\n', ' '))
m266_out.append('sin present in __main__ before the spike: %s' % ('sin' in M266_G))

m266_probe = M266Namespace()
m266_probe._group = {'m266_only_missing': 7}
m266_seed(m266_probe)
exec(compile('def m266_probe_fn():\n    return m266_only_missing\n', '<m266-probe>', 'exec'), m266_probe)
m266_out.append('LOAD_GLOBAL honours __missing__ on a dict-subclass globals: %s' % (dict.__getitem__(m266_probe, 'm266_probe_fn')() == 7))
m266_out.append('')

m266_times = {}
for m266_n in M266_SIZES:
    m266_app = m266_make_app(m266_n)
    for m266_form in M266_FORMS:
        m266_fn, m266_ns = m266_build(m266_form, m266_app, 'ret = ' + M266_EXPR)
        M266_G['m266_app'] = m266_app
        assert m266_fn(1.0, 0) == 0.5 * m266_math.sin(1.0) + 2 + 1.0, m266_form
        m266_times[(m266_n, m266_form)] = m266_time(m266_fn, m266_app)

m266_out.append('Median ns per evaluation of `%s` (15 rounds):' % M266_EXPR)
m266_out.append('')
m266_out.append('| N | prelude (a) | shim (b) | shim cached (b+) | referenced-names (c) | b - c |')
m266_out.append('|---|---|---|---|---|---|')
for m266_n in M266_SIZES:
    m266_t = [m266_times[(m266_n, m266_f)] for m266_f in M266_FORMS]
    m266_out.append('| %d | %.0f | %.0f | %.0f | %.0f | %+.0f |' % (m266_n, m266_t[0], m266_t[1], m266_t[2], m266_t[3], m266_t[1] - m266_t[3]))
m266_out.append('')

m266_results = {}
m266_out.append('| Check | prelude (a) | shim (b) | shim cached (b+) | referenced-names (c) |')
m266_out.append('|---|---|---|---|---|')
m266_notes = []
for m266_label, m266_check in M266_CHECKS:
    m266_row = []
    for m266_form in M266_FORMS:
        try:
            m266_ok, m266_note = m266_check(m266_form)
        except Exception as m266_e:
            m266_ok, m266_note = False, 'check raised %s: %s' % (type(m266_e).__name__, m266_e)
        m266_results[(m266_label, m266_form)] = m266_ok
        m266_row.append('pass' if m266_ok else 'fail')
        if m266_note:
            m266_notes.append('- %s / %s: %s' % (m266_label, m266_form, m266_note))
    m266_out.append('| %s | %s |' % (m266_label, ' | '.join(m266_row)))
m266_out.append('')
m266_out.append('Notes:')
m266_out.extend(m266_notes)
m266_out.append('')

m266_faster = m266_times[(5000, 'shim')] <= m266_times[(5000, 'referenced')]
m266_close = (m266_times[(10, 'shim')] - m266_times[(10, 'referenced')]) <= 1000.0
m266_checksOk = all(m266_results[(m266_l, 'shim')] for m266_l, _ in M266_CHECKS if m266_results[(m266_l, 'referenced')])
m266_out.append('Rule: shim no slower than referenced-names at N=5000: %s' % m266_faster)
m266_out.append('Rule: shim within 1 us of referenced-names at N=10: %s' % m266_close)
m266_out.append('Rule: shim passes every check referenced-names passes: %s' % m266_checksOk)
m266_out.append('Chosen form: %s' % ('shim' if (m266_faster and m266_close and m266_checksOk) else 'referenced-names-only'))

m266_report = '\n'.join(m266_out)

for m266_k in [k for k in list(globals().keys()) if (k.startswith('m266_') or k.startswith('M266')) and k != 'm266_report']:
    globals().pop(m266_k, None)
globals().pop('m266_k', None)
)PY";

} // namespace

class ExpressionNamespaceSpike
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }
};

TEST_F(ExpressionNamespaceSpike, TimesAndChecksEachForm)
{
    std::string error;
    bool ok = interpretPythonScript(kSpikeScript, &error, 0);
    ASSERT_TRUE(ok) << error;

    std::string report;
    {
        PythonGILLocker gil;
        PyObject* mainDict = PyModule_GetDict(getMainModule());
        PyObject* value = PyDict_GetItemString(mainDict, "m266_report");
        ASSERT_NE(value, nullptr);
        report = PyStringToStdString(value);
        PyDict_DelItemString(mainDict, "m266_report");
    }
    std::cout << "\n===== M266 expression namespace spike =====\n"
              << report << "\n===========================================\n"
              << std::flush;
    EXPECT_FALSE(report.empty());
}
