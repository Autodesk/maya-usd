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
from pxr import Usd
from pxr import UsdVol
from pxr import Vt

import fixturesUtils

_POSITIONS = [(0.0, 0.0, 0.0), (1.0, 2.0, 3.0), (-0.5, 0.25, -4.0), (2.0, -1.0, 0.5)]
_SCALES = [(0.5, 0.25, 2.0), (1.0, 1.0, 1.0), (0.125, 0.5, 0.75), (2.0, 3.0, 4.0)]
_ORIENTATIONS = [Gf.Quatf(1.0), Gf.Quatf(0.0, 1.0, 0.0, 0.0),
                 Gf.Quatf(0.5, 0.5, 0.5, 0.5), Gf.Quatf(0.0, 0.0, 0.0, 1.0)]
_OPACITIES = [0.5, 0.25, 1.0, 0.75]

_SAMPLES_DIR = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'testSamples', '3dgs')

def _elements(values):
    """
    Returns the elements of a Vt array or a Gf vector as a list, read by index. Iterating them
    makes the USD Python bindings create a static object which is destroyed after Python is
    finalized, and that crashes Maya on exit with a debug Python.
    """
    return [values[i] for i in range(len(values))]

def _hasGaussianSplatShape():
    try:
        return (hasattr(om, 'MFnGaussianSplats')
                and cmds.attributeQuery('inSplat', type='gaussianSplatShape', exists=True))
    except RuntimeError:
        # The node type is not known to this Maya.
        return False

class testUsdExportGaussianSplat(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__)
        cls._outputDir = os.path.abspath('.')

    def setUp(self):
        if not _hasGaussianSplatShape():
            self.skipTest("the gaussianSplatShape node is not available")
        cmds.file(new=True, force=True)
        cmds.workspace(self._outputDir, openWorkspace=True)

    def _createStage(self, name, degree, coeffs=None):
        usdFile = os.path.join(self._outputDir, name + '_source.usda')
        stage = Usd.Stage.CreateNew(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat.Define(stage, '/Splat')
        count = len(_POSITIONS)
        coeffCount = (degree + 1) ** 2
        if coeffs is None:
            coeffs = [(0.1 * i + 0.01 * k, -0.2 * k, 0.05 * (i - k))
                      for i in range(count) for k in range(coeffCount)]
        splat.CreatePositionsAttr(Vt.Vec3fArray(_POSITIONS))
        splat.CreateScalesAttr(Vt.Vec3fArray(_SCALES))
        splat.CreateOrientationsAttr(Vt.QuatfArray(_ORIENTATIONS))
        splat.CreateOpacitiesAttr(Vt.FloatArray(_OPACITIES))
        splat.CreateRadianceSphericalHarmonicsCoefficientsAttr(Vt.Vec3fArray(coeffs))
        splat.CreateRadianceSphericalHarmonicsDegreeAttr(degree)
        stage.GetRootLayer().Save()
        return usdFile

    def _importShape(self, usdFile):
        cmds.usdImport(file=usdFile, primPath='/')
        shapes = cmds.ls(type='gaussianSplatShape', long=True)
        self.assertEqual(len(shapes), 1)
        return shapes[0]

    def _export(self, name, **kwargs):
        usdFile = os.path.join(self._outputDir, name + '.usda')
        cmds.usdExport(
            mergeTransformAndShape=True, file=usdFile, shadingMode='none', **kwargs)
        # Kept on the test so that the returned prim does not expire with the stage.
        self._exportedStage = stage = Usd.Stage.Open(usdFile)
        splats = [UsdVol.ParticleField3DGaussianSplat(p) for p in stage.Traverse()
                  if p.IsA(UsdVol.ParticleField3DGaussianSplat)]
        self.assertEqual(len(splats), 1)
        return splats[0]

    def _openSplat(self, usdFile):
        # Kept on the test so that the returned prim does not expire with the stage.
        self._sourceStage = Usd.Stage.Open(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat(self._sourceStage.GetPrimAtPath('/Splat'))
        self.assertTrue(splat)
        return splat

    def _assertArraysClose(self, actual, expected, places=5):
        actual = _elements(actual)
        expected = _elements(expected)
        self.assertEqual(len(actual), len(expected))
        for i in range(len(expected)):
            a, e = actual[i], expected[i]
            if isinstance(e, (Gf.Quatf, Gf.Quath)):
                a = [a.GetReal()] + _elements(a.GetImaginary())
                e = [e.GetReal()] + _elements(e.GetImaginary())
            if isinstance(e, float):
                self.assertAlmostEqual(a, e, places=places, msg='element %d' % i)
            else:
                a, e = _elements(a), _elements(e)
                self.assertEqual(len(a), len(e))
                for k in range(len(e)):
                    self.assertAlmostEqual(a[k], e[k], places=places, msg='element %d' % i)

    def _assertSameSplats(self, exported, source):
        """The exported prim holds the same splats as the source prim, in the same order."""
        self.assertEqual(exported.GetRadianceSphericalHarmonicsDegreeAttr().Get(),
            source.GetRadianceSphericalHarmonicsDegreeAttr().Get())
        for getter in ('GetPositionsAttr', 'GetScalesAttr', 'GetOrientationsAttr',
                       'GetOpacitiesAttr', 'GetRadianceSphericalHarmonicsCoefficientsAttr'):
            self._assertArraysClose(getattr(exported, getter)().Get(),
                getattr(source, getter)().Get())

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testRoundTrip(self):
        """Imported splats are exported unchanged, spherical harmonics included."""
        for degree in (0, 1, 3):
            cmds.file(new=True, force=True)
            sourceFile = self._createStage('UsdExportGaussianSplatTest_Degree%d' % degree, degree)
            self._importShape(sourceFile)
            exported = self._export('UsdExportGaussianSplatTest_Degree%d' % degree)
            source = self._openSplat(sourceFile)
            self._assertSameSplats(exported, source)
            self.assertTrue(exported.GetExtentAttr().HasAuthoredValue())

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testRoundTripBaseColorOutOfDisplayRange(self):
        """The exact base color is exported, not the one clamped to the display range."""
        coeffs = [(3.0, -3.0, 0.5), (0.0, 0.0, 0.0), (-2.5, 4.0, 1.0), (0.25, 0.5, 0.75)]
        sourceFile = self._createStage('UsdExportGaussianSplatTest_Dc', 0, coeffs)
        self._importShape(sourceFile)
        exported = self._export('UsdExportGaussianSplatTest_Dc')
        self._assertArraysClose(
            exported.GetRadianceSphericalHarmonicsCoefficientsAttr().Get(), coeffs, places=4)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testRoundTripSample(self):
        sourceFile = os.path.join(_SAMPLES_DIR, 'usd', 'tennisball_degree3_10.usda')
        self._importShape(sourceFile)
        exported = self._export('UsdExportGaussianSplatTest_Sample')
        source = self._openSplat(sourceFile)
        self._assertSameSplats(exported, source)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testExportPointEdits(self):
        """The point edits are exported: the splats are read with the edits applied."""
        shape = self._importShape(self._createStage('UsdExportGaussianSplatTest_Edits', 0))
        cmds.move(10.0, 0.0, 0.0, shape + '.sp[1]', relative=True, objectSpace=True)
        cmds.move(0.0, -1.0, 2.0, shape + '.sp[3]', relative=True, objectSpace=True)
        self.assertEqual(list(cmds.getAttr(shape + '.pointEditIndices')), [1, 3])

        positions = self._export('UsdExportGaussianSplatTest_Edits').GetPositionsAttr().Get()
        self._assertArraysClose(positions,
            [_POSITIONS[0], (11.0, 2.0, 3.0), _POSITIONS[2], (2.0, -2.0, 2.5)])

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testExportDeletedPoints(self):
        """Deleted splats are not exported."""
        shape = self._importShape(self._createStage('UsdExportGaussianSplatTest_Deleted', 0))
        cmds.delete(shape + '.sp[1]')

        exported = self._export('UsdExportGaussianSplatTest_Deleted')
        self._assertArraysClose(exported.GetPositionsAttr().Get(),
            [_POSITIONS[0], _POSITIONS[2], _POSITIONS[3]])
        self._assertArraysClose(exported.GetOpacitiesAttr().Get(),
            [_OPACITIES[0], _OPACITIES[2], _OPACITIES[3]])

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testExportUnits(self):
        """The positions, scales and extent are in the units of the USD stage."""
        self._importShape(self._createStage('UsdExportGaussianSplatTest_Units', 0))
        exported = self._export('UsdExportGaussianSplatTest_Units', unit='m')

        # The splats are in the centimeters of Maya.
        self._assertArraysClose(exported.GetPositionsAttr().Get(),
            [tuple(0.01 * c for c in p) for p in _POSITIONS])
        self._assertArraysClose(exported.GetScalesAttr().Get(),
            [tuple(0.01 * c for c in s) for s in _SCALES])
        # Opacities and orientations are not distances.
        self._assertArraysClose(exported.GetOpacitiesAttr().Get(), _OPACITIES)

        # The extent holds every splat, grown by 3 times its largest scale.
        extent = exported.GetExtentAttr().Get()
        self.assertEqual(len(extent), 2)
        for p, s in zip(_POSITIONS, _SCALES):
            for k in range(3):
                self.assertLessEqual(extent[0][k], 0.01 * (p[k] - 3.0 * max(s)) + 1e-6)
                self.assertGreaterEqual(extent[1][k], 0.01 * (p[k] + 3.0 * max(s)) - 1e-6)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testExportShapeLoadedFromPly(self):
        """
        A shape loaded from a .ply by a gaussianSplat creator node is exported. Maya sorts and
        recenters the splats it loads, so only order independent values are checked.
        """
        plyFile = os.path.join(_SAMPLES_DIR, 'ply', 'tennisball_degree3_binary_10.ply')
        transform = cmds.createNode('transform', name='plySplat')
        shape = cmds.createNode('gaussianSplatShape', parent=transform)
        creator = cmds.createNode('gaussianSplat')
        cmds.setAttr(creator + '.sourceUpAxis', 1)  # +Y, no conversion.
        cmds.setAttr(creator + '.fileName', plyFile, type='string')
        cmds.connectAttr(creator + '.outSplat', shape + '.inSplat')

        exported = self._export('UsdExportGaussianSplatTest_Ply')
        source = self._openSplat(os.path.join(_SAMPLES_DIR, 'usd', 'tennisball_degree3_10.usda'))

        self.assertEqual(exported.GetRadianceSphericalHarmonicsDegreeAttr().Get(), 3)
        self._assertArraysClose(sorted(_elements(exported.GetOpacitiesAttr().Get())),
            sorted(_elements(source.GetOpacitiesAttr().Get())), places=4)
        positions = _elements(exported.GetPositionsAttr().Get())
        self.assertEqual(len(positions), len(source.GetPositionsAttr().Get()))
        center = sum(positions, Gf.Vec3f(0.0)) / len(positions)
        for k in range(3):
            self.assertAlmostEqual(center[k], 0.0, places=4)

if __name__ == '__main__':
    unittest.main(verbosity=2)
