#!/usr/bin/env mayapy
#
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

import unittest

from maya import cmds
import maya.mel as mel
import maya.OpenMayaUI as omui

import fixturesUtils

try:
    from PySide2 import QtCore, QtGui, QtWidgets
    from shiboken2 import wrapInstance
except ImportError:
    from PySide6 import QtCore, QtGui, QtWidgets
    from shiboken6 import wrapInstance


class KeyPressRecorder(QtCore.QObject):
    '''Records the keys of the key presses that reach the watched widget.'''

    def __init__(self):
        super().__init__()
        self.keys = []

    def eventFilter(self, watched, event):
        if event.type() == QtCore.QEvent.KeyPress:
            self.keys.append(int(event.key()))
        return False


class EnterKeyTestMixin(object):
    '''Tests the key presses a window lets through to Maya.

    Subclasses set the command that opens the window and its workspace control name.'''

    windowCommand = None
    workspaceControl = None

    @classmethod
    def setUpClass(cls):
        fixturesUtils.readOnlySetUpClass(__file__, initializeStandalone=False, loadPlugin=False)
        cmds.loadPlugin('mayaUsdPlugin', quiet=True)
        if not mel.eval('exists %s' % cls.windowCommand):
            raise unittest.SkipTest('%s is not available in this build.' % cls.windowCommand)

    def setUp(self):
        cmds.file(new=True, force=True)
        import mayaUsd_createStageWithNewLayer
        cmds.select(mayaUsd_createStageWithNewLayer.createStageWithNewLayer())
        mel.eval(self.windowCommand)
        self.addCleanup(cmds.workspaceControl, self.workspaceControl, edit=True, close=True)
        cmds.refresh(force=True)

        # The workspace control is an ancestor of the window content, so any key press the
        # window lets through reaches it on its way to Maya's hotkeys.
        self.control = wrapInstance(int(omui.MQtUtil.findControl(self.workspaceControl)), QtWidgets.QWidget)
        self.treeView = next(
            (view for view in self.control.findChildren(QtWidgets.QTreeView) if view.isVisible()), None)
        self.assertIsNotNone(self.treeView)

        self.recorder = KeyPressRecorder()
        self.control.installEventFilter(self.recorder)
        self.addCleanup(self.control.removeEventFilter, self.recorder)

    def pressKey(self, key, modifiers=QtCore.Qt.NoModifier):
        event = QtGui.QKeyEvent(QtCore.QEvent.KeyPress, key, modifiers)
        QtWidgets.QApplication.sendEvent(self.treeView, event)

    def testEnterDoesNotReachMaya(self):
        '''Maya's Enter hotkey would rename the item selected in the Outliner.'''
        self.pressKey(QtCore.Qt.Key_Return)
        self.pressKey(QtCore.Qt.Key_Enter, QtCore.Qt.KeypadModifier)
        self.assertEqual(self.recorder.keys, [])

    def testOtherKeysReachMaya(self):
        '''These windows rely on Maya's undo hotkey.'''
        self.pressKey(QtCore.Qt.Key_Z, QtCore.Qt.ControlModifier)
        self.assertEqual(self.recorder.keys, [int(QtCore.Qt.Key_Z)])


class MayaUsdInteractiveRenderSetupEnterKeyTestCase(EnterKeyTestMixin, unittest.TestCase):
    windowCommand = 'mayaUsdRenderSetupWindow'
    workspaceControl = 'mayaUsdRenderSetup'


class MayaUsdInteractiveCompositionEditorEnterKeyTestCase(EnterKeyTestMixin, unittest.TestCase):
    windowCommand = 'mayaUsdCompositionEditor'
    workspaceControl = 'mayaUsdCompositionEditor'


if __name__ == '__main__':
    fixturesUtils.runTests(globals())
