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
#ifndef MAYAUSDUI_KEY_EVENT_UTILS_H
#define MAYAUSDUI_KEY_EVENT_UTILS_H

#include <mayaUsdUI/ui/api.h>

#include <QtWidgets/QWidget>

namespace MayaUsdUI {

//! Keeps the Return, Enter, Delete and Backspace presses that no child of `widget` accepted
//! from reaching Maya, whose hotkeys for them rename or delete the item selected in the
//! Outliner. Other keys still reach Maya, so its hotkeys such as undo keep working while the
//! widget has focus.
//! \param widget The window content to filter. It owns the filter.
MAYAUSD_UI_PUBLIC void keepEnterAndDeleteKeysInWidget(QWidget& widget);

} // namespace MayaUsdUI

#endif
