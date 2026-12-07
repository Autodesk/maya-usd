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
from maya.api import OpenMayaUI as OMUI

import mayaUsd.lib as mayaUsdLib

from pxr import Sdf, Usd, UsdGeom, UsdRender, UsdShade

import fixturesUtils

import os
import shutil
import tempfile
import unittest

import ufe

try:
    from PySide2 import QtCore
    from PySide2.QtWidgets import QWidget
    from shiboken2 import wrapInstance
except Exception:
    from PySide6 import QtCore
    from PySide6.QtWidgets import QWidget
    from shiboken6 import wrapInstance

import qtInputHelpers

try:
    import AdskUsdRenderSetup as rs
except ImportError:
    rs = None


GROUPS = ('RedGroup', 'GreenGroup', 'BlueGroup')
CUBES = ['/World/{}/Cube_{}'.format(group, i) for group in GROUPS for i in (1, 2, 3)]
INSTANCES = ['/World/Instances/Inst_{}'.format(i) for i in (1, 2, 3)]
# A point instancer is picked as a whole.
POINTS = ['/World/Points']
EVERYTHING = CUBES + INSTANCES + POINTS

PASSES = '/Render/Passes/'


def _group(name):
    return [p for p in CUBES if p.startswith('/World/{}/'.format(name))]


def _addPass(stage, name, **collections):
    '''
    Author a render pass. Each collection is given as a dict with any of
    includeRoot, includes, excludes and expression.
    '''
    prim = UsdRender.Pass.Define(stage, PASSES + name).GetPrim()
    for collectionName, spec in collections.items():
        collection = Usd.CollectionAPI(prim, collectionName)
        if 'includeRoot' in spec:
            collection.CreateIncludeRootAttr(spec['includeRoot'])
        for path in spec.get('includes', []):
            collection.CreateIncludesRel().AddTarget(path)
        for path in spec.get('excludes', []):
            collection.CreateExcludesRel().AddTarget(path)
        if 'expression' in spec:
            collection.CreateMembershipExpressionAttr(Sdf.PathExpression(spec['expression']))
    return prim


def _buildStage(stage):
    '''
    Nine cubes in three groups, one of them with a material, three native
    instances of a cube, a point instancer, and render passes that filter them
    in various ways.
    '''
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, '/World')

    material = UsdShade.Material.Define(stage, '/World/Materials/Grey')
    shader = UsdShade.Shader.Define(stage, '/World/Materials/Grey/Surface')
    shader.CreateIdAttr('UsdPreviewSurface')
    shader.CreateInput('diffuseColor', Sdf.ValueTypeNames.Color3f).Set((0.5, 0.5, 0.6))
    material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), 'surface')

    colors = {'RedGroup': (1.0, 0.1, 0.1), 'GreenGroup': (0.1, 1.0, 0.1)}
    for column, group in enumerate(GROUPS):
        xform = UsdGeom.Xform.Define(stage, '/World/' + group)
        UsdGeom.XformCommonAPI(xform).SetTranslate((6.0 * (column - 1), 0.0, 0.0))
        for row in (1, 2, 3):
            cube = UsdGeom.Cube.Define(stage, '/World/{}/Cube_{}'.format(group, row))
            cube.CreateSizeAttr(1.5)
            UsdGeom.XformCommonAPI(cube).SetTranslate((0.0, 3.0 * row, 0.0))
            if group in colors:
                cube.CreateDisplayColorAttr([colors[group]])
            else:
                UsdShade.MaterialBindingAPI.Apply(cube.GetPrim()).Bind(material)

    # The prototype is under a class prim so that only its instances draw.
    stage.CreateClassPrim('/Prototype')
    UsdGeom.Cube.Define(stage, '/Prototype/geom').CreateSizeAttr(1.5)
    UsdGeom.Xform.Define(stage, '/World/Instances')
    for column, path in enumerate(INSTANCES):
        inst = stage.DefinePrim(path, 'Xform')
        inst.GetReferences().AddInternalReference('/Prototype')
        inst.SetInstanceable(True)
        UsdGeom.XformCommonAPI(inst).SetTranslate((6.0 * (column - 1), -3.0, 0.0))

    points = UsdGeom.PointInstancer.Define(stage, POINTS[0])
    prototype = UsdGeom.Cube.Define(stage, POINTS[0] + '/Prototypes/Cube')
    prototype.CreateSizeAttr(1.5)
    points.CreatePrototypesRel().AddTarget(prototype.GetPath())
    points.CreateProtoIndicesAttr([0, 0, 0])
    points.CreatePositionsAttr([(-6.0, -6.0, 0.0), (0.0, -6.0, 0.0), (6.0, -6.0, 0.0)])

    UsdGeom.Scope.Define(stage, '/Render')
    UsdGeom.Scope.Define(stage, '/Render/Passes')
    UsdRender.Settings.Define(stage, '/Render/Settings')

    # The way Render Setup authors collections: includes and excludes.
    _addPass(stage, 'NoFilter')
    _addPass(stage, 'PruneRed', prune=dict(includes=['/World/RedGroup']))
    _addPass(stage, 'PruneGreenCube', prune=dict(includes=['/World/GreenGroup/Cube_2']))
    _addPass(stage, 'OnlyGreen',
             renderVisibility=dict(includeRoot=False, includes=['/World/GreenGroup']))
    _addPass(stage, 'NotBlue', renderVisibility=dict(excludes=['/World/BlueGroup']))
    _addPass(stage, 'Nothing', renderVisibility=dict(includeRoot=False))
    _addPass(stage, 'CameraOnlyRed',
             cameraVisibility=dict(includeRoot=False, includes=['/World/RedGroup'],
                                   excludes=['/World/RedGroup/Cube_2']))
    _addPass(stage, 'MatteGreen', matte=dict(includes=['/World/GreenGroup']))
    _addPass(stage, 'Combined',
             prune=dict(includes=['/World/RedGroup']),
             renderVisibility=dict(excludes=['/World/GreenGroup/Cube_1']),
             cameraVisibility=dict(excludes=['/World/BlueGroup/Cube_3']),
             matte=dict(includes=['/World/BlueGroup']))
    _addPass(stage, 'PruneInstances', prune=dict(includes=['/World/Instances']))
    _addPass(stage, 'PrunePoints', prune=dict(includes=POINTS))
    _addPass(stage, 'OnlyInstanced',
             renderVisibility=dict(includeRoot=False, includes=[INSTANCES[1]] + POINTS))
    _addPass(stage, 'HideInstance', renderVisibility=dict(excludes=[INSTANCES[0]]))
    _addPass(stage, 'CameraHideInstanced',
             cameraVisibility=dict(excludes=[INSTANCES[2]] + POINTS))
    # The other way: path expressions.
    _addPass(stage, 'ExpressionPrune', prune=dict(expression='//Cube_1'))
    _addPass(stage, 'ExpressionOnlyBlue',
             renderVisibility=dict(includeRoot=False, expression='/World/BlueGroup//'))


@unittest.skipUnless(rs, 'Requires the AdskUsdRenderSetup module.')
class testVP2RenderDelegateRenderPass(unittest.TestCase):
    '''
    Tests that the render pass bound to the active render layer of a stage
    filters what the viewport draws of that stage. Prims that are not drawn
    cannot be picked, so a marquee selection of the whole viewport tells what
    is drawn.
    '''
    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__, initializeStandalone=False)
        cls._tempDir = tempfile.mkdtemp(prefix='testVP2RenderDelegateRenderPass')

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls._tempDir, ignore_errors=True)

    def setUp(self):
        cmds.file(new=True, force=True)

    def _processViewEvents(self, timeout=10):
        QtCore.QCoreApplication.processEvents(QtCore.QEventLoop.ProcessEventsFlag.AllEvents, timeout)

    def _dragSelectActiveView(self):
        view = OMUI.M3dView.active3dView()
        viewWidget = wrapInstance(int(view.widget()), QWidget)

        viewWidget.update()
        self._processViewEvents()

        top_left = viewWidget.rect().topLeft() + QtCore.QPoint(1, 1)
        bottom_right = viewWidget.rect().bottomRight() - QtCore.QPoint(1, 1)
        qtInputHelpers.send_mouse_drag(viewWidget, top_left, bottom_right)

    def _createProxy(self, filePath=None):
        '''
        Create a proxy shape on the test stage, in memory or loaded from a file.
        '''
        cmds.createNode('mayaUsdProxyShape', name='stageShape')
        proxyShape = cmds.ls(sl=True, l=True)[0]
        if filePath:
            cmds.setAttr(proxyShape + '.filePath', filePath, type='string')
        stage = mayaUsdLib.GetPrim(proxyShape).GetStage()
        if not filePath:
            _buildStage(stage)
        cmds.setAttr(proxyShape + '.enableUfeSelection', True)
        cmds.select(clear=True)
        return proxyShape, stage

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

    def _setActivePass(self, proxyShape, name):
        '''
        Make active the render layer bound to one of the passes of the test stage.
        '''
        self._activate(proxyShape, name, PASSES + name)

    def _selectable(self):
        '''
        Marquee-select the whole viewport and return the UFE paths selected.
        '''
        globalSel = ufe.GlobalSelection.get()
        globalSel.clear()

        cmds.viewFit(all=True)
        cmds.refresh(force=True)
        self._processViewEvents()
        self._dragSelectActiveView()

        selected = sorted(ufe.PathString.string(item.path()) for item in globalSel)
        globalSel.clear()
        return selected

    def _verifyDrawn(self, proxyShape, primPaths):
        '''
        Verify what is drawn of the stage of a proxy shape, and only of it.
        '''
        prefix = proxyShape + ','
        drawn = [p[len(prefix):] for p in self._selectable() if p.startswith(prefix)]
        self.assertEqual(drawn, sorted(primPaths))

    @staticmethod
    def _without(*removed):
        return [p for p in EVERYTHING if p not in removed]

    def testNoActivePass(self):
        '''
        Without an active render pass the whole stage is drawn.
        '''
        proxyShape, _ = self._createProxy()
        self._verifyDrawn(proxyShape, EVERYTHING)

        # A pass whose collections are all left to their default filters nothing.
        self._setActivePass(proxyShape, 'NoFilter')
        self._verifyDrawn(proxyShape, EVERYTHING)

    def testEachCollection(self):
        '''
        Each collection is applied when its pass becomes active, and what it
        filtered comes back when the pass is no longer active.
        '''
        proxyShape, _ = self._createProxy()

        expected = [
            ('PruneRed', self._without(*_group('RedGroup'))),
            ('PruneGreenCube', self._without('/World/GreenGroup/Cube_2')),
            ('OnlyGreen', _group('GreenGroup')),
            ('NotBlue', self._without(*_group('BlueGroup'))),
            ('Nothing', []),
            ('CameraOnlyRed', ['/World/RedGroup/Cube_1', '/World/RedGroup/Cube_3']),
            ('MatteGreen', EVERYTHING),
            ('Combined',
             self._without('/World/GreenGroup/Cube_1', '/World/BlueGroup/Cube_3',
                           *_group('RedGroup'))),
            ('PruneInstances', CUBES + POINTS),
            ('PrunePoints', CUBES + INSTANCES),
            ('OnlyInstanced', [INSTANCES[1]] + POINTS),
            ('HideInstance', self._without(INSTANCES[0])),
            ('CameraHideInstanced', self._without(INSTANCES[2], *POINTS)),
            ('ExpressionPrune', self._without(*[p for p in CUBES if p.endswith('Cube_1')])),
            ('ExpressionOnlyBlue', _group('BlueGroup')),
        ]
        for name, drawn in expected:
            with self.subTest(renderPass=name):
                self._setActivePass(proxyShape, name)
                self._verifyDrawn(proxyShape, drawn)

                self._setActivePass(proxyShape, '')
                self._verifyDrawn(proxyShape, EVERYTHING)

    def testFilteringOneNativeInstance(self):
        '''
        Native instances that share a prototype are drawn together, yet a pass
        filters each of them on its own, whichever of them it names.
        '''
        proxyShape, stage = self._createProxy()

        for index, path in enumerate(INSTANCES):
            with self.subTest(pruned=path):
                name = 'PruneInstance{}'.format(index)
                _addPass(stage, name, prune=dict(includes=[path, '/World/RedGroup']))
                self._setActivePass(proxyShape, name)
                self._verifyDrawn(proxyShape, self._without(path, *_group('RedGroup')))

            with self.subTest(hidden=path):
                name = 'HideInstance{}'.format(index)
                _addPass(stage, name, renderVisibility=dict(excludes=[path]))
                self._setActivePass(proxyShape, name)
                self._verifyDrawn(proxyShape, self._without(path))

            with self.subTest(only=path):
                name = 'OnlyInstance{}'.format(index)
                _addPass(stage, name, cameraVisibility=dict(includeRoot=False, includes=[path]))
                self._setActivePass(proxyShape, name)
                self._verifyDrawn(proxyShape, [path])

        self._setActivePass(proxyShape, '')
        self._verifyDrawn(proxyShape, EVERYTHING)

    def testInstancesEditedWhileActive(self):
        '''
        Instances that appear, or stop being instances, while a pass is active
        are filtered as what they then are.
        '''
        proxyShape, stage = self._createProxy()
        _addPass(stage, 'HideSome', renderVisibility=dict(
            excludes=[INSTANCES[0], '/World/Instances/Inst_4']))
        self._setActivePass(proxyShape, 'HideSome')
        self._verifyDrawn(proxyShape, self._without(INSTANCES[0]))

        for name, x in (('Inst_4', 12.0), ('Inst_5', 18.0)):
            inst = stage.DefinePrim('/World/Instances/' + name, 'Xform')
            inst.GetReferences().AddInternalReference('/Prototype')
            inst.SetInstanceable(True)
            UsdGeom.XformCommonAPI(inst).SetTranslate((x, -3.0, 0.0))
        self._verifyDrawn(
            proxyShape, self._without(INSTANCES[0]) + ['/World/Instances/Inst_5'])

        self._setActivePass(proxyShape, '')
        self._verifyDrawn(
            proxyShape, EVERYTHING + ['/World/Instances/Inst_4', '/World/Instances/Inst_5'])

    def testSwitchingPasses(self):
        '''
        Going from a pass straight to another applies the second one only.
        '''
        proxyShape, _ = self._createProxy()

        self._setActivePass(proxyShape, 'PruneRed')
        self._verifyDrawn(proxyShape, self._without(*_group('RedGroup')))

        self._setActivePass(proxyShape, 'OnlyGreen')
        self._verifyDrawn(proxyShape, _group('GreenGroup'))

        self._setActivePass(proxyShape, 'ExpressionPrune')
        self._verifyDrawn(
            proxyShape, self._without(*[p for p in CUBES if p.endswith('Cube_1')]))

        self._setActivePass(proxyShape, 'PruneRed')
        self._verifyDrawn(proxyShape, self._without(*_group('RedGroup')))

        self._setActivePass(proxyShape, 'NoFilter')
        self._verifyDrawn(proxyShape, EVERYTHING)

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

    def testNotARenderPass(self):
        '''
        A render layer bound to something that is not a render pass filters nothing.
        '''
        proxyShape, _ = self._createProxy()

        self._setActivePass(proxyShape, 'PruneRed')
        self._verifyDrawn(proxyShape, self._without(*_group('RedGroup')))

        self._activate(proxyShape, 'Settings', '/Render/Settings')
        self._verifyDrawn(proxyShape, EVERYTHING)

        self._setActivePass(proxyShape, 'PruneRed')
        self._activate(proxyShape, 'Missing', '/Render/Passes/DoesNotExist')
        self._verifyDrawn(proxyShape, EVERYTHING)

    def testCollectionEditedWhileActive(self):
        '''
        Editing the collections of the active pass updates the viewport.
        '''
        proxyShape, stage = self._createProxy()
        passPrim = stage.GetPrimAtPath(PASSES + 'PruneRed')
        prune = Usd.CollectionAPI(passPrim, 'prune')
        visibility = Usd.CollectionAPI(passPrim, 'renderVisibility')

        self._setActivePass(proxyShape, 'PruneRed')
        self._verifyDrawn(proxyShape, self._without(*_group('RedGroup')))

        prune.GetIncludesRel().AddTarget('/World/GreenGroup/Cube_1')
        self._verifyDrawn(
            proxyShape, self._without('/World/GreenGroup/Cube_1', *_group('RedGroup')))

        prune.GetIncludesRel().SetTargets(['/World/BlueGroup'])
        self._verifyDrawn(proxyShape, self._without(*_group('BlueGroup')))

        visibility.CreateExcludesRel().AddTarget('/World/RedGroup/Cube_2')
        self._verifyDrawn(
            proxyShape, self._without('/World/RedGroup/Cube_2', *_group('BlueGroup')))

        visibility.CreateIncludeRootAttr(False)
        self._verifyDrawn(proxyShape, [])

        visibility.GetIncludeRootAttr().Set(True)
        visibility.GetExcludesRel().ClearTargets(True)
        prune.GetIncludesRel().ClearTargets(True)
        self._verifyDrawn(proxyShape, EVERYTHING)

    def testPassCreatedAfterActivation(self):
        '''
        The active render layer can be bound to a pass that does not exist yet,
        which is applied when it appears, and no longer when it goes away.
        '''
        proxyShape, stage = self._createProxy()

        self._setActivePass(proxyShape, 'Later')
        self._verifyDrawn(proxyShape, EVERYTHING)

        _addPass(stage, 'Later', prune=dict(includes=['/World/GreenGroup']))
        self._verifyDrawn(proxyShape, self._without(*_group('GreenGroup')))

        stage.RemovePrim(PASSES + 'Later')
        self._verifyDrawn(proxyShape, EVERYTHING)

    def testPrimsAddedWhileActive(self):
        '''
        Prims that appear on the stage while a pass is active are filtered too.
        '''
        proxyShape, stage = self._createProxy()

        self._setActivePass(proxyShape, 'OnlyGreen')
        self._verifyDrawn(proxyShape, _group('GreenGroup'))

        for group in ('RedGroup', 'GreenGroup'):
            cube = UsdGeom.Cube.Define(stage, '/World/{}/Cube_4'.format(group))
            cube.CreateSizeAttr(1.5)
            UsdGeom.XformCommonAPI(cube).SetTranslate((0.0, 12.0, 0.0))
        self._verifyDrawn(
            proxyShape, _group('GreenGroup') + ['/World/GreenGroup/Cube_4'])

        self._setActivePass(proxyShape, '')
        self._verifyDrawn(
            proxyShape,
            EVERYTHING + ['/World/RedGroup/Cube_4', '/World/GreenGroup/Cube_4'])

    def testOtherStagesAreNotFiltered(self):
        '''
        Each stage is filtered by its own active render layer, even when
        another stage has prims and passes at the same paths.
        '''
        first, _ = self._createProxy()
        second, _ = self._createProxy()
        transform = cmds.listRelatives(second, parent=True, fullPath=True)[0]
        cmds.xform(transform, translation=(0.0, 0.0, -10.0))
        polyCube = cmds.ls(cmds.polyCube()[0], long=True)[0]
        cmds.xform(polyCube, translation=(0.0, 16.0, 0.0))
        cmds.select(clear=True)

        self._setActivePass(first, 'PruneRed')
        self._verifyDrawn(first, self._without(*_group('RedGroup')))
        self._verifyDrawn(second, EVERYTHING)
        self.assertIn(polyCube, self._selectable())

        self._setActivePass(second, 'OnlyGreen')
        self._verifyDrawn(first, self._without(*_group('RedGroup')))
        self._verifyDrawn(second, _group('GreenGroup'))
        self.assertIn(polyCube, self._selectable())

        self._setActivePass(first, '')
        self._verifyDrawn(first, EVERYTHING)
        self._verifyDrawn(second, _group('GreenGroup'))

        self._setActivePass(second, '')
        self._verifyDrawn(first, EVERYTHING)
        self._verifyDrawn(second, EVERYTHING)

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
