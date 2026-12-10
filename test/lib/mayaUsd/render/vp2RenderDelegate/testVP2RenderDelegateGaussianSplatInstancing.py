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

import fixturesUtils
import imageUtils
import mayaUtils
import usdUtils

from maya import cmds
from mayaUsd import lib as mayaUsdLib
from mayaUsd import ufe as mayaUsdUfe

from pxr import Gf, Usd, UsdGeom, Vt

try:
    from pxr import UsdVol
except ImportError:
    UsdVol = None

from PySide6 import QtGui

import ufe

import math
import os
import unittest

SPLAT_SCHEMA_NAME = 'ParticleField3DGaussianSplat'

# The customData keys of a splat prim: the draw mode, the percentage of its splats to draw and the
# radiance quality.
DRAW_MODE_KEY = 'AdskMayaGSplats:drawMode'
DENSITY_KEY = 'AdskMayaGSplats:density'
RADIANCE_QUALITY_KEY = 'AdskMayaGSplats:radianceQuality'

SNAPSHOT_WIDTH = 960
SNAPSHOT_HEIGHT = 540

# The camera is 8 units from the origin: with the default lens one unit is about 115 pixels wide at
# the origin, and the view is about 4.6 units high.
CAMERA_DISTANCE = 8.0

# The Maya view cube and axis tripod are at the corners, so the pixels within this distance of the
# left and right edges of the snapshot are never measured.
SIDE_MARGIN = 170

# Pixels are sampled every STEP pixels in each direction, to keep the Python loop short.
STEP = 2

# A pixel is covered when a channel differs from the background by more than this (out of 255).
COVERED_THRESHOLD = 40

# A pixel is red, green or blue when that channel is above the other two by more than this.
DOMINANCE = 60

# The drawn pixels are gathered into cells of this many pixels, and connected cells form a blob: a
# splat, or splats that touch.
CELL_SIZE = 8

# A blob of fewer sampled pixels than this is noise.
MIN_BLOB_PIXELS = 20

# The points are too small for that: a point is POINT_SIZE pixels wide, and covers DISC_PIXELS pixels
# in the snapshots (a little more or less when it is not aligned with the pixel grid). A blob of
# points has at least MIN_POINT_PIXELS pixels.
POINT_SIZE = 2
DISC_PIXELS = (2, 12)
MIN_POINT_PIXELS = 2

# The points of an instance that is scaled, rotated or stretched may not differ from the points of
# the others by more than this number of pixels.
MAX_POINT_PIXELS_DIFFERENCE = 6

# The instanced draw matches the CPU oracle when each blob has the area of the oracle blob within
# this fraction, its centroid within MAX_CENTER_ERRORS standard errors (plus a pixel) and its spread
# (the square roots of its second moments) within MAX_SPREAD_FRACTION. The opacity is stochastic,
# and the instanced draw drops other pixels than the plain one (the noise is seeded by the
# primitive ID, which differs between the instances but the first), so the blobs are only compared
# statistically.
MAX_AREA_FRACTION = 0.15
MAX_CENTER_ERRORS = 3.0
MAX_SPREAD_FRACTION = 0.15

# The points and the boxes are not stochastic: the instanced draw has each blob of the CPU oracle,
# within this fraction of its pixels (plus two pixels), and its centroid within
# MAX_CENTER_ERROR_EXACT pixels, for the rounding of the instance matrices.
MAX_AREA_FRACTION_EXACT = 0.05
MAX_CENTER_ERROR_EXACT = 1.0

# Identical instances drop different pixels when, around their centers, at the best alignment of
# up to ALIGNMENT pixels, more than this fraction of the pixels is drawn by one and not the other.
# Independent noise of opacity 0.5 gives about half of them, the same noise none.
MIN_NOISE_MISMATCH = 0.25
ALIGNMENT = 2

# The half size in pixels of the square around the center of a splat where the noise is compared.
NOISE_WINDOW = 12

# Four instances of one prototype, apart from each other, at distinct positions, angles and
# non-uniform scales: (prototype index, position, angle around Z in degrees, scale).
SPREAD_INSTANCES = [
    (0, (-1.8, 0.8, 0.0), 0.0, (1.0, 1.0, 1.0)),
    (0, (-0.6, -0.8, 0.0), 90.0, (1.5, 0.7, 1.0)),
    (0, (0.6, 0.8, 0.0), 45.0, (0.8, 1.6, 1.0)),
    (0, (1.8, -0.8, 0.0), -60.0, (2.0, 1.0, 1.0)),
]

RED = (1.0, 0.0, 0.0)
GREEN = (0.0, 1.0, 0.0)
BLUE = (0.0, 0.0, 1.0)

# Factor converting the first SH coefficient to a color: rgb = 0.5 + SH_C0 * coefficient.
SH_C0 = 0.28209479177387814

# Factors of the SH basis functions that the SH test splat uses (see shViewCoefficients): band 1
# along z, and the zonal functions of bands 2 and 3.
SH_C1 = 0.4886025119029199
SH_C2_ZONAL = 0.31539156525252005
SH_C3_ZONAL = 0.3731763325901154

# The color class of the splat of shViewCoefficients seen along -z, drawn with the SH up to each
# degree: each band changes the color of the previous degree. The last color is yellow.
SH_VIEW_COLORS = {0: 'red', 1: 'green', 2: 'blue', 3: 'other'}

# The SH degree that each radiance quality draws at most.
QUALITY_DEGREES = {'static': 0, 'low': 1, 'med': 2, 'high': 3}

# The rotation of 90 degrees around Y, as a quaternion (real, x, y, z).
ROTATE_90_Y = (math.sqrt(0.5), 0.0, math.sqrt(0.5), 0.0)


def shCoefficients(colors):
    """The degree 0 SH coefficients of splats of the given rgb colors."""
    return [tuple((c - 0.5) / SH_C0 for c in rgb) for rgb in colors]


def shViewCoefficients(degree=3):
    """
    The SH coefficients, up to the degree, of a splat whose color seen along -z (from the default
    camera) is a different color at each degree: SH_VIEW_COLORS. Along -z the only basis functions
    that are not zero are the zonal ones, and band 1 along z is -SH_C1, the zonal function of band
    2 is 2 * SH_C2_ZONAL and the one of band 3 is -2 * SH_C3_ZONAL. Each band adds a change of
    color to the previous degree, before the clamp: red, then green, blue and yellow. Seen along x,
    the band 1 term is zero: the color at degree 1 is red.
    """
    coefficients = [(0.0, 0.0, 0.0)] * ((degree + 1) ** 2)
    coefficients[0] = tuple((c - 0.5) / SH_C0 for c in RED)
    if degree >= 1:
        coefficients[2] = tuple(d / -SH_C1 for d in (-1.0, 1.0, 0.0))
    if degree >= 2:
        coefficients[6] = tuple(d / (2.0 * SH_C2_ZONAL) for d in (0.0, -1.0, 1.0))
    if degree >= 3:
        coefficients[12] = tuple(d / (-2.0 * SH_C3_ZONAL) for d in (1.0, 1.0, -1.0))
    return coefficients


def quatZ(degrees):
    """The quaternion (real, x, y, z) of a rotation around Z, the view axis."""
    half = math.radians(degrees) / 2.0
    return (math.cos(half), 0.0, 0.0, math.sin(half))


def dominantColor(r, g, b):
    if r > g + DOMINANCE and r > b + DOMINANCE:
        return 'red'
    if g > r + DOMINANCE and g > b + DOMINANCE:
        return 'green'
    if b > r + DOMINANCE and b > g + DOMINANCE:
        return 'blue'
    return 'other'


class Coverage(object):
    """The sampled pixels of a snapshot that are drawn, with their color class."""

    def __init__(self):
        self.pixels = {}

    def add(self, x, y, color):
        self.pixels[(x, y)] = color

    @property
    def count(self):
        return len(self.pixels)

    def colorCount(self, color):
        return sum(1 for c in self.pixels.values() if c == color)

    def countIn(self, box):
        """The number of drawn pixels in the box (left, top, right, bottom)."""
        left, top, right, bottom = box
        return sum(1 for (x, y) in self.pixels if left <= x < right and top <= y < bottom)

    def center(self):
        """The centroid of the drawn pixels."""
        n = float(self.count)
        return (sum(x for x, _ in self.pixels) / n, sum(y for _, y in self.pixels) / n)

    def without(self, other):
        """The drawn pixels that are not drawn in the other coverage."""
        result = Coverage()
        for (x, y), color in self.pixels.items():
            if (x, y) not in other.pixels:
                result.add(x, y, color)
        return result

    def blobs(self, minPixels=MIN_BLOB_PIXELS, color=None):
        """
        The connected sets of drawn pixels, from cells of CELL_SIZE pixels that touch, sorted by
        centroid. Each is (count, (x, y) centroid, (xx, xy, yy) second moments, color counts).
        Blobs of fewer than minPixels pixels are ignored. Only the pixels of the color class are
        gathered, when it is given.
        """
        cells = {}
        for (x, y), pixelColor in self.pixels.items():
            if color is not None and pixelColor != color:
                continue
            cells.setdefault((x // CELL_SIZE, y // CELL_SIZE), []).append((x, y, pixelColor))
        blobs = []
        remaining = set(cells)
        while remaining:
            stack = [remaining.pop()]
            pixels = []
            while stack:
                cx, cy = stack.pop()
                pixels.extend(cells[(cx, cy)])
                for dx in (-1, 0, 1):
                    for dy in (-1, 0, 1):
                        neighbour = (cx + dx, cy + dy)
                        if neighbour in remaining:
                            remaining.remove(neighbour)
                            stack.append(neighbour)
            if len(pixels) < minPixels:
                continue
            n = float(len(pixels))
            mx = sum(p[0] for p in pixels) / n
            my = sum(p[1] for p in pixels) / n
            moments = (sum((p[0] - mx) ** 2 for p in pixels) / n,
                       sum((p[0] - mx) * (p[1] - my) for p in pixels) / n,
                       sum((p[1] - my) ** 2 for p in pixels) / n)
            colors = {}
            for p in pixels:
                colors[p[2]] = colors.get(p[2], 0) + 1
            blobs.append((len(pixels), (mx, my), moments, colors))
        return sorted(blobs, key=lambda blob: blob[1])


@unittest.skipUnless(UsdVol is not None and hasattr(UsdVol, SPLAT_SCHEMA_NAME),
                     'USD has no Gaussian splat schema, it needs USD 26.05')
class testVP2RenderDelegateGaussianSplatInstancing(imageUtils.ImageDiffingTestCase):
    """
    Tests the instanced draw of Gaussian splats in the Viewport 2.0 render delegate. The output is
    stochastic, so the snapshots are not compared to baseline images. The CPU oracle is the same
    scene with each instance baked into a plain splat prim, with its instance matrix computed by
    USD: the plain draw is the reference for the instanced one, and the comparison needs no camera
    math.
    """

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__, initializeStandalone=False, loadPlugin=False)

        # Pick the individual instances of a point instancer, as the selection tests do, and keep
        # the previous options (None when unset) to restore them.
        cls._pickModeOptionVar = mayaUsdLib.OptionVarTokens.PointInstancesPickMode
        cls._selectionKindOptionVar = mayaUsdLib.OptionVarTokens.SelectionKind
        cls._previousPickMode = cmds.optionVar(query=cls._pickModeOptionVar) or None
        cls._previousSelectionKind = cmds.optionVar(query=cls._selectionKindOptionVar) or None
        cmds.optionVar(stringValue=(cls._pickModeOptionVar, 'Instances'))
        cmds.optionVar(remove=cls._selectionKindOptionVar)

    @classmethod
    def tearDownClass(cls):
        for name, previous in ((cls._pickModeOptionVar, cls._previousPickMode),
                               (cls._selectionKindOptionVar, cls._previousSelectionKind)):
            if previous is None:
                cmds.optionVar(remove=name)
            else:
                cmds.optionVar(stringValue=(name, previous))

    def setUp(self):
        cmds.file(force=True, new=True)
        # A new scene restores color management, which would change the colors of the snapshot.
        cmds.colorManagementPrefs(edit=True, cmEnabled=False)
        # A gradient background would not be one color for the classification of the pixels.
        gradient = cmds.displayPref(query=True, displayGradient=True)
        cmds.displayPref(displayGradient=False)
        self.addCleanup(cmds.displayPref, displayGradient=gradient)
        mayaUtils.loadPlugin('mayaUsdPlugin')
        ufe.GlobalSelection.get().clear()

        cmds.setAttr('persp.translate', 0, 0, CAMERA_DISTANCE, type='float3')
        cmds.setAttr('persp.rotate', 0, 0, 0, type='float3')
        panel = mayaUtils.activeModelPanel()
        self.addCleanup(
            cmds.modelEditor, panel, edit=True,
            displayAppearance=cmds.modelEditor(panel, query=True, displayAppearance=True))
        cmds.modelEditor(panel, edit=True, grid=False, displayAppearance='smoothShaded')

        self._snapshotCount = 0
        self._selectedPaths = ()

    # Stage helpers

    def _createStage(self):
        self._shapePath, stage = mayaUtils.createProxyAndStage()
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        return stage

    def _defineSplats(self, stage, path, positions, scales, opacities, colors=None,
                      orientations=None, sh=None, shDegree=0):
        """
        Define a splat prim. The orientations are (real, x, y, z) tuples, the identity when not
        given. The splats have the degree 0 SH coefficients of the colors, or the coefficients
        given in sh, of the given degree.
        """
        prim = stage.DefinePrim(path, SPLAT_SCHEMA_NAME)
        self.assertTrue(prim.GetAttribute('extent').Set(
            Vt.Vec3fArray([Gf.Vec3f(-3, -3, -3), Gf.Vec3f(3, 3, 3)])))
        self.assertTrue(prim.GetAttribute('positions').Set(Vt.Vec3fArray(positions)))
        self.assertTrue(prim.GetAttribute('scales').Set(Vt.Vec3fArray(scales)))
        self.assertTrue(prim.GetAttribute('opacities').Set(Vt.FloatArray(opacities)))
        orientations = orientations or [(1.0, 0.0, 0.0, 0.0)] * len(positions)
        self.assertTrue(prim.GetAttribute('orientations').Set(
            Vt.QuatfArray([Gf.Quatf(*q) for q in orientations])))
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsCoefficients').Set(
            Vt.Vec3fArray(sh if sh is not None else shCoefficients(colors))))
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsDegree').Set(shDegree))
        return prim

    def _copySplats(self, stage, source, path):
        """
        Define a splat prim with the splat data and the customData (draw mode, density and
        radiance quality) of the source prim, and no transform.
        """
        prim = stage.DefinePrim(path, SPLAT_SCHEMA_NAME)
        for name in ('extent', 'positions', 'scales', 'opacities', 'orientations',
                     'radiance:sphericalHarmonicsCoefficients',
                     'radiance:sphericalHarmonicsDegree'):
            self.assertTrue(prim.GetAttribute(name).Set(source.GetAttribute(name).Get()))
        for key in (DRAW_MODE_KEY, DENSITY_KEY, RADIANCE_QUALITY_KEY):
            value = source.GetCustomDataByKey(key)
            if value is not None:
                prim.SetCustomDataByKey(key, value)
        return prim

    def _setCustomData(self, prim, key, value):
        """
        Author a customData value of the prim, in the session layer, from a script, or clear it
        when the value is None.
        """
        stage = prim.GetStage()
        with Usd.EditContext(stage, stage.GetSessionLayer()):
            if value is None:
                prim.ClearCustomDataByKey(key)
            else:
                prim.SetCustomDataByKey(key, value)

    def _setDrawMode(self, prim, mode):
        """Author the draw mode customData of the prim, in the session layer, from a script."""
        self._setCustomData(prim, DRAW_MODE_KEY, mode)

    def _setDensity(self, prim, percentage):
        """Author the density customData of the prim, a percentage, or clear it when None."""
        self._setCustomData(prim, DENSITY_KEY, percentage)

    def _setRadianceQuality(self, prim, quality):
        """Author the radiance quality customData of the prim, in the session layer."""
        self._setCustomData(prim, RADIANCE_QUALITY_KEY, quality)

    def _defineRedSplats(self, stage, path, opacity=1.0, size=1.0):
        """
        A prototype with a round red splat and a long red splat, turned by 30 degrees, so that a
        wrong covariance changes the shape of the long one. The prototype has its own transform.
        The size scales the positions and the scales of the splats.
        """
        prim = self._defineSplats(
            stage, path,
            positions=[(-0.2 * size, 0.0, 0.0), (0.25 * size, 0.0, 0.0)],
            scales=[(0.08 * size, 0.08 * size, 0.08 * size),
                    (0.18 * size, 0.04 * size, 0.04 * size)],
            opacities=[opacity] * 2,
            colors=[RED, RED],
            orientations=[(1.0, 0.0, 0.0, 0.0), quatZ(30.0)])
        xformable = UsdGeom.Xformable(prim)
        xformable.AddTranslateOp().Set(Gf.Vec3d(0.05, 0.1, 0.0))
        xformable.AddRotateZOp().Set(10.0)
        return prim

    def _defineBlueSplat(self, stage, path):
        """A prototype with one long blue splat, along Y."""
        return self._defineSplats(
            stage, path,
            positions=[(0.0, 0.0, 0.0)],
            scales=[(0.04, 0.2, 0.04)],
            opacities=[1.0],
            colors=[BLUE])

    def _defineInstancer(self, stage, prototypeFns, path='/Inst'):
        """
        Define a point instancer with a transform, and its prototypes under it, from functions of
        (stage, path) that define them. It has no instance: see _setInstances.
        """
        instancer = UsdGeom.PointInstancer.Define(stage, path)
        xformable = UsdGeom.Xformable(instancer.GetPrim())
        xformable.AddTranslateOp().Set(Gf.Vec3d(0.1, -0.1, 0.0))
        xformable.AddScaleOp().Set(Gf.Vec3f(1.1, 1.1, 1.1))
        stage.DefinePrim(path + '/Protos', 'Scope')
        prototypes = []
        for i, defineFn in enumerate(prototypeFns):
            prototypes.append(defineFn(stage, '%s/Protos/P%d' % (path, i)).GetPath())
        instancer.CreatePrototypesRel().SetTargets(prototypes)
        self._setInstances(instancer, [])
        return instancer

    def _setInstances(self, instancer, instances):
        """
        Author the instances of the instancer: a list of (prototype index, position, angle around
        Z in degrees, scale). The angle may be a quaternion (real, x, y, z) instead.
        """
        instancer.CreateProtoIndicesAttr().Set(Vt.IntArray([i[0] for i in instances]))
        instancer.CreatePositionsAttr().Set(Vt.Vec3fArray([i[1] for i in instances]))
        instancer.CreateOrientationsAttr().Set(Vt.QuathArray(
            [Gf.Quath(*(i[2] if isinstance(i[2], tuple) else quatZ(i[2]))) for i in instances]))
        instancer.CreateScalesAttr().Set(Vt.Vec3fArray([i[3] for i in instances]))

    def _bake(self, stage, instancer, path='/Baked'):
        """
        The CPU oracle: one plain splat prim per instance under the path, with the world matrix of
        the instance computed by USD: the instance transform with the prototype transform, then the
        transform of the instancer. The baked prims are hidden, see _show.
        """
        if stage.GetPrimAtPath(path):
            stage.RemovePrim(path)
        root = UsdGeom.Xform.Define(stage, path)
        time = Usd.TimeCode.Default()
        matrices = instancer.ComputeInstanceTransformsAtTime(time, time)
        instancerToWorld = UsdGeom.XformCache(time).GetLocalToWorldTransform(instancer.GetPrim())
        prototypes = instancer.GetPrototypesRel().GetTargets()
        protoIndices = instancer.GetProtoIndicesAttr().Get() or []
        for i, (matrix, protoIndex) in enumerate(zip(matrices, protoIndices)):
            prim = self._copySplats(
                stage, stage.GetPrimAtPath(prototypes[protoIndex]), '%s/I%d' % (path, i))
            UsdGeom.Xformable(prim).AddTransformOp().Set(Gf.Matrix4d(matrix) * instancerToWorld)
        root.MakeInvisible()
        return root

    def _defineNestedInstancers(self, stage):
        """
        An outer point instancer whose only prototype is an inner point instancer of a red
        prototype, each with its own transform. Return (outer, inner).
        """
        inner = []

        def defineInner(innerStage, path):
            inner.append(self._defineInstancer(innerStage, [self._defineRedSplats], path=path))
            return inner[0]

        outer = self._defineInstancer(stage, [defineInner], path='/Outer')
        return outer, inner[0]

    def _bakeNested(self, stage, outer, inner, path='/Baked'):
        """
        The CPU oracle of nested instancers: one plain splat prim per inner instance of each outer
        instance, with the matrix of the inner instance, then of the outer instance (which has the
        transform of the inner instancer), then the transform of the outer instancer.
        """
        if stage.GetPrimAtPath(path):
            stage.RemovePrim(path)
        root = UsdGeom.Xform.Define(stage, path)
        time = Usd.TimeCode.Default()
        outerMatrices = outer.ComputeInstanceTransformsAtTime(time, time)
        innerMatrices = inner.ComputeInstanceTransformsAtTime(time, time)
        outerToWorld = UsdGeom.XformCache(time).GetLocalToWorldTransform(outer.GetPrim())
        source = stage.GetPrimAtPath(inner.GetPrototypesRel().GetTargets()[0])
        for i, outerMatrix in enumerate(outerMatrices):
            for j, innerMatrix in enumerate(innerMatrices):
                prim = self._copySplats(stage, source, '%s/I%d_%d' % (path, i, j))
                UsdGeom.Xformable(prim).AddTransformOp().Set(
                    Gf.Matrix4d(innerMatrix) * Gf.Matrix4d(outerMatrix) * outerToWorld)
        root.MakeInvisible()
        return root

    def _defineNativeInstances(self, stage, instances, path='/Insts'):
        """
        Define native (scene graph) instances of a prototype with a red splat prim, under a
        transformed parent, and return the parent. The instances are (position, angle around Z in
        degrees, scale) tuples. The prototype is the source prim /_Src. It is an Xform def (not a bare
        class), so its child /Splat draws at the origin as well; the tests count that extra blob.
        """
        source = stage.CreateClassPrim('/_Src')
        UsdGeom.Xform.Define(stage, '/_Src')
        self._defineRedSplats(stage, '/_Src/Splat')
        parent = UsdGeom.Xform.Define(stage, path)
        parent.AddTranslateOp().Set(Gf.Vec3d(0.1, -0.1, 0.0))
        parent.AddScaleOp().Set(Gf.Vec3f(1.1, 1.1, 1.1))
        for i, (position, angle, scale) in enumerate(instances):
            instance = UsdGeom.Xform.Define(stage, '%s/I%d' % (path, i))
            instance.GetPrim().GetReferences().AddInternalReference(source.GetPath())
            instance.GetPrim().SetInstanceable(True)
            instance.AddTranslateOp().Set(Gf.Vec3d(*position))
            instance.AddRotateZOp().Set(float(angle))
            instance.AddScaleOp().Set(Gf.Vec3f(*scale))
        return parent

    def _bakeNative(self, stage, parent, path='/Baked'):
        """
        The CPU oracle of native instances: one plain splat prim per instance, with the transform
        of the splat prim of the prototype, then the world matrix of the instance computed by USD.
        """
        if stage.GetPrimAtPath(path):
            stage.RemovePrim(path)
        root = UsdGeom.Xform.Define(stage, path)
        source = stage.GetPrimAtPath('/_Src/Splat')
        sourceMatrix = UsdGeom.Xformable(source).GetLocalTransformation()
        cache = UsdGeom.XformCache(Usd.TimeCode.Default())
        for instance in parent.GetPrim().GetChildren():
            prim = self._copySplats(stage, source, '%s/%s' % (path, instance.GetName()))
            UsdGeom.Xformable(prim).AddTransformOp().Set(
                sourceMatrix * cache.GetLocalToWorldTransform(instance))
        root.MakeInvisible()
        return root

    def _show(self, shown, hidden):
        """Show the shown prims and hide the hidden ones (UsdGeom imageables)."""
        for prim in hidden:
            prim.MakeInvisible()
        for prim in shown:
            prim.MakeVisible()

    # Snapshot helpers

    def _takeSnapshot(self):
        """Snapshot the view and return it."""
        self._snapshotCount += 1
        path = os.path.join(
            os.path.abspath('.'), '%s_%d.png' % (self._testMethodName, self._snapshotCount))
        imageUtils.snapshot(path, width=SNAPSHOT_WIDTH, height=SNAPSHOT_HEIGHT)
        image = QtGui.QImage(path)
        self.assertFalse(image.isNull())
        return image

    def _snapshotCoverage(self, box=None, step=STEP):
        """
        Snapshot the view and return the drawn pixels of the box (left, top, right, bottom, by
        default the snapshot without its side margins), with their color class. The background of
        a snapshot is transparent and the splats are opaque: the alpha tells them apart even when a
        splat has the color of the background.
        """
        image = self._takeSnapshot()
        left, top, right, bottom = box or (
            SIDE_MARGIN, 0, image.width() - SIDE_MARGIN, image.height())

        background = image.pixel(0, 0)
        backgroundAlpha = (background >> 24) & 255
        backgroundRgb = ((background >> 16) & 255, (background >> 8) & 255, background & 255)

        coverage = Coverage()
        for y in range(top, bottom, step):
            for x in range(left, right, step):
                pixel = image.pixel(x, y)
                rgb = ((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255)
                if ((pixel >> 24) & 255 == backgroundAlpha
                        and max(abs(c - b) for c, b in zip(rgb, backgroundRgb)) < COVERED_THRESHOLD):
                    continue
                coverage.add(x, y, dominantColor(*rgb))
        return coverage

    def _assertMatchesOracle(self, stage, instancer, minPixels, bake=None):
        """
        Assert that the instanced draw of the instancer matches the draw of its baked instances:
        the same blobs, each with about the same area, centroid, spread and color. Return the
        coverage of the instanced draw. The instancer is any object with a prim to hide, and the
        bake function (by default the bake of a point instancer) returns the baked prim to show.
        """
        baked = bake() if bake else self._bake(stage, instancer)
        instancerPrim = UsdGeom.Imageable(instancer.GetPrim())

        instanced = self._snapshotCoverage()
        self._show([baked], [instancerPrim])
        expected = self._snapshotCoverage()
        self._show([instancerPrim], [baked])

        self.assertGreater(expected.count, minPixels, 'oracle pixels %d' % expected.count)
        actualBlobs = instanced.blobs()
        expectedBlobs = expected.blobs()
        info = 'instanced %s, oracle %s' % (actualBlobs, expectedBlobs)
        self.assertEqual(len(actualBlobs), len(expectedBlobs), info)
        # The blobs are sorted by centroid, so blobs at the same X (the splats of a column) swap
        # places between the draws for a pixel of difference: pair each oracle blob with the
        # closest instanced one.
        remaining = list(actualBlobs)
        pairs = []
        for oracle in expectedBlobs:
            closest = min(remaining, key=lambda blob: (blob[1][0] - oracle[1][0]) ** 2
                          + (blob[1][1] - oracle[1][1]) ** 2)
            remaining.remove(closest)
            pairs.append((closest, oracle))
        for actual, oracle in pairs:
            count, center, moments, colors = actual
            oracleCount, oracleCenter, oracleMoments, oracleColors = oracle
            self.assertAlmostEqual(count, oracleCount, delta=MAX_AREA_FRACTION * oracleCount,
                                   msg=info)
            # The standard error of the centroid is the spread over the square root of the count.
            for axis, moment in ((0, oracleMoments[0]), (1, oracleMoments[2])):
                error = math.sqrt(max(moment, 0.0) / oracleCount)
                self.assertAlmostEqual(center[axis], oracleCenter[axis],
                                       delta=MAX_CENTER_ERRORS * error + 1.0, msg=info)
            # The spread along X and Y, and along the diagonals, so that the orientation counts.
            spreads = (moments[0], moments[2],
                       (moments[0] + moments[2]) / 2.0 + moments[1],
                       (moments[0] + moments[2]) / 2.0 - moments[1])
            oracleSpreads = (oracleMoments[0], oracleMoments[2],
                             (oracleMoments[0] + oracleMoments[2]) / 2.0 + oracleMoments[1],
                             (oracleMoments[0] + oracleMoments[2]) / 2.0 - oracleMoments[1])
            for spread, oracleSpread in zip(spreads, oracleSpreads):
                oracleSpread = math.sqrt(max(oracleSpread, 0.0))
                self.assertAlmostEqual(math.sqrt(max(spread, 0.0)), oracleSpread,
                                       delta=MAX_SPREAD_FRACTION * oracleSpread + 0.5, msg=info)
            self.assertEqual(max(colors, key=colors.get), max(oracleColors, key=oracleColors.get),
                             info)
        return instanced

    def _assertSameDraw(self, stage, instancer, blobCount, bake=None, minBlobPixels=MIN_BLOB_PIXELS):
        """
        Assert that the instanced draw of the instancer is the draw of its baked instances, when it
        draws points or boxes, which are not stochastic: blobCount blobs, each with the pixels and
        the centroid of the oracle blob, measured pixel by pixel. Return the blobs of the instanced
        draw. The bake function is as for _assertMatchesOracle. The blobs of points are small:
        they have the pixels of minBlobPixels at least.
        """
        baked = bake() if bake else self._bake(stage, instancer)
        instancerPrim = UsdGeom.Imageable(instancer.GetPrim())

        instanced = self._snapshotCoverage(step=1)
        self._show([baked], [instancerPrim])
        expected = self._snapshotCoverage(step=1)
        self._show([instancerPrim], [baked])

        actualBlobs = instanced.blobs(minBlobPixels)
        expectedBlobs = expected.blobs(minBlobPixels)
        info = 'instanced %s, oracle %s' % (actualBlobs, expectedBlobs)
        self.assertEqual(len(expectedBlobs), blobCount, info)
        self.assertEqual(len(actualBlobs), blobCount, info)
        for actual, oracle in zip(actualBlobs, expectedBlobs):
            self.assertAlmostEqual(actual[0], oracle[0],
                                   delta=MAX_AREA_FRACTION_EXACT * oracle[0] + 2, msg=info)
            for axis in (0, 1):
                self.assertAlmostEqual(actual[1][axis], oracle[1][axis],
                                       delta=MAX_CENTER_ERROR_EXACT, msg=info)
        return actualBlobs

    def _defineSpreadInstances(self, stage, path='/Inst', drawMode=None):
        """
        A point instancer of the red prototype, with the SPREAD_INSTANCES. The prototype has a
        small extent, so that the boxes of the instances are apart, and the draw mode when given.
        """
        instancer = self._defineInstancer(stage, [self._defineRedSplats], path=path)
        prototype = stage.GetPrimAtPath(instancer.GetPrototypesRel().GetTargets()[0])
        self.assertTrue(prototype.GetAttribute('extent').Set(
            Vt.Vec3fArray([Gf.Vec3f(-0.4, -0.2, -0.1), Gf.Vec3f(0.5, 0.2, 0.1)])))
        if drawMode:
            self._setDrawMode(prototype, drawMode)
        self._setInstances(instancer, SPREAD_INSTANCES)
        return instancer

    def _setDisplayAppearance(self, appearance):
        """Set the display appearance of the active viewport (setUp restores it)."""
        cmds.modelEditor(mayaUtils.activeModelPanel(), edit=True, displayAppearance=appearance)

    def _noiseWindow(self, coverage, center):
        """
        The drawn pixels of the coverage in the square of NOISE_WINDOW plus ALIGNMENT pixels
        around the center, as offsets from the rounded center.
        """
        cx, cy = int(round(center[0])), int(round(center[1]))
        size = NOISE_WINDOW + ALIGNMENT
        return set((x - cx, y - cy) for (x, y) in coverage.pixels
                   if abs(x - cx) <= size and abs(y - cy) <= size)

    def _noiseMismatch(self, first, second):
        """
        The fraction of the pixels of the NOISE_WINDOW square that are drawn in one of the two
        noise windows and not in the other, at their best alignment of up to ALIGNMENT pixels.
        """
        offsets = range(-NOISE_WINDOW, NOISE_WINDOW + 1)
        total = float(len(offsets) ** 2)
        best = 1.0
        for dx in range(-ALIGNMENT, ALIGNMENT + 1):
            for dy in range(-ALIGNMENT, ALIGNMENT + 1):
                mismatch = sum(1 for x in offsets for y in offsets
                               if ((x, y) in first) != ((x + dx, y + dy) in second))
                best = min(best, mismatch / total)
        return best

    def _assertPoints(self, blobs):
        """Assert that the blobs are points: a few pixels each."""
        for count, _, _, _ in blobs:
            self.assertGreaterEqual(count, DISC_PIXELS[0], blobs)
            self.assertLessEqual(count, DISC_PIXELS[1], blobs)

    def _assertBoxes(self, blobs):
        """Assert that the blobs are box outlines: larger than the points."""
        for count, _, _, _ in blobs:
            self.assertGreater(count, 3 * DISC_PIXELS[1], blobs)

    # Tests

    def test_TP_01_point_instancer_places_each_instance_as_the_cpu_oracle(self):
        """
        Four instances of one prototype, at distinct positions, angles and non-uniform scales, under
        a transformed instancer, with a transformed prototype: each one is drawn where the CPU
        oracle puts it, with the shape it gives (the long splat turns and stretches with the
        instance).
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [self._defineRedSplats])
        self._setInstances(instancer, [
            (0, (-1.8, 0.8, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (-0.6, -0.8, 0.0), 90.0, (1.5, 0.7, 1.0)),
            (0, (0.6, 0.8, 0.0), 45.0, (0.8, 1.6, 1.0)),
            (0, (1.8, -0.8, 0.0), -60.0, (2.0, 1.0, 1.0)),
        ])

        instanced = self._assertMatchesOracle(stage, instancer, minPixels=1000)

        # The four instances are apart: each quarter of the measured width has one.
        quarter = (SNAPSHOT_WIDTH - 2 * SIDE_MARGIN) // 4
        for i in range(4):
            left = SIDE_MARGIN + i * quarter
            count = instanced.countIn((left, 0, left + quarter, SNAPSHOT_HEIGHT))
            self.assertGreater(count, 100, 'instance %d pixels %d' % (i, count))

    def test_TP_02_multiple_prototypes_draw_at_their_own_instances(self):
        """
        One instancer with a red and a blue prototype, alternating: each prototype is drawn at its
        own instances only, as the CPU oracle draws them.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [self._defineRedSplats, self._defineBlueSplat])
        self._setInstances(instancer, [
            (0, (-1.8, 0.0, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (1, (-0.6, 0.5, 0.0), 30.0, (1.0, 1.5, 1.0)),
            (0, (0.6, -0.5, 0.0), 90.0, (1.2, 1.2, 1.0)),
            (1, (1.8, 0.0, 0.0), -45.0, (2.0, 1.0, 1.0)),
        ])

        instanced = self._assertMatchesOracle(stage, instancer, minPixels=1000)

        # The oracle compares the colors too. Both prototypes are drawn, the red one on the
        # instances 0 and 2, the blue one on the instances 1 and 3, further right.
        self.assertGreater(instanced.colorCount('red'), 300)
        self.assertGreater(instanced.colorCount('blue'), 300)

        def meanX(color):
            xs = [x for (x, _), c in instanced.pixels.items() if c == color]
            return sum(xs) / float(len(xs))
        self.assertGreater(meanX('blue'), meanX('red') + 60)

    def test_TP_03_nested_instancers_compose_their_transforms(self):
        """
        A point instancer instanced by another point instancer, each with its own transform and
        instances: the splats are drawn at the composition of the inner instance, the outer
        instance and the transforms of the instancers, as the CPU oracle computes it.
        """
        stage = self._createStage()
        outer, inner = self._defineNestedInstancers(stage)
        self._setInstances(inner, [
            (0, (-0.6, 0.1, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (0.6, -0.1, 0.0), 90.0, (1.0, 1.4, 1.0)),
        ])
        self._setInstances(outer, [
            (0, (-1.2, 0.9, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (1.2, -0.9, 0.0), 60.0, (1.2, 0.8, 1.0)),
        ])

        instanced = self._assertMatchesOracle(
            stage, outer, minPixels=1000, bake=lambda: self._bakeNested(stage, outer, inner))

        # The outer instances are far apart: at least one blob for each (the oracle has the same).
        self.assertGreaterEqual(len(instanced.blobs()), 2)

        # The inner instances move with the outer ones.
        self._setInstances(outer, [(0, (0.0, 0.0, 0.0), 30.0, (1.0, 1.0, 1.0))])
        self._assertMatchesOracle(
            stage, outer, minPixels=400, bake=lambda: self._bakeNested(stage, outer, inner))

    def test_TP_04_instance_count_grows_and_shrinks(self):
        """
        Editing the instances to more, then fewer of them updates the instanced draw, which keeps
        matching the CPU oracle: no instance is left over, none is missing.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [self._defineRedSplats])
        allInstances = [
            (0, (-1.8, 0.8, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (-0.6, -0.8, 0.0), 90.0, (1.5, 0.7, 1.0)),
            (0, (0.6, 0.8, 0.0), 45.0, (0.8, 1.6, 1.0)),
            (0, (1.8, -0.8, 0.0), -60.0, (2.0, 1.0, 1.0)),
        ]

        counts = []
        for count in (2, 4, 1, 3):
            self._setInstances(instancer, allInstances[:count])
            counts.append(self._assertMatchesOracle(stage, instancer, minPixels=200).count)

        # More instances draw more pixels.
        self.assertLess(counts[0], counts[1])
        self.assertLess(counts[2], counts[0])
        self.assertLess(counts[2], counts[3])
        self.assertLess(counts[3], counts[1])

        # The instances move with an edit that keeps their count.
        moved = [(i[0], (i[1][0], -i[1][1], 0.0), i[2], i[3]) for i in allInstances[:3]]
        self._setInstances(instancer, moved)
        self._assertMatchesOracle(stage, instancer, minPixels=200)

    def test_TP_05_empty_instancer_draws_nothing(self):
        """
        An instancer without instances draws nothing, whether it starts empty or loses all of its
        instances, while a plain splat prim next to it is drawn.
        """
        stage = self._createStage()
        self._defineSplats(
            stage, '/Plain',
            positions=[(0.0, 1.5, 0.0)],
            scales=[(0.15, 0.15, 0.15)],
            opacities=[1.0],
            colors=[GREEN])
        instancer = self._defineInstancer(stage, [self._defineRedSplats])

        def assertOnlyThePlainSplat():
            coverage = self._snapshotCoverage()
            self.assertGreater(coverage.colorCount('green'), 300)
            self.assertEqual(coverage.colorCount('red'), 0)

        # Empty from the start.
        assertOnlyThePlainSplat()

        # Instances appear, then all are removed.
        self._setInstances(instancer, [
            (0, (-1.0, -0.5, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (1.0, -0.5, 0.0), 0.0, (1.0, 1.0, 1.0)),
        ])
        self.assertGreater(self._snapshotCoverage().colorCount('red'), 300)
        self._setInstances(instancer, [])
        assertOnlyThePlainSplat()

    def test_TP_06_native_instances_draw_at_their_own_transforms(self):
        """
        Four native (scene graph) instances of a prototype, at distinct positions, angles and
        non-uniform scales, under a transformed parent: each one is drawn where the CPU oracle
        puts it.
        """
        stage = self._createStage()
        parent = self._defineNativeInstances(stage, [
            ((-1.8, 0.8, 0.0), 0.0, (1.0, 1.0, 1.0)),
            ((-0.6, -0.8, 0.0), 90.0, (1.5, 0.7, 1.0)),
            ((0.6, 0.8, 0.0), 45.0, (0.8, 1.6, 1.0)),
            ((1.8, -0.8, 0.0), -60.0, (2.0, 1.0, 1.0)),
        ])

        instanced = self._assertMatchesOracle(
            stage, parent, minPixels=1000, bake=lambda: self._bakeNative(stage, parent))

        # The four instances are apart: each quarter of the measured width has one.
        quarter = (SNAPSHOT_WIDTH - 2 * SIDE_MARGIN) // 4
        for i in range(4):
            left = SIDE_MARGIN + i * quarter
            count = instanced.countIn((left, 0, left + quarter, SNAPSHOT_HEIGHT))
            self.assertGreater(count, 100, 'instance %d pixels %d' % (i, count))

    def test_TP_07_instances_follow_the_viewport_draw_mode(self):
        """
        Following the viewport, the instances draw their splats when shaded, their points in
        wireframe and their bounding boxes in the bounding box style, each as the CPU oracle draws
        them, then their splats again when shaded. The points need no instanced shader: Maya
        applies the instance matrix to the position of the stock fat points shader.

        A draw mode authored on the prototype applies to its instances, as on the plain prims of
        the CPU oracle, whether authored before the first draw or changed later, also while the
        instancer has no instance, and on native instances.
        """
        stage = self._createStage()
        instancer = self._defineSpreadInstances(stage)

        self.assertEqual(len(self._assertMatchesOracle(stage, instancer, minPixels=1000).blobs()), 4)

        # A point per splat, two per instance.
        self._setDisplayAppearance('wireframe')
        self._assertPoints(
            self._assertSameDraw(stage, instancer, blobCount=8, minBlobPixels=MIN_POINT_PIXELS))

        # A box outline per instance, larger than a point.
        self._setDisplayAppearance('boundingBox')
        self._assertBoxes(self._assertSameDraw(stage, instancer, blobCount=4))

        self._setDisplayAppearance('smoothShaded')
        self.assertEqual(len(self._assertMatchesOracle(stage, instancer, minPixels=1000).blobs()), 4)

        # Point instancer: a box per instance, the draw mode authored before the first draw.
        stage.RemovePrim(instancer.GetPath())
        instancer = self._defineSpreadInstances(stage, path='/Authored', drawMode='boundingBox')
        prototype = stage.GetPrimAtPath(instancer.GetPrototypesRel().GetTargets()[0])
        self._assertBoxes(self._assertSameDraw(stage, instancer, blobCount=4))

        # The draw mode changed after the first draw: a point per splat, though shaded.
        self._setDrawMode(prototype, 'points')
        self._assertPoints(
            self._assertSameDraw(stage, instancer, blobCount=8, minBlobPixels=MIN_POINT_PIXELS))

        # Changed while the instancer has no instance: the instances get it when they come back.
        # The splats, though in wireframe.
        self._setInstances(instancer, [])
        self.assertEqual(self._snapshotCoverage().count, 0)
        self._setDrawMode(prototype, 'splats')
        self._setInstances(instancer, SPREAD_INSTANCES)
        self._setDisplayAppearance('wireframe')
        self.assertEqual(len(self._assertMatchesOracle(stage, instancer, minPixels=1000).blobs()), 4)

        # Native instances: a point per splat, the draw mode authored before the first draw, then
        # the splats, though in wireframe, after a change. The source of the prototype is drawn
        # too, at the origin, in both draws: Xform.Define makes the class prim a def.
        stage.RemovePrim(instancer.GetPath())
        self._setDisplayAppearance('smoothShaded')
        parent = self._defineNativeInstances(
            stage, [(i[1], i[2], i[3]) for i in SPREAD_INSTANCES])
        source = stage.GetPrimAtPath('/_Src/Splat')
        self._setDrawMode(source, 'points')
        bakeNative = lambda: self._bakeNative(stage, parent)
        self._assertPoints(self._assertSameDraw(
            stage, parent, blobCount=10, bake=bakeNative, minBlobPixels=MIN_POINT_PIXELS))

        self._setDrawMode(source, 'splats')
        self._setDisplayAppearance('wireframe')
        self.assertEqual(len(self._assertMatchesOracle(
            stage, parent, minPixels=1000, bake=bakeNative).blobs()), 5)

    def test_TP_08_bounding_box_is_drawn_once_per_instance(self):
        """
        In the bounding box style, each instance draws its own box, turned and stretched with the
        instance, as the CPU oracle draws it, and the boxes follow the instances when their count
        changes and when they move.
        """
        stage = self._createStage()
        instancer = self._defineSpreadInstances(stage)
        self._setDisplayAppearance('boundingBox')

        for count in (4, 2, 3):
            self._setInstances(instancer, SPREAD_INSTANCES[:count])
            self._assertSameDraw(stage, instancer, blobCount=count)

        moved = [(i[0], (i[1][0], -i[1][1], 0.0), i[2], i[3]) for i in SPREAD_INSTANCES[:3]]
        self._setInstances(instancer, moved)
        self._assertSameDraw(stage, instancer, blobCount=3)

    def test_TP_09_identical_instances_drop_different_pixels(self):
        """
        Three instances of a translucent splat, with the same angle and scale, side by side: the
        noise of the stochastic opacity hashes the screen pixel, so each instance drops other
        pixels than the others, though the splat is the same. As a check of the measure, the first
        instance drops the same pixels as the same splat drawn plain at its place.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [lambda s, p: self._defineSplats(
            s, p, positions=[(0.0, 0.0, 0.0)], scales=[(0.15, 0.15, 0.15)], opacities=[0.5],
            colors=[RED])])
        self._setInstances(
            instancer, [(0, (x, 0.0, 0.0), 0.0, (1.0, 1.0, 1.0)) for x in (-1.5, 0.0, 1.5)])
        baked = self._bake(stage, instancer)

        instanced = self._snapshotCoverage(step=1)
        self._show([baked], [UsdGeom.Imageable(instancer.GetPrim())])
        plain = self._snapshotCoverage(step=1)

        # The blobs are sorted from left to right: the first one is the first instance.
        centers = [blob[1] for blob in instanced.blobs()]
        self.assertEqual(len(centers), 3, centers)
        windows = [self._noiseWindow(instanced, center) for center in centers]
        for i in range(len(windows)):
            for j in range(i + 1, len(windows)):
                mismatch = self._noiseMismatch(windows[i], windows[j])
                self.assertGreater(mismatch, MIN_NOISE_MISMATCH,
                                   'instances %d and %d mismatch %f' % (i, j, mismatch))

        mismatch = self._noiseMismatch(windows[0], self._noiseWindow(plain, centers[0]))
        self.assertLess(mismatch, 0.05, 'first instance and plain splat mismatch %f' % mismatch)

    def test_TP_10_translucent_instances_do_not_thicken(self):
        """
        Translucent splats, instanced, cover the same fraction of their pixels as the same splats
        drawn plain, whatever the instance count. VP2 would otherwise draw each instance once per
        instance (one clone per instance, each drawing them all), and the splats would thicken with
        the count, or be misplaced.

        Note: the stochastic splat item is opaque, so VP2 never takes the N-squared clone fallback
        and this test also passes with setAllowTransparentInstances off. It is kept as a
        regression guard for the thickening behaviour.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(
            stage, [lambda s, p: self._defineRedSplats(s, p, opacity=0.4, size=1.5)])
        # The instances are on a grid, apart from each other.
        allInstances = [
            (0, (-1.4, 0.9, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (1.4, 0.9, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (-1.4, -0.9, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (1.4, -0.9, 0.0), 0.0, (1.0, 1.0, 1.0)),
        ]

        # The pixels of the first instance only, at the top left, at the same place for every
        # count.
        firstBox = (SIDE_MARGIN, 0, SNAPSHOT_WIDTH // 2, SNAPSHOT_HEIGHT // 2)

        firstCounts = []
        for count in (1, 4):
            self._setInstances(instancer, allInstances[:count])
            coverage = self._assertMatchesOracle(stage, instancer, minPixels=150)
            firstCounts.append(coverage.countIn(firstBox))

        single, many = firstCounts
        self.assertGreater(single, 150)
        self.assertAlmostEqual(many, single, delta=MAX_AREA_FRACTION * single)

    def test_TP_11_switching_between_instanced_and_plain_renders_each_time(self):
        """
        Native instances made plain prims, then instanceable again: Hydra replaces the splat
        rprims each time, and every state draws as the CPU oracle, with no stale instance.
        """
        stage = self._createStage()
        parent = self._defineNativeInstances(stage, [
            ((-1.8, 0.8, 0.0), 0.0, (1.0, 1.0, 1.0)),
            ((-0.6, -0.8, 0.0), 90.0, (1.5, 0.7, 1.0)),
            ((0.6, 0.8, 0.0), 45.0, (0.8, 1.6, 1.0)),
            ((1.8, -0.8, 0.0), -60.0, (2.0, 1.0, 1.0)),
        ])
        instances = list(parent.GetPrim().GetChildren())

        counts = []
        for instanceable in (True, False, True, False, True):
            for instance in instances:
                instance.SetInstanceable(instanceable)
            counts.append(self._assertMatchesOracle(
                stage, parent, minPixels=1000, bake=lambda: self._bakeNative(stage, parent)).count)

        # The instanced and plain draws cover about the same pixels.
        for count in counts:
            self.assertAlmostEqual(count, counts[0], delta=MAX_AREA_FRACTION * counts[0])

    def test_TP_12_points_keep_their_pixel_size_on_instances(self):
        """
        In wireframe, following the viewport, the point of a splat has the size of a point in
        pixels on every instance, as on the plain splats of the CPU oracle, whatever the scale of
        the instance: small, large or stretched.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [lambda s, p: self._defineSplats(
            s, p, positions=[(0.0, 0.0, 0.0)], scales=[(0.05, 0.05, 0.05)], opacities=[1.0],
            colors=[RED])])
        self._setInstances(instancer, [
            (0, (-1.8, 0.5, 0.0), 0.0, (0.3, 0.3, 0.3)),
            (0, (-0.6, -0.5, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (0.6, 0.5, 0.0), 30.0, (3.0, 3.0, 3.0)),
            (0, (1.8, -0.5, 0.0), -45.0, (3.0, 0.4, 1.0)),
        ])
        self._setDisplayAppearance('wireframe')

        blobs = self._assertSameDraw(stage, instancer, blobCount=4, minBlobPixels=MIN_POINT_PIXELS)

        self._assertPoints(blobs)
        # A stretched or scaled instance would stretch or scale its point: they cover about the
        # same pixels, and are as wide as they are high.
        counts = [blob[0] for blob in blobs]
        self.assertLessEqual(max(counts) - min(counts), MAX_POINT_PIXELS_DIFFERENCE, counts)
        for count, _, moments, _ in blobs:
            self.assertAlmostEqual(moments[0], moments[2], delta=1.0, msg=str(blobs))


    # Selection highlight

    def _instanceUfePath(self, instancerPath, instanceIndex=-1):
        """The UFE path of the instancer, or of one of its instances."""
        segment = mayaUsdUfe.usdPathToUfePathSegment(instancerPath, instanceIndex)
        return ufe.Path([mayaUtils.createUfePathSegment(self._shapePath),
                         usdUtils.createUfePathSegment(segment)])

    def _select(self, *paths):
        """Select the UFE paths, the last one is the lead."""
        self._selectedPaths = paths
        selection = ufe.Selection()
        for path in paths:
            selection.append(ufe.Hierarchy.createItem(path))
        ufe.GlobalSelection.get().replaceWith(selection)

    def _selectionBoxes(self, unselected):
        """
        The blobs of the selection highlight boxes in a snapshot: the pixels that are drawn and
        were not in the unselected coverage. The splats are opaque, so they are in both.
        """
        return self._snapshotCoverage(step=1).without(unselected).blobs()

    def testSelectionHighlightBoundingBoxIsDrawnOncePerInstance(self):
        """
        Selecting a point instancer draws the selection highlight box of each instance, in the
        active selection color of particles, around the instance, and no box once it is deselected.
        """
        stage = self._createStage()
        self._defineSpreadInstances(stage)
        unselected = self._snapshotCoverage(step=1)
        splats = unselected.blobs()
        self.assertEqual(len(splats), 4)

        self._select(self._instanceUfePath('/Inst'))
        boxes = self._selectionBoxes(unselected)

        # The instances of the instancer are selected, not the whole splat prim: the boxes have the
        # active selection color of particles, as for the other instanced prims, not the lead one.
        index = cmds.displayColor('particle', query=True, active=True)
        highlightColor = dominantColor(*[255 * c for c in cmds.colorIndex(index, query=True)])
        self.assertEqual(len(boxes), 4, boxes)
        for box, splat in zip(boxes, splats):
            count, center, _, colors = box
            self.assertGreater(count, 100, box)
            self.assertEqual(max(colors, key=colors.get), highlightColor, box)
            for axis in (0, 1):
                self.assertAlmostEqual(center[axis], splat[1][axis], delta=30, msg=str(box))

        ufe.GlobalSelection.get().clear()
        self.assertEqual(self._selectionBoxes(unselected), [])

    def testSelectionHighlightBoundingBoxOfASelectedInstanceOnly(self):
        """
        Selecting one instance of a point instancer draws the box of that instance only, around
        it, and selecting another one moves the box to it.
        """
        stage = self._createStage()
        self._defineSpreadInstances(stage)
        unselected = self._snapshotCoverage(step=1)
        splats = unselected.blobs()
        self.assertEqual(len(splats), 4)

        for index in (2, 0):
            self._select(self._instanceUfePath('/Inst', index))
            boxes = self._selectionBoxes(unselected)
            with self.subTest(instance=index):
                self.assertEqual(len(boxes), 1, boxes)
                self.assertGreater(boxes[0][0], 100, boxes)
                for axis in (0, 1):
                    self.assertAlmostEqual(
                        boxes[0][1][axis], splats[index][1][axis], delta=30, msg=str(boxes))

    def testSelectionHighlightBoundingBoxFollowsTheInstances(self):
        """
        The boxes of a selected point instancer follow its instances when their count changes and
        when they move.
        """
        stage = self._createStage()
        instancer = self._defineSpreadInstances(stage)
        self._select(self._instanceUfePath('/Inst'))

        for instances in (SPREAD_INSTANCES[:2], SPREAD_INSTANCES[:4], SPREAD_INSTANCES[:1]):
            self._setInstances(instancer, instances)
            with self.subTest(count=len(instances)):
                unselected = self._unselectedCoverage()
                self.assertEqual(len(self._selectionBoxes(unselected)), len(instances))

        moved = [(i[0], (i[1][0], -i[1][1], 0.0), i[2], i[3]) for i in SPREAD_INSTANCES[:3]]
        self._setInstances(instancer, moved)
        self.assertEqual(len(self._selectionBoxes(self._unselectedCoverage())), 3)

    def _unselectedCoverage(self):
        """The coverage of the view without the selection, which is restored."""
        selected = self._selectedPaths
        ufe.GlobalSelection.get().clear()
        coverage = self._snapshotCoverage(step=1)
        self._select(*selected)
        return coverage

    # Draw mode, density and radiance quality of the prototype

    def testDrawModeOfThePrototypeAppliesToEveryInstance(self):
        """
        The draw mode authored on the prototype applies to each of its instances, as on the plain
        prims of the CPU oracle: the splats, the points, both, the box and following the viewport.
        """
        stage = self._createStage()
        instancer = self._defineSpreadInstances(stage)
        prototype = stage.GetPrimAtPath(instancer.GetPrototypesRel().GetTargets()[0])

        self._setDrawMode(prototype, 'points')
        self._assertPoints(
            self._assertSameDraw(stage, instancer, blobCount=8, minBlobPixels=MIN_POINT_PIXELS))

        self._setDrawMode(prototype, 'boundingBox')
        self._assertBoxes(self._assertSameDraw(stage, instancer, blobCount=4))

        self._setDrawMode(prototype, 'splats')
        self.assertEqual(len(self._assertMatchesOracle(stage, instancer, minPixels=1000).blobs()), 4)

        self._setDrawMode(prototype, 'splatsAndPoints')
        self.assertEqual(len(self._assertMatchesOracle(stage, instancer, minPixels=1000).blobs()), 4)

        self._setDrawMode(prototype, 'followViewport')
        self._setDisplayAppearance('wireframe')
        self._assertPoints(
            self._assertSameDraw(stage, instancer, blobCount=8, minBlobPixels=MIN_POINT_PIXELS))

    def _defineTwoColorSplats(self, stage, path):
        """
        A prototype with a large red splat and, apart from it, a smaller blue one. They are far
        enough apart that their blobs never touch, whatever the scale of the instance.
        """
        return self._defineSplats(
            stage, path,
            positions=[(-0.3, 0.0, 0.0), (0.3, 0.0, 0.0)],
            scales=[(0.08, 0.08, 0.08), (0.05, 0.05, 0.05)],
            opacities=[1.0, 1.0],
            colors=[RED, BLUE])

    def testDensityOfThePrototypeAppliesToEveryInstance(self):
        """
        The density authored on the prototype keeps its most important splats on each instance, as
        on the plain prims of the CPU oracle: at 50 only the large red splat is drawn, and the
        blue one is drawn again once the density is cleared.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [self._defineTwoColorSplats])
        self._setInstances(instancer, SPREAD_INSTANCES)
        prototype = stage.GetPrimAtPath(instancer.GetPrototypesRel().GetTargets()[0])

        everySplat = self._assertMatchesOracle(stage, instancer, minPixels=500)
        self.assertGreater(everySplat.colorCount('red'), 300)
        self.assertGreater(everySplat.colorCount('blue'), 100)

        self._setDensity(prototype, 50)
        half = self._assertMatchesOracle(stage, instancer, minPixels=300)
        self.assertEqual(half.colorCount('blue'), 0)
        self.assertGreater(half.colorCount('red'), 300)

        self._setDensity(prototype, None)
        restored = self._assertMatchesOracle(stage, instancer, minPixels=500)
        self.assertGreater(restored.colorCount('blue'), 100)

    def testDensityOfThePrototypeAppliesWhenTheInstancerHasNoInstance(self):
        """
        A density authored while the instancer has no instance applies to the instances that come
        afterwards.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [self._defineTwoColorSplats])
        prototype = stage.GetPrimAtPath(instancer.GetPrototypesRel().GetTargets()[0])

        self._setDensity(prototype, 50)
        self._setInstances(instancer, SPREAD_INSTANCES)

        half = self._assertMatchesOracle(stage, instancer, minPixels=300)
        self.assertEqual(half.colorCount('blue'), 0)
        self.assertGreater(half.colorCount('red'), 300)

    def _defineViewDependentSplat(self, stage, path):
        """A prototype with one splat of shViewCoefficients, up to the degree 3."""
        return self._defineSplats(
            stage, path,
            positions=[(0.0, 0.0, 0.0)],
            scales=[(0.5, 0.5, 0.5)],
            opacities=[1.0],
            sh=shViewCoefficients(3),
            shDegree=3)

    def _dominantColors(self, coverage):
        """The dominant color class of each blob of the coverage, from left to right."""
        return [max(blob[3], key=blob[3].get) for blob in coverage.blobs()]

    def testRadianceQualityOfThePrototypeAppliesToEveryInstance(self):
        """
        The radiance quality authored on the prototype sets the SH degree of each instance, as on
        the plain prims of the CPU oracle: the instance seen along -z has the color of the degree
        of its quality (red, green, blue then yellow), and it follows a change of quality.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [self._defineViewDependentSplat])
        self._setInstances(instancer, [
            (0, (0.0, 0.0, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (2.0, 0.0, 0.0), 90.0, (1.0, 1.0, 1.0)),
        ])
        prototype = stage.GetPrimAtPath(instancer.GetPrototypesRel().GetTargets()[0])

        for quality in ('static', 'low', 'med', 'high', 'static'):
            self._setRadianceQuality(prototype, quality)
            with self.subTest(quality=quality):
                coverage = self._assertMatchesOracle(stage, instancer, minPixels=2000)
                self.assertEqual(self._dominantColors(coverage)[0],
                                 SH_VIEW_COLORS[QUALITY_DEGREES[quality]])

    def testInstancedSphericalHarmonicsColorFollowsTheInstanceOrientation(self):
        """
        The SH color of an instance is evaluated for the direction to the splat in the local space
        of the prototype: the instance seen along -z is green at the low radiance quality, and the
        instance turned by 90 degrees around Y, seen along x, is red, as the CPU oracle draws them.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [self._defineViewDependentSplat])
        self._setInstances(instancer, [
            (0, (-1.5, 0.0, 0.0), 0.0, (1.0, 1.0, 1.0)),
            (0, (1.5, 0.0, 0.0), ROTATE_90_Y, (1.0, 1.0, 1.0)),
        ])
        prototype = stage.GetPrimAtPath(instancer.GetPrototypesRel().GetTargets()[0])
        self._setRadianceQuality(prototype, 'low')

        coverage = self._assertMatchesOracle(stage, instancer, minPixels=2000)

        self.assertEqual(self._dominantColors(coverage), ['green', 'red'])


    def _defineSHColorColumn(self, stage, path):
        """
        A prototype with a red, a green and a blue splat in a column, with degree 1 SH
        coefficients that give each splat its color from every direction: the SH texture has
        three different splats.
        """
        coefficients = []
        for rgb in (RED, GREEN, BLUE):
            coefficients.extend(shCoefficients([rgb]) + [(0.0, 0.0, 0.0)] * 3)
        return self._defineSplats(
            stage, path,
            positions=[(0.0, -0.7, 0.0), (0.0, 0.0, 0.0), (0.0, 0.7, 0.0)],
            scales=[(0.09, 0.09, 0.09)] * 3,
            opacities=[1.0] * 3,
            sh=coefficients,
            shDegree=1)

    def testInstancedSphericalHarmonicsOfSeveralSplatsKeepTheirColorOnEveryInstance(self):
        """
        Every instance of a prototype of several splats with SH colors draws each splat with its
        own color, as the CPU oracle does: the splat number that indexes the SH texture is the one
        in the prototype for the later instances too, whatever the primitive ID counts.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(stage, [self._defineSHColorColumn])
        # Side by side, far enough apart that no splat touches another instance.
        instances = [(0, (x, 0.0, 0.0), 0.0, (1.0, 1.0, 1.0)) for x in (-2.0, -1.0, 0.0, 1.0, 2.0)]
        self._setInstances(instancer, instances)

        instanced = self._assertMatchesOracle(stage, instancer, minPixels=300)

        for color in ('red', 'green', 'blue'):
            blobs = instanced.blobs(minPixels=5, color=color)
            self.assertEqual(len(blobs), len(instances), '%s %s' % (color, blobs))
        self.assertLess(instanced.colorCount('other'), 0.1 * instanced.count)


    # The prototype of the large splat prim tests: its colored splats are its last ones, the others
    # are invisible. The splat number that indexes the SH texture is then large. With 100 instances
    # the draw has 20 million splats: the primitive ID, which may keep counting across the instances
    # of a draw, exceeds 2^24, and the driver splits the draw (from about 7 million splats), which
    # restarts the primitive ID.
    LARGE_SPLAT_COUNT = 200000

    def _defineLargeSplatPrim(self, stage, path, shDegree):
        """
        A prototype of LARGE_SPLAT_COUNT splats, of which only the last three are visible: a red,
        a green and a blue one, side by side. They have their colors from the SH coefficients of
        the given degree (zero but for the first one, so that the color is the same from every
        direction), which is the SH texture above degree 0.
        """
        count = self.LARGE_SPLAT_COUNT
        stride = (shDegree + 1) ** 2
        positions = Vt.Vec3fArray(count)
        scales = Vt.Vec3fArray(count)
        opacities = Vt.FloatArray(count)
        coefficients = Vt.Vec3fArray(count * stride)
        for k, (x, color) in enumerate(((-0.14, RED), (0.0, GREEN), (0.14, BLUE))):
            i = count - 3 + k
            positions[i] = Gf.Vec3f(x, 0.0, 0.0)
            scales[i] = Gf.Vec3f(0.035, 0.035, 0.035)
            opacities[i] = 1.0
            coefficients[i * stride] = Gf.Vec3f(*shCoefficients([color])[0])

        prim = stage.DefinePrim(path, SPLAT_SCHEMA_NAME)
        self.assertTrue(prim.GetAttribute('extent').Set(
            Vt.Vec3fArray([Gf.Vec3f(-3, -3, -3), Gf.Vec3f(3, 3, 3)])))
        self.assertTrue(prim.GetAttribute('positions').Set(positions))
        self.assertTrue(prim.GetAttribute('scales').Set(scales))
        self.assertTrue(prim.GetAttribute('opacities').Set(opacities))
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsCoefficients').Set(
            coefficients))
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsDegree').Set(shDegree))
        return prim

    def _assertLargeSplatPrimColorsOnEveryInstance(self, instanceCount, shDegree):
        """
        Draw instanceCount instances of the large splat prim, on a grid, and assert that every
        instance has its red, green and blue splats: the colors of the splats of the later
        instances are the ones of the splat numbers of the prototype, not of numbers beyond it.
        """
        stage = self._createStage()
        instancer = self._defineInstancer(
            stage, [lambda s, p: self._defineLargeSplatPrim(s, p, shDegree)])
        columns = 10
        rows = (instanceCount + columns - 1) // columns
        # The columns end 2.6 units from the center, so that the right one is not cut by the side
        # margin of the measured pixels, with the transform of the instancer.
        instances = [(0, (-1.95 + 0.44 * (i % columns), 1.8 - 0.4 * (i // columns), 0.0), 0.0,
                      (1.0, 1.0, 1.0)) for i in range(instanceCount)]
        self.assertLessEqual(rows, 10)
        self._setInstances(instancer, instances)

        coverage = self._snapshotCoverage()

        for color in ('red', 'green', 'blue'):
            blobs = coverage.blobs(minPixels=5, color=color)
            self.assertEqual(len(blobs), instanceCount, '%s %s' % (color, blobs))
        self.assertLess(coverage.colorCount('other'), 0.15 * coverage.count)

    def testInstancedSplatColorsOfALargePrimOnTenInstances(self):
        """
        Ten instances of a prototype of 200 thousand splats draw each splat with its own color,
        from the stream (SH degree 0).
        """
        self._assertLargeSplatPrimColorsOnEveryInstance(10, 0)

    def testInstancedSplatSHColorsOfALargePrimOnTenInstances(self):
        """
        Ten instances of a prototype of 200 thousand splats draw each splat with its own color,
        from the SH texture (SH degree 3).
        """
        self._assertLargeSplatPrimColorsOnEveryInstance(10, 3)

    def testInstancedSplatColorsOfALargePrimOnAHundredInstances(self):
        """
        A hundred instances of a prototype of 200 thousand splats draw each splat with its own
        color, from the stream (SH degree 0).
        """
        self._assertLargeSplatPrimColorsOnEveryInstance(100, 0)

    def testInstancedSplatSHColorsOfALargePrimOnAHundredInstances(self):
        """
        A hundred instances of a prototype of 200 thousand splats draw each splat with its own
        color, from the SH texture (SH degree 3): the primitive ID of a draw of 20 million splats
        exceeds 2^24 and restarts where the driver splits the draw, which the splat number that
        indexes the SH texture must not depend on.
        """
        self._assertLargeSplatPrimColorsOnEveryInstance(100, 3)


if __name__ == '__main__':
    fixturesUtils.runTests(globals(), verbosity=2)
