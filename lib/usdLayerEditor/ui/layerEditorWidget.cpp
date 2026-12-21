//
// Copyright 2020 Autodesk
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

#include "layerEditorWidget.h"

#include <usdLayerEditor/lib/abstractCommandHook.h>
#include <usdLayerEditor/lib/layerEditorDCCFunctions.h>
#include <usdLayerEditor/lib/utilSerialization.h>
#include <usdLayerEditor/ui/dirtyLayersCountBadge.h>
#include <usdLayerEditor/ui/layerContentsWidget.h>
#include <usdLayerEditor/ui/layerEditorWidgetManager.h>
#include <usdLayerEditor/ui/layerTreeModel.h>
#include <usdLayerEditor/ui/layerTreeView.h>
#include <usdLayerEditor/ui/sessionState.h>
#include <usdLayerEditor/ui/stageSelectorWidget.h>
#include <usdLayerEditor/ui/stringResources.h>
#include <usdLayerEditor/ui/utilQT.h>

#include <pxr/usd/sdf/schema.h>

#include <QtCore/QItemSelectionModel>
#include <QtCore/QSignalBlocker>
#include <QtCore/QTimer>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QtGui/QActionGroup>
#else
#include <QtWidgets/QActionGroup>
#endif

#include <usdUfe/ufe/Utils.h>

#include <ufe/pathString.h>

#include <QtWidgets/QApplication>
#include <QtWidgets/QFrame>
#include <QtWidgets/QGraphicsOpacityEffect>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMainWindow>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSplitter>
#include <QtWidgets/QVBoxLayout>

#include <cstddef>
#include <type_traits>

PXR_NAMESPACE_USING_DIRECTIVE

// Q_INIT_RESOURCE must be called from global scope; calling it inside a namespace
// makes the linker look for a namespaced symbol that Qt's rcc never generates.
static void initLayerEditorResources() { Q_INIT_RESOURCE(resources); }

namespace UsdLayerEditor {
namespace {
QString iconButtonStyleSheet(const QString& iconName, const QString& hoverIconName)
{
    return QString("QPushButton { padding: %1px; background-image: url(%2); "
                   "background-position: center center; background-repeat: no-repeat; "
                   "border: 0px; background-origin: content; }"
                   "QPushButton::hover { background-image: url(%3); }")
        .arg(DPIScale(4))
        .arg(QtUtils::getDPIPixmapName(iconName))
        .arg(QtUtils::getDPIPixmapName(hoverIconName));
}
} // namespace

LayerEditorWidget::~LayerEditorWidget()
{
    disconnect(
        qApp, &QApplication::focusChanged, this, &LayerEditorWidget::updateTreeContainerBorder);
}

LayerEditorWidget::LayerEditorWidget(SessionState& in_sessionState, QMainWindow* in_parent)
    : QWidget(in_parent)
    , _sessionState(in_sessionState)
{
    // Force link the resources - needed to prevent the compiler to cull out the icons from the lib.
    initLayerEditorResources();

    setupLayout();
    setupDefaultMenu(in_parent);
    auto layerEditorManager = LayerEditorWidgetManager::getInstance();
    layerEditorManager->setWidget(this);
}

// create the default menus on the parent QMainWindow
void LayerEditorWidget::setupDefaultMenu(QMainWindow* in_parent)
{
    auto          menuBar = in_parent->menuBar();
    SessionState* ss = &_sessionState;
    // don't add menu twice -- this window is destroyed and re-created on new scene
    if (menuBar->actions().length() == 0) {
        auto createMenu = menuBar->addMenu(GET_LE_QSTR(kCreate));
        auto aboutToShowCallback = [createMenu, ss]() {
            if (createMenu->actions().length() == 0) {
                ss->setupCreateMenu(createMenu);
            }
        };
        // we delay populating the create menu to first show, because in the python prototype, if
        // the layer editor was docked, the menu would get populated before the runtime commands had
        // the time to be created
        QObject::connect(createMenu, &QMenu::aboutToShow, in_parent, aboutToShowCallback);

        auto optionMenu = menuBar->addMenu(GET_LE_QSTR(kOption));

        _actions._autoHide = optionMenu->addAction(GET_LE_QSTR(kAutoHideSessionLayer));
        QObject::connect(
            _actions._autoHide, &QAction::toggled, ss, &SessionState::setAutoHideSessionLayer);
        _actions._autoHide->setCheckable(true);
        _actions._autoHide->setChecked(ss->autoHideSessionLayer());

        optionMenu->addSeparator();

        _actions._displayLayerContents = optionMenu->addAction(GET_LE_QSTR(kDisplayLayerContents));
        QObject::connect(
            _actions._displayLayerContents,
            &QAction::toggled,
            ss,
            &SessionState::setDisplayLayerContents);
        _actions._displayLayerContents->setCheckable(true);
        _actions._displayLayerContents->setChecked(ss->displayLayerContents());

        _actions._displayLayerExpandAllValues
            = optionMenu->addAction(GET_LE_QSTR(kDisplayLayerExpandAllValues));
        _actions._displayLayerExpandAllValues->setStatusTip(
            GET_LE_QSTR(kDisplayLayerExpandAllValuesTooltip));
        QObject::connect(
            _actions._displayLayerExpandAllValues,
            &QAction::toggled,
            ss,
            &SessionState::setDisplayLayerExpandAllValues);
        _actions._displayLayerExpandAllValues->setCheckable(true);
        _actions._displayLayerExpandAllValues->setChecked(ss->displayLayerExpandAllValues());

        // Echo Edit Forwarding menu item is only shown when the DCC integration
        // actually supports EF (e.g. Maya builds with WANT_ADSK_USD_EDIT_FORWARD_BUILD).
        // No EF symbols are referenced here — only the SessionState virtuals.
        if (UsdLayerEditor::supportsEditForwarding()) {
            optionMenu->addSeparator();
            _actions._echoEditForwarding = optionMenu->addAction(GET_LE_QSTR(kEchoEditForwarding));
            QObject::connect(_actions._echoEditForwarding, &QAction::toggled, [](bool checked) {
                UsdLayerEditor::setEchoEditForwarding(checked);
            });
            _actions._echoEditForwarding->setCheckable(true);
            _actions._echoEditForwarding->setChecked(UsdLayerEditor::echoEditForwarding());

            auto configureEditForwardingAction
                = optionMenu->addAction(GET_LE_QSTR(kConfigureEditForwarding));
            // The menu lives on the persistent parent window, but this widget is destroyed and
            // recreated on scene reset. Capture the persistent SessionState so the connection
            // survives the reset instead of dangling on the deleted widget.
            QObject::connect(configureEditForwardingAction, &QAction::triggered, [ss]() {
                UsdLayerEditor::openEditForwardDialog(ss->stage());
            });
        }

        auto helpMenu = menuBar->addMenu(GET_LE_QSTR(kHelp));
        helpMenu->addAction(GET_LE_QSTR(kHelpOnUSDLayerEditor), [ss]() {
            ss->commandHook()->showLayerEditorHelp();
        });
    }
}

// helper for setupLayout
QLayout* LayerEditorWidget::setupLayout_toolbar()
{
    auto buttonSize = DPIScale(24);
    auto toolbar = new QHBoxLayout();
    toolbar->setContentsMargins(0, 0, 0, 0);
    auto buttonAlignment = Qt::AlignLeft | Qt::AlignRight;

    auto addHIGButton
        = [buttonSize, toolbar, buttonAlignment](
              const QString& iconName, const QString& tooltip, const QString& uiName) {
              auto higButtonYOffset = DPIScale(4);
              auto higBtn = new QPushButton();
              higBtn->move(0, higButtonYOffset);
              QtUtils::setupButtonWithHIGBitmaps(higBtn, iconName);
              higBtn->setFixedSize(buttonSize, buttonSize);
              higBtn->setToolTip(tooltip);
              higBtn->setObjectName(uiName);
              toolbar->addWidget(higBtn, 0, buttonAlignment);
              return higBtn;
          };

    _buttons._newLayer = addHIGButton(
        ":/UsdLayerEditor/LE_add_layer", GET_LE_QSTR(kAddNewLayer), "LayerEditorAddLayerButton");
    // clicked callback
    connect(
        _buttons._newLayer,
        &QAbstractButton::clicked,
        this,
        &LayerEditorWidget::onNewLayerButtonClicked);
    // update layer button on stage change
    connect(
        _treeView->model(),
        &QAbstractItemModel::modelReset,
        this,
        &LayerEditorWidget::updateNewLayerButton);
    // update layer button if muted state changes
    connect(
        _treeView->model(),
        &QAbstractItemModel::dataChanged,
        this,
        &LayerEditorWidget::updateNewLayerButton);
    // update layer button on selection change
    connect(
        _treeView->selectionModel(),
        &QItemSelectionModel::selectionChanged,
        this,
        &LayerEditorWidget::updateNewLayerButton);

    // send callback notification to usdufe when selection changes
    connect(
        _treeView->selectionModel(),
        &QItemSelectionModel::selectionChanged,
        this,
        &LayerEditorWidget::onSelectionChanged);

    // update layer contents widget on selection change
    connect(
        _treeView->selectionModel(),
        &QItemSelectionModel::selectionChanged,
        this,
        &LayerEditorWidget::onLazyUpdateLayerContents);

    // update layer contents widget on selected layer data change
    connect(
        _treeView->layerTreeModel(),
        &LayerTreeModel::selectedLayerDataChangedSignal,
        this,
        &LayerEditorWidget::onLazyUpdateLayerContents);

    _buttons._loadLayer = addHIGButton(
        ":/UsdLayerEditor/LE_import_layer",
        GET_LE_QSTR(kLoadExistingLayer),
        "LayerEditorImportLayerButton");
    // clicked callback
    connect(
        _buttons._loadLayer,
        &QAbstractButton::clicked,
        this,
        &LayerEditorWidget::onLoadLayersButtonClicked);

    const bool hasEFButton = UsdLayerEditor::supportsEditForwarding();
    const bool hasRSButton = UsdLayerEditor::supportsRenderSetup();
    if (hasEFButton || hasRSButton) {
        auto separator = new QFrame();
        separator->setFrameShape(QFrame::VLine);
        separator->setFrameShadow(QFrame::Sunken);
        separator->setFixedHeight(buttonSize);
        toolbar->addWidget(separator);
    }

    // Tooltip and icon of these buttons reflect the current state; set by updateButtons().
    auto addToolbarButton = [&](const char* objectName, auto slot) {
        auto* button = new QPushButton();
        button->setFlat(true);
        button->setFixedSize(buttonSize, buttonSize);
        button->setObjectName(objectName);
        toolbar->addWidget(button, 0, buttonAlignment);
        connect(button, &QAbstractButton::clicked, this, slot);
        return button;
    };

    if (hasEFButton) {
        _buttons._toggleEFButton = addToolbarButton(
            "LayerEditorToggleEFButton", &LayerEditorWidget::openEditForwardDialog);
    }

    if (hasRSButton) {
        _buttons._renderSetupButton
            = addToolbarButton("LayerEditorRenderSetupButton", &LayerEditorWidget::openRenderSetup);
    }

    toolbar->addStretch();

    QWidget* saveContainer = new QWidget;
    auto     saveLayout = new QHBoxLayout(saveContainer);
    saveLayout->setContentsMargins(0, 0, 0, 0);
    saveLayout->setSpacing(0);
    saveLayout->addStretch();
    {
        auto badgeYOffset = DPIScale(4);
        auto dirtyCountBadge = new DirtyLayersCountBadge(nullptr);
        auto badgeSize = QSize(buttonSize + DPIScale(12), buttonSize + badgeYOffset);
        dirtyCountBadge->setFixedSize(badgeSize);

        saveLayout->addWidget(dirtyCountBadge, 0, Qt::AlignRight);
        _buttons._dirtyCountBadge = dirtyCountBadge;
    }

    // save stage button: contains a push button and a "badge" widget
    {
        auto saveButtonYOffset = DPIScale(4);
        auto saveButtonSize = QSize(buttonSize + DPIScale(12), buttonSize + saveButtonYOffset);
        auto saveStageBtn = new QPushButton();
        saveStageBtn->setFixedSize(saveButtonSize);
        QtUtils::setupButtonWithHIGBitmaps(saveStageBtn, ":/UsdLayerEditor/LE_save_all");
        saveStageBtn->setFixedSize(buttonSize, buttonSize);

        saveStageBtn->setToolTip(GET_LE_QSTR(kSaveAllEditsInLayerStack));
        saveStageBtn->setObjectName("LayerEditorSaveAllButton");
        connect(
            saveStageBtn,
            &QAbstractButton::clicked,
            this,
            &LayerEditorWidget::onSaveStageButtonClicked);

        saveLayout->addWidget(saveStageBtn, 0, buttonAlignment);
        _buttons._saveStageButton = saveStageBtn;
    }

    toolbar->addWidget(saveContainer, 0, buttonAlignment);

    // update buttons on stage change for example dirty count
    connect(
        _treeView->model(),
        &QAbstractItemModel::modelReset,
        this,
        &LayerEditorWidget::updateButtonsOnIdle);
    // update dirty count on dirty notfication
    connect(
        _treeView->model(),
        &QAbstractItemModel::dataChanged,
        this,
        &LayerEditorWidget::updateButtonsOnIdle);

    return toolbar;
}

void LayerEditorWidget::setupLayout()
{
    // Horizontal splitter that will contain the Layer Editor and Display Layer
    // Contents Window.
    auto mainHSplitter = new QSplitter(Qt::Horizontal);

    // Main LayerEditor widget that will contain the Stage Selector widget, toolbar
    // and Layer Editor tree view.
    auto mainVWidget = new QWidget();
    {
        _treeView = new LayerTreeView(&_sessionState, mainVWidget);

        auto mainVLayout = new QVBoxLayout();
        mainVLayout->setSpacing(DPIScale(4));
        mainVLayout->setContentsMargins(0, 0, 0, 0);

        auto stageSelector = new StageSelectorWidget(&_sessionState, mainVWidget);
        mainVLayout->addWidget(stageSelector);

        auto toolbarLayout = setupLayout_toolbar();
        mainVLayout->addLayout(toolbarLayout);

        // Wrap the banner and tree view together in a framed container so they
        // share the same border.
        _treeContainer = new QFrame(mainVWidget);
        _treeContainer->setFrameShape(QFrame::NoFrame);
        _treeContainer->setFocusPolicy(Qt::NoFocus);
        _treeContainer->setObjectName("layerEditorTreeContainer");
        updateTreeContainerStyle(false);

        connect(
            qApp, &QApplication::focusChanged, this, &LayerEditorWidget::updateTreeContainerBorder);

        auto treeContainerLayout = new QVBoxLayout(_treeContainer);
        treeContainerLayout->setSpacing(0);
        treeContainerLayout->setContentsMargins(0, 0, 0, 0);

        _treeView->setFrameShape(QFrame::NoFrame);
        treeContainerLayout->addWidget(_treeView);

        mainVLayout->addWidget(_treeContainer);

        mainVWidget->setLayout(mainVLayout);
        mainHSplitter->addWidget(mainVWidget);
    }

    _layerContents = new LayerContentsWidget(this);
    mainHSplitter->addWidget(_layerContents);
    _layerContents->setVisible(_sessionState.displayLayerContents());

    connect(
        &_sessionState,
        &SessionState::showDisplayLayerContents,
        this,
        &LayerEditorWidget::showDisplayLayerContents);

    connect(
        &_sessionState,
        &SessionState::editForwardingChanged,
        this,
        &LayerEditorWidget::updateButtonsOnIdle);

    // Follow the Layer editor selection in the EF config dialog.
    if (UsdLayerEditor::supportsEditForwarding()) {
        connect(&_sessionState, &SessionState::currentStageChangedSignal, this, [this]() {
            if (UsdLayerEditor::isEditForwardDialogOpen())
                UsdLayerEditor::openEditForwardDialog(_sessionState.stage());
        });
    }

    auto mainLayout = new QVBoxLayout(this);
    mainLayout->setSpacing(0);
    mainLayout->setContentsMargins(DPIScale(4), DPIScale(4), DPIScale(4), DPIScale(4));
    mainLayout->addWidget(mainHSplitter);
    setLayout(mainLayout);

    connect(mainHSplitter, &QSplitter::splitterMoved, this, &LayerEditorWidget::onSplitterMoved);

    updateNewLayerButton();
    updateButtons();
}

void LayerEditorWidget::updateTreeContainerBorder(QWidget*, QWidget* now)
{
    if (!_treeContainer)
        return;

    // Setting a style sheet repolishes every descendant, including an open dialog parented
    // inside the container, which can drop a click in progress. Only restyle on a change.
    static const char* kFocusedProperty = "treeContainerFocused";
    const bool         focused = now && _treeContainer->isAncestorOf(now);
    if (focused == _treeContainer->property(kFocusedProperty).toBool())
        return;
    _treeContainer->setProperty(kFocusedProperty, focused);
    updateTreeContainerStyle(focused);
}

void LayerEditorWidget::updateTreeContainerStyle(bool focused)
{
    // Also mimic the selection highlight of treeview around both the banner and tree.
    const QString baseStyle = QString("QFrame#layerEditorTreeContainer { border: 2px solid %1; }")
                                  .arg(uiColor(UiColor::TreeBackground).name());
    static const QString focusStyle
        = "QFrame#layerEditorTreeContainer { border: 1px solid palette(highlight); }";

    if (!_treeContainer)
        return;

    _treeContainer->setStyleSheet(focused ? focusStyle : baseStyle);

    // When highlighted we want the border to be a single pixel wide, so adjust the
    // margin to avoid the content moving.
    auto layout = _treeContainer->layout();
    if (!layout)
        return;

    const int margin = focused ? 1 : 0;
    layout->setContentsMargins(margin, margin, margin, margin);
}

void LayerEditorWidget::openEditForwardDialog()
{
    // The DCC integration registers how to open its EF configuration dialog.
    UsdLayerEditor::openEditForwardDialog(_sessionState.stage());
}

void LayerEditorWidget::openRenderSetup()
{
    UsdLayerEditor::openRenderSetup(_sessionState.stage());
}

void LayerEditorWidget::updateButtonsOnIdle()
{
    if (!_updateButtonsOnIdle) {
        _updateButtonsOnIdle = true;
        QTimer::singleShot(0, this, &LayerEditorWidget::updateButtons);
    }
}

void LayerEditorWidget::updateNewLayerButton()
{
    bool disabled = _treeView->model()->rowCount() == 0;
    if (!disabled) {
        auto selectionModel = _treeView->selectionModel();
        // enabled if no or one layer selected
        disabled = selectionModel->selectedRows().size() > 1;

        // also disable if the selected layer is muted or invalid
        if (!disabled) {
            auto           selectedRows = selectionModel->selectedRows();
            LayerTreeItem* item = nullptr;
            if (!selectedRows.empty()) {
                item = _treeView->layerItemFromIndex(selectedRows[0]);
            }
            // When nothing is selected, the button adds a new layer to the root layer.
            else {
                auto treeModel = _treeView->layerTreeModel();
                item = treeModel->layerItemFromIndex(treeModel->rootLayerIndex());
            }

            if (item) {
                disabled = item->isInvalidLayer() || item->appearsMuted() || item->isReadOnly()
                    || item->isLocked();
            } else {
                // if for whatever reason we get an invalid item
                // we should disable the buttons as well
                disabled = true;
            }
        }
    }
    _buttons._newLayer->setDisabled(disabled);
    _buttons._loadLayer->setDisabled(disabled);
}

void LayerEditorWidget::updateButtons()
{
    if (UsdLayerEditor::isDccObjectSharedStage(_sessionState.stageEntry()._dccObjectPath)) {
        if (_buttons._dirtyCountBadge) {
            _buttons._dirtyCountBadge->setVisible(true);
        }
        if (_buttons._saveStageButton) {
            _buttons._saveStageButton->setVisible(true);
        }

        int count = 0;

        // Special case for components created by the component creator. Non-local layers,
        // non-active layers, and non-dirty but to be renamed layers, can be impacted when
        // saving a component. Only the component creator knows how to save a component
        // properly, we need to ask it what layers will be impacted.
        if (UsdLayerEditor::isStageAComponent(_sessionState.stageEntry()._dccObjectPath)) {
            const auto layerIds = UsdLayerEditor::getComponentLayersToSave(
                _sessionState.stageEntry()._dccObjectPath);
            count = static_cast<int>(layerIds.size());
        } else {
            const auto layers = _treeView->layerTreeModel()->getAllNeedsSavingLayers();
            count = static_cast<int>(layers.size());
            for (auto layer : layers) {
                // The active render layer is in the tree as a session sublayer, but it is
                // counted with the other render layers below.
                if (UsdLayerEditor::isRenderLayer(layer->layer())) {
                    count--;
                    continue;
                }
                // The system locked layers do not count towards saving.
                if (layer->isSystemLocked()) {
                    count--;
                }
                // Neither does any anonymous layer whose parent is locked or system-locked.
                // This is because saving an anonymous layer will cause
                // the parent layer to re-path the sub layer with a file name.
                if (layer->isAnonymous()
                    && (layer->appearsLocked() || layer->appearsSystemLocked())) {
                    count--;
                }
            }

            // Inactive render layers are outside the layer stack, so count them all here.
            count += static_cast<int>(
                Serialization::getSaveableRenderLayers(_sessionState.stage()).size());
        }
        _buttons._dirtyCountBadge->updateCount(count);
        bool disable = count == 0;
        QtUtils::disableHIGButton(_buttons._saveStageButton, disable);
    } else {
        if (_buttons._dirtyCountBadge) {
            _buttons._dirtyCountBadge->setVisible(false);
        }
        if (_buttons._saveStageButton) {
            _buttons._saveStageButton->setVisible(false);
        }
    }
    // Update the EF toolbar button icon and tooltip to reflect the current edit forwarding
    // active state.
    if (_buttons._toggleEFButton) {
        const bool efActive = _sessionState.isEditForwardMode();
        _buttons._toggleEFButton->setToolTip(StringResources::getAsQString(
            efActive ? StringResources::kEditForwardingTooltipEnabled
                     : StringResources::kEditForwardingTooltipDisabled));
        const auto baseName = efActive ? ":/UsdLayerEditor/ef_on" : ":/UsdLayerEditor/ef_default";
        _buttons._toggleEFButton->setStyleSheet(
            iconButtonStyleSheet(baseName, QString(baseName) + "_hover"));
    }

    // The render setup button is blue while a render layer is active on this stage.
    if (_buttons._renderSetupButton) {
        const bool renderLayerActive
            = static_cast<bool>(UsdLayerEditor::getActiveRenderLayer(_sessionState.stage()));
        _buttons._renderSetupButton->setToolTip(StringResources::getAsQString(
            renderLayerActive ? StringResources::kRenderSetupTooltipActive
                              : StringResources::kRenderSetupTooltipInactive));
        const QString baseName = renderLayerActive ? ":/UsdLayerEditor/render_setup_active"
                                                   : ":/UsdLayerEditor/render_setup";
        _buttons._renderSetupButton->setStyleSheet(
            iconButtonStyleSheet(baseName + "_default", baseName + "_hover"));
    }

    _updateButtonsOnIdle = false;
}

void LayerEditorWidget::onNewLayerButtonClicked()
{
    // if nothing or root selected, add new layer to top of root
    auto model = _treeView->layerTreeModel();
    auto selectionModel = _treeView->selectionModel();
    auto selection = selectionModel->selectedRows();
    bool addToRoot = false;

    LayerTreeItem* layerTreeItem;
    if (selection.size() == 0) {
        addToRoot = true;
        layerTreeItem = model->layerItemFromIndex(model->rootLayerIndex());
    } else {
        layerTreeItem = model->layerItemFromIndex(selection[0]);
        // this test catches both root layer and session layer
        if (layerTreeItem->parent() == nullptr) {
            addToRoot = true;
        }
    }

    if (addToRoot) {
        layerTreeItem->addAnonymousSublayer(_treeView);
    } else {
        // Single undo bracket spanning the add + reorder.
        UndoContext            context(_sessionState.commandHook(), "Add Anonymous Layer");
        auto                   parentItem = layerTreeItem->parentLayerItem();
        int                    rowToInsert = layerTreeItem->row();
        PXR_NS::SdfLayerRefPtr newLayer = context.hook()->addAnonymousSubLayer(
            parentItem->layer(), model->findNameForNewAnonymousLayer());

        // move it to the right place, if it's not top
        if (rowToInsert > 0 && newLayer) {
            context.hook()->removeSubLayerPath(parentItem->layer(), newLayer->GetIdentifier());
            context.hook()->insertSubLayerPath(
                parentItem->layer(), newLayer->GetIdentifier(), rowToInsert);
        }
        if (newLayer)
            model->selectUsdLayerOnIdle(newLayer);
    }
}

void LayerEditorWidget::onLoadLayersButtonClicked()
{
    const auto     model = _treeView->layerTreeModel();
    const auto     selectionModel = _treeView->selectionModel();
    const auto     selection = selectionModel->selectedRows();
    LayerTreeItem* layerTreeItem;
    if (selection.size() == 0) {
        layerTreeItem = model->layerItemFromIndex(model->rootLayerIndex());
    } else {
        layerTreeItem = model->layerItemFromIndex(selection[0]);
    }
    layerTreeItem->loadSubLayers(this);
}

void LayerEditorWidget::onSaveStageButtonClicked() { _treeView->layerTreeModel()->saveStage(this); }

void LayerEditorWidget::onSelectionChanged(
    const QItemSelection& selected,
    const QItemSelection& deselected)
{
    if (!UsdUfe::isUICallbackRegistered(TfToken("onLayerEditorSelectionChanged"))) {
        return;
    }

    const std::vector<std::string> selectedLayerIDs = getSelectedLayers();

    PXR_NS::VtDictionary callbackContext;
    callbackContext["objectPath"] = PXR_NS::VtValue(
        Ufe::PathString::string(UsdUfe::stagePath(_sessionState.stageEntry()._stage)).c_str());
    PXR_NS::VtDictionary callbackData;

    VtStringArray layerIds(selectedLayerIDs.begin(), selectedLayerIDs.end());
    callbackData["layerIds"] = layerIds;

    UsdUfe::triggerUICallback(
        TfToken("onLayerEditorSelectionChanged"), callbackContext, callbackData);
}

std::vector<std::string> LayerEditorWidget::getSelectedLayers()
{
    auto                     selectedLayerItems = _treeView->getSelectedLayerItems();
    std::vector<std::string> selectedLayerIDs;
    selectedLayerIDs.reserve(selectedLayerItems.size());
    for (const auto& item : selectedLayerItems) {
        if (item && !item->isInvalidLayer()) {
            selectedLayerIDs.emplace_back(item->layer()->GetIdentifier());
        }
    }
    return selectedLayerIDs;
}

void LayerEditorWidget::selectLayers(const std::vector<std::string>& layerIdentifiers)
{
    const auto model = _treeView->layerTreeModel();
    const auto selectionModel = _treeView->selectionModel();

    // clear selection first
    selectionModel->clearSelection();

    if (layerIdentifiers.empty()) {
        // Also clear the current index so getSelectedLayerItems() doesn't
        // return it via the "currentIndex not in selection" fallback path.
        selectionModel->setCurrentIndex(QModelIndex(), QItemSelectionModel::NoUpdate);
        return;
    }

    // apply selection if layer exists in stage
    QItemSelection* selection = nullptr;
    for (const auto& layerId : layerIdentifiers) {
        const auto sdfLayer = SdfLayer::Find(layerId);
        if (sdfLayer) {
            if (const auto item = model->findUSDLayerItem(sdfLayer)) {
                auto index = item->index();
                if (nullptr == selection) {
                    selection = new QItemSelection();

                    // Set the current index to the first item in the selection.
                    // This is necessary since the other command flags (like isSessionLayer) act
                    // on the current index.
                    selectionModel->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
                }
                selection->select(index, index);
            }
        }
    }
    if (selection != nullptr) {
        selectionModel->select(
            *selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        delete selection;
    }
}

void LayerEditorWidget::showDisplayLayerContents(bool showIt)
{
    // Update the menu action to reflect the current state.
    // But don't send any Signal.
    if (nullptr != _actions._displayLayerContents) {
        QSignalBlocker blocker(_actions._displayLayerContents);
        _actions._displayLayerContents->setChecked(showIt);
    }

    if (_layerContents) {
        _layerContents->setVisible(showIt);
    }
    if (showIt) {
        // Use lazy method in order to allow the window to become visible first.
        onLazyUpdateLayerContents();
    }
}

void LayerEditorWidget::onLazyUpdateLayerContents()
{
    // Start (or restart) the timer to update the layer contents widget.
    _layerContentsTimer.start(500, this);
}

void LayerEditorWidget::timerEvent(QTimerEvent* event)
{
    if (event->timerId() == _layerContentsTimer.timerId()) {
        _layerContentsTimer.stop();
        updateLayerContentsWidget();
    } else {
        QWidget::timerEvent(event);
    }
}

void LayerEditorWidget::updateLayerContentsWidget()
{
    if (!_layerContents) {
        return;
    }
    // If the layer contents widget is not visible, we don't need to update it.
    if (_layerContents->isVisible() && (_layerContents->width() > 0)) {
        // Update the layer contents widget with the current selection
        // if there is one selected item.
        const auto selection = _treeView->selectionModel()->selectedRows();
        if (selection.size() == 1) {
            const auto model = _treeView->layerTreeModel();
            auto       layerTreeItem = model->layerItemFromIndex(selection[0]);
            _layerContents->setLayer(
                layerTreeItem->layer(), _sessionState.displayLayerExpandAllValues());
        } else {
            // If there is no selection or multiple items selected, clear the contents.
            _layerContents->setLayer(nullptr);
        }
    }
}

void LayerEditorWidget::onSplitterMoved(int pos, int index)
{
    if (index == 1 && _layerContents) {
        // If the user collapsed the layer contents pane, we disable the contents.
        auto w = _layerContents->width();
        if (w == 0) {
            _layerContents->clear();
        }
        // If the user expanded the layer contents pane, and it is empty, we update it.
        else if ((w > 0) && _layerContents->isEmpty()) {
            // Lazy update to allow the user to continue resizing panel.
            onLazyUpdateLayerContents();
        }
    }
}

} // namespace UsdLayerEditor
