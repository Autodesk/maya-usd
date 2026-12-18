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
import tempfile
import unittest

import mayaUsd.lib

from pxr import Gf, Sdf, Usd, UsdGeom, Vt

from maya import cmds
from maya import standalone
from maya.api import OpenMaya as om

import fixturesUtils
import mayaUtils

try:
    from pxr import UsdVol
    _HAS_SPLAT_SCHEMA = hasattr(UsdVol, 'ParticleField3DGaussianSplat')
except ImportError:
    _HAS_SPLAT_SCHEMA = False

_POSITIONS = [(10.0, 0.0, 0.0), (11.0, 1.0, 0.0), (12.0, 0.0, 1.0), (13.0, 2.0, 2.0)]
_SCALES = [(0.5, 0.5, 0.5), (0.25, 0.5, 1.0), (1.0, 1.0, 1.0), (0.5, 0.25, 0.125)]
_ORIENTATIONS = [Gf.Quatf(1.0, 0.0, 0.0, 0.0)] * 4
_OPACITIES = [0.25, 0.5, 0.75, 1.0]
_DEGREE = 1
_COEFFS_PER_SPLAT = (_DEGREE + 1) ** 2


def _elements(values):
    """
    Returns the elements of a Vt array or a Gf vector as a list, read by index. Iterating them
    makes the USD Python bindings create a static object which is destroyed after Python is
    finalized, and that crashes Maya on exit with a debug Python.
    """
    return [values[i] for i in range(len(values))]


def _hasGaussianSplatsApi():
    try:
        return (hasattr(om, 'MFnGaussianSplats')
                and cmds.attributeQuery('inSplat', type='gaussianSplatShape', exists=True))
    except RuntimeError:
        return False


class testEditAsMayaGaussianSplat(unittest.TestCase):
    """
    Edit as Maya of a Gaussian splat prim, then merge: only the edited splats (moved, rotated,
    scaled, with a new opacity or color) and the deleted ones are authored, as sparse array edits.
    """

    @classmethod
    def setUpClass(cls):
        fixturesUtils.readOnlySetUpClass(__file__, loadPlugin=False)
        mayaUtils.isMayaUsdPluginLoaded()

    @classmethod
    def tearDownClass(cls):
        standalone.uninitialize()

    def setUp(self):
        if not _HAS_SPLAT_SCHEMA or not _hasGaussianSplatsApi():
            self.skipTest('requires UsdVol.ParticleField3DGaussianSplat and MFnGaussianSplats')
        cmds.file(new=True, force=True)
        self._dir = tempfile.mkdtemp()

    def _createStage(self):
        """The splats are in a sublayer, so that the merge into the root layer is an edit."""
        basePath = os.path.join(self._dir, 'base.usda')
        base = Usd.Stage.CreateNew(basePath)
        UsdGeom.SetStageMetersPerUnit(base, UsdGeom.LinearUnits.centimeters)
        UsdGeom.SetStageUpAxis(base, UsdGeom.Tokens.y)
        splat = UsdVol.ParticleField3DGaussianSplat.Define(base, '/Splat')
        splat.CreatePositionsAttr(Vt.Vec3fArray(_POSITIONS))
        splat.CreateScalesAttr(Vt.Vec3fArray(_SCALES))
        splat.CreateOrientationsAttr(Vt.QuatfArray(_ORIENTATIONS))
        splat.CreateOpacitiesAttr(Vt.FloatArray(_OPACITIES))
        self._coeffs = [(0.1 * i + 0.01 * k, -0.2 * k, 0.05 * (i - k))
                        for i in range(len(_POSITIONS)) for k in range(_COEFFS_PER_SPLAT)]
        splat.CreateRadianceSphericalHarmonicsCoefficientsAttr(Vt.Vec3fArray(self._coeffs))
        splat.CreateRadianceSphericalHarmonicsDegreeAttr(_DEGREE)
        base.GetRootLayer().Save()

        rootPath = os.path.join(self._dir, 'root.usda')
        root = Sdf.Layer.CreateNew(rootPath)
        root.subLayerPaths.append(basePath)
        root.Save()
        return rootPath

    def _editAsMaya(self, proxyShape, primPath):
        ufePathStr = proxyShape + ',' + primPath
        with mayaUsd.lib.OpUndoItemList():
            self.assertTrue(mayaUsd.lib.PrimUpdaterManager.canEditAsMaya(ufePathStr))
            self.assertTrue(mayaUsd.lib.PrimUpdaterManager.editAsMaya(ufePathStr))
        shapes = cmds.ls(type='gaussianSplatShape', long=True)
        self.assertEqual(len(shapes), 1)
        transform = cmds.listRelatives(shapes[0], parent=True, fullPath=True)[0]
        return transform, shapes[0]

    def _merge(self, transform):
        with mayaUsd.lib.OpUndoItemList():
            self.assertTrue(mayaUsd.lib.PrimUpdaterManager.mergeToUsd(transform))

    @contextlib.contextmanager
    def _unlocked(self, shape):
        # Edit as Maya locks the pulled nodes, and the delete command refuses
        # components of locked nodes. Unlock only around the edit.
        cmds.lockNode(shape, lock=False)
        try:
            yield
        finally:
            cmds.lockNode(shape, lock=True)

    def _deleteSplats(self, shape, *indices):
        with self._unlocked(shape):
            cmds.delete(*['%s.sp[%d]' % (shape, i) for i in indices])

    def _splatsFn(self, shape):
        return om.MFnGaussianSplats(om.MSelectionList().add(shape).getDagPath(0))

    def _assertVectorsClose(self, actual, expected, places=4):
        actual = _elements(actual)
        self.assertEqual(len(actual), len(expected))
        for i in range(len(expected)):
            a, e = actual[i], expected[i]
            for k in range(len(e)):
                self.assertAlmostEqual(a[k], e[k], places=places, msg='at %d' % i)

    def _assertIsArrayEdit(self, layer, propPath):
        spec = layer.GetAttributeAtPath(propPath)
        self.assertTrue(spec, propPath)
        # A dense array would mean the arrays were written in full.
        self.assertNotIsInstance(spec.default, (Vt.Vec3fArray, Vt.QuatfArray, Vt.FloatArray),
                                 propPath)
        self.assertIn('Edit', type(spec.default).__name__, propPath)

    def testMoveAndDeleteAreSparse(self):
        proxyShape, stage = mayaUtils.createProxyFromFile(self._createStage())
        transform, shape = self._editAsMaya(proxyShape, '/Splat')

        # No sort and no centroid shift: the shape's splats are the prim's particles.
        fn = om.MFnGaussianSplats(om.MSelectionList().add(shape).getDagPath(0))
        self._assertVectorsClose([tuple(p)[:3] for p in fn.getPositions()], _POSITIONS)

        cmds.move(0.0, 5.0, 0.0, shape + '.sp[1]', relative=True)
        self._deleteSplats(shape, 2)
        self._merge(transform)

        root = stage.GetRootLayer()
        for name in ('positions', 'opacities', 'scales', 'orientations',
                     'radiance:sphericalHarmonicsCoefficients'):
            self._assertIsArrayEdit(root, '/Splat.' + name)

        # The base layer is untouched.
        base = Sdf.Layer.FindOrOpen(os.path.join(self._dir, 'base.usda'))
        self.assertEqual(len(base.GetAttributeAtPath('/Splat.positions').default), 4)

        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        expectedPositions = [_POSITIONS[0], (11.0, 6.0, 0.0), _POSITIONS[3]]
        self._assertVectorsClose(splat.GetPositionsAttr().Get(), expectedPositions)
        self._assertVectorsClose(splat.GetScalesAttr().Get(), [_SCALES[0], _SCALES[1], _SCALES[3]])
        self.assertEqual(_elements(splat.GetOpacitiesAttr().Get()),
                         [_OPACITIES[0], _OPACITIES[1], _OPACITIES[3]])
        expectedCoeffs = [c for i, c in enumerate(self._coeffs)
                          if i // _COEFFS_PER_SPLAT != 2]
        self._assertVectorsClose(
            splat.GetRadianceSphericalHarmonicsCoefficientsAttr().Get(), expectedCoeffs)

    def _assertAuthoredArrays(self, layer, *names):
        """Only the given per-particle arrays are authored, and as array edits."""
        allNames = ('positions', 'orientations', 'scales', 'opacities',
                    'radiance:sphericalHarmonicsCoefficients')
        for name in allNames:
            if name in names:
                self._assertIsArrayEdit(layer, '/Splat.' + name)
            else:
                self.assertFalse(layer.GetAttributeAtPath('/Splat.' + name), name)

    def _assertQuaternionsClose(self, actual, expected, places=4):
        actual = _elements(actual)
        self.assertEqual(len(actual), len(expected))
        for i in range(len(expected)):
            a, e = actual[i], expected[i]
            self._assertVectorsClose(
                [[a.GetReal()] + _elements(a.GetImaginary())],
                [[e.GetReal()] + _elements(e.GetImaginary())], places)

    def testRotateIsSparse(self):
        proxyShape, stage = mayaUtils.createProxyFromFile(self._createStage())
        transform, shape = self._editAsMaya(proxyShape, '/Splat')

        # A quarter turn around Y, as (x, y, z, w).
        half = 0.5 ** 0.5
        with self._unlocked(shape):
            self._splatsFn(shape).setOrientations(
                om.MUintArray([1]), om.MFloatArray([0.0, half, 0.0, half]))
        self._merge(transform)

        self._assertAuthoredArrays(stage.GetRootLayer(), 'orientations')
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        expected = list(_ORIENTATIONS)
        expected[1] = Gf.Quatf(half, 0.0, half, 0.0)
        self._assertQuaternionsClose(splat.GetOrientationsAttr().Get(), expected)
        self._assertVectorsClose(splat.GetPositionsAttr().Get(), _POSITIONS)

    def testScaleIsSparse(self):
        proxyShape, stage = mayaUtils.createProxyFromFile(self._createStage())
        transform, shape = self._editAsMaya(proxyShape, '/Splat')

        with self._unlocked(shape):
            self._splatsFn(shape).setScales(
                om.MUintArray([2]), om.MFloatVectorArray([om.MFloatVector(2.0, 3.0, 4.0)]))
        self._merge(transform)

        self._assertAuthoredArrays(stage.GetRootLayer(), 'scales')
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        expected = list(_SCALES)
        expected[2] = (2.0, 3.0, 4.0)
        self._assertVectorsClose(splat.GetScalesAttr().Get(), expected)

    def testOpacityIsSparse(self):
        proxyShape, stage = mayaUtils.createProxyFromFile(self._createStage())
        transform, shape = self._editAsMaya(proxyShape, '/Splat')

        # The shape stores its splats, so their opacities can be set.
        with self._unlocked(shape):
            self._splatsFn(shape).setOpacities(om.MUintArray([3]), om.MFloatArray([0.125]))
        self._merge(transform)

        self._assertAuthoredArrays(stage.GetRootLayer(), 'opacities')
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        expected = list(_OPACITIES)
        expected[3] = 0.125
        self.assertEqual(_elements(splat.GetOpacitiesAttr().Get()), expected)

    def testColorIsSparse(self):
        proxyShape, stage = mayaUtils.createProxyFromFile(self._createStage())
        transform, shape = self._editAsMaya(proxyShape, '/Splat')

        # The base color, then the other coefficients: all the red, the green, then the blue.
        base = [0.5, -0.25, 0.25]
        red, green, blue = [0.1, 0.2, 0.3], [0.4, 0.5, 0.6], [0.7, 0.8, 0.9]
        with self._unlocked(shape):
            self._splatsFn(shape).setSphericalHarmonics(
                om.MUintArray([0]), om.MFloatArray(base + red + green + blue))
        self._merge(transform)

        self._assertAuthoredArrays(
            stage.GetRootLayer(), 'radiance:sphericalHarmonicsCoefficients')
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        expected = list(self._coeffs)
        expected[0] = tuple(base)
        for k in range(3):
            expected[k + 1] = (red[k], green[k], blue[k])
        self._assertVectorsClose(
            splat.GetRadianceSphericalHarmonicsCoefficientsAttr().Get(), expected)

    def testDeleteLastSplatIsSparse(self):
        """The last splat is deleted: its point index is missing, so it is erased, not kept."""
        proxyShape, stage = mayaUtils.createProxyFromFile(self._createStage())
        transform, shape = self._editAsMaya(proxyShape, '/Splat')
        self._deleteSplats(shape, 3)
        self._merge(transform)

        for name in ('positions', 'opacities', 'scales', 'orientations',
                     'radiance:sphericalHarmonicsCoefficients'):
            self._assertIsArrayEdit(stage.GetRootLayer(), '/Splat.' + name)
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        self._assertVectorsClose(splat.GetPositionsAttr().Get(), _POSITIONS[:3])
        self.assertEqual(_elements(splat.GetOpacitiesAttr().Get()), _OPACITIES[:3])
        self._assertVectorsClose(splat.GetRadianceSphericalHarmonicsCoefficientsAttr().Get(),
                                 self._coeffs[:3 * _COEFFS_PER_SPLAT])

    def testUnchangedMergeAuthorsNoArrays(self):
        proxyShape, stage = mayaUtils.createProxyFromFile(self._createStage())
        transform, _ = self._editAsMaya(proxyShape, '/Splat')
        self._merge(transform)

        root = stage.GetRootLayer()
        for name in ('positions', 'opacities', 'scales', 'orientations',
                     'radiance:sphericalHarmonicsCoefficients'):
            self.assertFalse(root.GetAttributeAtPath('/Splat.' + name), name)
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        self._assertVectorsClose(splat.GetPositionsAttr().Get(), _POSITIONS)

    def testSecondEditComposesOverFirst(self):
        proxyShape, stage = mayaUtils.createProxyFromFile(self._createStage())
        transform, shape = self._editAsMaya(proxyShape, '/Splat')
        self._deleteSplats(shape, 0)
        self._merge(transform)

        # The prim now has 3 particles: indices are relative to the composed arrays.
        transform, shape = self._editAsMaya(proxyShape, '/Splat')
        cmds.move(0.0, 0.0, 3.0, shape + '.sp[2]', relative=True)
        self._merge(transform)

        self._assertIsArrayEdit(stage.GetRootLayer(), '/Splat.positions')
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        self._assertVectorsClose(
            splat.GetPositionsAttr().Get(), [_POSITIONS[1], _POSITIONS[2], (13.0, 2.0, 5.0)])

    def testVariantIsNotEditedFromOutside(self):
        """
        In a variant, the merge writes into the selected variant: the other variant keeps its
        particles.
        """
        path = os.path.join(self._dir, 'variants.usda')
        stage = Usd.Stage.CreateNew(path)
        UsdGeom.SetStageMetersPerUnit(stage, UsdGeom.LinearUnits.centimeters)
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        root = stage.DefinePrim('/Root', 'Xform')
        variantSet = root.GetVariantSets().AddVariantSet('v')
        for name, count in (('a', 4), ('b', 3)):
            variantSet.AddVariant(name)
            variantSet.SetVariantSelection(name)
            with variantSet.GetVariantEditContext():
                splat = UsdVol.ParticleField3DGaussianSplat.Define(stage, '/Root/Splat')
                splat.CreatePositionsAttr(Vt.Vec3fArray(_POSITIONS[:count]))
                splat.CreateOpacitiesAttr(Vt.FloatArray(_OPACITIES[:count]))
                splat.CreateRadianceSphericalHarmonicsDegreeAttr(0)
        variantSet.SetVariantSelection('a')
        stage.GetRootLayer().Save()

        proxyShape, proxyStage = mayaUtils.createProxyFromFile(path)
        transform, shape = self._editAsMaya(proxyShape, '/Root/Splat')
        self._deleteSplats(shape, 0)
        self._merge(transform)

        splat = UsdVol.ParticleField3DGaussianSplat(proxyStage.GetPrimAtPath('/Root/Splat'))
        self._assertVectorsClose(splat.GetPositionsAttr().Get(), _POSITIONS[1:4])
        proxyStage.GetPrimAtPath('/Root').GetVariantSets().SetSelection('v', 'b')
        splat = UsdVol.ParticleField3DGaussianSplat(proxyStage.GetPrimAtPath('/Root/Splat'))
        self._assertVectorsClose(splat.GetPositionsAttr().Get(), _POSITIONS[:3])


if __name__ == '__main__':
    unittest.main(verbosity=2)
