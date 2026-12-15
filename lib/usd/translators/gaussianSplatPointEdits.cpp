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

#include <mayaUsd/fileio/utils/gaussianSplatPly.h>

#include <pxr/base/gf/half.h>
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

#include <maya/MDagPath.h>
#include <maya/MFnDagNode.h>
#include <maya/MFnDependencyNode.h>

#include <algorithm>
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
    return status == MS::kSuccess && depFn.typeName() == GaussianSplatMayaNames::kShapeNodeType;
}

// Number of elements of the attribute's composed value, or 0 if it has none.
size_t arraySize(const UsdAttribute& attr)
{
    VtValue value;
    if (!attr || !attr.Get(&value, UsdTimeCode::Default()) || !value.IsArrayValued()) {
        return 0;
    }
    return value.GetArraySize();
}

// The per-particle arrays of a splat prim, the float or half attribute, whichever is authored.
struct SplatAttrs
{
    UsdAttribute positions;
    UsdAttribute orientations;
    UsdAttribute scales;
    UsdAttribute opacities;
    UsdAttribute coefficients;
    bool         floatPositions = true;
    bool         floatOrientations = true;
    bool         floatScales = true;
    bool         floatOpacities = true;
    bool         floatCoefficients = true;
    // Number of SH coefficients per particle.
    size_t coefficientsPerParticle = 1;
};

SplatAttrs splatAttrs(const UsdVolParticleField3DGaussianSplat& splat)
{
    SplatAttrs attrs;
    attrs.floatPositions = splat.UsesFloatPositions(&attrs.positions);
    attrs.floatOrientations = splat.UsesFloatOrientations(&attrs.orientations);
    attrs.floatScales = splat.UsesFloatScales(&attrs.scales);
    attrs.floatOpacities = splat.UsesFloatOpacities(&attrs.opacities);
    attrs.floatCoefficients = splat.UsesFloatRadianceCoefficients(&attrs.coefficients);
    // The schema fallback for the degree is 3.
    int degree = 3;
    splat.GetRadianceSphericalHarmonicsDegreeAttr().Get(&degree, UsdTimeCode::Default());
    attrs.coefficientsPerParticle = size_t(utils::splatShCoeffCount(degree));
    return attrs;
}

// Authors an array edit which writes the values at their indices, then erases the deleted
// particles, of stride elements each. The indices are the ones of the particles. It is composed
// over the layer's existing opinion if there is one: composing over an array edit keeps its edits,
// and composing over a dense array gives an updated dense array.
template <typename ELEM, typename FLOAT_ELEM>
void authorArrayEdit(
    const UsdAttribute&            attr,
    const SdfPrimSpecHandle&       primSpec,
    const std::vector<int>&        indices,
    const std::vector<FLOAT_ELEM>& values,
    const std::vector<int>&        deleted,
    size_t                         stride)
{
    VtArrayEditBuilder<ELEM> builder;
    // The values have stride elements for each index.
    for (size_t i = 0; i < indices.size() && (i + 1) * stride <= values.size(); ++i) {
        for (size_t k = 0; k < stride; ++k) {
            builder.Write(ELEM(values[i * stride + k]), int64_t(indices[i]) * int64_t(stride) + k);
        }
    }
    // From the last to the first, so that the indices still to erase don't move.
    for (auto it = deleted.rbegin(); it != deleted.rend(); ++it) {
        for (size_t k = stride; k > 0; --k) {
            builder.EraseRef(int64_t(*it) * int64_t(stride) + int64_t(k - 1));
        }
    }
    const VtArrayEdit<ELEM> edit = builder.FinalizeAndReset();

    SdfAttributeSpecHandle attrSpec = primSpec->GetLayer()->GetAttributeAtPath(
        primSpec->GetPath().AppendProperty(attr.GetName()));
    if (!attrSpec) {
        attrSpec = SdfAttributeSpec::New(primSpec, attr.GetName().GetString(), attr.GetTypeName());
    }
    if (!attrSpec) {
        TF_WARN("%s: could not create the attribute to edit.", attr.GetPath().GetText());
        return;
    }

    const VtValue existing = attrSpec->GetDefaultValue();
    VtValue       value;
    if (existing.IsHolding<VtArray<ELEM>>()) {
        value = edit.ComposeOver(existing.UncheckedGet<VtArray<ELEM>>());
    } else if (existing.IsHolding<VtArrayEdit<ELEM>>()) {
        value = edit.ComposeOver(existing.UncheckedGet<VtArrayEdit<ELEM>>());
    } else {
        value = edit;
    }
    if (!attrSpec->SetDefaultValue(value)) {
        TF_WARN("%s: could not author the splat edits.", attr.GetPath().GetText());
    }
}

// Authors the edits of an attribute, if it has values to edit.
template <typename FLOAT_ELEM, typename HALF_ELEM, typename VALUE>
void authorAttrEdits(
    const UsdAttribute&            attr,
    bool                           isFloat,
    const SdfPrimSpecHandle&       primSpec,
    const GaussianSplatShapeEdits& edits,
    const std::vector<VALUE>&      values,
    size_t                         stride)
{
    if (arraySize(attr) == 0 || (values.empty() && edits.deleted.empty())) {
        return;
    }
    if (isFloat) {
        authorArrayEdit<FLOAT_ELEM>(attr, primSpec, edits.indices, values, edits.deleted, stride);
    } else {
        authorArrayEdit<HALF_ELEM>(attr, primSpec, edits.indices, values, edits.deleted, stride);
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

bool readGaussianSplatShapeEdits(
    const MObject&           shape,
    const UsdPrim&           prim,
    GaussianSplatShapeEdits* edits,
    std::string*             reason)
{
    *edits = GaussianSplatShapeEdits();

    // What the reader loaded from the prim, which the splats of an unedited shape equal. The
    // values Maya does not accept were replaced when the shape was created, so they are here too.
    const UsdVolParticleField3DGaussianSplat splat(prim);
    utils::SplatCloud                        original;
    UsdAttribute                             radianceAttr;
    if (!splat || !readSplatCloudFromPrim(splat, &original, &radianceAttr)) {
        *reason = "the particles of the prim could not be read";
        return false;
    }
    fixSplatCloudForMaya(&original);
    edits->numPoints = original.count();
    edits->coefficientsPerParticle = size_t(original.shCoeffCount());

    MDagPath shapePath;
    if (MDagPath::getAPathTo(shape, shapePath) != MS::kSuccess) {
        *reason = "the splat shape is not in the DAG";
        return false;
    }
    utils::SplatCloud         current;
    std::vector<unsigned int> pointIndices;
    std::string               error;
    if (!getSplatCloudFromShape(shapePath, &current, &pointIndices, &error)) {
        *reason = error;
        return false;
    }
    if (!pointIndices.empty() && pointIndices.back() >= edits->numPoints) {
        *reason = "the splats of the shape don't match the particles of the prim";
        return false;
    }
    if (!pointIndices.empty() && current._shDegree != original._shDegree) {
        *reason = "the spherical harmonics degree of the shape is not the one of the prim";
        return false;
    }

    // Maya may normalize the quaternions, and q and -q are the same rotation.
    const auto sameRotation = [](const float* a, const float* b) {
        const float la = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]);
        const float lb = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2] + b[3] * b[3]);
        const float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
        return std::fabs(dot) >= (1.0f - 1e-6f) * la * lb;
    };
    const auto same3 = [](const float* a, const float* b) {
        return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
    };
    // Maya stores the base color as a color, so it comes back with a rounding error.
    const auto sameBase = [](const float* a, const float* b) {
        for (int c = 0; c < 3; ++c) {
            const float scale = std::max(1.0f, std::max(std::fabs(a[c]), std::fabs(b[c])));
            if (std::fabs(a[c] - b[c]) > 1e-5f * scale) {
                return false;
            }
        }
        return true;
    };

    const size_t perSplat = 3 * size_t(original.shCoeffCount());
    struct Edited
    {
        size_t slot, index;
        bool   position, orientation, scale, opacity, color;
    };
    std::vector<Edited> edited;
    size_t              nextDeleted = 0;
    for (size_t slot = 0; slot < pointIndices.size(); ++slot) {
        const size_t index = pointIndices[slot];
        for (; nextDeleted < index; ++nextDeleted) {
            edits->deleted.push_back(int(nextDeleted));
        }
        nextDeleted = index + 1;

        const float* currentColor = &current._shCoeffs[perSplat * slot];
        const float* originalColor = &original._shCoeffs[perSplat * index];
        const Edited e = {
            slot,
            index,
            !same3(&current._positions[3 * slot], &original._positions[3 * index]),
            !sameRotation(&current._rotations[4 * slot], &original._rotations[4 * index]),
            !same3(&current._scales[3 * slot], &original._scales[3 * index]),
            current._opacities[slot] != original._opacities[index],
            !sameBase(currentColor, originalColor)
                || !std::equal(currentColor + 3, currentColor + perSplat, originalColor + 3),
        };
        if (e.position || e.orientation || e.scale || e.opacity || e.color) {
            edited.push_back(e);
            edits->indices.push_back(int(index));
        }
    }
    // The splats after the last one listed are deleted: a shape created by the reader has all the
    // particles, and deleting splats does not renumber the others.
    for (; nextDeleted < edits->numPoints; ++nextDeleted) {
        edits->deleted.push_back(int(nextDeleted));
    }

    // A channel is written for all the edited splats if any of them changed it, as the edits of
    // a channel have one value per index.
    const auto any = [&edited](bool Edited::* member) {
        return std::any_of(
            edited.begin(), edited.end(), [member](const Edited& e) { return e.*member; });
    };
    const bool positionsEdited = any(&Edited::position);
    const bool orientationsEdited = any(&Edited::orientation);
    const bool scalesEdited = any(&Edited::scale);
    const bool opacitiesEdited = any(&Edited::opacity);
    const bool colorsEdited = any(&Edited::color);
    for (const Edited& e : edited) {
        if (positionsEdited) {
            const float* p = &current._positions[3 * e.slot];
            edits->positions.emplace_back(p[0], p[1], p[2]);
        }
        if (orientationsEdited) {
            // SplatCloud stores the rotations as (w, x, y, z).
            const float* q = &current._rotations[4 * e.slot];
            edits->orientations.emplace_back(q[0], q[1], q[2], q[3]);
        }
        if (scalesEdited) {
            const float* s = &current._scales[3 * e.slot];
            edits->scales.emplace_back(s[0], s[1], s[2]);
        }
        if (opacitiesEdited) {
            edits->opacities.push_back(current._opacities[e.slot]);
        }
        if (colorsEdited) {
            // The color of a splat that was not edited is the one of the prim, not the one read
            // back from Maya with its rounding error.
            const float* c = e.color ? &current._shCoeffs[perSplat * e.slot]
                                     : &original._shCoeffs[perSplat * e.index];
            for (size_t k = 0; k < perSplat; k += 3) {
                edits->coefficients.emplace_back(c[k], c[k + 1], c[k + 2]);
            }
        }
    }
    return true;
}

bool canAuthorGaussianSplatEditsSparsely(
    const GaussianSplatShapeEdits& edits,
    const UsdPrim&                 prim,
    std::string*                   reason)
{
    const UsdVolParticleField3DGaussianSplat splat(prim);
    if (!splat) {
        *reason = "the prim is not a Gaussian splat prim";
        return false;
    }

    const SplatAttrs attrs = splatAttrs(splat);
    const size_t     count = arraySize(attrs.positions);
    if (count != edits.numPoints) {
        *reason = "the particles of the prim changed since the splats were read";
        return false;
    }
    // Every array with values must hold one value per particle, so that the deleted particles
    // can be erased from it, and the edited channels must have values to write to.
    const std::pair<const UsdAttribute*, size_t> perParticle[] = {
        { &attrs.orientations, count },
        { &attrs.scales, count },
        { &attrs.opacities, count },
        { &attrs.coefficients, count * attrs.coefficientsPerParticle },
    };
    for (const auto& entry : perParticle) {
        const size_t size = arraySize(*entry.first);
        if (size != 0 && size != entry.second) {
            *reason = "the per-particle arrays of the prim have different sizes";
            return false;
        }
    }
    if ((!edits.orientations.empty() && arraySize(attrs.orientations) == 0)
        || (!edits.scales.empty() && arraySize(attrs.scales) == 0)
        || (!edits.opacities.empty() && arraySize(attrs.opacities) == 0)
        || (!edits.coefficients.empty() && arraySize(attrs.coefficients) == 0)) {
        *reason = "an edited channel has no values in the prim";
        return false;
    }
    if (!edits.coefficients.empty()
        && edits.coefficientsPerParticle != attrs.coefficientsPerParticle) {
        *reason = "the spherical harmonics degree of the prim is not the one of the splats";
        return false;
    }
    return true;
}

void authorGaussianSplatShapeEdits(
    const GaussianSplatShapeEdits& edits,
    const UsdPrim&                 prim,
    const SdfLayerHandle&          layer,
    const SdfPath&                 primSpecPath)
{
    if (edits.indices.empty() && edits.deleted.empty()) {
        return;
    }
    const UsdVolParticleField3DGaussianSplat splat(prim);
    if (!splat) {
        return;
    }
    const SdfPrimSpecHandle primSpec = SdfCreatePrimInLayer(layer, primSpecPath);
    if (!primSpec) {
        TF_WARN(
            "%s: could not create the prim to author the splat edits on.", primSpecPath.GetText());
        return;
    }

    const SplatAttrs attrs = splatAttrs(splat);
    authorAttrEdits<GfVec3f, GfVec3h>(
        attrs.positions, attrs.floatPositions, primSpec, edits, edits.positions, 1);
    authorAttrEdits<GfQuatf, GfQuath>(
        attrs.orientations, attrs.floatOrientations, primSpec, edits, edits.orientations, 1);
    authorAttrEdits<GfVec3f, GfVec3h>(
        attrs.scales, attrs.floatScales, primSpec, edits, edits.scales, 1);
    authorAttrEdits<float, GfHalf>(
        attrs.opacities, attrs.floatOpacities, primSpec, edits, edits.opacities, 1);
    authorAttrEdits<GfVec3f, GfVec3h>(
        attrs.coefficients,
        attrs.floatCoefficients,
        primSpec,
        edits,
        edits.coefficients,
        attrs.coefficientsPerParticle);
}

} // namespace MAYAUSD_NS_DEF
