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

#include "renderPassSupport.h"

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER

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
        // Not every version of UsdRenderPass has the four collections. One it
        // does not have is one nobody authored, so it gets what the schemas
        // that have it default to: everything for the visibility collections,
        // which would otherwise hide the whole stage, and nothing for the
        // others. An applied collection that includes nothing stays empty.
        const bool isVisibility
            = (name == _tokens->renderVisibility || name == _tokens->cameraVisibility);
        return isVisibility ? SdfPathExpression::Everything() : SdfPathExpression();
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

//! The path of a collection of a prim, as UsdCollectionAPI::GetCollectionPath,
//! but for a prim or a collection that need not exist.
SdfPath _CollectionPath(const SdfPath& primPath, const std::string& name)
{
    return primPath.AppendProperty(TfToken(kCollectionPropertyPrefix + name));
}

//! Adds a collection, and the collections it includes, to the ones the
//! collections of a render pass are made of. The ones that do not exist are
//! added too: they change the result the day they do.
void _AddDependencies(const UsdStageWeakPtr& stage, const SdfPath& collectionPath, SdfPathSet* all)
{
    // Also what stops collections that include each other.
    if (!all->insert(collectionPath).second) {
        return;
    }

    TfToken name;
    if (!UsdCollectionAPI::IsCollectionAPIPath(collectionPath, &name)) {
        return;
    }
    const UsdPrim prim = stage->GetPrimAtPath(collectionPath.GetPrimPath());
    if (!prim) {
        return;
    }
    const UsdCollectionAPI api(prim, name);

    // Both ways of including another are followed, whichever of them the
    // collection uses now: it costs nothing, and covers it changing its mind.

    // A rule-based collection includes another by targeting it.
    if (const UsdRelationship includes = api.GetIncludesRel()) {
        SdfPathVector targets;
        includes.GetTargets(&targets);
        for (const SdfPath& target : targets) {
            TfToken targetName;
            if (UsdCollectionAPI::IsCollectionAPIPath(target, &targetName)) {
                _AddDependencies(stage, target, all);
            }
        }
    }

    // An expression-based one, by a reference: "%/World:others", or "%:others"
    // for one of the same prim. "%_" is not a collection.
    if (const UsdAttribute expressionAttr = api.GetMembershipExpressionAttr()) {
        SdfPathExpression expression;
        if (expressionAttr.Get(&expression) && expression.ContainsExpressionReferences()) {
            const SdfPath& primPath = prim.GetPath();
            // TfFunctionRef only refers to a function that outlives it.
            auto onLogic = [](SdfPathExpression::Op, int) {};
            auto onPattern = [](const SdfPathExpression::PathPattern&) {};
            auto onReference = [&](const SdfPathExpression::ExpressionReference& ref) {
                if (ref == SdfPathExpression::ExpressionReference::Weaker()) {
                    return;
                }
                const SdfPath refPrimPath
                    = ref.path.IsEmpty() ? primPath : ref.path.MakeAbsolutePath(primPath);
                _AddDependencies(stage, _CollectionPath(refPrimPath, ref.name), all);
            };
            expression.Walk(onLogic, onReference, onPattern);
        }
    }
}

//! Whether a property is one of those of a collection: the collection itself,
//! or its includes, excludes, expression, and so on.
bool _IsPropertyOfCollection(const SdfPath& propertyPath, const SdfPath& collectionPath)
{
    if (propertyPath.GetPrimPath() != collectionPath.GetPrimPath()) {
        return false;
    }
    const std::string& property = propertyPath.GetName();
    const std::string& collection = collectionPath.GetName();
    return TfStringStartsWith(property, collection)
        && (property.size() == collection.size() || property[collection.size()] == ':');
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
    _dependencies.clear();
    _dirty = true;
}

HdVP2RenderPassCollections HdVP2RenderPassResolver::Resolve(bool* changed)
{
    _dirty = false;

    HdVP2RenderPassCollections collections;
    _dependencies.clear();
    if (_stage && !_passPath.IsEmpty()) {
        collections = ComputeCollections(_stage->GetPrimAtPath(_passPath));

        // Even of a pass that does not exist yet, or has not authored them.
        for (const TfToken& name : { _tokens->prune,
                                     _tokens->renderVisibility,
                                     _tokens->cameraVisibility,
                                     _tokens->matte }) {
            _AddDependencies(_stage, _CollectionPath(_passPath, name.GetString()), &_dependencies);
        }
    }

    TF_DEBUG(HDVP2_DEBUG_RENDER_PASS)
        .Msg(
            "Render pass <%s>: %s\n",
            _passPath.GetText(),
            collections.active ? "resolved" : "none, or not a UsdRenderPass on the stage");

    if (changed) {
        *changed = (collections != _resolved);
    }
    _resolved = collections;

    return collections;
}

/* static */
SdfPathExpression
HdVP2RenderPassResolver::ComputeCollectionExpression(const UsdPrim& prim, const TfToken& name)
{
    return _CollectionExpression(prim, name);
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
HdVP2RenderPassCollections HdVP2RenderPassResolver::Rebase(
    const HdVP2RenderPassCollections& collections,
    const SdfPath&                    prefix)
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

    // Only the collections the pass is made of matter: its own, and the ones
    // they include, which can be anywhere on the stage.
    auto isOfDependency = [this](const SdfPath& propertyPath) {
        for (const SdfPath& dependency : _dependencies) {
            if (_IsPropertyOfCollection(propertyPath, dependency)) {
                return true;
            }
        }
        return false;
    };

    for (const SdfPath& path : notice.GetResyncedPaths()) {
        // A property of one of those collections was added or removed.
        if (path.IsPropertyPath()) {
            if (isOfDependency(path)) {
                _dirty = true;
                return;
            }
            continue;
        }

        // The pass prim, or one of its ancestors, was added, removed or
        // recomposed, as when the render layer that defines it is activated.
        if (_passPath.HasPrefix(path)) {
            _dirty = true;
            return;
        }

        // The same for the prim of a collection the pass includes.
        for (const SdfPath& dependency : _dependencies) {
            if (dependency.GetPrimPath().HasPrefix(path)) {
                _dirty = true;
                return;
            }
        }
    }

    // One of those collections was edited.
    for (const SdfPath& path : notice.GetChangedInfoOnlyPaths()) {
        if (path == _passPath || (path.IsPropertyPath() && isOfDependency(path))) {
            _dirty = true;
            return;
        }
    }
}

PXR_NAMESPACE_CLOSE_SCOPE

#endif // MAYAUSD_VP2_RENDER_PASS_FILTER
