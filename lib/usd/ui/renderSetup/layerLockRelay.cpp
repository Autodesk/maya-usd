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

#include "layerLockRelay.h"

#include <usdLayerEditor/lib/layerLocking.h>

#include <pxr/base/tf/weakPtr.h>

#include <QtCore/QTimer>

namespace MayaUsdRenderSetup {

LayerLockRelay::LayerLockRelay(QObject* parent)
    : QObject(parent)
{
    _key = PXR_NS::TfNotice::Register(
        PXR_NS::TfCreateWeakPtr(this), &LayerLockRelay::onLayerLockChanged);
}

LayerLockRelay::~LayerLockRelay() { PXR_NS::TfNotice::Revoke(_key); }

void LayerLockRelay::onLayerLockChanged(const UsdLayerEditor::UsdLayerLockChangedNotice&)
{
    // Sent from inside the lock command, once per layer: refresh once it has finished.
    if (_queued)
        return;
    _queued = true;
    QTimer::singleShot(0, this, [this]() {
        _queued = false;
        Q_EMIT layerLockChanged();
    });
}

} // namespace MayaUsdRenderSetup
