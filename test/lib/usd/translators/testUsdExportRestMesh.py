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

import contextlib
import os
import unittest

import maya.api.OpenMaya as om
from maya import cmds
from maya import mel
from maya import standalone

from pxr import Usd, UsdGeom

import fixturesUtils


class testUsdExportRestMesh(unittest.TestCase):
    """Verify that mayaUSDExportRestMesh writes the undeformed mesh as a flat root prim."""

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__)

    @classmethod
    def tearDownClass(cls):
        standalone.uninitialize()

    def setUp(self):
        cmds.file(new=True, force=True)
        cmds.currentUnit(linear='cm')

    @contextlib.contextmanager
    def _outputMessages(self):
        messages = []
        callback = om.MCommandMessage.addCommandOutputCallback(lambda msg, type, data: messages.append(msg))
        try:
            yield messages
        finally:
            om.MMessage.removeCallback(callback)

    def _makeTube(self, name='tube', parentName='char_par'):
        """Creates |<parentName>|geos|<name> and returns (transform path, shape path, rest points)."""
        cmds.group(empty=True, name=parentName)
        geos = cmds.group(empty=True, name='geos', parent=parentName)
        cmds.setAttr(geos + '.translateY', 2)
        tube = cmds.polyCylinder(name=name, subdivisionsY=4)[0]
        tube = cmds.parent(tube, geos)[0]
        path = cmds.ls(tube, long=True)[0]
        shape = cmds.listRelatives(path, shapes=True, fullPath=True, noIntermediate=True)[0]
        return path, shape, self._points(shape)

    @staticmethod
    def _points(shape):
        return cmds.xform(shape + '.vtx[*]', query=True, objectSpace=True, translation=True)

    def _skin(self, path):
        cmds.select(clear=True)
        j1 = cmds.joint(position=(0, -1, 0))
        j2 = cmds.joint(position=(0, 1, 0))
        cmds.skinCluster(j1, j2, path)
        cmds.move(0, 0, 3, j2, relative=True)

    def _blendShape(self, path):
        target = cmds.duplicate(path, name='blendTarget')[0]
        cmds.move(0, 1, 0, target + '.vtx[*]', relative=True)
        cmds.blendShape(target, path, weight=(0, 1))

    def _lattice(self, path):
        lattice = cmds.lattice(path, divisions=(2, 3, 2), objectCentered=True)[1]
        cmds.select(lattice + '.pt[0:1][2][0:1]', replace=True)
        cmds.move(0, 2, 0, relative=True)

    def _export(self, name, **flags):
        usdFile = os.path.abspath('UsdExportRestMesh_%s.usda' % name)
        cmds.mayaUSDExportRestMesh(file=usdFile, **flags)
        return Usd.Stage.Open(usdFile)

    @staticmethod
    def _flat(points):
        return [c for p in points for c in p]

    def _assertRest(self, stage, restPoints, deformedPoints, primName='tube'):
        root = stage.GetPseudoRoot().GetChildren()
        self.assertEqual([p.GetName() for p in root], [primName])
        prim = root[0]
        self.assertEqual(prim.GetTypeName(), 'Mesh')
        self.assertEqual(UsdGeom.Xformable(prim).GetOrderedXformOps(), [])
        self.assertEqual(stage.GetDefaultPrim().GetPath(), prim.GetPath())

        points = self._flat(UsdGeom.Mesh(prim).GetPointsAttr().Get())
        self.assertEqual(len(points), len(restPoints))
        for actual, expected in zip(points, restPoints):
            self.assertAlmostEqual(actual, expected, places=4)
        # Guard against a deformer that does not move anything.
        self.assertGreater(max(abs(a - b) for a, b in zip(deformedPoints, restPoints)), 0.1)

    def _checkDeformer(self, name, deform):
        path, shape, rest = self._makeTube()
        deform(path)
        deformed = self._points(shape)
        cmds.select(path, replace=True)
        self._assertRest(self._export(name), rest, deformed)

    def testSkinCluster(self):
        self._checkDeformer('skin', self._skin)

    def testBlendShape(self):
        self._checkDeformer('blendShape', self._blendShape)

    def testLattice(self):
        self._checkDeformer('lattice', self._lattice)

    def testTwoDeformers(self):
        self._checkDeformer('two', lambda p: (self._lattice(p), self._blendShape(p)))

    def testDeformedBlendShapeTargetIsNotTheRest(self):
        # A deformer on the blend shape target is a side branch of the chain, not part of it.
        path, shape, rest = self._makeTube()
        target = cmds.duplicate(path, name='blendTarget')[0]
        self._lattice(target)
        cmds.blendShape(target, path, weight=(0, 1))
        deformed = self._points(shape)
        cmds.select(path, replace=True)
        self._assertRest(self._export('sidebranch'), rest, deformed)

    def testWrapWithSkinnedDriver(self):
        # The driver's skin cluster feeds the wrap but is not part of the base mesh's chain.
        path, shape, rest = self._makeTube()
        driver = cmds.polyCube(name='driver', subdivisionsX=3, subdivisionsY=3, subdivisionsZ=3)[0]
        cmds.scale(2, 3, 2, driver)
        cmds.makeIdentity(driver, apply=True, scale=True)
        cmds.select(path, driver, replace=True)
        mel.eval('CreateWrap')
        self._skin(driver)
        deformed = self._points(shape)
        cmds.select(path, replace=True)
        self._assertRest(self._export('wrap'), rest, deformed)

    def testDeformerDrivingTwoShapes(self):
        # The second shape is input[1] of the lattice.
        a, _, _ = self._makeTube('tube', 'char_a')
        b, shapeB, restB = self._makeTube('tube', 'char_b')
        lattice = cmds.lattice(a, b, divisions=(2, 3, 2), objectCentered=True)[1]
        cmds.select(lattice + '.pt[0:1][2][0:1]', replace=True)
        cmds.move(0, 2, 0, relative=True)
        deformed = self._points(shapeB)
        self._assertRest(self._export('twoshapes', mesh=b), restB, deformed)

    def testUiUnit(self):
        # Like the regular export, points and metersPerUnit follow the UI unit.
        cmds.currentUnit(linear='m')
        path, _, rest = self._makeTube()
        cmds.select(path, replace=True)
        stage = self._export('meters')
        self.assertAlmostEqual(UsdGeom.GetStageMetersPerUnit(stage), 1.0)
        points = self._flat(UsdGeom.Mesh(stage.GetDefaultPrim()).GetPointsAttr().Get())
        self.assertEqual(len(points), len(rest))
        for actual, expected in zip(points, rest):
            self.assertAlmostEqual(actual, expected, places=4)

    def testNameWithQuoteIsNotFound(self):
        self.assertIn('not found', self._assertNoExport(mesh='bad"name'))

    def testTopologyChangeAfterDeformerErrors(self):
        path, _, _ = self._makeTube()
        self._skin(path)
        cmds.polySmooth(path)
        cmds.select(path, replace=True)
        self._assertNoExport()

    def testNoDeformerExportsAsIs(self):
        path, _, rest = self._makeTube()
        cmds.select(path, replace=True)
        with self._outputMessages() as messages:
            stage = self._export('none')
        self.assertEqual(len([m for m in messages if 'No deformer found' in m]), 1)
        points = self._flat(UsdGeom.Mesh(stage.GetDefaultPrim()).GetPointsAttr().Get())
        self.assertEqual(len(points), len(rest))
        for actual, expected in zip(points, rest):
            self.assertAlmostEqual(actual, expected, places=4)

    def testUVsAndComponentTags(self):
        path, _, _ = self._makeTube()
        self._skin(path)
        cmds.select(path, replace=True)
        stage = self._export('uvtags')
        prim = stage.GetDefaultPrim()
        self.assertTrue(UsdGeom.PrimvarsAPI(prim).HasPrimvar('st'))
        self.assertTrue([c for c in prim.GetChildren() if c.GetTypeName() == 'GeomSubset'])

    def _primNames(self, stage):
        return [p.GetName() for p in stage.GetPseudoRoot().GetChildren()]

    def _assertNoExport(self, **flags):
        usdFile = os.path.abspath('UsdExportRestMesh_noexport.usda')
        if os.path.exists(usdFile):
            os.remove(usdFile)
        with self.assertRaises(RuntimeError) as ctx:
            cmds.mayaUSDExportRestMesh(file=usdFile, **flags)
        self.assertFalse(os.path.exists(usdFile))
        return str(ctx.exception)

    def testMeshFlagWinsOverSelection(self):
        path, _, _ = self._makeTube()
        other, _, _ = self._makeTube('other', 'char_b')
        cmds.select(other, replace=True)
        stage = self._export('flagwins', mesh=path)
        self.assertEqual(self._primNames(stage), ['tube'])

    def testMeshFlagAcceptsTransformAndShape(self):
        path, shape, _ = self._makeTube()
        for name in (path, shape):
            self.assertEqual(self._primNames(self._export('flagxs', mesh=name)), ['tube'])

    def testSameMeshRequestedTwiceIsWrittenOnce(self):
        path, shape, _ = self._makeTube()
        self.assertEqual(self._primNames(self._export('twice', mesh=[path, shape])), ['tube'])

    def testAmbiguousShortNameErrors(self):
        self._makeTube('tube', 'char_a')
        path, _, _ = self._makeTube('tube', 'char_b')
        self.assertEqual(self._primNames(self._export('full', mesh=path)), ['tube'])
        error = self._assertNoExport(mesh='tube')
        self.assertIn('ambiguous', error)
        self.assertIn('|char_a|geos|tube', error)
        self.assertIn('|char_b|geos|tube', error)

    def testNameCollisionGetsSuffix(self):
        a, _, _ = self._makeTube('tube', 'char_a')
        b, _, _ = self._makeTube('tube', 'char_b')
        stage = self._export('collide', mesh=[a, b])
        self.assertEqual(self._primNames(stage), ['tube', 'tube1'])
        self.assertFalse(stage.HasDefaultPrim())

    def testIntermediateShapeNotExported(self):
        path, shape, _ = self._makeTube()
        self._skin(path)
        self._assertNoExport(mesh=shape + 'Orig')

    def testNonMeshSkipped(self):
        path, _, _ = self._makeTube()
        sphere = cmds.sphere(name='nurbs')[0]
        stage = self._export('nonmesh', mesh=[path, sphere])
        self.assertEqual(self._primNames(stage), ['tube'])

    def testEmptySelectionErrors(self):
        usdFile = os.path.abspath('UsdExportRestMesh_empty.usda')
        if os.path.exists(usdFile):
            os.remove(usdFile)
        cmds.select(clear=True)
        with self.assertRaises(RuntimeError):
            cmds.mayaUSDExportRestMesh(file=usdFile)
        self.assertFalse(os.path.exists(usdFile))


if __name__ == '__main__':
    unittest.main(verbosity=2)
