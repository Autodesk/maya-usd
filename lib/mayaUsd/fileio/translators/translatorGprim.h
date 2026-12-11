//
// Copyright 2016 Pixar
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
#ifndef PXRUSDMAYA_TRANSLATOR_GPRIM_H
#define PXRUSDMAYA_TRANSLATOR_GPRIM_H

#include <mayaUsd/base/api.h>
#include <mayaUsd/fileio/primReaderContext.h>
#include <mayaUsd/fileio/primWriterContext.h>

#include <pxr/base/tf/token.h>
#include <pxr/pxr.h>
#include <pxr/usd/usdGeom/gprim.h>

#include <maya/MObject.h>

PXR_NAMESPACE_OPEN_SCOPE

enum GeomSidedness
{
    Derived,
    Single,
    Double
};

/// \brief Provides helper functions for reading UsdGeomGprim.
struct UsdMayaTranslatorGprim
{
    MAYAUSD_CORE_PUBLIC
    static void
    Read(const UsdGeomGprim& gprim, MObject mayaNode, UsdMayaPrimReaderContext* context);

    MAYAUSD_CORE_PUBLIC
    static void Write(
        const MObject&            mayaNode,
        const UsdGeomGprim&       gprim,
        UsdMayaPrimWriterContext* context,
        GeomSidedness             sidedness);

    /// Converts a value of the geomSidedness export job argument (see
    /// UsdMayaJobExportArgsTokens) to a GeomSidedness. Issues a coding error
    /// and returns GeomSidedness::Derived for an unsupported value.
    MAYAUSD_CORE_PUBLIC
    static GeomSidedness GetSidedness(const TfToken& sidednessArg);
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
