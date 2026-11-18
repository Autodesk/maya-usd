//
// Copyright 2026 Autodesk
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
#include "gaussianSplatPointEdits.h"

#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/arrayEdit.h>
#include <pxr/base/vt/arrayEditBuilder.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>

#include <maya/MFloatVectorArray.h>
#include <maya/MFnDagNode.h>
#include <maya/MFnDependencyNode.h>
#include <maya/MFnFloatVectorArrayData.h>
#include <maya/MFnIntArrayData.h>
#include <maya/MIntArray.h>
#include <maya/MPlug.h>

#include <cmath>
#include <utility>

// The TF diagnostic macros expect the pxr namespace.
PXR_NAMESPACE_USING_DIRECTIVE

namespace MAYAUSD_NS_DEF {

namespace {

bool isGaussianSplatShape(const MObject& node)
{
    MStatus                 status;
    const MFnDependencyNode depFn(node, &status);
    return status == MS::kSuccess && depFn.typeName() == GaussianSplatMayaNames::kNodeType;
}

// Returns the MObject held by a typed plug. It is null if the plug has never been set.
MObject plugData(const MFnDependencyNode& depFn, const char* name, MStatus* status)
{
    const MPlug plug = depFn.findPlug(name, true, status);
    if (*status != MS::kSuccess) {
        return MObject();
    }
    return plug.asMObject(status);
}

bool readVectors(
    const MFnDependencyNode&      depFn,
    const char*                   name,
    std::vector<PXR_NS::GfVec3f>* out)
{
    out->clear();
    MStatus       status;
    const MObject data = plugData(depFn, name, &status);
    if (status != MS::kSuccess) {
        return false;
    }
    if (data.isNull()) {
        return true;
    }
    MFnFloatVectorArrayData fn(data, &status);
    if (status != MS::kSuccess) {
        return false;
    }
    const MFloatVectorArray array = fn.array();
    out->reserve(array.length());
    for (unsigned int i = 0; i < array.length(); ++i) {
        out->emplace_back(array[i].x, array[i].y, array[i].z);
    }
    return true;
}

// Reads an attribute into a fresh array, converting half values to float. The result is empty
// if the attribute is invalid, has no value, or its value cannot be converted.
template <typename T> T readArray(const PXR_NS::UsdAttribute& attr)
{
    PXR_NS::VtValue value;
    if (!attr || !attr.Get(&value, PXR_NS::UsdTimeCode::Default())) {
        return T();
    }
    return PXR_NS::VtValue::Cast<T>(value).template GetWithDefault<T>();
}

// The quaternion of a rotation vector (axis * angle in radians), as the node computes it.
PXR_NS::GfQuatf rotationToQuat(const PXR_NS::GfVec3f& rotation)
{
    const double angle = std::sqrt(
        double(rotation[0]) * rotation[0] + double(rotation[1]) * rotation[1]
        + double(rotation[2]) * rotation[2]);
    if (angle < 1e-12) {
        return PXR_NS::GfQuatf::GetIdentity();
    }
    const double s = std::sin(angle * 0.5) / angle;
    return PXR_NS::GfQuatf(
        float(std::cos(angle * 0.5)),
        float(rotation[0] * s),
        float(rotation[1] * s),
        float(rotation[2] * s));
}

// Converts the final float values to the attribute's element type and authors them as an
// array edit, composed over the layer's existing opinion if there is one. Composing over an
// array edit keeps its writes, and composing over a dense array gives an updated dense array.
template <typename ELEM, typename FLOAT_ELEM>
void authorArrayEdit(
    const PXR_NS::UsdAttribute&                    attr,
    const PXR_NS::SdfPrimSpecHandle&               primSpec,
    const std::vector<std::pair<int, FLOAT_ELEM>>& writes)
{
    PXR_NS::VtArrayEditBuilder<ELEM> builder;
    for (const auto& write : writes) {
        builder.Write(ELEM(write.second), write.first);
    }
    const PXR_NS::VtArrayEdit<ELEM> edit = builder.FinalizeAndReset();

    PXR_NS::SdfAttributeSpecHandle attrSpec = primSpec->GetLayer()->GetAttributeAtPath(
        primSpec->GetPath().AppendProperty(attr.GetName()));
    if (!attrSpec) {
        attrSpec = PXR_NS::SdfAttributeSpec::New(
            primSpec, attr.GetName().GetString(), attr.GetTypeName());
    }
    if (!attrSpec) {
        TF_WARN("%s: could not create the attribute to edit.", attr.GetPath().GetText());
        return;
    }

    const PXR_NS::VtValue existing = attrSpec->GetDefaultValue();
    PXR_NS::VtValue       value;
    if (existing.IsHolding<PXR_NS::VtArray<ELEM>>()) {
        value = edit.ComposeOver(existing.UncheckedGet<PXR_NS::VtArray<ELEM>>());
    } else if (existing.IsHolding<PXR_NS::VtArrayEdit<ELEM>>()) {
        value = edit.ComposeOver(existing.UncheckedGet<PXR_NS::VtArrayEdit<ELEM>>());
    } else {
        value = edit;
    }
    if (!attrSpec->SetDefaultValue(value)) {
        TF_WARN("%s: could not author the point edits.", attr.GetPath().GetText());
    }
}

} // namespace

MObject findGaussianSplatShape(const MObject& node)
{
    if (isGaussianSplatShape(node)) {
        return node;
    }
    MStatus          status;
    const MFnDagNode dagFn(node, &status);
    if (status != MS::kSuccess) {
        return MObject();
    }
    for (unsigned int i = 0; i < dagFn.childCount(); ++i) {
        const MObject child = dagFn.child(i);
        if (isGaussianSplatShape(child)) {
            return child;
        }
    }
    return MObject();
}

bool readGaussianSplatPointEdits(const MObject& shape, GaussianSplatPointEdits* edits)
{
    *edits = GaussianSplatPointEdits();

    MStatus                 status;
    const MFnDependencyNode depFn(shape, &status);
    if (status != MS::kSuccess) {
        return false;
    }

    const MObject indices = plugData(depFn, GaussianSplatMayaNames::kPointEditIndicesAttr, &status);
    if (status != MS::kSuccess) {
        return false;
    }
    if (!indices.isNull()) {
        MFnIntArrayData fn(indices, &status);
        if (status != MS::kSuccess) {
            return false;
        }
        const MIntArray array = fn.array();
        edits->indices.assign(array.begin(), array.end());
    }

    return readVectors(depFn, GaussianSplatMayaNames::kPointEditOffsetsAttr, &edits->offsets)
        && readVectors(depFn, GaussianSplatMayaNames::kPointEditRotationsAttr, &edits->rotations)
        && readVectors(depFn, GaussianSplatMayaNames::kPointEditScalesAttr, &edits->scales);
}

void authorGaussianSplatPointEdits(
    const GaussianSplatPointEdits& edits,
    const PXR_NS::UsdPrim&         prim,
    const PXR_NS::SdfLayerHandle&  layer,
    const PXR_NS::SdfPath&         primSpecPath)
{
    if (edits.indices.empty()) {
        return;
    }

    const PXR_NS::UsdVolParticleField3DGaussianSplat splat(prim);
    if (!splat) {
        TF_WARN(
            "%s: is not a Gaussian splat prim; the point edits are not exported.",
            prim.GetPath().GetText());
        return;
    }

    // The UsesFloat* methods pick the float or half attribute, whichever is authored.
    PXR_NS::UsdAttribute positionsAttr;
    PXR_NS::UsdAttribute orientationsAttr;
    PXR_NS::UsdAttribute scalesAttr;
    const bool           floatPositions = splat.UsesFloatPositions(&positionsAttr);
    const bool           floatOrientations = splat.UsesFloatOrientations(&orientationsAttr);
    const bool           floatScales = splat.UsesFloatScales(&scalesAttr);

    const PXR_NS::VtVec3fArray positions = readArray<PXR_NS::VtVec3fArray>(positionsAttr);
    if (positions.empty()) {
        TF_WARN(
            "%s: has no positions to apply the point edits to; they are not exported.",
            prim.GetPath().GetText());
        return;
    }
    const size_t count = positions.size();

    // PXR_NS::VtValue has no half to float cast for quaternions, so convert them here.
    PXR_NS::VtQuatfArray orientations;
    if (floatOrientations) {
        orientations = readArray<PXR_NS::VtQuatfArray>(orientationsAttr);
    } else {
        const PXR_NS::VtQuathArray halfOrientations
            = readArray<PXR_NS::VtQuathArray>(orientationsAttr);
        orientations.assign(halfOrientations.cbegin(), halfOrientations.cend());
    }
    const PXR_NS::VtVec3fArray scales = readArray<PXR_NS::VtVec3fArray>(scalesAttr);

    const size_t editCount = edits.indices.size();
    if (edits.offsets.size() > editCount || edits.rotations.size() > editCount
        || edits.scales.size() > editCount) {
        TF_WARN(
            "%s: some point edit arrays are longer than the edited indices; the extra values "
            "are ignored.",
            prim.GetPath().GetText());
    }

    std::vector<std::pair<int, PXR_NS::GfVec3f>> positionWrites;
    std::vector<std::pair<int, PXR_NS::GfQuatf>> orientationWrites;
    std::vector<std::pair<int, PXR_NS::GfVec3f>> scaleWrites;
    bool                                         outOfRange = false;
    bool                                         missingChannel = false;
    for (size_t e = 0; e < editCount; ++e) {
        const int index = edits.indices[e];
        if (index < 0 || size_t(index) >= count) {
            outOfRange = true;
            continue;
        }
        if (e < edits.offsets.size()) {
            positionWrites.emplace_back(index, positions[index] + edits.offsets[e]);
        }
        if (e < edits.rotations.size()) {
            if (orientations.size() == count) {
                const PXR_NS::GfQuatf rotated
                    = rotationToQuat(edits.rotations[e]) * orientations[index];
                orientationWrites.emplace_back(index, rotated.GetNormalized());
            } else {
                missingChannel = true;
            }
        }
        if (e < edits.scales.size()) {
            if (scales.size() == count) {
                scaleWrites.emplace_back(index, PXR_NS::GfCompMult(scales[index], edits.scales[e]));
            } else {
                missingChannel = true;
            }
        }
    }
    if (outOfRange) {
        TF_WARN(
            "%s: some edited point indices are out of range; they are ignored.",
            prim.GetPath().GetText());
    }
    if (missingChannel) {
        TF_WARN(
            "%s: the orientations or scales are missing or do not match the positions; their "
            "point edits are not exported.",
            prim.GetPath().GetText());
    }

    if (positionWrites.empty() && orientationWrites.empty() && scaleWrites.empty()) {
        return;
    }

    const PXR_NS::SdfPrimSpecHandle primSpec = PXR_NS::SdfCreatePrimInLayer(layer, primSpecPath);
    if (!primSpec) {
        TF_WARN(
            "%s: could not create the prim to author the point edits on.", primSpecPath.GetText());
        return;
    }

    if (!positionWrites.empty()) {
        if (floatPositions) {
            authorArrayEdit<PXR_NS::GfVec3f>(positionsAttr, primSpec, positionWrites);
        } else {
            authorArrayEdit<PXR_NS::GfVec3h>(positionsAttr, primSpec, positionWrites);
        }
    }
    if (!orientationWrites.empty()) {
        if (floatOrientations) {
            authorArrayEdit<PXR_NS::GfQuatf>(orientationsAttr, primSpec, orientationWrites);
        } else {
            authorArrayEdit<PXR_NS::GfQuath>(orientationsAttr, primSpec, orientationWrites);
        }
    }
    if (!scaleWrites.empty()) {
        if (floatScales) {
            authorArrayEdit<PXR_NS::GfVec3f>(scalesAttr, primSpec, scaleWrites);
        } else {
            authorArrayEdit<PXR_NS::GfVec3h>(scalesAttr, primSpec, scaleWrites);
        }
    }
}

} // namespace MAYAUSD_NS_DEF
