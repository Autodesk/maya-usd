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
import struct
import unittest

from maya import cmds
from maya.api import OpenMaya as om

from pxr import Gf
from pxr import Usd
from pxr import UsdGeom
from pxr import UsdVol
from pxr import Vt

import fixturesUtils

# Exactly representable in half precision, so float and half inputs give the same result.
_POSITIONS = [(0.0, 0.0, 0.0), (1.0, 2.0, 3.0), (-0.5, 0.25, -4.0)]

# The spherical harmonics constant of degree 0: the color of a base coefficient c is 0.5 + _SH_C0 * c.
_SH_C0 = 0.28209479177387814

_SAMPLES_DIR = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'testSamples', '3dgs')

def _hasGaussianSplatShape():
    try:
        return (hasattr(om, 'MFnGaussianSplats')
                and cmds.attributeQuery('inSplat', type='gaussianSplatShape', exists=True))
    except RuntimeError:
        # The node type is not known to this Maya.
        return False

def readSplats(shape):
    """
    Returns the splats of a gaussianSplatShape, read with MFnGaussianSplats, as a dictionary of
    per splat lists: 'positions', 'orientations' (x, y, z, w), 'scales', 'opacities', 'base' (the
    exact base color coefficients), 'color' (the first 3 coefficients of getSphericalHarmonics,
    clamped) and 'rest' (the other coefficients: all the red, then the green, then the blue).
    'indices' and 'degree' are the point indices and the spherical harmonics degree.
    """
    fn = om.MFnGaussianSplats(om.MSelectionList().add(shape).getDagPath(0))
    count = fn.numPoints
    degree = fn.shDegree
    perSplat = 3 * (degree + 1) ** 2
    orientations = fn.getOrientations()
    scales = fn.getScales()
    base = fn.getBaseColorCoefficients()
    harmonics = fn.getSphericalHarmonics()
    return {
        'indices': list(fn.getPointIndices()),
        'degree': degree,
        'positions': [tuple(p)[:3] for p in fn.getPositions()],
        'orientations': [tuple(orientations[4 * i:4 * i + 4]) for i in range(count)],
        'scales': [tuple(v)[:3] for v in scales],
        'opacities': list(fn.getOpacities()),
        'base': [tuple(base[3 * i:3 * i + 3]) for i in range(count)],
        'color': [tuple(harmonics[perSplat * i:perSplat * i + 3]) for i in range(count)],
        'rest': [tuple(harmonics[perSplat * i + 3:perSplat * (i + 1)]) for i in range(count)],
    }

def _readPlyVertices(plyPath):
    """Returns (propertyNames, vertices) of a binary .ply file with only float properties."""
    with open(plyPath, 'rb') as f:
        data = f.read()
    headerEnd = data.index(b'end_header\n') + len(b'end_header\n')
    header = data[:headerEnd].decode('ascii').splitlines()
    plyFormat = [line for line in header if line.startswith('format')][0]
    assert plyFormat.startswith('format binary_little_endian'), plyFormat
    count = int([line for line in header if line.startswith('element vertex')][0].split()[2])
    names = [line.split()[2] for line in header if line.startswith('property float')]
    propertyCount = len([line for line in header if line.startswith('property ')])
    assert propertyCount == len(names), 'Only float properties are supported'
    values = struct.unpack_from('<%df' % (count * len(names)), data, headerEnd)
    vertices = [dict(zip(names, values[i * len(names):(i + 1) * len(names)]))
                for i in range(count)]
    return names, vertices

class testUsdImportGaussianSplat(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__)
        cls._outputDir = os.path.abspath('.')

    def setUp(self):
        if not _hasGaussianSplatShape():
            self.skipTest("the gaussianSplatShape node is not available")
        cmds.file(new=True, force=True)
        cmds.workspace(self._outputDir, openWorkspace=True)

    def _createSplatStage(self, usdFileName, halfPrecision=False, degree=0):
        usdFile = os.path.join(self._outputDir, usdFileName)
        stage = Usd.Stage.CreateNew(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat.Define(stage, '/Splat')

        count = len(_POSITIONS)
        coeffs = [(0.5, 0.25, -0.5)] * (count * (degree + 1) ** 2)
        if halfPrecision:
            splat.CreatePositionshAttr(Vt.Vec3hArray([Gf.Vec3h(*p) for p in _POSITIONS]))
            splat.CreateScaleshAttr(Vt.Vec3hArray([Gf.Vec3h(0.5, 0.5, 0.5)] * count))
            splat.CreateOrientationshAttr(Vt.QuathArray([Gf.Quath(1.0)] * count))
            splat.CreateOpacitieshAttr(Vt.HalfArray([0.5] * count))
            splat.CreateRadianceSphericalHarmonicsCoefficientshAttr(
                Vt.Vec3hArray([Gf.Vec3h(*c) for c in coeffs]))
        else:
            splat.CreatePositionsAttr(Vt.Vec3fArray(_POSITIONS))
            splat.CreateScalesAttr(Vt.Vec3fArray([(0.5, 0.5, 0.5)] * count))
            splat.CreateOrientationsAttr(Vt.QuatfArray([Gf.Quatf(1.0)] * count))
            splat.CreateOpacitiesAttr(Vt.FloatArray([0.5] * count))
            splat.CreateRadianceSphericalHarmonicsCoefficientsAttr(Vt.Vec3fArray(coeffs))
        splat.CreateRadianceSphericalHarmonicsDegreeAttr(degree)
        stage.GetRootLayer().Save()
        return usdFile

    def _importSingleSplat(self, usdFile):
        """Imports the stage and returns the only splat shape and its splats."""
        cmds.usdImport(file=usdFile, primPath='/')
        shapes = cmds.ls(type='gaussianSplatShape', long=True)
        self.assertEqual(len(shapes), 1)
        splats = readSplats(shapes[0])
        # No splat is deleted, and the splat k is the particle k.
        self.assertEqual(splats['indices'], list(range(len(splats['positions']))))
        return shapes[0], splats

    def _assertClose(self, actual, expected, msg=None):
        if isinstance(expected, (tuple, list)):
            self.assertEqual(len(actual), len(expected), msg)
            for a, e in zip(actual, expected):
                self.assertAlmostEqual(a, e, places=5, msg=msg)
        else:
            self.assertAlmostEqual(actual, expected, places=5, msg=msg)

    def _assertSplats(self, splats, degree, scale=(0.5, 0.5, 0.5),
                      orientation=(0.0, 0.0, 0.0, 1.0), opacity=0.5, dc=(0.5, 0.25, -0.5)):
        """Asserts the splats hold _POSITIONS and the given per splat values."""
        self.assertEqual(splats['degree'], degree)
        self.assertEqual(splats['positions'], _POSITIONS)
        restCount = 3 * ((degree + 1) ** 2 - 1)
        clamped = tuple(min(max(c, -0.5 / _SH_C0), 0.5 / _SH_C0) for c in dc)
        for i in range(len(_POSITIONS)):
            self._assertClose(splats['scales'][i], scale)
            self._assertClose(splats['orientations'][i], orientation)
            self._assertClose(splats['opacities'][i], opacity)
            # The base color is exact, the one of getSphericalHarmonics is clamped so that its color is in 0 to 1.
            self._assertClose(splats['base'][i], dc)
            self._assertClose(splats['color'][i], clamped)
            self.assertEqual(len(splats['rest'][i]), restCount)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportFloat(self):
        """The splats are set on a shape, without a creator node or a .ply file."""
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_Float.usda")
        shape, splats = self._importSingleSplat(usdFile)

        self.assertEqual(shape.split('|')[-1], 'SplatShape')
        self.assertEqual(cmds.ls(type='gaussianSplat'), [])
        self.assertFalse(cmds.listConnections(shape + '.inSplat', source=True, destination=False))
        self.assertFalse(os.path.exists(os.path.join(self._outputDir, 'data',
            'UsdImportGaussianSplatTest_Float_Splat.ply')))
        self._assertSplats(splats, 0)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportHalf(self):
        usdFile = self._createSplatStage(
            "UsdImportGaussianSplatTest_Half.usda", halfPrecision=True, degree=1)
        _, splats = self._importSingleSplat(usdFile)
        self._assertSplats(splats, 1)
        for rest in splats['rest']:
            # The other coefficients are channel major: the 3 red ones, then green, then blue.
            for k, value in enumerate(rest):
                self._assertClose(value, (0.5, 0.25, -0.5)[k // 3])

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportSphericalHarmonicsLayout(self):
        """The coefficients of USD (per coefficient: red, green, blue) are given to Maya per channel."""
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_Layout.usda", degree=1)
        stage = Usd.Stage.Open(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        coeffs = [(i + 0.25 * k, i + 0.25 * k + 0.0625, i + 0.25 * k + 0.125)
                  for i in range(len(_POSITIONS)) for k in range(4)]
        splat.GetRadianceSphericalHarmonicsCoefficientsAttr().Set(Vt.Vec3fArray(coeffs))
        stage.GetRootLayer().Save()

        _, splats = self._importSingleSplat(usdFile)
        for i in range(len(_POSITIONS)):
            self._assertClose(splats['base'][i], coeffs[4 * i])
            for c in range(3):
                for k in range(1, 4):
                    self._assertClose(splats['rest'][i][c * 3 + k - 1], coeffs[4 * i + k][c])

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportPositionsOnly(self):
        """
        Only the positions are required. The other attributes use the schema defaults, and
        the default color is degree 0 even though the degree attribute falls back to 3.
        """
        usdFile = os.path.join(self._outputDir, "UsdImportGaussianSplatTest_PositionsOnly.usda")
        stage = Usd.Stage.CreateNew(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat.Define(stage, '/Splat')
        splat.CreatePositionsAttr(Vt.Vec3fArray(_POSITIONS))
        stage.GetRootLayer().Save()

        _, splats = self._importSingleSplat(usdFile)
        self._assertSplats(splats, 0, scale=(1.0, 1.0, 1.0), opacity=1.0, dc=(0.0, 0.0, 0.0))

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportShortArraysAreDiscarded(self):
        """
        An optional array shorter than the positions is discarded entirely, not padded: the
        authored values (which differ from the defaults) must not show up in the splats.
        """
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_Short.usda")
        stage = Usd.Stage.Open(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        short = len(_POSITIONS) - 1
        splat.GetScalesAttr().Set(Vt.Vec3fArray([(2.0, 2.0, 2.0)] * short))
        splat.GetOrientationsAttr().Set(Vt.QuatfArray([Gf.Quatf(0.0, 1.0, 0.0, 0.0)] * short))
        splat.GetOpacitiesAttr().Set(Vt.FloatArray([0.25] * short))
        splat.GetRadianceSphericalHarmonicsCoefficientsAttr().Set(
            Vt.Vec3fArray([(0.5, 0.25, -0.5)] * short))
        stage.GetRootLayer().Save()

        _, splats = self._importSingleSplat(usdFile)
        self._assertSplats(splats, 0, scale=(1.0, 1.0, 1.0), opacity=1.0, dc=(0.0, 0.0, 0.0))

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportOneShortArrayKeepsOthers(self):
        """A short opacities array falls back to the default without affecting the other data."""
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_OneShort.usda")
        stage = Usd.Stage.Open(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        splat.GetOpacitiesAttr().Set(Vt.FloatArray([0.25]))
        stage.GetRootLayer().Save()

        _, splats = self._importSingleSplat(usdFile)
        self._assertSplats(splats, 0, opacity=1.0)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportTruncatesLongerArrays(self):
        """Per-particle arrays longer than the positions are truncated, not rejected."""
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_Truncate.usda")
        stage = Usd.Stage.Open(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        splat.GetOpacitiesAttr().Set(Vt.FloatArray([0.25] * (len(_POSITIONS) + 2)))
        stage.GetRootLayer().Save()

        _, splats = self._importSingleSplat(usdFile)
        self._assertSplats(splats, 0, opacity=0.25)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportWithColorSpace(self):
        """The node has no color space: a radiance color space is ignored, the import works."""
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_ColorSpace.usda")
        stage = Usd.Stage.Open(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Splat'))
        splat.GetRadianceSphericalHarmonicsCoefficientsAttr().SetColorSpace('lin_rec709')
        stage.GetRootLayer().Save()
        _, splats = self._importSingleSplat(usdFile)
        self._assertSplats(splats, 0)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportSaveAndReopen(self):
        """The splats are stored in the Maya scene file, with their spherical harmonics."""
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_Reopen.usda", degree=2)
        shape, splats = self._importSingleSplat(usdFile)

        mayaFile = os.path.join(self._outputDir, 'UsdImportGaussianSplatTest_Reopen.ma')
        cmds.file(rename=mayaFile)
        cmds.file(save=True, type='mayaAscii', force=True)
        cmds.file(mayaFile, open=True, force=True)

        reopened = readSplats(shape)
        self.assertEqual(reopened['degree'], 2)
        for name in splats:
            if name in ('indices', 'degree'):
                self.assertEqual(reopened[name], splats[name], name)
                continue
            for actual, expected in zip(reopened[name], splats[name]):
                self._assertClose(actual, expected, msg=name)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportOutOfRangeValues(self):
        """
        Maya rejects a shape with a value out of range, so such values are clamped or replaced
        and the import still works, with the splats in the same order.
        """
        nan = float('nan')
        usdFile = os.path.join(self._outputDir, "UsdImportGaussianSplatTest_OutOfRange.usda")
        stage = Usd.Stage.CreateNew(usdFile)
        splat = UsdVol.ParticleField3DGaussianSplat.Define(stage, '/Splat')
        positions = [(1.0, 0.0, 0.0), (2.0, 0.0, 0.0), (3.0, 0.0, 0.0), (4.0, 0.0, 0.0),
                     (5.0, 0.0, 0.0), (nan, 0.0, 0.0), (7.0, 0.0, 0.0)]
        scales = [(0.5, 0.5, 0.5)] * 7
        scales[2] = (0.0, -2.0, 1.0)
        orientations = [Gf.Quatf(1.0)] * 7
        orientations[3] = Gf.Quatf(0.0, 0.0, 0.0, 0.0)
        coeffs = [(0.5, 0.25, -0.5)] * 7
        coeffs[4] = (nan, 0.25, -0.5)
        splat.CreatePositionsAttr(Vt.Vec3fArray(positions))
        splat.CreateScalesAttr(Vt.Vec3fArray(scales))
        splat.CreateOrientationsAttr(Vt.QuatfArray(orientations))
        splat.CreateOpacitiesAttr(Vt.FloatArray([1.5, -0.25, 0.5, 0.5, 0.5, 0.5, 0.5]))
        splat.CreateRadianceSphericalHarmonicsCoefficientsAttr(Vt.Vec3fArray(coeffs))
        splat.CreateRadianceSphericalHarmonicsDegreeAttr(0)
        stage.GetRootLayer().Save()

        _, splats = self._importSingleSplat(usdFile)
        self.assertEqual(len(splats['positions']), 7)
        # Opacities outside 0 to 1 are clamped.
        self._assertClose(splats['opacities'][0], 1.0)
        self._assertClose(splats['opacities'][1], 0.0)
        # A negative scale is its absolute value, and a zero one becomes tiny but positive.
        self.assertGreater(splats['scales'][2][0], 0.0)
        self.assertLess(splats['scales'][2][0], 1e-3)
        self._assertClose(splats['scales'][2][1:], (2.0, 1.0))
        # A rotation without length is the identity (x, y, z, w).
        self._assertClose(splats['orientations'][3], (0.0, 0.0, 0.0, 1.0))
        # A coefficient which is not finite is 0.
        self._assertClose(splats['base'][4], (0.0, 0.25, -0.5))
        # A position which is not finite is the origin, and the splat is transparent.
        self._assertClose(splats['positions'][5], (0.0, 0.0, 0.0))
        self._assertClose(splats['opacities'][5], 0.0)
        # The other splats are unchanged and keep their index.
        self._assertClose(splats['positions'][6], (7.0, 0.0, 0.0))
        self._assertClose(splats['opacities'][6], 0.5)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportUndoRedo(self):
        """
        MFnGaussianSplats.create() is not undoable: the import is undone by deleting the nodes
        it registered, and redone by bringing them back with their splats.
        """
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_Undo.usda", degree=1)
        undoWasOn = cmds.undoInfo(query=True, state=True)
        cmds.undoInfo(state=True)
        try:
            cmds.undoInfo(openChunk=True)
            try:
                shape, splats = self._importSingleSplat(usdFile)
            finally:
                cmds.undoInfo(closeChunk=True)

            transform = cmds.listRelatives(shape, parent=True, fullPath=True)[0]
            cmds.undo()
            self.assertEqual(cmds.ls(type='gaussianSplatShape'), [])
            self.assertFalse(cmds.objExists(transform))

            cmds.redo()
            self.assertEqual(cmds.ls(type='gaussianSplatShape', long=True), [shape])
            redone = readSplats(shape)
            self.assertEqual(redone['positions'], splats['positions'])
            self.assertEqual(redone['degree'], 1)
            for name in ('opacities', 'base', 'rest'):
                for actual, expected in zip(redone[name], splats[name]):
                    self._assertClose(actual, expected, msg=name)
        finally:
            cmds.undoInfo(state=undoWasOn)

    def _assertWorldMatrixMatchesUsd(self, usdFile, usdPrimPath, mayaTransform):
        """
        The Maya world matrix of the imported node must equal the USD local to world one,
        once converted to the Maya up axis.
        """
        stage = Usd.Stage.Open(usdFile)
        prim = stage.GetPrimAtPath(usdPrimPath)
        expected = UsdGeom.Xformable(prim).ComputeLocalToWorldTransform(Usd.TimeCode.Default())
        if UsdGeom.GetStageUpAxis(stage) == UsdGeom.Tokens.z:
            # Maya is Y-up: (x, y, z) in a Z-up stage becomes (x, z, -y).
            expected = expected * Gf.Matrix4d(
                1, 0, 0, 0,
                0, 0, -1, 0,
                0, 1, 0, 0,
                0, 0, 0, 1)
        actual = cmds.xform(mayaTransform, query=True, matrix=True, worldSpace=True)
        for i in range(4):
            for j in range(4):
                self.assertAlmostEqual(actual[i * 4 + j], expected[i][j], places=3,
                    msg='matrix[%d][%d]\nMaya: %s\nUSD:  %s' % (i, j, actual, expected))

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportTransform(self):
        """The imported splat is placed in the scene where the USD stage places it."""
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_Transform.usda")
        stage = Usd.Stage.Open(usdFile)
        splat = UsdGeom.Xformable(stage.GetPrimAtPath('/Splat'))
        splat.AddTranslateOp().Set(Gf.Vec3d(1.0, 2.0, 3.0))
        splat.AddRotateXYZOp().Set(Gf.Vec3f(30.0, 45.0, 60.0))
        splat.AddScaleOp().Set(Gf.Vec3f(2.0, 3.0, 4.0))
        stage.GetRootLayer().Save()

        node, _ = self._importSingleSplat(usdFile)
        transform = cmds.listRelatives(node, parent=True, fullPath=True)[0]
        self._assertWorldMatrixMatchesUsd(usdFile, '/Splat', transform)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportTransformUnderParent(self):
        """The transform of a parent prim is part of the splat world transform."""
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_ParentTransform.usda")
        stage = Usd.Stage.Open(usdFile)
        parent = UsdGeom.Xform.Define(stage, '/Group')
        parent.AddTranslateOp().Set(Gf.Vec3d(10.0, 0.0, -5.0))
        parent.AddRotateYOp().Set(90.0)
        stage.GetPrimAtPath('/Splat').GetStage().DefinePrim('/Group/Splat', 'ParticleField3DGaussianSplat')
        splat = UsdVol.ParticleField3DGaussianSplat(stage.GetPrimAtPath('/Group/Splat'))
        splat.CreatePositionsAttr(Vt.Vec3fArray(_POSITIONS))
        UsdGeom.Xformable(splat).AddTranslateOp().Set(Gf.Vec3d(1.0, 2.0, 3.0))
        UsdGeom.Xformable(splat).AddRotateXYZOp().Set(Gf.Vec3f(30.0, 45.0, 60.0))
        stage.RemovePrim('/Splat')
        stage.GetRootLayer().Save()

        node, _ = self._importSingleSplat(usdFile)
        transform = cmds.listRelatives(node, parent=True, fullPath=True)[0]
        self._assertWorldMatrixMatchesUsd(usdFile, '/Group/Splat', transform)

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testImportTransformZUpStage(self):
        """A Z-up stage is placed like any other prim: with the up axis conversion applied."""
        usdFile = self._createSplatStage("UsdImportGaussianSplatTest_ZUp.usda")
        stage = Usd.Stage.Open(usdFile)
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.z)
        splat = UsdGeom.Xformable(stage.GetPrimAtPath('/Splat'))
        splat.AddTranslateOp().Set(Gf.Vec3d(1.0, 2.0, 3.0))
        splat.AddRotateXYZOp().Set(Gf.Vec3f(30.0, 45.0, 60.0))
        stage.GetRootLayer().Save()

        node, _ = self._importSingleSplat(usdFile)
        transform = cmds.listRelatives(node, parent=True, fullPath=True)[0]
        self._assertWorldMatrixMatchesUsd(usdFile, '/Splat', transform)

    def _assertRoundTrip(self, usdName, plyName, expectedFirstPosition):
        """
        The splats must hold the values of the .ply the sample .usda was generated from by
        testSamples/3dgs/generateUsdSamples.py, activated like Maya does: exp of the scales,
        sigmoid of the opacities, and normalized rotations.
        """
        usdFile = os.path.join(_SAMPLES_DIR, 'usd', usdName)
        _, splats = self._importSingleSplat(usdFile)

        sourceNames, sourceVertices = _readPlyVertices(os.path.join(_SAMPLES_DIR, 'ply', plyName))
        self.assertEqual(len(splats['positions']), len(sourceVertices))

        # Values straight from the source file, so the check does not rely on the helpers above.
        for actual, expected in zip(splats['positions'][0], expectedFirstPosition):
            self.assertAlmostEqual(actual, expected, places=4)

        # The other coefficients keep the order of the .ply: all the red, the green, then the blue.
        restNames = [n for n in sourceNames if n.startswith('f_rest_')]
        self.assertEqual(len(splats['rest'][0]), len(restNames))
        for i, source in enumerate(sourceVertices):
            msg = 'vertex %d' % i
            rot = [source['rot_%d' % j] for j in range(4)]
            length = math.sqrt(sum(r * r for r in rot))
            # The .ply rotations are (w, x, y, z), the Maya ones (x, y, z, w).
            expectedRot = tuple(r / length for r in rot[1:] + rot[:1])
            for a, e in zip(splats['orientations'][i], expectedRot):
                self.assertAlmostEqual(a, e, places=4, msg=msg)
            for j in range(3):
                self.assertAlmostEqual(splats['positions'][i][j],
                    source['xyz'[j]], places=4, msg=msg)
                self.assertAlmostEqual(splats['scales'][i][j],
                    math.exp(source['scale_%d' % j]), places=5, msg=msg)
                self.assertAlmostEqual(splats['base'][i][j],
                    source['f_dc_%d' % j], places=4, msg=msg)
            self.assertAlmostEqual(splats['opacities'][i],
                1.0 / (1.0 + math.exp(-source['opacity'])), places=4, msg=msg)
            for k, name in enumerate(restNames):
                self.assertAlmostEqual(splats['rest'][i][k], source[name], places=4,
                    msg='%s, %s' % (msg, name))

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testRoundTripDegree3(self):
        self._assertRoundTrip('tennisball_degree3_10.usda', 'tennisball_degree3_binary_10.ply',
            (-1.5413243, 0.36054265, 7.3374977))

    @unittest.skipUnless(Usd.GetVersion() >= (0, 26, 5),
        "requires USD 0.26.5+ for UsdVol.ParticleField3DGaussianSplat")
    def testRoundTripDegree0(self):
        self._assertRoundTrip('tennisball_degree0_10.usda', 'tennisball_degree0_binary_10.ply',
            (-22.629562, 8.323967, -68.072632))

if __name__ == '__main__':
    unittest.main(verbosity=2)
