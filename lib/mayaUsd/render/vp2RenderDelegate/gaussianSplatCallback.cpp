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
#include "gaussianSplatCallback.h"

#include "colorManagementPreferences.h"
#include "gaussianSplatViewCache.h"

#include <pxr/base/plug/plugin.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/diagnostic.h>

#include <maya/MDrawContext.h>
#include <maya/MFragmentManager.h>
#include <maya/MStringArray.h>
#include <maya/MViewport2Renderer.h>

#include <cstring>
#include <fstream>
#include <iterator>
#include <unordered_map>
#include <utility>

PXR_NAMESPACE_USING_DIRECTIVE

namespace MAYAUSD_NS_DEF {

namespace {

//! Fragment names of the splat shader and its geometry stage (registered by shaderFragments.cpp).
const MString kSplatShaderName = "GaussianSplatShader";
const MString kSplatGeometryName = "GaussianSplatGeometry";
const MString kSplatStructOutputName = "outSurfaceFinal";

//! Name of the geometry stage input of the splat shader, and of the stage it is connected to.
const MString kGpuStageName = "GPUStage";

//! Plugin that holds the shader fragment resources, and the color managed graph template.
constexpr const char* kShaderFragmentsPluginName = "mayaUsd_ShaderFragments";
constexpr const char* kColorManagedGraphFile = "GaussianSplatShaderColorManaged.xml";
constexpr const char* kColorManagedGraphPrefix = "GaussianSplatShaderCM";

//! Color space names with a meaning of their own (as in material.cpp).
constexpr const char* kSrgbColorSpace = "sRGB";
constexpr const char* kRawColorSpace = "raw";
constexpr const char* kRawColorSpaceAlt = "Raw";

//! Placeholders of the color managed graph template.
constexpr const char* kGraphNameTag = "@GRAPH_NAME@";
constexpr const char* kOcioFragmentTag = "@OCIO_FRAGMENT@";
constexpr const char* kOcioInputTag = "@OCIO_INPUT@";
constexpr const char* kOcioOutputTag = "@OCIO_OUTPUT@";

//! Parameters of the splat shader that tint a selected or highlighted splat.
const MString kHighlightEnabledParam = "highlightEnabled";
const MString kHighlightColorParam = "highlightColor";

//! Render item (MRenderItem::InternalObjectId) to its view cache. The cache holds the index
//! buffer: the render item list of the callback is const, so the buffer is not read from the
//! item. Only accessed on the main thread, so it needs no lock.
using ItemCacheMap = std::unordered_map<MUint64, GaussianSplatViewCache>;
ItemCacheMap& _ItemCaches()
{
    static ItemCacheMap sItemCaches;
    return sItemCaches;
}

//! True for the beauty pass of a view: a color pass. Shadow, depth and normal-depth passes carry
//! other semantics.
bool _IsBeautyPass(const MHWRender::MDrawContext& context)
{
    const MStringArray& semantics = context.getPassContext().passSemantics();
    for (unsigned int i = 0; i < semantics.length(); ++i) {
        if (semantics[i] == MHWRender::MPassContext::kColorPassSemantic) {
            return true;
        }
    }
    return false;
}

//! The pre-draw callback of the splat shader: gives the index buffer of each item drawn with it
//! the back-to-front order of the current view, from the view cache of the item. Beauty pass
//! only, the order is kept for the other passes.
void _PreDrawCallback(
    MHWRender::MDrawContext&          context,
    const MHWRender::MRenderItemList& renderItems,
    MHWRender::MShaderInstance*)
{
    if (!_IsBeautyPass(context)) {
        return;
    }

    const GaussianSplatViewCache::View view = GaussianSplatViewCache::ReadView(context);
    for (int i = 0; i < renderItems.length(); ++i) {
        const MHWRender::MRenderItem* const item = renderItems.itemAt(i);
        if (!item) {
            continue;
        }
        const auto found = _ItemCaches().find(item->InternalObjectId());
        if (found != _ItemCaches().end()) {
            found->second.OnDraw(view);
        }
    }
}

//! The splat shader of a pixel graph: the graph with the geometry stage and the pre-draw
//! callback.
MHWRender::MShaderInstance* _AcquireShader(const MString& graphName)
{
    MHWRender::MRenderer* const            renderer = MHWRender::MRenderer::theRenderer();
    const MHWRender::MShaderManager* const shaderMgr
        = renderer ? renderer->getShaderManager() : nullptr;
    if (!shaderMgr) {
        return nullptr;
    }

    MHWRender::MShaderInstance* const shader = shaderMgr->getFragmentShader(
        graphName, kSplatStructOutputName, true, _PreDrawCallback, nullptr);
    if (shader) {
        shader->addInputFragment(kSplatGeometryName, kGpuStageName, kGpuStageName);
    }
    return shader;
}

#ifdef HAS_COLOR_MANAGEMENT_SUPPORT_API

//! The text of a shader fragment resource file, empty if it cannot be found or read.
std::string _ReadFragmentResource(const std::string& fileName)
{
    PlugPluginPtr plugin
        = PlugRegistry::GetInstance().GetPluginWithName(kShaderFragmentsPluginName);
    if (!plugin) {
        return std::string();
    }
    const std::string path = PlugFindPluginResource(plugin, fileName, false);
    std::ifstream     file(path.c_str());
    if (path.empty() || !file) {
        return std::string();
    }
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

//! The splat graph with the transform between the geometry color and the Gaussian falloff, built
//! from the GaussianSplatShaderColorManaged.xml template (see the comment in that file).
std::string
_ColorManagedGraphXml(const std::string& graphName, const GaussianSplatColorTransform& transform)
{
    std::string                               xml = _ReadFragmentResource(kColorManagedGraphFile);
    const std::pair<const char*, std::string> tokens[] = {
        { kGraphNameTag, graphName },
        { kOcioFragmentTag, transform.fragmentName.asChar() },
        { kOcioInputTag, transform.inputName.asChar() },
        { kOcioOutputTag, transform.outputName.asChar() },
    };
    for (const auto& token : tokens) {
        const size_t length = std::strlen(token.first);
        for (size_t pos = xml.find(token.first); pos != std::string::npos;
             pos = xml.find(token.first, pos + token.second.size())) {
            xml.replace(pos, length, token.second);
        }
    }
    return xml;
}

//! Asks Maya for the OCIO fragment from `space` to the rendering space. An unknown space is
//! remembered, so that it is looked up and warned about once.
bool _GetOcioFragment(
    MHWRender::MFragmentManager& fragmentManager,
    const std::string&           space,
    GaussianSplatColorTransform& transform)
{
    if (ColorManagementPreferences::isUnknownColorSpace(space)) {
        return false;
    }
    if (fragmentManager.getColorManagementFragmentInfo(
            MString(space.c_str()),
            transform.fragmentName,
            transform.inputName,
            transform.outputName)
        != MStatus::kSuccess) {
        ColorManagementPreferences::addUnknownColorSpace(space);
        TF_WARN(
            "The color space '%s' of a Gaussian splat is unknown to the color management "
            "config.",
            space.c_str());
        return false;
    }
    return true;
}

#endif // HAS_COLOR_MANAGEMENT_SUPPORT_API

} // anonymous namespace

bool GetGaussianSplatColorTransform(
    const std::string&           declaredColorSpace,
    GaussianSplatColorTransform& transform)
{
#ifdef HAS_COLOR_MANAGEMENT_SUPPORT_API
    if (!ColorManagementPreferences::Active()) {
        return false;
    }
    const std::string rendering = ColorManagementPreferences::RenderingSpaceName().asChar();
    const std::string sRGB = ColorManagementPreferences::sRGBName().asChar();

    MHWRender::MRenderer* const        renderer = MHWRender::MRenderer::theRenderer();
    MHWRender::MFragmentManager* const fragmentManager
        = renderer ? renderer->getFragmentManager() : nullptr;
    if (!fragmentManager) {
        return false;
    }

    // The names are read as material.cpp reads texture color spaces: raw data is not transformed,
    // and sRGB is the name the config gives it. Nothing authored: sRGB, the USD default of splat
    // colors. An unknown space: sRGB instead. A config without sRGB: no transform.
    if (declaredColorSpace == kRawColorSpace || declaredColorSpace == kRawColorSpaceAlt) {
        return false;
    }
    const bool declaredSrgb = declaredColorSpace.empty() || declaredColorSpace == kSrgbColorSpace;
    transform.sourceSpace = declaredSrgb ? sRGB : declaredColorSpace;
    if (transform.sourceSpace.empty()) {
        return false;
    }
    if (transform.sourceSpace != rendering
        && !_GetOcioFragment(*fragmentManager, transform.sourceSpace, transform)) {
        transform.sourceSpace = sRGB;
        if (transform.sourceSpace.empty() || transform.sourceSpace == rendering
            || !_GetOcioFragment(*fragmentManager, transform.sourceSpace, transform)) {
            return false;
        }
    }
    if (transform.sourceSpace == rendering) {
        return false;
    }
    transform.key = transform.sourceSpace + "\n" + rendering;
    return true;
#else
    (void)declaredColorSpace;
    (void)transform;
    return false;
#endif
}

std::string GetGaussianSplatColorSpaceKey(const std::string& declaredColorSpace)
{
#ifdef HAS_COLOR_MANAGEMENT_SUPPORT_API
    if (ColorManagementPreferences::Active()) {
        return declaredColorSpace + "\n"
            + ColorManagementPreferences::RenderingSpaceName().asChar();
    }
#endif
    return std::string();
}

MHWRender::MShaderInstance*
CreateGaussianSplatShader(const GaussianSplatColorTransform* colorTransform)
{
    if (!colorTransform) {
        return _AcquireShader(kSplatShaderName);
    }

#ifdef HAS_COLOR_MANAGEMENT_SUPPORT_API
    MHWRender::MRenderer* const        renderer = MHWRender::MRenderer::theRenderer();
    MHWRender::MFragmentManager* const fragmentManager
        = renderer ? renderer->getFragmentManager() : nullptr;
    if (!fragmentManager) {
        return nullptr;
    }

    // Each transform gets its own graph name.
    static unsigned int sGraphCount = 0;
    const std::string   graphName = kColorManagedGraphPrefix + std::to_string(sGraphCount++);
    const MString       added = fragmentManager->addFragmentGraphFromBuffer(
        _ColorManagedGraphXml(graphName, *colorTransform).c_str());
    return added.length() > 0 ? _AcquireShader(added) : nullptr;
#else
    return nullptr;
#endif
}

MHWRender::MShaderInstance* CreateGaussianSplatHighlightShader(
    const MHWRender::MShaderInstance& splatShader,
    const MColor&                     highlightColor)
{
    MHWRender::MShaderInstance* const shader = splatShader.clone();
    if (!shader) {
        return nullptr;
    }
    const float color[4]
        = { highlightColor.r, highlightColor.g, highlightColor.b, highlightColor.a };
    if (shader->setParameter(kHighlightEnabledParam, 1.0f) != MStatus::kSuccess
        || shader->setParameter(kHighlightColorParam, color) != MStatus::kSuccess) {
        TF_WARN("The Gaussian splat highlight could not be set.");
    }
    return shader;
}

void SetSplatItemData(
    const MHWRender::MRenderItem&                           renderItem,
    std::shared_ptr<const GaussianSplatViewCore::SplatData> data,
    MHWRender::MIndexBuffer*                                indexBuffer,
    bool                                                    indexResized)
{
    GaussianSplatViewCache& cache = _ItemCaches()[renderItem.InternalObjectId()];
    cache.OnDataSynced(std::move(data));
    cache.OnIndexBufferCommitted(indexBuffer, indexResized);
}

void RemoveSplatItemData(MUint64 renderItemId) { _ItemCaches().erase(renderItemId); }

} // namespace MAYAUSD_NS_DEF
