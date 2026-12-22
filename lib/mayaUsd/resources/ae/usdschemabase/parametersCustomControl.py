# Copyright 2026 Autodesk
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#

from .parameterTable import STORAGE_CUSTOM_DATA, WIDGET_DROP_DOWN, WIDGET_SLIDER

from mayaUsdLibRegisterStrings import getMayaUsdLibString
import mayaUsd.lib as mayaUsdLib

import maya.cmds as cmds

import math

from pxr import Usd


def setCustomDataParameter(prim, row, value):
    '''
    Write the value of a customData row to the session layer of the prim's stage,
    as one undo step. The root layer is not touched, so the value is never written
    to a USD file. The session layer is saved inside the Maya scene file, so the
    value is saved with the scene.
    '''
    stage = prim.GetStage()
    sessionLayer = stage.GetSessionLayer()
    with mayaUsdLib.UsdUndoBlock():
        # Undo only records the layers that are tracked, and the session layer
        # is tracked only once it has been an edit target.
        mayaUsdLib.UsdUndoManager.trackLayerStates(sessionLayer)
        with Usd.EditContext(stage, sessionLayer):
            prim.SetCustomDataByKey(row.name, value)


def getSessionLayerValue(prim, row):
    '''
    The value the session layer itself holds for a customData row, or None. Unlike
    prim.GetCustomDataByKey, it ignores the weaker layers.
    '''
    spec = prim.GetStage().GetSessionLayer().GetPrimAtPath(prim.GetPath())
    if not spec:
        return None
    value = spec.customData
    for part in row.name.split(':'):
        if not hasattr(value, 'get'):
            return None
        value = value.get(part)
        if value is None:
            return None
    return value


def previewCustomDataParameter(prim, row, value):
    '''
    Write a customData value, or clear it when the value is None, to the session
    layer with no undo record. It is the live preview of a slider drag.
    '''
    stage = prim.GetStage()
    with Usd.EditContext(stage, stage.GetSessionLayer()):
        if value is None:
            prim.ClearCustomDataByKey(row.name)
        else:
            prim.SetCustomDataByKey(row.name, value)


class ParametersCustomControl(object):
    '''
    Custom control that shows the rows of a parameter table. It only reads and
    writes USD data. Drop-down and slider rows stored as customData are supported.

    A whole slider drag is one undo step: the previews are written without undo
    records, then the final value is written as one undoable edit.
    '''

    def __init__(self, prim, rows):
        super(ParametersCustomControl, self).__init__()
        self.prim = prim
        self.rows = tuple(rows)
        self._widgets = {}
        self._refreshing = False
        # The value the session layer held, for each slider row, before its current drag
        # started (None if it held none). A row that is not being dragged has no entry.
        self._dragStart = {}

    def onCreate(self, *args):
        for row in self.rows:
            if row.widget == WIDGET_DROP_DOWN:
                widget = cmds.optionMenuGrp(
                    label=getMayaUsdLibString(row.labelKey),
                    ann=getMayaUsdLibString(row.annKey),
                    cc=lambda label, row=row: self._onMenuChanged(row))
                for _, labelKey in row.choices:
                    cmds.menuItem(label=getMayaUsdLibString(labelKey))
                self._widgets[row.name] = widget
            elif row.widget == WIDGET_SLIDER:
                lo, hi = row.range
                widget = cmds.floatSliderGrp(
                    label=getMayaUsdLibString(row.labelKey),
                    ann=getMayaUsdLibString(row.annKey),
                    field=True,
                    minValue=lo, maxValue=hi,
                    fieldMinValue=lo, fieldMaxValue=hi,
                    precision=1,
                    value=row.default,
                    dc=lambda value, row=row: self._onDrag(row, value),
                    cc=lambda value, row=row: self._onChanged(row, value))
                self._widgets[row.name] = widget
        self.refresh()

    def onReplace(self, *args):
        self.refresh()

    def _rowByName(self, name):
        for row in self.rows:
            if row.name == name:
                return row
        raise KeyError(name)

    def readValue(self, row):
        '''
        The authored value of the row, or its default when it is missing or not valid:
        not one of the choices of a drop-down, not a finite number of a slider. The value
        of a slider is clamped to its range.
        '''
        value = None
        if row.storage == STORAGE_CUSTOM_DATA:
            value = self.prim.GetCustomDataByKey(row.name)
        if row.widget == WIDGET_SLIDER:
            if (isinstance(value, bool) or not isinstance(value, (int, float))
                    or not math.isfinite(value)):
                return row.default
            return min(max(float(value), row.range[0]), row.range[1])
        if row.widget == WIDGET_DROP_DOWN and value not in [v for v, _ in row.choices]:
            return row.default
        return value if value is not None else row.default

    def refresh(self):
        '''Show the current value of every row.'''
        for row in self.rows:
            widget = self._widgets.get(row.name)
            if widget is None:
                continue
            if row.widget == WIDGET_SLIDER:
                self._refreshSlider(row, widget)
            elif cmds.optionMenuGrp(widget, exists=True):
                values = [v for v, _ in row.choices]
                cmds.optionMenuGrp(widget, edit=True, select=values.index(self.readValue(row)) + 1)

    def _refreshSlider(self, row, widget):
        if row.name in self._dragStart:
            return  # Do not fight the user's drag.
        if not cmds.floatSliderGrp(widget, exists=True):
            return
        self._refreshing = True
        try:
            cmds.floatSliderGrp(widget, edit=True, value=self.readValue(row))
        finally:
            self._refreshing = False

    def onParameterChanged(self, name, value):
        '''
        Handler of a change in the UI: writes the value of the named row. The
        value is the choice value (for example 'points'), not its label.
        '''
        row = self._rowByName(name)
        try:
            if row.storage == STORAGE_CUSTOM_DATA:
                setCustomDataParameter(self.prim, row, value)
        except Exception as ex:
            # A write that failed leaves the UI showing what is in the stage.
            self.refresh()
            cmds.error(str(ex))

    def _onMenuChanged(self, row):
        # The selected item gives the choice: labels are localized and need not be unique.
        index = cmds.optionMenuGrp(self._widgets[row.name], query=True, select=True) - 1
        value = row.choices[index][0]
        if value != self.readValue(row):
            self.onParameterChanged(row.name, value)

    def _onDrag(self, row, value):
        '''Live preview while dragging: written without undo records.'''
        if self._refreshing:
            return
        try:
            if row.name not in self._dragStart:
                self._dragStart[row.name] = getSessionLayerValue(self.prim, row)
            previewCustomDataParameter(self.prim, row, float(value))
        except Exception:
            # Do not leave untracked previews behind.
            self._endDrag(row, restore=True)

    def _endDrag(self, row, restore):
        '''
        End the drag of the row, and put back the value the session layer held before it
        when asked. Return whether a drag was in progress.
        '''
        if row.name not in self._dragStart:
            return False
        start = self._dragStart.pop(row.name)
        if restore:
            try:
                previewCustomDataParameter(self.prim, row, start)
            except Exception:
                pass
        return True

    def _onChanged(self, row, value):
        '''Commit: one undoable edit, whose undo goes back to the value from before the drag.'''
        if self._refreshing:
            return
        # Undo the previews so that the undo block records the state from before the drag.
        dragged = self._endDrag(row, restore=True)
        value = min(max(float(value), row.range[0]), row.range[1])
        if not dragged and value == self.readValue(row):
            return
        self.onParameterChanged(row.name, value)
