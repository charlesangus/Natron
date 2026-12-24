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

#ifndef Engine_Nodes_Scene_RenderTimeline_h
#define Engine_Nodes_Scene_RenderTimeline_h

#include <cstdio>
#include <string>

/**
 * @brief The passes of one render that changed what its delegate reported, kept in a bounded
 * text. The first entries are kept, and the last slot always holds the newest, so the pass a
 * render converged on is in the text however many passes changed before it. Diagnostics only.
 **/
class RenderTimeline {
public:
    static const int kMaxEntries = 32;

    struct State {
        long long requested = -1;
        long long written = -1;
        long long convergedResets = -1;
        long long memory = -1;
        bool converged = false;
        bool restartSeen = false;
        bool showsRestart = true; // false for a caller that does not watch for the restart
        std::string phase;
        int samples = -1; // shown, never compared: it grows on nearly every pass of a progressive render

        bool sameAs(const State& other) const
        {
            return requested == other.requested && written == other.written && convergedResets == other.convergedResets && memory == other.memory && converged == other.converged && restartSeen == other.restartSeen && phase == other.phase;
        }
    };

    // The annotation up to the sample counter it ends in, which changes every pass.
    static std::string phaseOf(const std::string& annotation)
    {
        const std::string::size_type sample = annotation.find("Sample ");

        return sample == std::string::npos ? annotation : annotation.substr(0, sample);
    }

    // True when state differs from the last one given, which is when the caller adds an entry.
    bool changed(const State& state)
    {
        if (_seen && _last.sameAs(state)) {
            return false;
        }
        _seen = true;
        _last = state;

        return true;
    }

    void append(const State& state,
                int pass,
                long long milliseconds)
    {
        char text[512];
        char samples[32] = "";
        const char* restart = !state.showsRestart ? "restart not watched" : (state.restartSeen ? "restart seen" : "restart unseen");
        if (state.samples >= 0) {
            std::snprintf(samples, sizeof(samples), "samples %d, ", state.samples);
        }
        std::snprintf(text, sizeof(text), "  pass %d +%lld ms: %sresets %lld/%lld/%lld, %s, %s, memory %lld, \"%s\"\n", pass, milliseconds, samples, state.requested, state.written,
                      state.convergedResets, state.converged ? "converged" : "running", restart, state.memory, state.phase.c_str());
        if (_entries < kMaxEntries - 1) {
            _head += text;
        } else {
            _newest = text;
        }
        ++_entries;
    }

    std::string text() const { return _head + _newest; }

    // Entries that were replaced by a newer one and are not in the text.
    int omitted() const { return _entries > kMaxEntries ? _entries - kMaxEntries : 0; }

private:
    std::string _head;
    std::string _newest;
    State _last;
    bool _seen = false;
    int _entries = 0;
};

#endif // Engine_Nodes_Scene_RenderTimeline_h
