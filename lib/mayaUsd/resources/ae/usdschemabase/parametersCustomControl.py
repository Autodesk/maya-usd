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

from .parameterTable import STORAGE_CUSTOM_DATA, WIDGET_DROP_DOWN

from mayaUsdLibRegisterStrings import getMayaUsdLibString
import mayaUsd.lib as mayaUsdLib

import maya.cmds as cmds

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


class ParametersCustomControl(object):
    '''
    Custom control that shows the rows of a parameter table. It only reads and
    writes USD data. Drop-down rows stored as customData are supported.
    '''

    def __init__(self, prim, rows):
        super(ParametersCustomControl, self).__init__()
        self.prim = prim
        self.rows = tuple(rows)
        self._widgets = {}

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
        self.refresh()

    def onReplace(self, *args):
        self.refresh()

    def _rowByName(self, name):
        for row in self.rows:
            if row.name == name:
                return row
        raise KeyError(name)

    def readValue(self, row):
        '''The authored value of the row, or its default when it is missing or not a valid choice.'''
        value = None
        if row.storage == STORAGE_CUSTOM_DATA:
            value = self.prim.GetCustomDataByKey(row.name)
        if row.widget == WIDGET_DROP_DOWN and value not in [v for v, _ in row.choices]:
            return row.default
        return value if value is not None else row.default

    def refresh(self):
        '''Show the current value of every row.'''
        for row in self.rows:
            widget = self._widgets.get(row.name)
            if widget is None or not cmds.optionMenuGrp(widget, exists=True):
                continue
            values = [v for v, _ in row.choices]
            cmds.optionMenuGrp(widget, edit=True, select=values.index(self.readValue(row)) + 1)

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
