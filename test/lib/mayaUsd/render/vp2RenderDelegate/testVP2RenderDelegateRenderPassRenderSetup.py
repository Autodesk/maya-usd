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

from maya import cmds

import mayaUsd.lib as mayaUsdLib

from pxr import Sdf, Usd

import fixturesUtils
import renderPassTestUtils
from renderPassTestUtils import EVERYTHING, PASSES, _buildStage, _group

import os
import unittest

try:
    import AdskUsdRenderSetup as rs
except ImportError:
    rs = None


@unittest.skipUnless(rs, 'Requires the AdskUsdRenderSetup module.')
class testVP2RenderDelegateRenderPassRenderSetup(
        renderPassTestUtils.ActivationTests, renderPassTestUtils.RenderPassTestCase):
    '''
    Tests that the render pass bound to the active render layer of a stage, as
    Render Setup has it, filters what the viewport draws of that stage. What is
    drawn of a stage for each kind of pass is in testVP2RenderDelegateRenderPass,
    which does not need Render Setup.
    '''
    @classmethod
    def setUpClass(cls):
        cls.setUpRenderPassTest(__file__)

    def _activate(self, proxyShape, layerName, passPath=None):
        '''
        Make a render layer of the stage of the proxy shape the active one,
        creating it, bound to a render pass, if the stage has none of that
        name. An empty name leaves no render layer active.
        '''
        stage = mayaUsdLib.GetPrim(proxyShape).GetStage()
        manager = rs.RenderLayerManager
        if layerName and layerName not in [l.name for l in manager.GetRenderLayers(stage)]:
            self.assertEqual(manager.CreateRenderLayer(stage, layerName), layerName)
            manager.BindRenderPass(stage, layerName, Sdf.Path(passPath))
        manager.SetActiveRenderLayer(stage, layerName)

    def testTargetedRenderLayer(self):
        '''
        Targeting a render layer activates it too, and the collections the
        artist then edits are overrides in the layer: they go away with it.
        '''
        proxyShape, stage = self._createProxy()
        manager = rs.RenderLayerManager
        self._setActivePass(proxyShape, 'PruneRed')
        self._setActivePass(proxyShape, '')

        manager.SetTargetRenderLayer(stage, 'PruneRed')
        self._verifyDrawn(proxyShape, self._without(*_group('RedGroup')))

        prune = Usd.CollectionAPI(stage.GetPrimAtPath(PASSES + 'PruneRed'), 'prune')
        prune.GetIncludesRel().AddTarget('/World/BlueGroup')
        self._verifyDrawn(
            proxyShape, self._without(*(_group('RedGroup') + _group('BlueGroup'))))

        manager.SetTargetRenderLayer(stage, '')
        self._verifyDrawn(proxyShape, EVERYTHING)

        manager.SetActiveRenderLayer(stage, 'PruneRed')
        self._verifyDrawn(
            proxyShape, self._without(*(_group('RedGroup') + _group('BlueGroup'))))

    def testRenderPassBoundWhileActive(self):
        '''
        Binding another render pass to the active render layer applies it.
        '''
        proxyShape, stage = self._createProxy()
        manager = rs.RenderLayerManager

        self._setActivePass(proxyShape, 'PruneRed')
        self._verifyDrawn(proxyShape, self._without(*_group('RedGroup')))

        manager.BindRenderPass(stage, 'PruneRed', Sdf.Path(PASSES + 'OnlyGreen'))
        self._verifyDrawn(proxyShape, _group('GreenGroup'))

        manager.DeleteRenderLayer(stage, 'PruneRed')
        self._verifyDrawn(proxyShape, EVERYTHING)

    def testFilteredOnLoad(self):
        '''
        A scene saved with an active render layer is filtered when it is opened.
        '''
        usdFile = os.path.join(self._tempDir, 'renderPass.usda')
        stage = Usd.Stage.CreateInMemory()
        _buildStage(stage)
        stage.GetRootLayer().Export(usdFile)
        renderLayer = Sdf.Layer.CreateNew(os.path.join(self._tempDir, 'beauty.usda'))
        renderLayer.Save()

        proxyShape, stage = self._createProxy(usdFile)
        manager = rs.RenderLayerManager
        self.assertEqual(manager.AddRenderLayer(stage, renderLayer, 'Beauty', False), 'Beauty')
        manager.BindRenderPass(stage, 'Beauty', Sdf.Path(PASSES + 'PruneRed'))
        # The render layers of a stage are listed in its root layer.
        stage.GetRootLayer().Save()
        manager.SetActiveRenderLayer(stage, 'Beauty')
        self._verifyDrawn(proxyShape, self._without(*_group('RedGroup')))

        # Keep what is unsaved of the stage, here its session layer, in the Maya
        # file, without asking.
        cmds.optionVar(intValue=(mayaUsdLib.OptionVarTokens.SerializedUsdEditsLocation, 2))
        cmds.optionVar(intValue=(mayaUsdLib.OptionVarTokens.SerializedUsdEditsLocationPrompt, 0))
        mayaFile = os.path.join(self._tempDir, 'renderPass.ma')
        cmds.file(rename=mayaFile)
        cmds.file(save=True, force=True, type='mayaAscii')
        del stage

        cmds.file(new=True, force=True)
        cmds.file(mayaFile, open=True, force=True)

        stage = mayaUsdLib.GetPrim(proxyShape).GetStage()
        active = manager.GetActiveRenderLayer(stage)
        self.assertIsNotNone(active)
        self.assertEqual(active.name, 'Beauty')
        self._verifyDrawn(proxyShape, self._without(*_group('RedGroup')))

        manager.SetActiveRenderLayer(stage, '')
        self._verifyDrawn(proxyShape, EVERYTHING)


if __name__ == '__main__':
    fixturesUtils.runTests(globals())
