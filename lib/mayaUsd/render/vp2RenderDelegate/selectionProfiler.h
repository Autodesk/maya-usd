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
#ifndef HDVP2_SELECTION_PROFILER_H
#define HDVP2_SELECTION_PROFILER_H

#include "debugCodes.h"

#include <cxx17_legacy_support.h>

#include <pxr/base/tf/debug.h>
#include <pxr/pxr.h>

#include <maya/MProfiler.h>
#include <maya/MString.h>
#include <maya/MTimer.h>

#include <cstddef>

PXR_NAMESPACE_OPEN_SCOPE

/*! \brief Profiles VP2 selection performance using existing profiling and
    logging mechanisms.

    - Maya Profiler: Records UpdateSelectionStates, PopulateSelection,
      SelectionSync and updateUfeIdentifiers as MProfilingScope events
      under the HdVP2RenderDelegate category.

    - TF_DEBUG: When HDVP2_DEBUG_SELECTION is enabled, prints an aggregated
      timing report in the Script Editor using MTimer:

        <proxy shape> selection: <total> ms
          pick          <ms> ms  <%>  <hits> hits -> <items> UFE items
            resolve     <ms> ms
            prim        <ms> ms
            ufe         <ms> ms
          update        <ms> ms  <%>
            populate    <ms> ms  <%>  <ufe items> UFE items
            sync        <ms> ms
            other       <ms> ms

    Total measures wall-clock time from the last selection pass's update
    to highlight readiness, excluding frame drawing. Non-viewport
    selection changes (e.g. Outliner) report "total n/a".

    Pick timings cover only the last selection pass, excluding earlier
    passes such as preselection highlighting. Individual pick hits and
    path resolutions are also profiled when debugging is enabled.
    "Other" primarily accounts for marking rprims dirty.
*/
namespace HdVP2SelectionProfiler {

//! std::optional in C++17 builds, boost::optional in C++14 ones.
template <typename T> using Optional = MayaUsdCxxLegacySupport::optional<T>;

enum Stage
{
    kPickResolve,    //!< Pick hit: rprim and instance to USD path.
    kPickPrim,       //!< Pick hit: prim lookup, selectability and kind.
    kPickUfe,        //!< Pick hit: UFE item creation and append.
    kPathSingle,     //!< One GetScenePrimPath call.
    kPathBatch,      //!< One GetScenePrimPaths call.
    kPopulate,       //!< Rebuilding the active Hydra selections.
    kSync,           //!< The rprim sync that redraws the highlight.
    kUfeIdentifiers, //!< updateUfeIdentifiers updating a render item.
    kUpdate,         //!< The whole selection update; reports when it ends.
    kStageCount
};

//! Whether the report ,and the per-hit events are wanted.
inline bool IsEnabled() { return TfDebug::IsEnabled(HDVP2_DEBUG_SELECTION); }

//! Starts a selection pass. Picking is reported for the last pass only.
void BeginSelectionPass(const void* owner);

//! Records the size of the UFE selection being populated.
void CountUfeItems(const void* owner, std::size_t items);

/*! \brief Prints the totals of one ProxyRenderDelegate if a selection update
    ended since the last report, then resets them either way.

    Called at the end of every ProxyRenderDelegate::update that is not a
    selection pass, so "total" spans the whole update that synced the
    highlight. A selection pass's data is only kept until that next update: if
    the pick did not change the selection, it is dropped there unreported.
*/
void EndUpdate(const void* owner);

//! An MTimer read in laps, in milliseconds.
class Stopwatch
{
public:
    Stopwatch() { _timer.beginTimer(); }

    double LapMs()
    {
        _timer.endTimer();
        const double ms = _timer.elapsedTime() * 1000.0;
        _timer.beginTimer();
        return ms;
    }

private:
    MTimer _timer;
};

//! Times a block as one stage and always records it in the profiler.
class Scope
{
public:
    Scope(const void* owner, Stage stage, const MString& name = MString());
    ~Scope();

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    const void*               _owner;
    const Stage               _stage;
    const MString             _name;
    Optional<Stopwatch>       _watch;
    Optional<MProfilingScope> _profiling;
};

/*! \brief  Records one scene path resolution, single or batched, as a profiler
            event.
*/
class PathResolution
{
public:
    explicit PathResolution(Stage stage);

    PathResolution(const PathResolution&) = delete;
    PathResolution& operator=(const PathResolution&) = delete;

private:
    Optional<MProfilingScope> _profiling;
};

/*! \brief  Times one getInstancedSelectionPath call.
 */
class PickHit
{
public:
    explicit PickHit(const void* owner);
    ~PickHit();

    void Mark(Stage next);

    PickHit(const PickHit&) = delete;
    PickHit& operator=(const PickHit&) = delete;

private:
    const void*               _owner;
    Stage                     _current = kPickResolve;
    Optional<Stopwatch>       _watch;
    Optional<Stopwatch>       _total;
    Optional<MProfilingScope> _profiling;
};

} // namespace HdVP2SelectionProfiler

PXR_NAMESPACE_CLOSE_SCOPE

#endif
