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
#include <maya/MFloatArray.h>
#include <maya/MFloatPoint.h>
#include <maya/MFloatPointArray.h>
#include <maya/MFloatVector.h>
#include <maya/MFloatVectorArray.h>
#include <maya/MFnDagNode.h>
#include <maya/MFnDependencyNode.h>
#include <maya/MFnGaussianSplats.h>
#include <maya/MUintArray.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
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

// What the comparisons of the channels share. The original values are the ones the reader
// loaded from the prim, which the splats of an unedited shape equal: the values Maya does not
// accept were replaced when the shape was created, so they are replaced here too. A slot is the
// position of a splat in the arrays of MFnGaussianSplats, and pointIndices gives its particle.
struct SplatDiff
{
    SplatDiff(const UsdVolParticleField3DGaussianSplat& s, const MFnGaussianSplats& f)
        : splat(s)
        , fn(f)
    {
    }

    const UsdVolParticleField3DGaussianSplat& splat;
    const MFnGaussianSplats&                  fn;
    // Number of particles of the prim.
    unsigned int numPoints = 0;
    // Number of splats of the shape.
    unsigned int count = 0;
    // The point index of each slot, in increasing order.
    MUintArray pointIndices;
    // The particles whose position was replaced, so made transparent.
    std::vector<unsigned int> hiddenSplats;
    // Needed by the read functions, not used.
    std::vector<bool> fixedSplats;
    // The slots with an edit, and the ones with an edited color.
    std::vector<bool> editedSlots;
    std::vector<bool> colorSlots;
};

// Moves forward an iterator of the original values, which is at the element *at, to the element
// target. The point indices increase, so the iterators only move forward.
template <typename ITERATOR> void advanceTo(ITERATOR& it, size_t* at, size_t target)
{
    std::advance(it, std::ptrdiff_t(target) - std::ptrdiff_t(*at));
    *at = target;
}

// Maya may normalize the quaternions, and q and -q are the same rotation.
bool sameRotation(const float a[4], const float b[4])
{
    const float la = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]);
    const float lb = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2] + b[3] * b[3]);
    const float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    return std::fabs(dot) >= (1.0f - 1e-6f) * la * lb;
}

bool samePoint(const MFloatPoint& a, const MFloatPoint& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool sameVector(const MFloatVector& a, const MFloatVector& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool sameOpacity(const float& a, const float& b) { return a == b; }

// Maya stores the base color as a color, so it comes back with a rounding error.
bool sameBaseColor(const GfVec3f& a, const GfVec3f& b)
{
    for (size_t c = 0; c < 3; ++c) {
        const float scale = std::max(1.0f, std::max(std::fabs(a[c]), std::fabs(b[c])));
        if (std::fabs(a[c] - b[c]) > 1e-5f * scale) {
            return false;
        }
    }
    return true;
}

// Compares the next n values of a and b, and advances both by n.
bool sameCoefficients(MFloatArray::ConstIterator& a, MFloatArray::ConstIterator& b, unsigned int n)
{
    bool same = true;
    for (unsigned int k = 0; k < n; ++k) {
        if (*a != *b) {
            same = false;
        }
        ++a;
        ++b;
    }
    return same;
}

// Marks the slots whose value, one per splat, differs from the one of its particle. Returns true
// if any does.
template <typename ARRAY, typename ELEM>
bool diffChannel(
    const ARRAY&      original,
    const ARRAY&      current,
    const MUintArray& pointIndices,
    bool (*same)(const ELEM&, const ELEM&),
    std::vector<bool>* editedSlots)
{
    bool                          edited = false;
    typename ARRAY::ConstIterator orig = original.cbegin();
    typename ARRAY::ConstIterator cur = current.cbegin();
    size_t                        at = 0;
    unsigned int                  slot = 0;
    for (MUintArray::ConstIterator index = pointIndices.cbegin(); index != pointIndices.cend();
         ++index, ++cur, ++slot) {
        advanceTo(orig, &at, *index);
        if (!same(*cur, *orig)) {
            (*editedSlots)[slot] = true;
            edited = true;
        }
    }
    return edited;
}

// Reads the positions of the prim, which give the particle count, and compares them.
bool diffPositions(SplatDiff* diff, bool* edited, std::string* reason)
{
    MFloatPointArray original;
    if (!readSplatPositions(diff->splat, &original, &diff->fixedSplats, &diff->hiddenSplats)) {
        *reason = "the particles of the prim could not be read";
        return false;
    }
    diff->numPoints = original.length();
    if (diff->count == 0) {
        return true;
    }
    if (diff->pointIndices[diff->count - 1] >= diff->numPoints) {
        *reason = "the splats of the shape don't match the particles of the prim";
        return false;
    }
    MFloatPointArray current;
    if (!getShapePositions(diff->fn, diff->count, &current, reason)) {
        return false;
    }
    *edited = diffChannel(original, current, diff->pointIndices, samePoint, &diff->editedSlots);
    return true;
}

bool diffOrientations(SplatDiff* diff, bool* edited, std::string* reason)
{
    MFloatArray original;
    readSplatOrientations(diff->splat, diff->numPoints, &original, &diff->fixedSplats);
    MFloatArray current;
    if (!getShapeOrientations(diff->fn, diff->count, &current, reason)) {
        return false;
    }
    MFloatArray::ConstIterator orig = original.cbegin();
    MFloatArray::ConstIterator cur = current.cbegin();
    size_t                     at = 0;
    unsigned int               slot = 0;
    for (MUintArray::ConstIterator index = diff->pointIndices.cbegin();
         index != diff->pointIndices.cend();
         ++index, ++slot) {
        advanceTo(orig, &at, 4 * size_t(*index));
        float originalRotation[4];
        float currentRotation[4];
        takeQuaternion(orig, originalRotation);
        at += 4;
        takeQuaternion(cur, currentRotation);
        if (!sameRotation(currentRotation, originalRotation)) {
            diff->editedSlots[slot] = true;
            *edited = true;
        }
    }
    return true;
}

bool diffScales(SplatDiff* diff, bool* edited, std::string* reason)
{
    MFloatVectorArray original;
    readSplatScales(diff->splat, diff->numPoints, &original, &diff->fixedSplats);
    MFloatVectorArray current;
    if (!getShapeScales(diff->fn, diff->count, &current, reason)) {
        return false;
    }
    *edited = diffChannel(original, current, diff->pointIndices, sameVector, &diff->editedSlots);
    return true;
}

bool diffOpacities(SplatDiff* diff, bool* edited, std::string* reason)
{
    MFloatArray original;
    readSplatOpacities(
        diff->splat, diff->numPoints, diff->hiddenSplats, &original, &diff->fixedSplats);
    MFloatArray current;
    if (!getShapeOpacities(diff->fn, diff->count, &current, reason)) {
        return false;
    }
    *edited = diffChannel(original, current, diff->pointIndices, sameOpacity, &diff->editedSlots);
    return true;
}

// Compares the colors, and gives the degree of the spherical harmonics, which must be the same
// in the shape and the prim.
bool diffColors(SplatDiff* diff, int* shDegree, bool* edited, std::string* reason)
{
    MFloatArray  original;
    UsdAttribute radianceAttr;
    *shDegree = readSplatHarmonics(
        diff->splat, diff->numPoints, &original, &radianceAttr, &diff->fixedSplats);
    int         currentDegree = 0;
    MFloatArray harmonics;
    MFloatArray baseColor;
    if (!getShapeHarmonics(diff->fn, diff->count, &currentDegree, &harmonics, &baseColor, reason)) {
        return false;
    }
    if (currentDegree != *shDegree) {
        *reason = "the spherical harmonics degree of the shape is not the one of the prim";
        return false;
    }

    const unsigned int perSplat
        = 3 * static_cast<unsigned int>(utils::splatShCoeffCount(*shDegree));
    MFloatArray::ConstIterator orig = original.cbegin();
    MFloatArray::ConstIterator h = harmonics.cbegin();
    MFloatArray::ConstIterator b = baseColor.cbegin();
    size_t                     at = 0;
    unsigned int               slot = 0;
    for (MUintArray::ConstIterator index = diff->pointIndices.cbegin();
         index != diff->pointIndices.cend();
         ++index, ++slot) {
        advanceTo(orig, &at, perSplat * size_t(*index));
        const GfVec3f originalBase = takeVec3(orig);
        const GfVec3f currentBase = takeVec3(b);
        // The base color of the harmonics is clamped, the one of baseColor is not.
        std::advance(h, 3);
        const bool sameRest = sameCoefficients(h, orig, perSplat - 3);
        at += perSplat;
        if (!sameRest || !sameBaseColor(currentBase, originalBase)) {
            diff->colorSlots[slot] = true;
            diff->editedSlots[slot] = true;
            *edited = true;
        }
    }
    return true;
}

// Lists the particles which have no splat: the gaps between the point indices, and the ones after
// the last: a shape created by the reader has all the particles, and deleting splats does not
// renumber the others.
void findDeletedSplats(
    const MUintArray& pointIndices,
    unsigned int      numPoints,
    std::vector<int>* deleted)
{
    unsigned int next = 0;
    for (MUintArray::ConstIterator index = pointIndices.cbegin(); index != pointIndices.cend();
         ++index) {
        for (; next < *index; ++next) {
            deleted->push_back(int(next));
        }
        next = *index + 1;
    }
    for (; next < numPoints; ++next) {
        deleted->push_back(int(next));
    }
}

void collectIndices(const SplatDiff& diff, std::vector<int>* indices)
{
    unsigned int slot = 0;
    for (MUintArray::ConstIterator index = diff.pointIndices.cbegin();
         index != diff.pointIndices.cend();
         ++index, ++slot) {
        if (diff.editedSlots[slot]) {
            indices->push_back(int(*index));
        }
    }
}

bool collectPositions(const SplatDiff& diff, std::vector<GfVec3f>* out, std::string* reason)
{
    MFloatPointArray current;
    if (!getShapePositions(diff.fn, diff.count, &current, reason)) {
        return false;
    }
    unsigned int slot = 0;
    for (MFloatPointArray::ConstIterator p = current.cbegin(); p != current.cend(); ++p, ++slot) {
        if (diff.editedSlots[slot]) {
            const MFloatPoint& point = *p;
            out->emplace_back(point.x, point.y, point.z);
        }
    }
    return true;
}

bool collectOrientations(const SplatDiff& diff, std::vector<GfQuatf>* out, std::string* reason)
{
    MFloatArray current;
    if (!getShapeOrientations(diff.fn, diff.count, &current, reason)) {
        return false;
    }
    MFloatArray::ConstIterator q = current.cbegin();
    for (unsigned int slot = 0; slot < diff.count; ++slot) {
        float rotation[4];
        takeQuaternion(q, rotation);
        if (diff.editedSlots[slot]) {
            out->push_back(toUsdQuaternion(rotation));
        }
    }
    return true;
}

bool collectScales(const SplatDiff& diff, std::vector<GfVec3f>* out, std::string* reason)
{
    MFloatVectorArray current;
    if (!getShapeScales(diff.fn, diff.count, &current, reason)) {
        return false;
    }
    unsigned int slot = 0;
    for (MFloatVectorArray::ConstIterator s = current.cbegin(); s != current.cend(); ++s, ++slot) {
        if (diff.editedSlots[slot]) {
            const MFloatVector& scale = *s;
            out->emplace_back(scale.x, scale.y, scale.z);
        }
    }
    return true;
}

bool collectOpacities(const SplatDiff& diff, std::vector<float>* out, std::string* reason)
{
    MFloatArray current;
    if (!getShapeOpacities(diff.fn, diff.count, &current, reason)) {
        return false;
    }
    unsigned int slot = 0;
    for (MFloatArray::ConstIterator o = current.cbegin(); o != current.cend(); ++o, ++slot) {
        if (diff.editedSlots[slot]) {
            out->push_back(*o);
        }
    }
    return true;
}

bool collectColors(
    const SplatDiff&      diff,
    int                   shDegree,
    std::vector<GfVec3f>* out,
    std::string*          reason)
{
    int         currentDegree = 0;
    MFloatArray harmonics;
    MFloatArray baseColor;
    if (!getShapeHarmonics(diff.fn, diff.count, &currentDegree, &harmonics, &baseColor, reason)) {
        return false;
    }
    MFloatArray       original;
    UsdAttribute      radianceAttr;
    std::vector<bool> fixedSplats(diff.numPoints, false);
    readSplatHarmonics(diff.splat, diff.numPoints, &original, &radianceAttr, &fixedSplats);

    const unsigned int coeffCount = static_cast<unsigned int>(utils::splatShCoeffCount(shDegree));
    const unsigned int perSplat = 3 * coeffCount;
    MFloatArray::ConstIterator orig = original.cbegin();
    MFloatArray::ConstIterator h = harmonics.cbegin();
    MFloatArray::ConstIterator b = baseColor.cbegin();
    size_t                     at = 0;
    unsigned int               slot = 0;
    for (MUintArray::ConstIterator index = diff.pointIndices.cbegin();
         index != diff.pointIndices.cend();
         ++index, ++slot) {
        if (!diff.editedSlots[slot]) {
            std::advance(h, perSplat);
            std::advance(b, 3);
            continue;
        }
        const std::vector<GfVec3f>::iterator splat
            = out->insert(out->end(), coeffCount, GfVec3f(0.0f));
        if (diff.colorSlots[slot]) {
            takeSplatCoefficients(h, coeffCount, splat);
            // The base color of the harmonics is clamped, the one of baseColor is not.
            *splat = takeVec3(b);
        } else {
            // The color of a splat that was not edited is the one of the prim, not the one read
            // back from Maya with its rounding error.
            std::advance(h, perSplat);
            std::advance(b, 3);
            advanceTo(orig, &at, perSplat * size_t(*index));
            takeSplatCoefficients(orig, coeffCount, splat);
            at += perSplat;
        }
    }
    return true;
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

    const UsdVolParticleField3DGaussianSplat splat(prim);
    if (!splat) {
        *reason = "the particles of the prim could not be read";
        return false;
    }
    MDagPath shapePath;
    if (MDagPath::getAPathTo(shape, shapePath) != MS::kSuccess) {
        *reason = "the splat shape is not in the DAG";
        return false;
    }
    MStatus                 status;
    const MFnGaussianSplats fn(shapePath, &status);
    if (status != MS::kSuccess) {
        *reason = "not a Gaussian splat shape";
        return false;
    }

    SplatDiff diff(splat, fn);
    diff.count = fn.numPoints(&status);
    if (status != MS::kSuccess) {
        *reason = "could not count the Gaussian splats";
        return false;
    }
    if (diff.count > 0
        && (fn.getPointIndices(diff.pointIndices) != MS::kSuccess
            || diff.pointIndices.length() != diff.count)) {
        *reason = "could not read the Gaussian splat point indices";
        return false;
    }
    diff.editedSlots.assign(diff.count, false);
    diff.colorSlots.assign(diff.count, false);

    // Pass 1: find the edited splats, one channel at a time. The positions come first, as they
    // give the particle count.
    bool positionsEdited = false;
    if (!diffPositions(&diff, &positionsEdited, reason)) {
        return false;
    }
    edits->numPoints = diff.numPoints;
    findDeletedSplats(diff.pointIndices, diff.numPoints, &edits->deleted);
    if (diff.count == 0) {
        return true;
    }

    bool orientationsEdited = false;
    bool scalesEdited = false;
    bool opacitiesEdited = false;
    bool colorsEdited = false;
    int  shDegree = 0;
    if (!diffOrientations(&diff, &orientationsEdited, reason)
        || !diffScales(&diff, &scalesEdited, reason)
        || !diffOpacities(&diff, &opacitiesEdited, reason)
        || !diffColors(&diff, &shDegree, &colorsEdited, reason)) {
        return false;
    }
    edits->coefficientsPerParticle = size_t(utils::splatShCoeffCount(shDegree));

    // Pass 2: collect the values of the edited splats. A channel is written for all the edited
    // splats if any of them changed it, as the edits of a channel have one value per index.
    collectIndices(diff, &edits->indices);
    if ((positionsEdited && !collectPositions(diff, &edits->positions, reason))
        || (orientationsEdited && !collectOrientations(diff, &edits->orientations, reason))
        || (scalesEdited && !collectScales(diff, &edits->scales, reason))
        || (opacitiesEdited && !collectOpacities(diff, &edits->opacities, reason))
        || (colorsEdited && !collectColors(diff, shDegree, &edits->coefficients, reason))) {
        return false;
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
