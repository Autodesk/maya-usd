//
// Copyright 2026 Sony Interactive Entertainment
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
#include "selectionProfiler.h"

#include "renderDelegate.h"

#include <maya/MGlobal.h>

#include <chrono>
#include <iomanip>
#include <locale>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>

PXR_NAMESPACE_OPEN_SCOPE

namespace HdVP2SelectionProfiler {

namespace {

const char* StageName(Stage stage)
{
    static const char* const names[kStageCount] = {
        "PickResolve",           "PickPrim",          "PickUfe",       "GetScenePrimPath",
        "GetScenePrimPaths",     "PopulateSelection", "SelectionSync", "updateUfeIdentifiers",
        "UpdateSelectionStates",
    };
    return names[stage];
}

struct Totals
{
    double      ms[kStageCount] = {};
    std::size_t count[kStageCount] = {};
    std::size_t hits = 0;
    double      pickMs = 0;
    std::size_t ufeItems = 0;

    Optional<std::chrono::steady_clock::time_point> passStart;

    bool    reportPending = false;
    MString name;
};

struct Registry
{
    std::mutex                              mutex;
    std::unordered_map<const void*, Totals> totals;
};

Registry& GetRegistry()
{
    static Registry registry;
    return registry;
}

template <class Update> void UpdateTotals(const void* owner, Update update)
{
    Registry&                   registry = GetRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    update(registry.totals[owner]);
}

} // namespace

void BeginSelectionPass(const void* owner)
{
    if (!IsEnabled()) {
        return;
    }

    UpdateTotals(owner, [](Totals& t) {
        t = Totals();
        t.passStart = std::chrono::steady_clock::now();
    });
}

void CountUfeItems(const void* owner, std::size_t items)
{
    if (IsEnabled()) {
        UpdateTotals(owner, [items](Totals& t) { t.ufeItems = items; });
    }
}

namespace {

void AppendLine(std::string& out, const std::string& text)
{
    out += text;
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    out += '\n';
}

std::string Fixed(double value, int decimals)
{
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::fixed << std::setprecision(decimals) << value;
    return stream ? stream.str() : std::string("?");
}

std::string PadLeft(const std::string& text, std::size_t width)
{
    return text.size() < width ? std::string(width - text.size(), ' ') + text : text;
}

std::string PadRight(const std::string& text, std::size_t width)
{
    return text.size() < width ? text + std::string(width - text.size(), ' ') : text;
}

void AppendRow(
    std::string&       out,
    const char*        label,
    double             ms,
    double             totalMs,
    const std::string& note = std::string())
{
    const std::string share = totalMs > 0 ? Fixed(100.0 * ms / totalMs, 0) + "%" : std::string();
    AppendLine(
        out,
        PadRight(label, 12) + PadLeft(Fixed(ms, 1), 10) + " ms " + PadLeft(share, 4) + "  " + note);
}

std::string FormatReport(const Totals& t)
{
    static const char divider[]
        = "------------------------------------------------------------------------";

    double totalMs = 0;
    if (t.passStart) {
        totalMs = std::chrono::duration<double, std::milli>(
                      std::chrono::steady_clock::now() - *t.passStart)
                      .count();
    }

    const double other = t.ms[kUpdate] - t.ms[kPopulate] - t.ms[kSync];

    std::string out;
    AppendLine(out, divider);

    out += t.name.asChar();
    if (t.passStart) {
        AppendLine(out, " selection: " + Fixed(totalMs, 1) + " ms");
    } else {
        AppendLine(out, " selection: total n/a (no viewport selection pass)");
    }

    AppendRow(
        out,
        "  pick",
        t.pickMs,
        totalMs,
        std::to_string(t.hits) + " hits -> " + std::to_string(t.count[kPickUfe]) + " UFE items");
    AppendRow(out, "    resolve", t.ms[kPickResolve], 0);
    AppendRow(out, "    prim", t.ms[kPickPrim], 0);
    AppendRow(out, "    ufe", t.ms[kPickUfe], 0);

    AppendRow(out, "  update", t.ms[kUpdate], totalMs);
    AppendRow(
        out, "    populate", t.ms[kPopulate], totalMs, std::to_string(t.ufeItems) + " UFE items");
    AppendRow(out, "    sync", t.ms[kSync], 0);
    AppendRow(out, "    other", other > 0 ? other : 0.0, 0);

    out += divider;
    return out;
}

} // namespace

void EndUpdate(const void* owner)
{
    if (!IsEnabled()) {
        return;
    }

    std::string report;
    UpdateTotals(owner, [&report](Totals& t) {
        if (t.reportPending) {
            report = FormatReport(t);
        }
        // Reset even without a report. A pick that left the selection unchanged
        // reports nothing, and its hits and start time must not end up in the
        // report of a later selection change, such as one made in the Outliner.
        t = Totals();
    });

    // Print outside the lock. ProxyRenderDelegate::update runs on the main thread.
    if (!report.empty()) {
        MGlobal::displayInfo(MString(report.c_str()));
    }
}

Scope::Scope(const void* owner, Stage stage, const MString& name)
    : _owner(owner)
    , _stage(stage)
    , _name(name)
{
    _profiling.emplace(
        HdVP2RenderDelegate::sProfilerCategory,
        MProfiler::kColorC_L2,
        StageName(stage),
        _name.length() ? _name.asChar() : nullptr);

    if (IsEnabled()) {
        _watch.emplace();
    }
}

Scope::~Scope()
{
    if (!_watch) {
        return;
    }

    const double ms = _watch->LapMs();
    UpdateTotals(_owner, [this, ms](Totals& t) {
        t.ms[_stage] += ms;
        ++t.count[_stage];
        if (_stage == kUpdate) {
            t.reportPending = true;
            t.name = _name;
        }
    });
}

PathResolution::PathResolution(Stage stage)
{
    if (IsEnabled()) {
        _profiling.emplace(
            HdVP2RenderDelegate::sProfilerCategory, MProfiler::kColorD_L2, StageName(stage));
    }
}

PickHit::PickHit(const void* owner)
    : _owner(owner)
{
    if (IsEnabled()) {
        _watch.emplace();
        _total.emplace();
        _profiling.emplace(
            HdVP2RenderDelegate::sProfilerCategory, MProfiler::kColorD_L3, "PickHit");
    }
}

void PickHit::Mark(Stage next)
{
    if (_watch) {
        const double ms = _watch->LapMs();
        const Stage  current = _current;
        UpdateTotals(_owner, [current, ms](Totals& t) {
            t.ms[current] += ms;
            ++t.count[current];
        });
        _current = next;
    }
}

PickHit::~PickHit()
{
    if (_watch) {
        Mark(_current);
        const double ms = _total->LapMs();
        UpdateTotals(_owner, [ms](Totals& t) {
            ++t.hits;
            t.pickMs += ms;
        });
    }
}

} // namespace HdVP2SelectionProfiler

PXR_NAMESPACE_CLOSE_SCOPE
