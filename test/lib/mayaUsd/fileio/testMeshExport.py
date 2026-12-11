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
from maya import standalone

from pxr import Sdf, Usd, UsdGeom

import fixturesUtils
import meshRestPoseUtils as rp


class testMeshExport(unittest.TestCase):
    """Tests the mayaUsd.lib.meshExport pipeline helper."""

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__)

    @classmethod
    def tearDownClass(cls):
        standalone.uninitialize()

    def setUp(self):
        cmds.file(new=True, force=True)

    def _meshExport(self):
        from mayaUsd.lib import meshExport
        return meshExport

    def _assertNoXformOps(self, prim):
        self.assertEqual(UsdGeom.Xformable(prim).GetOrderedXformOps(), [])
        self.assertFalse(prim.GetAttribute('xformOpOrder').HasAuthoredValue())

    def testSelectionFallback(self):
        tube, _ = rp.buildTube()
        cmds.select(tube)
        stage, paths = self._meshExport().exportMeshes()

        self.assertEqual(paths, [Sdf.Path('/tube')])
        self.assertFalse(stage.GetPrimAtPath('/char_par'))
        prim = stage.GetPrimAtPath('/tube')
        self.assertEqual(prim.GetTypeName(), 'Mesh')
        self._assertNoXformOps(prim)
        self.assertEqual([p.GetPath() for p in stage.GetPseudoRoot().GetChildren()],
                         [Sdf.Path('/tube')])

    def testExplicitShapesTransformsGroups(self):
        rp.buildTube()
        cmds.polySphere(name='sphere')
        cmds.parent('sphere', '|char_par|geos')

        stage, paths = self._meshExport().exportMeshes(['tubeShape'])
        self.assertEqual(paths, [Sdf.Path('/tube')])

        # A group expands to the meshes below it; the same mesh given twice is
        # exported once.
        stage, paths = self._meshExport().exportMeshes(['tubeShape', '|char_par|geos'])
        self.assertEqual(sorted(paths), [Sdf.Path('/sphere'), Sdf.Path('/tube')])

    def testExistingStageNestedPath(self):
        tube, _ = rp.buildTube()
        stage = Usd.Stage.CreateInMemory()
        returnedStage, paths = self._meshExport().exportMeshes(
            [tube], stage=stage, primPath='/asset/geo')

        self.assertEqual(returnedStage, stage)
        self.assertEqual(paths, [Sdf.Path('/asset/geo/tube')])
        self.assertEqual(stage.GetPrimAtPath('/asset/geo').GetTypeName(), '')
        self.assertEqual(stage.GetPrimAtPath('/asset/geo/tube').GetTypeName(), 'Mesh')

    def testRestPoseDefault(self):
        tube, _ = rp.buildTube()
        restPoints = rp.mayaPoints(rp.origShape(tube))

        stage, paths = self._meshExport().exportMeshes([tube])
        mesh = UsdGeom.Mesh(stage.GetPrimAtPath(paths[0]))
        rp.assertPointsAlmostEqual(self, mesh.GetPointsAttr().Get(), restPoints)

        stage, paths = self._meshExport().exportMeshes([tube], options={'restPose': False})
        mesh = UsdGeom.Mesh(stage.GetPrimAtPath(paths[0]))
        self.assertTrue(rp.pointsDiffer(mesh.GetPointsAttr().Get(), restPoints))

    def testDuplicateNamesRaise(self):
        for char in ('charA', 'charB'):
            tube = cmds.polyCylinder(name='tube')[0]
            cmds.group(cmds.group(tube, name='geos'), name=char)
        with self.assertRaises(ValueError):
            self._meshExport().exportMeshes(['|charA|geos|tube', '|charB|geos|tube'])

    def testNamespaces(self):
        cmds.namespace(add='ns')
        cmds.polyCylinder(name='ns:tube')
        stage, paths = self._meshExport().exportMeshes(['ns:tube'])
        self.assertEqual(paths, [Sdf.Path('/tube')])

        cmds.namespace(add='ns1')
        cmds.namespace(add='ns2')
        cmds.polyCylinder(name='ns1:tube')
        cmds.polyCylinder(name='ns2:tube')
        with self.assertRaises(ValueError):
            self._meshExport().exportMeshes(['ns1:tube', 'ns2:tube'])

    def testReplaceExisting(self):
        cmds.polyCylinder(name='tube')
        stage = Usd.Stage.CreateInMemory()
        stage.DefinePrim('/tube', 'Xform')
        stage.DefinePrim('/tube/child', 'Xform')

        with rp.WarningRecorder() as recorder:
            self._meshExport().exportMeshes(['tube'], stage=stage)
        self.assertTrue(recorder.warnings, 'expected a replacement warning')

        prim = stage.GetPrimAtPath('/tube')
        self.assertEqual(prim.GetTypeName(), 'Mesh')
        self.assertTrue(all(c.IsA(UsdGeom.Subset) for c in prim.GetChildren()))
        self.assertFalse(stage.GetPrimAtPath('/tube/child'))

    def testNothingToExport(self):
        cmds.select(clear=True)
        with self.assertRaises(ValueError):
            self._meshExport().exportMeshes()

        cmds.group(empty=True, name='emptyGroup')
        with self.assertRaises(ValueError):
            self._meshExport().exportMeshes(['emptyGroup'])

    def testCreatedStageMetadata(self):
        # The points are written in the export units, so the stage created by
        # the helper must say which units and up axis they use.
        cmds.polyCube(name='cube')
        previous = cmds.currentUnit(query=True, linear=True)
        cmds.currentUnit(linear='m')
        try:
            stage, _ = self._meshExport().exportMeshes(['cube'])
        finally:
            cmds.currentUnit(linear=previous)
        self.assertEqual(UsdGeom.GetStageMetersPerUnit(stage), 1.0)
        self.assertTrue(stage.HasAuthoredMetadata('metersPerUnit'))
        self.assertEqual(UsdGeom.GetStageUpAxis(stage), UsdGeom.Tokens.y)
        self.assertTrue(stage.HasAuthoredMetadata('upAxis'))

    def testInvalidMeshRaisesBeforeChanges(self):
        # A transform with two mesh shapes cannot be converted: nothing in the
        # target stage must change.
        cmds.polyCylinder(name='tube')
        cubeA = cmds.polyCube(name='cubeA')[0]
        cubeB = cmds.polyCube(name='cubeB')[0]
        shapeB = cmds.listRelatives(cubeB, shapes=True, fullPath=True)[0]
        cmds.parent(shapeB, cubeA, add=True, shape=True)

        stage = Usd.Stage.CreateInMemory()
        stage.DefinePrim('/cubeA', 'Xform')
        with self.assertRaises(ValueError):
            self._meshExport().exportMeshes(['tube', 'cubeA'], stage=stage)
        self.assertEqual(stage.GetPrimAtPath('/cubeA').GetTypeName(), 'Xform')
        self.assertFalse(stage.GetPrimAtPath('/tube'))


    def testFailedConversionRestoresReplacedPrim(self):
        # If a conversion fails, the helper must raise instead of returning an
        # empty path, and put back the prim it was replacing.
        cmds.polyCube(name='cube')
        stage = Usd.Stage.CreateInMemory()
        stage.DefinePrim('/cube', 'Xform')
        stage.DefinePrim('/cube/child', 'Scope')

        meshExport = self._meshExport()
        realConverter = meshExport.MeshConverter

        class FailingConverter(object):
            @staticmethod
            def convertToUsdMesh(*args, **kwargs):
                return UsdGeom.Mesh()

        meshExport.MeshConverter = FailingConverter
        try:
            with self.assertRaises(RuntimeError):
                meshExport.exportMeshes(['cube'], stage=stage)
        finally:
            meshExport.MeshConverter = realConverter

        self.assertEqual(stage.GetPrimAtPath('/cube').GetTypeName(), 'Xform')
        self.assertEqual(stage.GetPrimAtPath('/cube/child').GetTypeName(), 'Scope')


if __name__ == '__main__':
    unittest.main(verbosity=2)
