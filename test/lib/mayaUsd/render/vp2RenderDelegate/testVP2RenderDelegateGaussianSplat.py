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

from maya import cmds

from pxr import Gf, UsdGeom, Vt

try:
    from pxr import UsdVol
except ImportError:
    UsdVol = None

try:
    from PySide2 import QtGui
except ImportError:
    from PySide6 import QtGui

import ufe

import math
import os
import unittest

SPLAT_SCHEMA_NAME = 'ParticleField3DGaussianSplat'

SNAPSHOT_WIDTH = 960
SNAPSHOT_HEIGHT = 540

# The camera is 8 units from the origin: with the default lens one unit is about 115 pixels
# wide at the origin, and the view is about 4.6 units high. The bounds of the tests are loose
# enough to not depend on that value.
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

RED = (1.0, 0.0, 0.0)
GREEN = (0.0, 1.0, 0.0)
BLUE = (0.0, 0.0, 1.0)

# Factor converting the first SH coefficient to a color: rgb = 0.5 + SH_C0 * coefficient.
SH_C0 = 0.28209479177387814

# Quaternion (real, x, y, z) of a rotation of 90 degrees around Z, the view axis.
ROTATE_90_Z = (math.sqrt(0.5), 0.0, 0.0, math.sqrt(0.5))

# The splat inputs: the float attribute and array type, then the half attribute and array type.
SPLAT_INPUTS = {
    'positions': ('positions', Vt.Vec3fArray, 'positionsh', Vt.Vec3hArray),
    'scales': ('scales', Vt.Vec3fArray, 'scalesh', Vt.Vec3hArray),
    'opacities': ('opacities', Vt.FloatArray, 'opacitiesh', Vt.HalfArray),
    'orientations': ('orientations', Vt.QuatfArray, 'orientationsh', Vt.QuathArray),
    'sh': ('radiance:sphericalHarmonicsCoefficients', Vt.Vec3fArray,
           'radiance:sphericalHarmonicsCoefficientsh', Vt.Vec3hArray),
}

ALL_HALF = tuple(SPLAT_INPUTS)


def shCoefficients(colors, degree=0):
    """
    The SH coefficients of splats of the given rgb colors. Only the first coefficient of a splat
    gives its color: the others are set to a value that would give white if they were used.
    """
    stride = (degree + 1) ** 2
    coefficients = []
    for rgb in colors:
        coefficients.append(tuple((c - 0.5) / SH_C0 for c in rgb))
        coefficients.extend([(3.0, 3.0, 3.0)] * (stride - 1))
    return coefficients


class Blob(object):
    """The area, bounding box and centroid of a set of sampled pixels."""

    def __init__(self):
        self.count = 0
        self._sumX = 0
        self._sumY = 0
        self._minX = self._minY = float('inf')
        self._maxX = self._maxY = float('-inf')

    def add(self, x, y):
        # A sample stands for STEP * STEP pixels.
        area = STEP * STEP
        self.count += area
        self._sumX += x * area
        self._sumY += y * area
        self._minX = min(self._minX, x)
        self._maxX = max(self._maxX, x)
        self._minY = min(self._minY, y)
        self._maxY = max(self._maxY, y)

    @property
    def centerX(self):
        return self._sumX / float(self.count)

    @property
    def centerY(self):
        return self._sumY / float(self.count)

    @property
    def width(self):
        return self._maxX - self._minX + STEP

    @property
    def height(self):
        return self._maxY - self._minY + STEP


def dominantColor(r, g, b):
    if r > g + DOMINANCE and r > b + DOMINANCE:
        return 'red'
    if g > r + DOMINANCE and g > b + DOMINANCE:
        return 'green'
    if b > r + DOMINANCE and b > g + DOMINANCE:
        return 'blue'
    return 'other'


@unittest.skipUnless(UsdVol is not None and hasattr(UsdVol, SPLAT_SCHEMA_NAME),
                     'USD has no Gaussian splat schema, it needs USD 26.05')
class testVP2RenderDelegateGaussianSplat(imageUtils.ImageDiffingTestCase):
    """
    Tests the stochastic Gaussian splat draw of the Viewport 2.0 render delegate. The output is
    stochastic, so the tests measure the snapshots instead of comparing them to baseline images:
    the splats have flat colors, and a snapshot is classified in pixels that are red, green, blue,
    other colors, or the background.
    """

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__, initializeStandalone=False, loadPlugin=False)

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
        cmds.modelEditor(mayaUtils.activeModelPanel(), edit=True, grid=False)

        self._snapshotCount = 0
        self._center = (SNAPSHOT_WIDTH // 2, SNAPSHOT_HEIGHT // 2)

    # Stage helpers

    def _createStage(self):
        _, stage = mayaUtils.createProxyAndStage()
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        return stage

    def _setSplatInput(self, prim, name, values, half=False):
        """
        Author the values of a splat input, a list of tuples (or floats, for the opacities),
        with the attribute of the given precision. The orientations are (real, x, y, z) tuples.
        """
        floatName, floatType, halfName, halfType = SPLAT_INPUTS[name]
        attrName, arrayType = (halfName, halfType) if half else (floatName, floatType)
        if name == 'orientations':
            quatType = Gf.Quath if half else Gf.Quatf
            values = [quatType(*q) for q in values]
        self.assertTrue(prim.GetAttribute(attrName).Set(arrayType(values)))

    def _defineSplats(self, stage, half=(), shDegree=0, **inputs):
        """
        Define a splat prim, with the given inputs (see SPLAT_INPUTS). The inputs that are not
        given are not authored. The inputs named in half are authored in half precision. The SH
        degree is authored with the SH coefficients, unless it is None: the schema fallback of 3
        then applies.
        """
        prim = stage.DefinePrim('/Splat', SPLAT_SCHEMA_NAME)
        # The extent contains all the splats of the tests.
        self.assertTrue(prim.GetAttribute('extent').Set(
            Vt.Vec3fArray([Gf.Vec3f(-3, -3, -3), Gf.Vec3f(3, 3, 3)])))
        for name, values in inputs.items():
            self._setSplatInput(prim, name, values, half=name in half)
        if 'sh' in inputs and shDegree is not None:
            self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsDegree').Set(shDegree))
        return prim

    def _defineRgbRow(self, stage, shDegree=0, half=()):
        """Define a splat prim with opaque red, green and blue splats in a row."""
        return self._defineSplats(
            stage,
            half=half,
            shDegree=shDegree,
            positions=[(-1.5, 0.0, 0.0), (0.0, 0.0, 0.0), (1.5, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 3,
            opacities=[1.0] * 3,
            sh=shCoefficients([RED, GREEN, BLUE], shDegree))

    def _defineEllipses(self, stage, orientations, half=()):
        """
        Define a splat prim with a red splat and a blue splat, which are ellipsoids that are long
        along X before their orientation.
        """
        return self._defineSplats(
            stage,
            half=half,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.4, 0.05, 0.05)] * 2,
            opacities=[1.0] * 2,
            orientations=orientations,
            sh=shCoefficients([RED, BLUE]))

    # Snapshot helpers

    def _snapshotBlobs(self, box=None, step=STEP):
        """
        Snapshot the view and classify the pixels of the box (left, top, right, bottom, by
        default the snapshot without its side margins). The pixels that are not the background
        are in the blob 'all' (the pixels with another alpha or another color than the
        background) and in the blob of their color: 'red', 'green', 'blue' or 'other'.
        """
        self._snapshotCount += 1
        path = os.path.join(
            os.path.abspath('.'), '%s_%d.png' % (self._testMethodName, self._snapshotCount))
        imageUtils.snapshot(path, width=SNAPSHOT_WIDTH, height=SNAPSHOT_HEIGHT)
        image = QtGui.QImage(path)
        self.assertFalse(image.isNull())
        self._image = image
        self._center = (image.width() // 2, image.height() // 2)

        left, top, right, bottom = box or (
            SIDE_MARGIN, 0, image.width() - SIDE_MARGIN, image.height())
        # The background of a snapshot is transparent, and the splats are opaque: the alpha
        # tells them apart even when a splat has the color of the background.
        background = image.pixel(0, 0)
        backgroundAlpha = (background >> 24) & 255
        backgroundRgb = ((background >> 16) & 255, (background >> 8) & 255, background & 255)

        blobs = dict((name, Blob()) for name in ('all', 'red', 'green', 'blue', 'other'))
        for y in range(top, bottom, step):
            for x in range(left, right, step):
                pixel = image.pixel(x, y)
                rgb = ((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255)
                if (pixel >> 24) & 255 == backgroundAlpha and max(
                        abs(c - b) for c, b in zip(rgb, backgroundRgb)) < COVERED_THRESHOLD:
                    continue
                blobs['all'].add(x, y)
                blobs[dominantColor(*rgb)].add(x, y)
        return blobs

    def _centerColor(self):
        """The rgb color (0 to 255) of the center pixel of the last snapshot."""
        pixel = self._image.pixel(*self._center)
        return ((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255)

    def _assertCenterColor(self, expected):
        """Assert the center pixel of the last snapshot has the given rgb color (0 to 1)."""
        actual = self._centerColor()
        for channel, (a, e) in enumerate(zip(actual, expected)):
            self.assertAlmostEqual(a, e * 255, delta=25, msg='channel %d of %s, expected %s' % (
                channel, actual, expected))

    def _particleColor(self):
        """The dormant color of particles in Maya preferences, the color of splats without one."""
        index = cmds.displayColor('particle', query=True, dormant=True)
        return tuple(cmds.colorIndex(index, query=True))

    def _assertNothingDrawn(self, blobs):
        self.assertEqual(blobs['all'].count, 0, 'drawn pixels %d' % blobs['all'].count)

    def _assertRgbRow(self, blobs):
        """Assert that the blobs are those of the splats of _defineRgbRow."""
        centerX = self._center[0]
        for name in ('red', 'green', 'blue'):
            # A splat of scale 0.25 has about 5000 kept pixels.
            self.assertGreater(blobs[name].count, 2000, '%s pixels' % name)
        self.assertLess(blobs['red'].centerX, centerX - 100)
        self.assertAlmostEqual(blobs['green'].centerX, centerX, delta=20)
        self.assertGreater(blobs['blue'].centerX, centerX + 100)
        self.assertLess(blobs['other'].count, 0.1 * blobs['all'].count)

    def _assertEllipses(self, blobs, vertical):
        """Assert that the blobs are those of the splats of _defineEllipses."""
        for name in ('red', 'blue'):
            blob = blobs[name]
            self.assertGreater(blob.count, 500, '%s pixels' % name)
            if vertical:
                self.assertGreater(blob.height, 2 * blob.width, name)
            else:
                self.assertGreater(blob.width, 2 * blob.height, name)

    # Tests

    def testOverlappingSplatsHaveIndependentNoise(self):
        """
        Two splats of different colors are at the same position, with the same opacity, so they
        cover the same pixels with the same position in the quad. A noise that depends only on
        the position in the quad is the same for both splats: both are kept or both are dropped
        at a pixel, and only one color ever shows. The noise is hashed from the pixel and the
        splat number, so each splat is kept independently, and both colors show (one of them on
        about alpha of the pixels, the other on about (1 - alpha) * alpha of them, depending on
        which one wins the depth test).
        """
        stage = self._createStage()
        self._defineSplats(
            stage,
            positions=[(0.0, 0.0, 0.0)] * 2,
            scales=[(1.0, 1.0, 1.0)] * 2,
            opacities=[0.5] * 2,
            sh=shCoefficients([RED, BLUE]))

        # A square of 20 pixels around the center, measured pixel by pixel.
        cx, cy = self._center
        box = (cx - 10, cy - 10, cx + 10, cy + 10)
        blobs = self._snapshotBlobs(box=box, step=1)
        red = blobs['red'].count / 400.0
        blue = blobs['blue'].count / 400.0

        # At the center the falloff is close to 1, so the opacity is about 0.5: about 0.5 of the
        # pixels show the splat that wins the depth test, 0.25 the other one.
        self.assertGreater(red, 0.1, 'red fraction %f' % red)
        self.assertGreater(blue, 0.1, 'blue fraction %f' % blue)
        self.assertGreater(red + blue, 0.5, 'red + blue fraction %f' % (red + blue))

        # Redraws of the same view are identical.
        blobs = self._snapshotBlobs(box=box, step=1)
        self.assertAlmostEqual(red, blobs['red'].count / 400.0)
        self.assertAlmostEqual(blue, blobs['blue'].count / 400.0)

    def testPositionsOnlyUsesDefaults(self):
        """
        Without colors, scales, orientations and opacities, a splat has the defaults of the
        schema: a unit scale, no rotation and an opacity of 1, and the dormant color of particles.
        """
        stage = self._createStage()
        self._defineSplats(stage, positions=[(0.0, 0.0, 0.0)])

        blobs = self._snapshotBlobs()
        splat = blobs['all']

        # A splat of unit scale is a disk of about 2 * pi * 115 ** 2 = 83000 kept pixels, one
        # sigma is about 115 pixels. It is round, and centered.
        self.assertGreater(splat.count, 40000)
        self.assertLess(splat.count, 130000)
        self.assertAlmostEqual(splat.centerX, self._center[0], delta=8)
        self.assertAlmostEqual(splat.centerY, self._center[1], delta=8)
        self.assertGreater(splat.height, 250)

        # The color is the dormant color of particles.
        self._assertCenterColor(self._particleColor())
        for name in ('red', 'green', 'blue'):
            self.assertEqual(blobs[name].count, 0, '%s pixels %d' % (name, blobs[name].count))

    def testNoColorsUseParticleColor(self):
        """
        Splats without SH coefficients are drawn with the constant color shader, in the dormant
        color of particles like points without a color.
        """
        stage = self._createStage()
        self._defineSplats(
            stage, positions=[(0.0, 0.0, 0.0)], scales=[(0.5, 0.5, 0.5)], opacities=[1.0])

        blobs = self._snapshotBlobs()
        self.assertGreater(blobs['all'].count, 4000)
        self._assertCenterColor(self._particleColor())

        # Another preference color gives another splat color.
        color = cmds.displayColor('particle', query=True, dormant=True)
        self.addCleanup(cmds.displayColor, 'particle', color, dormant=True)
        cmds.displayColor('particle', 13 if color != 13 else 14, dormant=True)
        self._snapshotBlobs()
        self._assertCenterColor(self._particleColor())

    def testColorsAppearAndDisappear(self):
        """
        The shader follows the SH coefficients of the prim: the constant color shader without
        them, the color stream shader with them, and the constant color shader again when they
        are removed.
        """
        stage = self._createStage()
        prim = self._defineSplats(
            stage, positions=[(0.0, 0.0, 0.0)], scales=[(0.5, 0.5, 0.5)], opacities=[1.0])
        particle = self._particleColor()

        self._snapshotBlobs()
        self._assertCenterColor(particle)

        self._setSplatInput(prim, 'sh', shCoefficients([RED]))
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsDegree').Set(0))
        blobs = self._snapshotBlobs()
        self.assertGreater(blobs['red'].count, 4000)
        self._assertCenterColor(RED)

        self._setSplatInput(prim, 'sh', shCoefficients([BLUE]))
        blobs = self._snapshotBlobs()
        self.assertGreater(blobs['blue'].count, 4000)
        self.assertEqual(blobs['red'].count, 0)

        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsCoefficients').Clear())
        self._snapshotBlobs()
        self._assertCenterColor(particle)

    def testSphericalHarmonicsColors(self):
        """The first SH coefficient of each splat gives its color."""
        stage = self._createStage()
        self._defineRgbRow(stage)

        self._assertRgbRow(self._snapshotBlobs())

    def _testSphericalHarmonicsDegree(self, degree):
        """
        Splats with SH of the given degree have (degree + 1) ** 2 coefficients each. The first
        one gives the color, the others (the view dependent bands) are set to a value that would
        give white, and are not evaluated.
        """
        stage = self._createStage()
        self._defineRgbRow(stage, shDegree=degree)

        self._assertRgbRow(self._snapshotBlobs())

    def testSphericalHarmonicsDegree1(self):
        self._testSphericalHarmonicsDegree(1)

    def testSphericalHarmonicsDegree3(self):
        self._testSphericalHarmonicsDegree(3)

    def testSphericalHarmonicsDegreeFallback(self):
        """Without an authored SH degree, the schema fallback of 3 gives 16 coefficients."""
        stage = self._createStage()
        self._defineSplats(
            stage,
            positions=[(-1.5, 0.0, 0.0), (0.0, 0.0, 0.0), (1.5, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 3,
            opacities=[1.0] * 3,
            shDegree=None,
            sh=shCoefficients([RED, GREEN, BLUE], degree=3))

        self._assertRgbRow(self._snapshotBlobs())

    def testSphericalHarmonicsTooFewCoefficients(self):
        """Coefficients for fewer splats than there are are ignored, the particle color is used."""
        stage = self._createStage()
        self._defineSplats(
            stage,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 2,
            opacities=[1.0] * 2,
            sh=shCoefficients([RED]))

        blobs = self._snapshotBlobs()

        # Both splats are drawn with the particle color, one at each side of the center.
        self.assertEqual(blobs['red'].count, 0, 'red pixels %d' % blobs['red'].count)
        self.assertGreater(blobs['all'].count, 4000)
        self.assertGreater(blobs['all'].width, 250)
        self.assertAlmostEqual(blobs['all'].centerX, self._center[0], delta=20)

    def testSphericalHarmonicsDegreeMismatch(self):
        """
        The coefficients are for degree 0 and the authored degree is 1, which needs 4 times as
        many: they are too few and are ignored, the particle color is used.
        """
        stage = self._createStage()
        self._defineSplats(
            stage,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 2,
            opacities=[1.0] * 2,
            shDegree=1,
            sh=shCoefficients([RED, RED]))

        blobs = self._snapshotBlobs()

        self.assertEqual(blobs['red'].count, 0, 'red pixels %d' % blobs['red'].count)
        self.assertGreater(blobs['all'].count, 4000)

    def testExtraValuesAreTruncated(self):
        """
        Scales, opacities, orientations and SH coefficients for more splats than there are
        (positions give the number of splats) are truncated, the first values are used. The
        extra splat is green, has a huge scale and an opacity of 0: it would show if the values
        were not truncated, and the arrays would be ignored (particle color, unit scale) if they
        were rejected.
        """
        stage = self._createStage()
        self._defineSplats(
            stage,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.4, 0.05, 0.05)] * 2 + [(5.0, 5.0, 5.0)],
            opacities=[1.0] * 2 + [0.0],
            orientations=[ROTATE_90_Z] * 2 + [(1.0, 0.0, 0.0, 0.0)],
            sh=shCoefficients([RED, BLUE, GREEN]))

        blobs = self._snapshotBlobs()

        self.assertEqual(blobs['green'].count, 0, 'green pixels %d' % blobs['green'].count)
        self._assertEllipses(blobs, vertical=True)
        for name in ('red', 'blue'):
            self.assertLess(blobs[name].width, 150, name)

    def testHalfPrecision(self):
        """The half precision attributes are used when there are no float ones."""
        stage = self._createStage()
        self._defineRgbRow(stage, half=('positions', 'scales', 'opacities', 'sh'))

        self._assertRgbRow(self._snapshotBlobs())

    def testOrientations(self):
        """The orientation of a splat rotates its ellipsoid."""
        stage = self._createStage()
        self._defineEllipses(stage, orientations=[ROTATE_90_Z] * 2)

        self._assertEllipses(self._snapshotBlobs(), vertical=True)

    def testHalfPrecisionOrientations(self):
        """The half precision orientations are used when there are no float ones."""
        stage = self._createStage()
        self._defineEllipses(stage, orientations=[ROTATE_90_Z] * 2, half=('orientations',))

        self._assertEllipses(self._snapshotBlobs(), vertical=True)

    def _assertDefaultColor(self, blobs):
        """
        Assert that the splats are drawn with the particle color: the data is not coherent, so
        the colors of the splats are not used.
        """
        for name in ('red', 'green', 'blue'):
            self.assertEqual(blobs[name].count, 0, '%s pixels %d' % (name, blobs[name].count))
        self.assertGreater(blobs['all'].count, 2000)
        # The splats are not at the center of the view, so the color is classified.
        self.assertGreater(blobs['other'].count, 0.9 * blobs['all'].count)

    def testScalesTooFew(self):
        """
        Scales for fewer splats than there are are not coherent: the unit scale is used and the
        splats have the default color.
        """
        stage = self._createStage()
        prim = self._defineSplats(
            stage,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 2,
            opacities=[1.0] * 2,
            sh=shCoefficients([RED, BLUE]))

        blobs = self._snapshotBlobs()
        for name in ('red', 'blue'):
            # A splat of scale 0.25 is about 170 pixels wide.
            self.assertGreater(blobs[name].count, 2000, name)
            self.assertLess(blobs[name].width, 250, name)

        self._setSplatInput(prim, 'scales', [(0.25, 0.25, 0.25)])

        blobs = self._snapshotBlobs()
        self._assertDefaultColor(blobs)
        # A splat of unit scale is much wider than the 2.8 units between the splats.
        self.assertGreater(blobs['all'].width, 500)

    def testOpacitiesSizeMismatch(self):
        """
        Opacities that are not for all the splats are not coherent: the splats are opaque and
        have the default color.
        """
        stage = self._createStage()
        prim = self._defineSplats(
            stage,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 2,
            opacities=[0.0] * 2,
            sh=shCoefficients([RED, BLUE]))

        # Splats of opacity 0 are not drawn.
        self._assertNothingDrawn(self._snapshotBlobs())

        self._setSplatInput(prim, 'opacities', [0.0])

        self._assertDefaultColor(self._snapshotBlobs())

    def testOrientationsSizeMismatch(self):
        """
        Orientations that are not for all the splats are not coherent: there is no rotation and
        the splats have the default color.
        """
        stage = self._createStage()
        prim = self._defineEllipses(stage, orientations=[ROTATE_90_Z] * 2)

        self._assertEllipses(self._snapshotBlobs(), vertical=True)

        self._setSplatInput(prim, 'orientations', [ROTATE_90_Z])

        blobs = self._snapshotBlobs()
        self._assertDefaultColor(blobs)
        self.assertGreater(blobs['all'].width, 2 * blobs['all'].height)

    def testIncoherentDataUsesDefaultColor(self):
        """
        The splats are drawn with their colors only when every attribute is coherent. Each
        attribute with too few values makes the whole prim use the default color, and the colors
        are back when the attribute is fixed.
        """
        for name, tooFew, valid in (
                ('scales', [(0.25, 0.25, 0.25)], [(0.25, 0.25, 0.25)] * 2),
                ('opacities', [1.0], [1.0] * 2),
                ('orientations', [(1.0, 0.0, 0.0, 0.0)], [(1.0, 0.0, 0.0, 0.0)] * 2),
                ('sh', shCoefficients([RED]), shCoefficients([RED, BLUE]))):
            with self.subTest(attribute=name):
                cmds.file(force=True, new=True)
                self.setUp()
                stage = self._createStage()
                prim = self._defineSplats(
                    stage,
                    positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
                    scales=[(0.25, 0.25, 0.25)] * 2,
                    opacities=[1.0] * 2,
                    orientations=[(1.0, 0.0, 0.0, 0.0)] * 2,
                    sh=shCoefficients([RED, BLUE]))

                blobs = self._snapshotBlobs()
                for color in ('red', 'blue'):
                    self.assertGreater(blobs[color].count, 2000, color)

                self._setSplatInput(prim, name, tooFew)
                self._assertDefaultColor(self._snapshotBlobs())

                self._setSplatInput(prim, name, valid)
                blobs = self._snapshotBlobs()
                for color in ('red', 'blue'):
                    self.assertGreater(blobs[color].count, 2000, color)

    def testExtraValuesAreCoherent(self):
        """Attributes with more values than there are splats are coherent: colors are used."""
        stage = self._createStage()
        self._defineSplats(
            stage,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 3,
            opacities=[1.0] * 3,
            orientations=[(1.0, 0.0, 0.0, 0.0)] * 3,
            sh=shCoefficients([RED, BLUE, GREEN]))

        blobs = self._snapshotBlobs()
        for color in ('red', 'blue'):
            self.assertGreater(blobs[color].count, 2000, color)
        self.assertEqual(blobs['green'].count, 0)

    def testZeroSplats(self):
        """A splat prim without splats draws nothing, and draws when it gets splats."""
        stage = self._createStage()
        # No positions are authored.
        prim = self._defineSplats(stage)

        self._assertNothingDrawn(self._snapshotBlobs())

        self._setSplatInput(prim, 'positions', [(0.0, 0.0, 0.0)])
        self._setSplatInput(prim, 'sh', shCoefficients([RED]))
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsDegree').Set(0))
        self._setSplatInput(prim, 'scales', [(0.25, 0.25, 0.25)])

        self.assertGreater(self._snapshotBlobs()['red'].count, 2000)

        # The other inputs have a splat, but no position does.
        self._setSplatInput(prim, 'positions', [])

        self._assertNothingDrawn(self._snapshotBlobs())

    def testVisibility(self):
        """A splat prim is not drawn when it is invisible."""
        stage = self._createStage()
        prim = self._defineSplats(
            stage,
            positions=[(0.0, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)],
            opacities=[1.0],
            sh=shCoefficients([RED]))
        imageable = UsdGeom.Imageable(prim)

        self.assertGreater(self._snapshotBlobs()['red'].count, 2000)

        imageable.MakeInvisible()
        self._assertNothingDrawn(self._snapshotBlobs())

        imageable.MakeVisible()
        self.assertGreater(self._snapshotBlobs()['red'].count, 2000)

    def testTransformChange(self):
        """The transform of the prim moves and scales its splats."""
        stage = self._createStage()
        prim = self._defineSplats(
            stage,
            positions=[(0.0, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)],
            opacities=[1.0],
            sh=shCoefficients([RED]))
        xformable = UsdGeom.Xformable(prim)

        origin = self._snapshotBlobs()['red']
        self.assertGreater(origin.count, 2000)
        self.assertAlmostEqual(origin.centerX, self._center[0], delta=8)

        # A move of 1 unit is about 115 pixels to the right.
        xformable.AddTranslateOp().Set(Gf.Vec3d(1.0, 0.0, 0.0))
        moved = self._snapshotBlobs()['red']
        self.assertGreater(moved.count, 2000)
        self.assertGreater(moved.centerX - origin.centerX, 70)
        self.assertLess(moved.centerX - origin.centerX, 170)
        self.assertAlmostEqual(moved.centerY, origin.centerY, delta=8)

        # The scale is applied before the translation: the splat has the same center, and four
        # times the area.
        xformable.AddScaleOp().Set(Gf.Vec3f(2.0, 2.0, 2.0))
        scaled = self._snapshotBlobs()['red']
        self.assertAlmostEqual(scaled.centerX, moved.centerX, delta=8)
        self.assertAlmostEqual(scaled.centerY, moved.centerY, delta=8)
        self.assertGreater(scaled.count, 3.2 * moved.count)
        self.assertLess(scaled.count, 4.8 * moved.count)

    def testCameraCloseToSurface(self):
        """
        The camera is close to a floor of flat splats, which are thin along Y, and looks forward
        and slightly down: the horizon is above the center of the view, so the top of the view
        must stay empty. A splat that is close to the camera must not grow over the whole view:
        its projected ellipse is computed at its center, which is a bad approximation when the
        splat is large compared to its distance to the camera.
        """
        columns = 40
        positions = [(-3 + 6.0 * i / (columns - 1), 0.0, -3 + 6.0 * j / (columns - 1))
                     for j in range(columns) for i in range(columns)]
        count = len(positions)
        stage = self._createStage()
        self._defineSplats(
            stage,
            positions=positions,
            scales=[(0.05, 0.002, 0.05)] * count,
            opacities=[1.0] * count,
            sh=shCoefficients([GREEN] * count))

        # The strip at the top of the view is more than 10 degrees above the horizon.
        topStrip = (SIDE_MARGIN, 0, SNAPSHOT_WIDTH - SIDE_MARGIN, 60)
        for height in (1.0, 0.4, 0.2, 0.1):
            cmds.setAttr('persp.translate', 0, height, 2.0, type='float3')
            cmds.setAttr('persp.rotate', -10, 0, 0, type='float3')
            blobs = self._snapshotBlobs(box=topStrip)
            self.assertEqual(
                blobs['all'].count, 0,
                'camera at height %s: %d pixels above the horizon' % (height, blobs['all'].count))

    def testManySplats(self):
        """
        More than 65536 (2 ** 16) splats are all drawn: 260 * 260 = 67600 splats in a grid.
        A splat is identified by its number, which is the primitive ID of the non-indexed draw
        and the index of its values in the streams. If the number was stored in 16 bits, the
        splats from number 65536 would wrap around to 0 and take the data of the first splats.
        The first 65536 splats (the bottom rows of the grid) are red and the last 2064 (the top
        rows) are green, so with a wrap there would be no green.
        """
        columns = rows = 260
        positions = [(-2.4 + 4.8 * column / (columns - 1), -2.0 + 4.0 * row / (rows - 1), 0.0)
                     for row in range(rows) for column in range(columns)]
        count = len(positions)
        colors = [RED] * 65536 + [GREEN] * (count - 65536)
        stage = self._createStage()
        self._defineSplats(
            stage,
            positions=positions,
            scales=[(0.01, 0.01, 0.01)] * count,
            opacities=[1.0] * count,
            sh=shCoefficients(colors))

        blobs = self._snapshotBlobs()

        red, green = blobs['red'], blobs['green']
        self.assertGreater(red.count, 40000, 'red pixels')
        self.assertGreater(green.count, 2000, 'green pixels')
        self.assertLess(green.centerY, red.centerY - 100)
        self.assertLess(green.height, 40)
        self.assertLess(blobs['other'].count, 0.1 * blobs['all'].count)


if __name__ == '__main__':
    fixturesUtils.runTests(globals())
