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

'''
What the tests of the viewport preview of a render pass share: the stage they
draw, and how they tell what the viewport draws of it.
'''

from maya import cmds
from maya.api import OpenMayaUI as OMUI

import mayaUsd.lib as mayaUsdLib

from pxr import Sdf, Usd, UsdGeom, UsdRender, UsdShade

import fixturesUtils
import imageUtils

import os
import shutil
import tempfile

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


class RenderPassTestCase(imageUtils.ImageDiffingTestCase):
    '''
    Tests that the render pass a stage previews filters what the viewport draws
    of that stage. Prims that are not drawn cannot be picked, so a marquee
    selection of the whole viewport tells what is drawn. How it is drawn, as
    the matte colour or the highlighting of what is selected, is compared with
    images.

    Which pass a stage previews is told to the viewport by whoever knows it:
    Render Setup, or the test itself. The test classes say how, in _activate.
    '''
    @classmethod
    def setUpRenderPassTest(cls, testFile):
        '''
        To be called by setUpClass with the file of the test.
        '''
        inputPath = fixturesUtils.setUpClass(testFile, initializeStandalone=False)
        cls._baselineDir = os.path.join(inputPath, 'VP2RenderDelegateRenderPassTest', 'baseline')
        cls._snapshotDir = os.path.abspath('.')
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

    def _createProxy(self, filePath=None, build=None):
        '''
        Create a proxy shape on the test stage, in memory or loaded from a file.
        Another function can be given to build the stage in memory.
        '''
        cmds.createNode('mayaUsdProxyShape', name='stageShape')
        proxyShape = cmds.ls(sl=True, l=True)[0]
        if filePath:
            cmds.setAttr(proxyShape + '.filePath', filePath, type='string')
        stage = mayaUsdLib.GetPrim(proxyShape).GetStage()
        if not filePath:
            (build or _buildStage)(stage)
        cmds.setAttr(proxyShape + '.enableUfeSelection', True)
        cmds.select(clear=True)
        return proxyShape, stage

    def _activate(self, proxyShape, layerName, passPath=None):
        '''
        Make a render layer of the stage of the proxy shape the active one,
        bound to a render pass the first time the stage sees that name. An
        empty name leaves no render layer active. How that is done is up to
        the test: it is what tells the viewport which pass to preview.
        '''
        raise NotImplementedError()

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

    def _clickInViewCenter(self):
        view = OMUI.M3dView.active3dView()
        viewWidget = wrapInstance(int(view.widget()), QWidget)
        viewWidget.update()
        self._processViewEvents()
        qtInputHelpers.send_mouse_click(viewWidget, viewWidget.rect().center())

    def _select(self, proxyShape, *primPaths):
        '''
        Make prims of the stage of a proxy shape the selection.
        '''
        globalSel = ufe.GlobalSelection.get()
        globalSel.clear()
        for primPath in primPaths:
            path = ufe.PathString.path(proxyShape + ',' + primPath)
            globalSel.append(ufe.Hierarchy.createItem(path))

    def _selected(self, proxyShape):
        prefix = proxyShape + ','
        return sorted(
            ufe.PathString.string(item.path())[len(prefix):]
            for item in ufe.GlobalSelection.get())

    def _picked(self, proxyShape, primPath):
        '''
        What a click on a prim selects: the prim is framed, so that it is under
        the centre of the view.
        '''
        self._select(proxyShape, primPath)
        cmds.viewFit()
        ufe.GlobalSelection.get().clear()
        cmds.refresh(force=True)
        self._processViewEvents()
        self._clickInViewCenter()
        picked = self._selected(proxyShape)
        ufe.GlobalSelection.get().clear()
        return picked

    def _verifySnapshot(self, imageName, snapshotName=None):
        '''
        Compare what the viewport shows with a baseline image. The snapshot can
        be given a name of its own, to keep it when the baseline is used again.
        '''
        cmds.refresh(force=True)
        self._processViewEvents()
        baselineImage = os.path.join(self._baselineDir, imageName)
        snapshotImage = os.path.join(self._snapshotDir, snapshotName or imageName)
        imageUtils.snapshot(snapshotImage, width=960, height=540)
        self.assertImagesClose(baselineImage, snapshotImage)

    @staticmethod
    def _without(*removed):
        return [p for p in EVERYTHING if p not in removed]


class ActivationTests(object):
    '''
    Tests of the passes of a stage becoming active and no longer so, which are
    run with each way of telling the viewport which pass is active.
    '''
    def testNoActivePass(self):
        '''
        Without an active render pass the whole stage is drawn.
        '''
        proxyShape, _ = self._createProxy()
        self._verifyDrawn(proxyShape, EVERYTHING)

        # A pass whose collections are all left to their default filters nothing.
        self._setActivePass(proxyShape, 'NoFilter')
        self._verifyDrawn(proxyShape, EVERYTHING)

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
