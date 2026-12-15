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

#ifndef MAYAUSDUI_USD_RENDERSETUP_LAYERLOCKRELAY_H
#define MAYAUSDUI_USD_RENDERSETUP_LAYERLOCKRELAY_H

#include <mayaUsdUI/ui/api.h>

#include <pxr/base/tf/notice.h>
#include <pxr/base/tf/weakBase.h>

#include <QtCore/QObject>

namespace UsdLayerEditor {
class UsdLayerLockChangedNotice;
}

namespace MayaUsdRenderSetup {

//! Relays UsdLayerEditor::UsdLayerLockChangedNotice as one queued Qt signal per event-loop pass.
class MAYAUSD_UI_PUBLIC LayerLockRelay
    : public QObject
    , public PXR_NS::TfWeakBase
{
    Q_OBJECT
public:
    explicit LayerLockRelay(QObject* parent = nullptr);
    ~LayerLockRelay() override;

Q_SIGNALS:
    void layerLockChanged();

private:
    void onLayerLockChanged(const UsdLayerEditor::UsdLayerLockChangedNotice& notice);

    PXR_NS::TfNotice::Key _key;
    bool                  _queued { false };
};

} // namespace MayaUsdRenderSetup

#endif // MAYAUSDUI_USD_RENDERSETUP_LAYERLOCKRELAY_H
