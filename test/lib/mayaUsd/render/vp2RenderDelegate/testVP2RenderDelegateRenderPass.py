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

from pxr import Gf, Sdf, Usd, UsdGeom, UsdRender

import fixturesUtils
import renderPassTestUtils
import testUtils
from renderPassTestUtils import (
    CUBES, EVERYTHING, INSTANCES, PASSES, POINTS, _addPass, _buildStage, _group)

import os

import ufe


class testVP2RenderDelegateRenderPass(
        renderPassTestUtils.ActivationTests, renderPassTestUtils.RenderPassTestCase):
    '''
    Tests what the viewport draws of a stage that previews a render pass.

    The test tells the viewport which pass each stage previews, the way Render
    Setup does it, so that it runs without Render Setup. What Render Setup does
    of its own is in testVP2RenderDelegateRenderPassRenderSetup.
    '''
    @classmethod
    def setUpClass(cls):
        cls.setUpRenderPassTest(__file__)

    @classmethod
    def tearDownClass(cls):
        mayaUsdLib.setActiveRenderPassFn(None)
        super(testVP2RenderDelegateRenderPass, cls).tearDownClass()

    def setUp(self):
        super(testVP2RenderDelegateRenderPass, self).setUp()
        # The pass each render layer is bound to and the pass that is active,
        # by stage, and the pass of the stages that were not given one.
        self._bound = {}
        self._active = {}
        self._activeOnLoad = Sdf.Path()
        mayaUsdLib.setActiveRenderPassFn(self._activeRenderPass)

    @staticmethod
    def _stageKey(stage):
        return stage.GetRootLayer().identifier

    def _activeRenderPass(self, stage):
        '''
        The function the viewport asks for the pass a stage previews.
        '''
        return self._active.get(self._stageKey(stage), self._activeOnLoad)

    def _activate(self, proxyShape, layerName, passPath=None):
        '''
        Make a render layer of the stage of the proxy shape the active one,
        bound to a render pass the first time the stage sees that name. An
        empty name leaves no render layer active.
        '''
        key = self._stageKey(mayaUsdLib.GetPrim(proxyShape).GetStage())
        if layerName:
            self._active[key] = self._bound.setdefault((key, layerName), Sdf.Path(passPath))
        else:
            self._active[key] = Sdf.Path()
        # The viewport asks again when a function is registered.
        mayaUsdLib.setActiveRenderPassFn(self._activeRenderPass)

    def testActiveRenderPassFunction(self):
        '''
        The function registered is the one that answers for a stage, and
        without one no stage previews a pass.
        '''
        proxyShape, stage = self._createProxy()
        self.assertEqual(mayaUsdLib.getActiveRenderPass(stage), Sdf.Path())

        self._setActivePass(proxyShape, 'PruneRed')
        self.assertEqual(mayaUsdLib.getActiveRenderPass(stage), Sdf.Path(PASSES + 'PruneRed'))

        mayaUsdLib.setActiveRenderPassFn(None)
        self.assertEqual(mayaUsdLib.getActiveRenderPass(stage), Sdf.Path())
        self._verifyDrawn(proxyShape, EVERYTHING)

    def testFilteredOnLoad(self):
        '''
        A stage that previews a pass from the moment it is loaded is filtered.
        '''
        usdFile = os.path.join(self._tempDir, 'renderPass.usda')
        stage = Usd.Stage.CreateInMemory()
        _buildStage(stage)
        stage.GetRootLayer().Export(usdFile)
        del stage

        self._activeOnLoad = Sdf.Path(PASSES + 'PruneRed')
        mayaUsdLib.setActiveRenderPassFn(self._activeRenderPass)

        proxyShape, _ = self._createProxy(usdFile)
        self._verifyDrawn(proxyShape, self._without(*_group('RedGroup')))

        self._setActivePass(proxyShape, '')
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

    def testInstanceAndWhatIsInsideIt(self):
        '''
        An instance is filtered as one thing, by its own path: the paths of
        what is inside it do not count, whether they are in a collection that
        the instance is not in, or the other way around.
        '''
        proxyShape, stage = self._createProxy()
        inside = INSTANCES[1] + '/geom'

        # What is inside the instance is in the collection, the instance is not.
        _addPass(stage, 'OnlyInsideInstance', renderVisibility=dict(
            includeRoot=False, includes=['/World/RedGroup', inside]))
        self._setActivePass(proxyShape, 'OnlyInsideInstance')
        self._verifyDrawn(proxyShape, _group('RedGroup'))

        # The instance is in the collection, what is inside it is not.
        _addPass(stage, 'NotInsideInstance', renderVisibility=dict(excludes=[inside]))
        self._setActivePass(proxyShape, 'NotInsideInstance')
        self._verifyDrawn(proxyShape, EVERYTHING)

        _addPass(stage, 'PruneInsideInstance', prune=dict(includes=[inside]))
        self._setActivePass(proxyShape, 'PruneInsideInstance')
        self._verifyDrawn(proxyShape, EVERYTHING)

        self._setActivePass(proxyShape, '')
        self._verifyDrawn(proxyShape, EVERYTHING)

    def testPickingWhileInstancesAreHidden(self):
        '''
        A click on an instance selects that instance, whichever of the other
        instances of its prototype a pass hides.
        '''
        proxyShape, stage = self._createProxy()

        for path in INSTANCES:
            self.assertEqual(self._picked(proxyShape, path), [path])

        # The instances before the one clicked are the ones that matter: they
        # change its number among the instances that are drawn.
        self._setActivePass(proxyShape, 'HideInstance')
        for path in INSTANCES[1:]:
            with self.subTest(hidden=INSTANCES[0], clicked=path):
                self.assertEqual(self._picked(proxyShape, path), [path])

        _addPass(stage, 'HideMiddle', renderVisibility=dict(excludes=[INSTANCES[1]]))
        self._setActivePass(proxyShape, 'HideMiddle')
        for path in (INSTANCES[0], INSTANCES[2]):
            with self.subTest(hidden=INSTANCES[1], clicked=path):
                self.assertEqual(self._picked(proxyShape, path), [path])

        _addPass(stage, 'PruneFirst', prune=dict(includes=[INSTANCES[0]]))
        self._setActivePass(proxyShape, 'PruneFirst')
        for path in INSTANCES[1:]:
            with self.subTest(pruned=INSTANCES[0], clicked=path):
                self.assertEqual(self._picked(proxyShape, path), [path])

        self._setActivePass(proxyShape, '')
        for path in INSTANCES:
            self.assertEqual(self._picked(proxyShape, path), [path])

    def testSelectionKeptWhilePassesChange(self):
        '''
        What is selected stays selected, and is the same prim, when passes that
        hide other prims come and go, and the selection can be changed while a
        pass is active.
        '''
        proxyShape, stage = self._createProxy()

        self._select(proxyShape, INSTANCES[2], CUBES[0])
        for name in ('HideInstance', 'PruneRed', 'CameraHideInstanced', 'Nothing', ''):
            with self.subTest(renderPass=name):
                self._setActivePass(proxyShape, name)
                cmds.refresh(force=True)
                self._processViewEvents()
                self.assertEqual(self._selected(proxyShape), sorted([INSTANCES[2], CUBES[0]]))

        # Changed while a pass is active, then the pass goes away.
        self._setActivePass(proxyShape, 'HideInstance')
        self._select(proxyShape, INSTANCES[1])
        cmds.refresh(force=True)
        self._processViewEvents()
        self.assertEqual(self._selected(proxyShape), [INSTANCES[1]])
        self._setActivePass(proxyShape, '')
        cmds.refresh(force=True)
        self._processViewEvents()
        self.assertEqual(self._selected(proxyShape), [INSTANCES[1]])

        # What is drawn is still what the pass says, selected or not.
        ufe.GlobalSelection.get().clear()
        self._verifyDrawn(proxyShape, EVERYTHING)

    def testHighlightingWhileInstancesAreHidden(self):
        '''
        The instance that is highlighted is the one that is selected, when a
        pass hides an instance of the same prototype, before or after the
        selection is made.
        '''
        proxyShape, stage = self._createProxy()
        cmds.viewFit(all=True)

        # Selected first, then an earlier instance is hidden.
        self._select(proxyShape, INSTANCES[1])
        with self.subTest(image='highlight_second_of_three'):
            self._verifySnapshot('highlight_second_of_three.png')
        self._setActivePass(proxyShape, 'HideInstance')
        with self.subTest(image='highlight_second_first_hidden'):
            self._verifySnapshot('highlight_second_first_hidden.png')

        # Selected while the instance is hidden.
        self._select(proxyShape, INSTANCES[2])
        with self.subTest(image='highlight_third_first_hidden'):
            self._verifySnapshot('highlight_third_first_hidden.png')

        # The pass goes away while it is selected.
        self._setActivePass(proxyShape, '')
        with self.subTest(image='highlight_third_of_three'):
            self._verifySnapshot('highlight_third_of_three.png')

    def testManyInstances(self):
        '''
        Hiding one instance among many leaves each of the others to be picked
        as itself.
        '''
        proxyShape, stage = self._createProxy()
        count = 2000
        many = []
        for index in range(count):
            path = '/World/Many/Inst_{:04d}'.format(index)
            inst = stage.DefinePrim(path, 'Xform')
            inst.GetReferences().AddInternalReference('/Prototype')
            inst.SetInstanceable(True)
            UsdGeom.XformCommonAPI(inst).SetTranslate(
                (3.0 * (index % 50) - 75.0, -12.0 - 3.0 * (index // 50), 0.0))
            many.append(path)

        self._verifyDrawn(proxyShape, EVERYTHING + many)

        _addPass(stage, 'HideOneOfMany', renderVisibility=dict(excludes=[many[0], many[1000]]))
        self._setActivePass(proxyShape, 'HideOneOfMany')
        self._verifyDrawn(
            proxyShape, EVERYTHING + [p for p in many if p not in (many[0], many[1000])])

        self._setActivePass(proxyShape, '')
        self._verifyDrawn(proxyShape, EVERYTHING + many)

    def testMatteComesAndGoes(self):
        '''
        Matte prims are drawn in the matte colour, and as they were once they
        are no longer matte: with their material, their colour, or neither.
        '''
        proxyShape, stage = self._createProxy()
        plain = UsdGeom.Cube.Define(stage, '/World/Plain')
        plain.CreateSizeAttr(1.5)
        UsdGeom.XformCommonAPI(plain).SetTranslate((12.0, 6.0, 0.0))
        _addPass(stage, 'MatteSome', matte=dict(
            includes=['/World/Plain', CUBES[0], '/World/BlueGroup']))
        cmds.viewFit(all=True)

        self._verifySnapshot('matte_none.png')
        self._setActivePass(proxyShape, 'MatteSome')
        self._verifySnapshot('matte_some.png')
        self._setActivePass(proxyShape, 'NoFilter')
        self._verifySnapshot('matte_none.png')
        self._setActivePass(proxyShape, 'MatteSome')
        self._setActivePass(proxyShape, '')
        self._verifySnapshot('matte_none.png')

    def testMatteWithGeomSubsets(self):
        '''
        A matte mesh is drawn in the matte colour all over, including the faces
        of its subsets that bind a material of their own.
        '''
        # The test data is authored Z-up, and a new scene is what points the
        # camera accordingly.
        cmds.upAxis(axis='z')
        try:
            cmds.file(new=True, force=True)
            cmds.move(2, -2, 1.5, 'persp')
            proxyShape, stage = self._createProxy(
                testUtils.getTestScene('geomSubset', 'perFaceShaders.usda'))
            UsdRender.Pass.Define(stage, PASSES + 'NoFilter')
            _addPass(stage, 'MatteCube', matte=dict(includes=['/pCube1']))

            self._setActivePass(proxyShape, 'NoFilter')
            self._verifySnapshot('subsets_not_matte.png')

            self._setActivePass(proxyShape, 'MatteCube')
            self._verifySnapshot('subsets_matte.png')

            # The materials of the subsets come back.
            self._setActivePass(proxyShape, '')
            self._verifySnapshot('subsets_not_matte.png')
        finally:
            cmds.upAxis(axis='y')

    def testMatteOnCurvesAndPoints(self):
        '''
        Matte curves and points are drawn in the matte colour, and as they were
        once they are no longer matte: in their colour, or in the default one.
        '''
        def build(stage):
            UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
            UsdGeom.Xform.Define(stage, '/World')
            for index, color in enumerate((None, (1.0, 0.1, 0.1))):
                x = 6.0 * index
                curves = UsdGeom.BasisCurves.Define(stage, '/World/Curves_{}'.format(index))
                curves.CreateTypeAttr(UsdGeom.Tokens.linear)
                curves.CreateCurveVertexCountsAttr([4])
                curves.CreatePointsAttr(
                    [Gf.Vec3f(x + px, py, 0.0)
                     for px, py in ((0.0, 0.0), (1.0, 3.0), (3.0, 1.0), (4.0, 4.0))])
                curves.CreateWidthsAttr([0.2])
                curves.SetWidthsInterpolation(UsdGeom.Tokens.constant)

                points = UsdGeom.Points.Define(stage, '/World/Points_{}'.format(index))
                points.CreatePointsAttr(
                    [Gf.Vec3f(x + px, -2.0 - py, 0.0) for px in range(5) for py in range(3)])
                points.CreateWidthsAttr([0.5])
                points.SetWidthsInterpolation(UsdGeom.Tokens.constant)

                if color:
                    curves.CreateDisplayColorAttr([color])
                    points.CreateDisplayColorAttr([color])

            UsdRender.Pass.Define(stage, PASSES + 'NoFilter')
            _addPass(stage, 'MatteAll', matte=dict(includes=['/World']))

        proxyShape, stage = self._createProxy(build=build)
        cmds.viewFit(all=True, fitFactor=0.6)

        with self.subTest(image='curves_points_not_matte'):
            self._verifySnapshot('curves_points_not_matte.png')
        self._setActivePass(proxyShape, 'MatteAll')
        with self.subTest(image='curves_points_matte'):
            self._verifySnapshot('curves_points_matte.png')
        self._setActivePass(proxyShape, 'NoFilter')
        with self.subTest(image='curves_points_not_matte_again'):
            self._verifySnapshot(
                'curves_points_not_matte.png', 'curves_points_not_matte_again.png')
        self._setActivePass(proxyShape, 'MatteAll')
        self._setActivePass(proxyShape, '')
        with self.subTest(image='curves_points_not_matte_inactive'):
            self._verifySnapshot(
                'curves_points_not_matte.png', 'curves_points_not_matte_inactive.png')


if __name__ == '__main__':
    fixturesUtils.runTests(globals())
