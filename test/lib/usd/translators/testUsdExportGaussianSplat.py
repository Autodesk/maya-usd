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

import math
import os
import unittest

from maya import cmds
from maya.api import OpenMaya as om

from pxr import Gf
from pxr import Sdf
from pxr import Usd
from pxr import UsdVol
from pxr import Vt

import fixturesUtils
import mayaUsd.lib
import mayaUtils

_POSITIONS = [(0.0, 0.0, 0.0), (1.0, 2.0, 3.0), (-0.5, 0.25, -4.0), (2.0, -1.0, 0.5)]
_SCALE = (0.5, 0.25, 2.0)
_ORIENTATION = Gf.Quatf(1.0)

def _hasGaussianSplatNode():
    try:
        return cmds.attributeQuery('fileName', type='gaussianSplat', exists=True)
    except RuntimeError:
        # The node type is not known to this Maya.
        return False

def _setVectors(depFn, name, vectors):
    data = om.MFnFloatVectorArrayData().create(
        om.MFloatVectorArray([om.MFloatVector(*v) for v in vectors]))
    depFn.findPlug(name, True).setMObject(data)

def _setPointEdits(node, indices, offsets=(), rotations=(), scales=()):
    sel = om.MSelectionList()
    sel.add(node)
    depFn = om.MFnDependencyNode(sel.getDependNode(0))
    depFn.findPlug('pointEditIndices', True).setMObject(
        om.MFnIntArrayData().create(om.MIntArray(list(indices))))
    _setVectors(depFn, 'pointEditOffsets', offsets)
    _setVectors(depFn, 'pointEditRotations', rotations)
    _setVectors(depFn, 'pointEditScales', scales)

class testUsdExportGaussianSplat(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__)
        cls._outputDir = os.path.abspath('.')

    def setUp(self):
        if not _hasGaussianSplatNode():
            self.skipTest("the gaussianSplat node is not available")
        cmds.file(new=True, force=True)
        cmds.workspace(self._outputDir, openWorkspace=True)

    def _createStage(self, name):
        """
        A splat prim with base arrays in a base layer, under an empty layer that is the edit
        target, like a shot layer over an asset.
        """
        baseFile = os.path.join(self._outputDir, name + '_base.usda')
        base = Sdf.Layer.CreateNew(baseFile)
        stage = Usd.Stage.Open(base)
        splat = UsdVol.ParticleField3DGaussianSplat.Define(stage, '/Splat')
        count = len(_POSITIONS)
        splat.CreatePositionsAttr(Vt.Vec3fArray(_POSITIONS))
        splat.CreateScalesAttr(Vt.Vec3fArray([_SCALE] * count))
        splat.CreateOrientationsAttr(Vt.QuatfArray([_ORIENTATION] * count))
        splat.CreateOpacitiesAttr(Vt.FloatArray([0.5] * count))
        splat.CreateRadianceSphericalHarmonicsCoefficientsAttr(
            Vt.Vec3fArray([(0.5, 0.25, -0.5)] * count))
        splat.CreateRadianceSphericalHarmonicsDegreeAttr(0)
        base.Save()

        topFile = os.path.join(self._outputDir, name + '.usda')
        top = Sdf.Layer.CreateNew(topFile)
        top.subLayerPaths.append(os.path.basename(baseFile))
        top.Save()

        proxyShape, stage = mayaUtils.createProxyFromFile(topFile)
        stage.SetEditTarget(stage.GetRootLayer())
        return proxyShape, stage

    def _editAsMaya(self, proxyShape):
        ufePath = proxyShape + ',/Splat'
        with mayaUsd.lib.OpUndoItemList():
            self.assertTrue(mayaUsd.lib.PrimUpdaterManager.editAsMaya(ufePath))
        nodes = cmds.ls(type='gaussianSplat', long=True)
        self.assertEqual(len(nodes), 1)
        return nodes[0]

    def _mergeToUsd(self, node):
        transform = cmds.listRelatives(node, parent=True, fullPath=True)[0]
        with mayaUsd.lib.OpUndoItemList():
            self.assertTrue(mayaUsd.lib.PrimUpdaterManager.mergeToUsd(transform))

    def _attrSpec(self, stage, name):
        return stage.GetRootLayer().GetAttributeAtPath('/Splat.' + name)

    def _assertVec3(self, actual, expected):
        for a, e in zip(actual, expected):
            self.assertAlmostEqual(a, e, places=5)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testMergeAuthorsSparseEdits(self):
        """The point edits are authored as sparse array edits over the base arrays."""
        proxyShape, stage = self._createStage('UsdExportGaussianSplatTest_Edits')
        node = self._editAsMaya(proxyShape)

        angle = math.pi / 2.0
        _setPointEdits(node, [1, 3],
            offsets=[(10.0, 0.0, 0.0), (0.0, -1.0, 2.0)],
            rotations=[(0.0, angle, 0.0)],
            scales=[(2.0, 4.0, 0.5), (1.0, 1.0, 3.0)])
        self._mergeToUsd(node)

        for name, editType in (('positions', Vt.Vec3fArrayEdit),
                               ('orientations', Vt.QuatfArrayEdit),
                               ('scales', Vt.Vec3fArrayEdit)):
            spec = self._attrSpec(stage, name)
            self.assertTrue(spec, name)
            self.assertIsInstance(spec.default, editType, name)

        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        positions = splat.GetPositionsAttr().Get()
        scales = splat.GetScalesAttr().Get()
        orientations = splat.GetOrientationsAttr().Get()
        self.assertEqual(len(positions), len(_POSITIONS))

        # Edited splats get the final values, the others are untouched.
        self._assertVec3(positions[1], (11.0, 2.0, 3.0))
        self._assertVec3(positions[3], (2.0, -2.0, 2.5))
        for i in (0, 2):
            self._assertVec3(positions[i], _POSITIONS[i])
            self._assertVec3(scales[i], _SCALE)
            self.assertEqual(orientations[i], _ORIENTATION)
        self._assertVec3(scales[1], (1.0, 1.0, 1.0))
        self._assertVec3(scales[3], (0.5, 0.25, 6.0))

        # A quarter turn around Y on splat 1; splat 3 has no rotation edit.
        expected = Gf.Quatf(math.cos(angle / 2.0), 0.0, math.sin(angle / 2.0), 0.0)
        self.assertAlmostEqual(orientations[1].GetReal(), expected.GetReal(), places=5)
        self._assertVec3(orientations[1].GetImaginary(), expected.GetImaginary())
        self.assertEqual(orientations[3], _ORIENTATION)

        # The base layer is untouched.
        baseLayer = Sdf.Layer.Find(
            os.path.join(self._outputDir, 'UsdExportGaussianSplatTest_Edits_base.usda'))
        self.assertEqual(list(baseLayer.GetAttributeAtPath('/Splat.positions').default),
            [Gf.Vec3f(*p) for p in _POSITIONS])

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testMergeKeepsEarlierEdits(self):
        """An earlier edit opinion in the edit target is kept, and new edits go over it."""
        proxyShape, stage = self._createStage('UsdExportGaussianSplatTest_EarlierEdits')
        earlier = Vt.Vec3fArrayEditBuilder() \
            .Write(Gf.Vec3f(5.0, 5.0, 5.0), 0) \
            .Write(Gf.Vec3f(7.0, 7.0, 7.0), 2) \
            .FinalizeAndReset()
        primSpec = Sdf.CreatePrimInLayer(stage.GetRootLayer(), '/Splat')
        spec = Sdf.AttributeSpec(primSpec, 'positions', Sdf.ValueTypeNames.Point3fArray)
        spec.default = earlier

        node = self._editAsMaya(proxyShape)
        # The node loaded the composed value, so its edits are relative to it.
        _setPointEdits(node, [2, 3], offsets=[(1.0, 0.0, 0.0), (0.0, 1.0, 0.0)])
        self._mergeToUsd(node)

        self.assertIsInstance(self._attrSpec(stage, 'positions').default, Vt.Vec3fArrayEdit)
        positions = UsdVol.ParticleField3DGaussianSplat(
            stage.GetPrimAtPath('/Splat')).GetPositionsAttr().Get()
        self._assertVec3(positions[0], (5.0, 5.0, 5.0))
        self._assertVec3(positions[1], _POSITIONS[1])
        self._assertVec3(positions[2], (8.0, 7.0, 7.0))
        self._assertVec3(positions[3], (2.0, 0.0, 0.5))

        # Channels without edits are not authored.
        self.assertFalse(self._attrSpec(stage, 'scales'))
        self.assertFalse(self._attrSpec(stage, 'orientations'))

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testMergeWithoutEditsAuthorsNothing(self):
        """Without point edits, no splat array is authored in the edit target."""
        proxyShape, stage = self._createStage('UsdExportGaussianSplatTest_NoEdits')
        node = self._editAsMaya(proxyShape)
        self._mergeToUsd(node)

        for name in ('positions', 'orientations', 'scales', 'opacities',
                     'radiance:sphericalHarmonicsCoefficients'):
            self.assertFalse(self._attrSpec(stage, name), name)
        positions = UsdVol.ParticleField3DGaussianSplat(
            stage.GetPrimAtPath('/Splat')).GetPositionsAttr().Get()
        self.assertEqual(list(positions), [Gf.Vec3f(*p) for p in _POSITIONS])

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testExportDefinesPrimOnly(self):
        """A plain export has no base arrays to edit: only the prim type is exported."""
        node = cmds.createNode('gaussianSplat')
        transform = cmds.listRelatives(node, parent=True)[0]
        _setPointEdits(node, [0], offsets=[(1.0, 0.0, 0.0)])

        usdFile = os.path.abspath("UsdExportGaussianSplatTest_PrimOnly.usda")
        cmds.usdExport(mergeTransformAndShape=True, file=usdFile, shadingMode='none')

        stage = Usd.Stage.Open(usdFile)
        prim = UsdVol.ParticleField3DGaussianSplat.Get(stage, '/' + transform)
        self.assertTrue(prim)
        self.assertFalse(prim.GetPositionsAttr().HasAuthoredValue())

if __name__ == '__main__':
    unittest.main(verbosity=2)
