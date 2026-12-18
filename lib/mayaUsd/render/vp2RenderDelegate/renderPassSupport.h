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
#ifndef HD_VP2_RENDER_PASS_SUPPORT
#define HD_VP2_RENDER_PASS_SUPPORT

#include <pxr/pxr.h>

// Filtering what VP2 draws by the active UsdRenderPass needs:
// - HdCollectionExpressionEvaluator (USD 24.05),
// - UsdComputePathExpressionFromCollectionMembershipQueryRuleMap (USD 24.08).
// With older USD the feature is absent and the whole stage is drawn.
#if PXR_VERSION >= 2408
#define MAYAUSD_VP2_RENDER_PASS_FILTER 1
#endif

#endif
