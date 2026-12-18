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
#include "keyEventUtils.h"

#include <QtCore/QEvent>
#include <QtCore/QObject>
#include <QtGui/QKeyEvent>

namespace MayaUsdUI {

namespace {

// A filter on a widget sees a key press only after the widget's children passed on it,
// so the line edits and item editors inside still get these keys.
class EnterAndDeleteKeyFilter : public QObject
{
public:
    explicit EnterAndDeleteKeyFilter(QObject* parent)
        : QObject(parent)
    {
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent*>(event)->key();
            if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Delete
                || key == Qt::Key_Backspace) {
                event->accept();
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

} // namespace

void keepEnterAndDeleteKeysInWidget(QWidget& widget)
{
    widget.installEventFilter(new EnterAndDeleteKeyFilter(&widget));
}

} // namespace MayaUsdUI
