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
#include "renderPassResolver.h"

#include "debugCodes.h"

#include <pxr/base/tf/staticTokens.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/collectionMembershipQuery.h>
#include <pxr/usd/usdRender/pass.h>

PXR_NAMESPACE_OPEN_SCOPE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(
    _tokens,

    // The collections of UsdRenderPass. UsdRenderTokens only has the first.
    (renderVisibility)
    (cameraVisibility)
    (prune)
    (matte)
);
// clang-format on

namespace {

const std::string kCollectionPropertyPrefix("collection:");

// As UsdImagingCollectionAPIAdapter, so that the viewport filters on the
// expression a Hydra render delegate would get for the same collection.
SdfPathExpression _CollectionExpression(const UsdPrim& passPrim, const TfToken& name)
{
    const UsdCollectionAPI api(passPrim, name);
    if (!api) {
        return SdfPathExpression();
    }

    // A collection is either rule-based (includes, excludes, includeRoot) or
    // path-expression-based.
    const UsdCollectionMembershipQuery query = api.ComputeMembershipQuery();
    if (query.UsesPathExpansionRuleMap()) {
        return UsdComputePathExpressionFromCollectionMembershipQueryRuleMap(
            query.GetAsPathExpansionRuleMap());
    }
    return api.ResolveCompleteMembershipExpression();
}

SdfPathExpression _Rebase(const SdfPathExpression& expr, const SdfPath& prefix)
{
    if (expr.IsEmpty()) {
        return expr;
    }
    return expr.ReplacePrefix(SdfPath::AbsoluteRootPath(), prefix);
}

bool _IsCollectionProperty(const SdfPath& path)
{
    return path.IsPropertyPath()
        && TfStringStartsWith(path.GetNameToken().GetString(), kCollectionPropertyPrefix);
}

} // namespace

HdVP2RenderPassResolver::~HdVP2RenderPassResolver()
{
    if (_objectsChangedKey.IsValid()) {
        TfNotice::Revoke(_objectsChangedKey);
    }
}

void HdVP2RenderPassResolver::SetRenderPass(const UsdStageRefPtr& stage, const SdfPath& passPath)
{
    const UsdStageWeakPtr weakStage(stage);
    if (weakStage == _stage && passPath == _passPath) {
        return;
    }

    if (weakStage != _stage) {
        if (_objectsChangedKey.IsValid()) {
            TfNotice::Revoke(_objectsChangedKey);
        }
        _stage = weakStage;
        if (_stage) {
            _objectsChangedKey = TfNotice::Register(
                TfCreateWeakPtr(this), &HdVP2RenderPassResolver::_OnObjectsChanged, _stage);
        }
    }

    _passPath = passPath;
    _dirty = true;
}

HdVP2RenderPassCollections HdVP2RenderPassResolver::Resolve()
{
    _dirty = false;

    HdVP2RenderPassCollections collections;
    if (_stage && !_passPath.IsEmpty()) {
        collections = ComputeCollections(_stage->GetPrimAtPath(_passPath));
    }

    TF_DEBUG(HDVP2_DEBUG_RENDER_PASS)
        .Msg(
            "Render pass <%s>: %s\n",
            _passPath.GetText(),
            collections.active ? "resolved" : "none, or not a UsdRenderPass on the stage");

    return collections;
}

/* static */
HdVP2RenderPassCollections HdVP2RenderPassResolver::ComputeCollections(const UsdPrim& passPrim)
{
    HdVP2RenderPassCollections collections;
    if (!passPrim || !passPrim.IsA<UsdRenderPass>()) {
        return collections;
    }

    collections.active = true;
    collections.prune = _CollectionExpression(passPrim, _tokens->prune);
    collections.renderVisibility = _CollectionExpression(passPrim, _tokens->renderVisibility);
    collections.cameraVisibility = _CollectionExpression(passPrim, _tokens->cameraVisibility);
    collections.matte = _CollectionExpression(passPrim, _tokens->matte);
    return collections;
}

/* static */
HdVP2RenderPassCollections
HdVP2RenderPassResolver::Rebase(const HdVP2RenderPassCollections& collections, const SdfPath& prefix)
{
    if (!collections.active || prefix.IsEmpty() || prefix.IsAbsoluteRootPath()) {
        return collections;
    }

    HdVP2RenderPassCollections rebased;
    rebased.active = true;
    rebased.prune = _Rebase(collections.prune, prefix);
    rebased.renderVisibility = _Rebase(collections.renderVisibility, prefix);
    rebased.cameraVisibility = _Rebase(collections.cameraVisibility, prefix);
    rebased.matte = _Rebase(collections.matte, prefix);
    return rebased;
}

void HdVP2RenderPassResolver::_OnObjectsChanged(const UsdNotice::ObjectsChanged& notice)
{
    // Layer metadata surfaces as a change of the pseudo-root, and a change of
    // the layer stack, as when a render layer is activated, resyncs it.
    if (!_renderPassChanged) {
        const SdfPath& root = SdfPath::AbsoluteRootPath();
        for (const SdfPath& path : notice.GetResyncedPaths()) {
            if (path == root) {
                _renderPassChanged = true;
                break;
            }
        }
        for (const SdfPath& path : notice.GetChangedInfoOnlyPaths()) {
            if (path == root) {
                _renderPassChanged = true;
                break;
            }
        }
    }

    if (_dirty || _passPath.IsEmpty()) {
        return;
    }

    // The pass prim, or one of its ancestors, was added, removed or
    // recomposed, as when the render layer that defines it is activated.
    for (const SdfPath& path : notice.GetResyncedPaths()) {
        if (_passPath.HasPrefix(path.GetPrimPath()) || _IsCollectionProperty(path)) {
            _dirty = true;
            return;
        }
    }

    // A collection was edited. Not only those of the pass: a collection can
    // include another, anywhere on the stage.
    for (const SdfPath& path : notice.GetChangedInfoOnlyPaths()) {
        if (_IsCollectionProperty(path) || path == _passPath) {
            _dirty = true;
            return;
        }
    }
}

PXR_NAMESPACE_CLOSE_SCOPE
