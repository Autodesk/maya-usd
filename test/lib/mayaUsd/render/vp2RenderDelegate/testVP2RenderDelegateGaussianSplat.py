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
from maya.api import OpenMaya
from maya.api import OpenMayaRender
import mayaUsd.lib as mayaUsdLib

from pxr import Gf, Sdf, Usd, UsdGeom, Vt

try:
    from pxr import UsdVol
except ImportError:
    UsdVol = None

from PySide6 import QtGui

import ufe

import math
import os
import shutil
import tempfile
import unittest

SPLAT_SCHEMA_NAME = 'ParticleField3DGaussianSplat'

# The customData key of the draw mode of a splat prim.
DRAW_MODE_KEY = 'AdskMayaGSplats:drawMode'

# The customData key of the radiance quality of a splat prim.
RADIANCE_QUALITY_KEY = 'AdskMayaGSplats:radianceQuality'

# The customData key of the density of a splat prim: the percentage of its splats to draw.
DENSITY_KEY = 'AdskMayaGSplats:density'

# An extent that contains the splats of _defineRgbRow, and is not much taller than they are: the top
# and bottom edges of its box are clear of the splats (see _boxEdgePixels).
BOX_EXTENT = ((-2.2, -1.2, -1.0), (2.2, 1.2, 1.0))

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

# The size of a point, in pixels, and the size of a point in the snapshots: the width and height,
# and the number of pixels (a point of 2 pixels covers 2 * 2 pixels, a little more or less when it
# is not aligned with the pixel grid).
POINT_SIZE = 2
DISC_SIZE = (1, 4)
DISC_PIXELS = (2, 12)

# About how many pixels one unit is at the origin, when the camera is CAMERA_DISTANCE away.
PIXELS_PER_UNIT = 115

# A connected set of fewer pixels than this is noise, not a disc.
MIN_DISC_PIXELS = 2

# The radius, in pixels, around the center of a splat where its speckle is measured.
SPLAT_CENTER_RADIUS = 4

# A pixel is red, green or blue when that channel is above the other two by more than this.
DOMINANCE = 60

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

# The colors of the SH test splat seen from the default camera, along -z, drawn with the SH up to
# each degree: each band changes the color of the previous degree.
YELLOW = (1.0, 1.0, 0.0)
SH_VIEW_COLORS = {0: RED, 1: GREEN, 2: BLUE, 3: YELLOW}

# The SH degree that each radiance quality draws at most.
QUALITY_DEGREES = {'static': 0, 'low': 1, 'med': 2, 'high': 3}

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
    gives its color: the others are zero, so the color is the same from every direction.
    """
    stride = (degree + 1) ** 2
    coefficients = []
    for rgb in colors:
        coefficients.append(tuple((c - 0.5) / SH_C0 for c in rgb))
        coefficients.extend([(0.0, 0.0, 0.0)] * (stride - 1))
    return coefficients


def shViewCoefficients(degree=3, band3=(1.0, 1.0, -1.0)):
    """
    The SH coefficients, up to the degree, of a splat whose color seen along -z (from the default
    camera) is a different color at each degree: SH_VIEW_COLORS. Along -z the only basis functions
    that are not zero are the zonal ones, and band 1 along z is -SH_C1, the zonal function of band
    2 is 2 * SH_C2_ZONAL and the one of band 3 is -2 * SH_C3_ZONAL. Each band adds a change of
    color to the previous degree, before the clamp: red, then green, blue and yellow (band3 is the
    change of band 3). Seen along x, the band 1 term is zero: the color at degree 1 is red.
    """
    coefficients = [(0.0, 0.0, 0.0)] * ((degree + 1) ** 2)
    coefficients[0] = tuple((c - 0.5) / SH_C0 for c in RED)
    if degree >= 1:
        coefficients[2] = tuple(d / -SH_C1 for d in (-1.0, 1.0, 0.0))
    if degree >= 2:
        coefficients[6] = tuple(d / (2.0 * SH_C2_ZONAL) for d in (0.0, -1.0, 1.0))
    if degree >= 3:
        coefficients[12] = tuple(d / (-2.0 * SH_C3_ZONAL) for d in band3)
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


class Disc(object):
    """A connected set of covered pixels of a snapshot: its area, bounding box and centroid."""

    def __init__(self):
        self.count = 0
        self._sumX = 0
        self._sumY = 0
        self._minX = self._minY = float('inf')
        self._maxX = self._maxY = float('-inf')
        self.color = None

    def add(self, x, y):
        self.count += 1
        self._sumX += x
        self._sumY += y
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
        return self._maxX - self._minX + 1

    @property
    def height(self):
        return self._maxY - self._minY + 1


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
        panel = mayaUtils.activeModelPanel()
        self.addCleanup(
            cmds.modelEditor, panel, edit=True,
            displayAppearance=cmds.modelEditor(panel, query=True, displayAppearance=True),
            displayTextures=cmds.modelEditor(panel, query=True, displayTextures=True),
            wireframeOnShaded=cmds.modelEditor(panel, query=True, wireframeOnShaded=True))
        self._setDisplayStyle('smoothShaded')

        # Multisampling blends partly covered pixels; the tests count kept/dropped pixels.
        for attribute in ('multiSampleEnable', 'multiSampleCount'):
            name = 'hardwareRenderingGlobals.' + attribute
            self.addCleanup(cmds.setAttr, name, cmds.getAttr(name))
        self._setMultisample(None)

        self._snapshotCount = 0
        self._center = (SNAPSHOT_WIDTH // 2, SNAPSHOT_HEIGHT // 2)

    def _setMultisample(self, count):
        """Set the number of samples of the viewport, or turn multisampling off with None."""
        cmds.setAttr('hardwareRenderingGlobals.multiSampleEnable', count is not None)
        if count is not None:
            cmds.setAttr('hardwareRenderingGlobals.multiSampleCount', count)

    def _setDisplayStyle(self, appearance, textures=False, wireframeOnShaded=False):
        """
        Set the display style of the active viewport: its display appearance (wireframe,
        smoothShaded or boundingBox), textures and wireframe on shaded. The style is restored when
        the test ends.
        """
        cmds.modelEditor(mayaUtils.activeModelPanel(), edit=True, displayAppearance=appearance,
                         displayTextures=textures, wireframeOnShaded=wireframeOnShaded)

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

    def _defineSplats(self, stage, half=(), shDegree=0, path='/Splat', **inputs):
        """
        Define a splat prim, with the given inputs (see SPLAT_INPUTS). The inputs that are not
        given are not authored. The inputs named in half are authored in half precision. The SH
        degree is authored with the SH coefficients, unless it is None: the schema fallback of 3
        then applies.
        """
        prim = stage.DefinePrim(path, SPLAT_SCHEMA_NAME)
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

    def _setExtent(self, prim, extent):
        lo, hi = extent
        self.assertTrue(prim.GetAttribute('extent').Set(Vt.Vec3fArray([Gf.Vec3f(*lo), Gf.Vec3f(*hi)])))

    def _setDrawMode(self, prim, mode):
        """Author the draw mode customData of the prim, in the session layer, from a script."""
        stage = prim.GetStage()
        with Usd.EditContext(stage, stage.GetSessionLayer()):
            prim.SetCustomDataByKey(DRAW_MODE_KEY, mode)

    def _defineColoredSplat(self, stage, path, x, color):
        """Define a prim with one splat of the given color at x, on the X axis."""
        return self._defineSplats(
            stage,
            path=path,
            positions=[(x, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)],
            opacities=[1.0],
            sh=shCoefficients([color]))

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

    def _takeSnapshot(self):
        """Snapshot the view, keep it as the last snapshot and return it."""
        self._snapshotCount += 1
        path = os.path.join(
            os.path.abspath('.'), '%s_%d.png' % (self._testMethodName, self._snapshotCount))
        # The snapshot sets attributes and options. Keep that out of the undo queue, so that an
        # undo after a snapshot undoes the last edit of the test and not the snapshot.
        cmds.undoInfo(stateWithoutFlush=False)
        try:
            imageUtils.snapshot(path, width=SNAPSHOT_WIDTH, height=SNAPSHOT_HEIGHT)
        finally:
            cmds.undoInfo(stateWithoutFlush=True)
        image = QtGui.QImage(path)
        self.assertFalse(image.isNull())
        self._image = image
        self._center = (image.width() // 2, image.height() // 2)
        return image

    def _isCovered(self, image):
        """
        A function telling if a pixel of the image is drawn. The background of a snapshot is
        transparent, and the splats are opaque: the alpha tells them apart even when a splat has
        the color of the background.
        """
        background = image.pixel(0, 0)
        backgroundAlpha = (background >> 24) & 255
        backgroundRgb = ((background >> 16) & 255, (background >> 8) & 255, background & 255)

        def isCovered(pixel):
            rgb = ((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255)
            return not ((pixel >> 24) & 255 == backgroundAlpha and max(
                abs(c - b) for c, b in zip(rgb, backgroundRgb)) < COVERED_THRESHOLD)
        return isCovered

    def _snapshotBlobs(self, box=None, step=STEP):
        """
        Snapshot the view and classify the pixels of the box (left, top, right, bottom, by
        default the snapshot without its side margins). The pixels that are not the background
        are in the blob 'all' (the pixels with another alpha or another color than the
        background) and in the blob of their color: 'red', 'green', 'blue' or 'other'.
        """
        image = self._takeSnapshot()

        left, top, right, bottom = box or (
            SIDE_MARGIN, 0, image.width() - SIDE_MARGIN, image.height())
        isCovered = self._isCovered(image)

        blobs = dict((name, Blob()) for name in ('all', 'red', 'green', 'blue', 'other'))
        for y in range(top, bottom, step):
            for x in range(left, right, step):
                pixel = image.pixel(x, y)
                if not isCovered(pixel):
                    continue
                rgb = ((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255)
                blobs['all'].add(x, y)
                blobs[dominantColor(*rgb)].add(x, y)
        return blobs

    def _snapshotDiscs(self, box=None):
        """
        Snapshot the view and return the connected sets of drawn pixels of the box (by default
        the snapshot without its side margins), from left to right. Each has the rgb color
        (0 to 255) of its pixel at its centroid. Sets of fewer than MIN_DISC_PIXELS pixels are
        ignored.
        """
        image = self._takeSnapshot()

        left, top, right, bottom = box or (
            SIDE_MARGIN, 0, image.width() - SIDE_MARGIN, image.height())
        isCovered = self._isCovered(image)

        covered = set((x, y) for y in range(top, bottom) for x in range(left, right)
                      if isCovered(image.pixel(x, y)))
        discs = []
        while covered:
            stack = [covered.pop()]
            disc = Disc()
            while stack:
                x, y = stack.pop()
                disc.add(x, y)
                for neighbour in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)):
                    if neighbour in covered:
                        covered.remove(neighbour)
                        stack.append(neighbour)
            if disc.count >= MIN_DISC_PIXELS:
                pixel = image.pixel(int(round(disc.centerX)), int(round(disc.centerY)))
                disc.color = ((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255)
                discs.append(disc)
        return sorted(discs, key=lambda disc: disc.centerX)

    def _assertDiscs(self, discs, count):
        """Assert that there are count discs, with the size of a point."""
        self.assertEqual(len(discs), count, [(d.centerX, d.centerY, d.width, d.height, d.count)
                                              for d in discs])
        for disc in discs:
            self._assertDisc(disc)

    def _assertDisc(self, disc):
        """Assert that the disc is square, with the size of a point."""
        info = (disc.centerX, disc.centerY, disc.width, disc.height, disc.count)
        for size in (disc.width, disc.height):
            self.assertGreaterEqual(size, DISC_SIZE[0], info)
            self.assertLessEqual(size, DISC_SIZE[1], info)
        self.assertLessEqual(abs(disc.width - disc.height), 2, info)
        self.assertGreaterEqual(disc.count, DISC_PIXELS[0], info)
        self.assertLessEqual(disc.count, DISC_PIXELS[1], info)

    def _pixelOf(self, x, y):
        """About the pixel of the snapshot of the point (x, y, 0), with the default camera."""
        return (SNAPSHOT_WIDTH // 2 + PIXELS_PER_UNIT * x, SNAPSHOT_HEIGHT // 2 - PIXELS_PER_UNIT * y)

    def _assertDiscsAt(self, discs, points, delta=12):
        """Assert that the discs, from left to right, are at the points (x, y, 0), by x."""
        self.assertEqual(len(discs), len(points))
        for disc, point in zip(discs, sorted(points)):
            expectedX, expectedY = self._pixelOf(point[0], point[1])
            self.assertAlmostEqual(disc.centerX, expectedX, delta=delta, msg=str(point))
            self.assertAlmostEqual(disc.centerY, expectedY, delta=delta, msg=str(point))

    def _centerCoverage(self, centers, radius):
        """
        The fraction of the pixels of the last snapshot within radius pixels of each center
        (x, y) that are drawn.
        """
        image = self._image
        isCovered = self._isCovered(image)
        fractions = []
        for cx, cy in centers:
            pixels = [image.pixel(cx + dx, cy + dy)
                      for dx in range(-radius, radius + 1)
                      for dy in range(-radius, radius + 1)
                      if dx * dx + dy * dy <= radius ** 2]
            fractions.append(sum(1 for p in pixels if isCovered(p)) / float(len(pixels)))
        return fractions

    def _ringAlpha(self, sigmas):
        """
        The mean alpha, and the fraction of partly covered pixels (alpha neither 0 nor 1), of the
        last snapshot's pixels at the given distance from its center, in sigmas of a unit scale
        splat.
        """
        image = self._image
        self.assertTrue(image.hasAlphaChannel())
        cx, cy = self._center
        inner = (sigmas - 0.05) * PIXELS_PER_UNIT
        outer = (sigmas + 0.05) * PIXELS_PER_UNIT
        total = partial = count = 0
        for y in range(int(cy - outer), int(cy + outer) + 1):
            for x in range(int(cx - outer), int(cx + outer) + 1):
                if not inner ** 2 <= (x - cx) ** 2 + (y - cy) ** 2 <= outer ** 2:
                    continue
                alpha = ((image.pixel(x, y) >> 24) & 255) / 255.0
                total += alpha
                partial += 0.0 < alpha < 1.0
                count += 1
        self.assertGreater(count, 1000)
        return total / count, partial / float(count)

    def _boxEdgePixels(self):
        """
        The number of drawn pixels in the strips above and below the splats of _defineRgbRow, where
        the top and bottom edges of the box of BOX_EXTENT are: it is zero without the box.
        """
        cy = SNAPSHOT_HEIGHT // 2
        top = self._snapshotBlobs(
            box=(SIDE_MARGIN, cy - 180, SNAPSHOT_WIDTH - SIDE_MARGIN, cy - 105), step=1)
        bottom = self._snapshotBlobs(
            box=(SIDE_MARGIN, cy + 105, SNAPSHOT_WIDTH - SIDE_MARGIN, cy + 180), step=1)
        return top['all'].count + bottom['all'].count

    def _assertSplatsOnly(self):
        """Assert the splats of _defineRgbRow are drawn, and not the box of BOX_EXTENT."""
        self._assertRgbRow(self._snapshotBlobs())
        edges = self._boxEdgePixels()
        self.assertEqual(edges, 0, 'box pixels %d' % edges)

    def _assertBoxOnly(self):
        """Assert the box of BOX_EXTENT is drawn, and not the splats of _defineRgbRow."""
        blobs = self._snapshotBlobs()
        for name in ('red', 'green', 'blue'):
            self.assertEqual(blobs[name].count, 0, '%s pixels %d' % (name, blobs[name].count))
        edges = self._boxEdgePixels()
        self.assertGreater(edges, 100, 'box pixels %d' % edges)

    def _assertFallbackBox(self):
        """
        Assert that only the bounding box of the prim is drawn, as for invalid data: no splat and
        no point. The splats of the tests are within the middle of the view, which the edges of
        the box of BOX_EXTENT, or of the extent of _defineSplats, do not cross.
        """
        cx, cy = self._center
        middle = self._snapshotBlobs(box=(cx - 200, cy - 100, cx + 200, cy + 100), step=1)
        self.assertEqual(middle['all'].count, 0, 'pixels in the box %d' % middle['all'].count)
        blobs = self._snapshotBlobs(step=1)
        for name in ('red', 'green', 'blue'):
            self.assertEqual(blobs[name].count, 0, '%s pixels %d' % (name, blobs[name].count))
        self.assertGreater(blobs['all'].count, 100, 'box pixels %d' % blobs['all'].count)

    def _assertWarned(self, warnings, text, orText=None):
        """
        Assert that a warning about the bounding box fallback contains the text, or the other
        text: the scene index producer loses the type of an unsupported value, so the warning
        reports the missing values instead.
        """
        mayaUsdLib.DiagnosticDelegate.Flush()
        texts = (text,) if orText is None else (text, orText)
        self.assertTrue(
            any(t in m and 'drawn as a bounding box' in m for m in warnings for t in texts),
            warnings)

    def _assertDiscsOnly(self):
        """
        Assert the three discs of _defineRgbRow are drawn, in the default particle color, and
        neither the splats nor the box of BOX_EXTENT.
        """
        discs = self._snapshotDiscs()
        self._assertDiscs(discs, 3)
        self._assertDiscsAt(discs, [(-1.5, 0), (0, 0), (1.5, 0)])
        expected = self._particleColor()
        for disc in discs:
            for channel, (a, e) in enumerate(zip(disc.color, expected)):
                self.assertAlmostEqual(a, e * 255, delta=25, msg='channel %d of %s, expected %s' % (
                    channel, disc.color, expected))
        edges = self._boxEdgePixels()
        self.assertEqual(edges, 0, 'box pixels %d' % edges)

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

    def _assertGaussianFalloff(self):
        """
        An opaque unit scale splat has the opacity exp(-d^2 / 2) at d sigmas: 0.61 at 1, 0.14 at 2.
        Returns the fraction of partly covered pixels at 1 sigma.
        """
        stage = self._createStage()
        self._defineSplats(stage, positions=[(0.0, 0.0, 0.0)], sh=shCoefficients([RED]))
        self._takeSnapshot()

        alpha1, partial1 = self._ringAlpha(1.0)
        alpha2, _ = self._ringAlpha(2.0)
        self.assertAlmostEqual(alpha1, math.exp(-0.5), delta=0.12)
        self.assertAlmostEqual(alpha2, math.exp(-2.0), delta=0.08)
        return partial1

    def testOneSampleFollowsTheGaussianFalloff(self):
        """Without multisampling no pixel is partly covered."""
        self.assertEqual(self._assertGaussianFalloff(), 0.0)

    def testMultisampleAveragesTheNoise(self):
        """With multisampling the mean opacity is unchanged and most pixels are partial."""
        # The HLSL pixel stage has no per-sample coverage.
        if OpenMayaRender.MRenderer.drawAPI() == OpenMayaRender.MRenderer.kDirectX11:
            self.skipTest('Per-sample coverage is only in the GLSL pixel stage')
        self._setMultisample(8)
        self.assertGreater(self._assertGaussianFalloff(), 0.5)

    def testPositionsOnlyUsesDefaults(self):
        """
        Without scales, orientations and opacities, a splat has the defaults of the schema: a unit
        scale, no rotation and an opacity of 1.
        """
        stage = self._createStage()
        self._defineSplats(stage, positions=[(0.0, 0.0, 0.0)], sh=shCoefficients([RED]))

        blobs = self._snapshotBlobs()
        splat = blobs['all']

        # A splat of unit scale is a disk of about 2 * pi * 115 ** 2 = 83000 kept pixels, one
        # sigma is about 115 pixels. It is round, and centered.
        self.assertGreater(splat.count, 40000)
        self.assertLess(splat.count, 130000)
        self.assertAlmostEqual(splat.centerX, self._center[0], delta=8)
        self.assertAlmostEqual(splat.centerY, self._center[1], delta=8)
        self.assertGreater(splat.height, 250)
        self._assertCenterColor(RED)


    def testMissingCoefficientsDrawTheBoundingBox(self):
        """Splats without SH coefficients are not drawn: the bounding box is drawn instead."""
        stage = self._createStage()
        warnings = self._recordWarnings()
        self._defineSplats(
            stage, positions=[(0.0, 0.0, 0.0)], scales=[(0.5, 0.5, 0.5)], opacities=[1.0])

        self._assertFallbackBox()
        self._assertWarned(warnings, 'radiance:sphericalHarmonicsCoefficients is missing')


    def testColorsAppearAndDisappear(self):
        """
        The splats follow the SH coefficients of the prim: the bounding box without them, the
        splats with them, and the bounding box again when they are removed.
        """
        stage = self._createStage()
        prim = self._defineSplats(
            stage, positions=[(0.0, 0.0, 0.0)], scales=[(0.5, 0.5, 0.5)], opacities=[1.0])

        self._assertFallbackBox()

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
        self._assertFallbackBox()


    def testSphericalHarmonicsColors(self):
        """The first SH coefficient of each splat gives its color."""
        stage = self._createStage()
        self._defineRgbRow(stage)

        self._assertRgbRow(self._snapshotBlobs())

    def _testSphericalHarmonicsDegree(self, degree):
        """
        Splats with SH of the given degree have (degree + 1) ** 2 coefficients each. The first
        one gives the color, the others (the view dependent bands) are zero.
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
        """Coefficients for fewer splats than there are draw the bounding box."""
        stage = self._createStage()
        warnings = self._recordWarnings()
        self._defineSplats(
            stage,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 2,
            opacities=[1.0] * 2,
            sh=shCoefficients([RED]))

        self._assertFallbackBox()
        self._assertWarned(warnings, 'radiance:sphericalHarmonicsCoefficients has 1 values, 2 expected')


    def testSphericalHarmonicsDegreeMismatch(self):
        """
        The coefficients are for degree 0 and the authored degree is 1, which needs 4 times as
        many: they are too few, and the bounding box is drawn. The degree is never inferred from
        the number of coefficients.
        """
        stage = self._createStage()
        self._defineSplats(
            stage,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 2,
            opacities=[1.0] * 2,
            shDegree=1,
            sh=shCoefficients([RED, RED]))

        self._assertFallbackBox()

    def testOutOfRangeSHDegreeDrawsTheBoundingBox(self):
        """A SH degree outside [0, 3] draws the bounding box."""
        stage = self._createStage()
        warnings = self._recordWarnings()
        self._defineSplats(
            stage,
            positions=[(-1.4, 0.0, 0.0), (1.4, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)] * 2,
            opacities=[1.0] * 2,
            shDegree=4,
            sh=shCoefficients([RED, BLUE], degree=3) * 2)

        self._assertFallbackBox()
        self._assertWarned(warnings, 'radiance:sphericalHarmonicsDegree is 4')

    def _setUnsupportedType(self, prim, name, typeName, value):
        """
        Author an attribute of the prim with a type that its schema does not define, in the
        layer of the edit target.
        """
        layer = prim.GetStage().GetEditTarget().GetLayer()
        primSpec = layer.GetPrimAtPath(prim.GetPath())
        attrSpec = primSpec.properties.get(name)
        if attrSpec:
            primSpec.RemoveProperty(attrSpec)
        attrSpec = Sdf.AttributeSpec(primSpec, name, typeName)
        attrSpec.default = value

    def testUnsupportedSHDegreeTypeDrawsTheBoundingBox(self):
        """A SH degree that is not an int draws the bounding box."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._assertRgbRow(self._snapshotBlobs())

        warnings = self._recordWarnings()
        self._setUnsupportedType(
            prim, 'radiance:sphericalHarmonicsDegree', Sdf.ValueTypeNames.Float, 0.0)
        self._assertFallbackBox()
        self._assertWarned(
            warnings,
            'radiance:sphericalHarmonicsDegree has an unsupported type',
            'radiance:sphericalHarmonicsCoefficients has')

    def testUnsupportedOpacityTypeDrawsTheBoundingBox(self):
        """Opacities that are not floats or halves draw the bounding box."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._assertRgbRow(self._snapshotBlobs())

        warnings = self._recordWarnings()
        self._setUnsupportedType(
            prim, 'opacities', Sdf.ValueTypeNames.IntArray, Vt.IntArray([1, 1, 1]))
        self._assertFallbackBox()
        self._assertWarned(warnings, 'opacities has an unsupported type', 'opacities has 0 values')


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

    def testScalesTooFew(self):
        """
        Scales for fewer splats than there are draw the bounding box, and the splats are drawn
        again when the scales are fixed.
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

        warnings = self._recordWarnings()
        self._setSplatInput(prim, 'scales', [(0.25, 0.25, 0.25)])
        self._assertFallbackBox()
        self._assertWarned(warnings, 'scales has 1 values, 2 expected')

        self._setSplatInput(prim, 'scales', [(0.25, 0.25, 0.25)] * 2)
        blobs = self._snapshotBlobs()
        for name in ('red', 'blue'):
            self.assertGreater(blobs[name].count, 2000, name)

    def testOpacitiesSizeMismatch(self):
        """
        Opacities that are not for all the splats draw the bounding box.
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

        self._assertFallbackBox()

    def testOrientationsSizeMismatch(self):
        """
        Orientations that are not for all the splats draw the bounding box.
        """
        stage = self._createStage()
        prim = self._defineEllipses(stage, orientations=[ROTATE_90_Z] * 2)

        self._assertEllipses(self._snapshotBlobs(), vertical=True)

        self._setSplatInput(prim, 'orientations', [ROTATE_90_Z])

        self._assertFallbackBox()

    def testInvalidDataDrawsTheBoundingBox(self):
        """
        The splats are drawn only when every attribute is valid. Each attribute with too few
        values makes the prim draw its bounding box, and the splats are back when the attribute
        is fixed.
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
                self._assertFallbackBox()

                self._setSplatInput(prim, name, valid)
                blobs = self._snapshotBlobs()
                for color in ('red', 'blue'):
                    self.assertGreater(blobs[color].count, 2000, color)

    def testInvalidThenValidRestoresTheDrawMode(self):
        """
        In the splats mode, invalid data draws the bounding box, and valid data the splats again,
        with no edit of the draw mode.
        """
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)
        self._setDrawMode(prim, 'splats')
        self._assertSplatsOnly()

        self._setSplatInput(prim, 'scales', [(0.25, 0.25, 0.25)])
        self._assertFallbackBox()

        self._setSplatInput(prim, 'scales', [(0.25, 0.25, 0.25)] * 3)
        self._assertSplatsOnly()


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

    # Display style tests

    def test_TP_39_splats_follow_the_viewport(self):
        """
        A splat prim follows the viewport: in a shaded viewport it draws its splats, and no
        bounding box.
        """
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)

        self._assertSplatsOnly()

    def test_TP_40_unknown_draw_mode_follows_the_viewport(self):
        """
        A draw mode that is not one of the modes follows the viewport, as if it was unset: in a
        shaded viewport it draws the splats.
        """
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)
        self._setDrawMode(prim, 'sparkles')

        self._assertSplatsOnly()

        # An empty value is unset too.
        self._setDrawMode(prim, 'boundingBox')
        self._assertBoxOnly()
        self._setDrawMode(prim, '')
        self._assertSplatsOnly()

        # The mode that follows the viewport can be authored too.
        self._setDrawMode(prim, 'boundingBox')
        self._assertBoxOnly()
        self._setDrawMode(prim, 'followViewport')
        self._assertSplatsOnly()

    def test_TP_07_draw_mode_pick_in_attribute_editor_shows_next_frame(self):
        """
        A pick through the handler of the Attribute Editor control shows on the next frame, for
        the first pick (the customData is created) and for a later pick (its value changes).
        """
        from ufe_ae.usd.nodes.usdschemabase.parameterTable import GAUSSIAN_SPLAT_PARAMETERS
        from ufe_ae.usd.nodes.usdschemabase.parametersCustomControl import ParametersCustomControl

        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)
        control = ParametersCustomControl(prim, GAUSSIAN_SPLAT_PARAMETERS)

        self._assertSplatsOnly()

        control.onParameterChanged(DRAW_MODE_KEY, 'boundingBox')
        self.assertEqual(prim.GetCustomDataByKey(DRAW_MODE_KEY), 'boundingBox')
        self._assertBoxOnly()

        control.onParameterChanged(DRAW_MODE_KEY, 'splats')
        self.assertEqual(prim.GetCustomDataByKey(DRAW_MODE_KEY), 'splats')
        self._assertSplatsOnly()

        # This also covers the viewport half of TP-04 (undo) and TP-36 (redo): the picks are one
        # undo step each, and the viewport follows them on the next frame.
        cmds.undo()
        self._assertBoxOnly()
        cmds.undo()
        self._assertSplatsOnly()
        cmds.redo()
        self._assertBoxOnly()
        cmds.redo()
        self._assertSplatsOnly()

    def test_TP_08_draw_mode_authored_from_script_shows_next_frame(self):
        """A draw mode authored in the session layer from a script shows on the next frame."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)

        self._assertSplatsOnly()

        self._setDrawMode(prim, 'boundingBox')
        self.assertIsNotNone(stage.GetSessionLayer().GetPrimAtPath('/Splat'))
        self.assertIsNone(stage.GetRootLayer().GetPrimAtPath('/Splat').customData.get('AdskMayaGSplats'))
        self._assertBoxOnly()

        self._setDrawMode(prim, 'splats')
        self._assertSplatsOnly()

    def test_TP_09_gaussians_mode_draws_only_splats(self):
        """In Gaussians mode the splats are drawn, and no bounding box."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)
        self._setDrawMode(prim, 'splats')

        self._assertSplatsOnly()

    def test_TP_12_bounding_box_mode_draws_only_the_box(self):
        """In bounding box mode only the box is drawn, and no splats."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)
        self._setDrawMode(prim, 'boundingBox')

        self._assertBoxOnly()

    def test_TP_13_bounding_box_spans_the_authored_extent(self):
        """
        The box spans the authored extent in the local space of the prim: an extent 2 units wide
        and 1 unit tall, which is 1 unit to the right of the origin.
        """
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, ((0.0, -0.5, -0.5), (2.0, 0.5, 0.5)))
        self._setDrawMode(prim, 'boundingBox')

        box = self._snapshotBlobs(step=1)['all']

        # One unit is about 115 pixels at the origin, and the front face of the box is a bit
        # closer to the camera.
        self.assertGreater(box.count, 100)
        self.assertGreater(box.width, 215)
        self.assertLess(box.width, 285)
        self.assertGreater(box.height, 100)
        self.assertLess(box.height, 150)
        self.assertGreater(box.centerX - self._center[0], 85)
        self.assertLess(box.centerX - self._center[0], 150)
        self.assertAlmostEqual(box.centerY, self._center[1], delta=12)

    def test_TP_14_bounding_box_follows_the_prim_transform(self):
        """The box moves with the prim when its transform changes."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, ((-1.0, -0.5, -0.5), (1.0, 0.5, 0.5)))
        self._setDrawMode(prim, 'boundingBox')

        origin = self._snapshotBlobs(step=1)['all']
        self.assertGreater(origin.count, 100)
        self.assertAlmostEqual(origin.centerX, self._center[0], delta=12)

        # A move of 1 unit is about 115 pixels to the right.
        UsdGeom.Xformable(prim).AddTranslateOp().Set(Gf.Vec3d(1.0, 0.0, 0.0))
        moved = self._snapshotBlobs(step=1)['all']
        self.assertGreater(moved.count, 100)
        self.assertGreater(moved.centerX - origin.centerX, 70)
        self.assertLess(moved.centerX - origin.centerX, 170)
        self.assertAlmostEqual(moved.centerY, origin.centerY, delta=12)
        self.assertAlmostEqual(moved.width, origin.width, delta=12)

    def test_TP_23_draw_mode_change_keeps_the_other_prim_mode(self):
        """A draw mode change on one of two splat prims does not change the other one."""
        stage = self._createStage()
        left = self._defineColoredSplat(stage, '/Left', -1.5, RED)
        right = self._defineColoredSplat(stage, '/Right', 1.5, BLUE)

        blobs = self._snapshotBlobs()
        self.assertGreater(blobs['red'].count, 2000)
        self.assertGreater(blobs['blue'].count, 2000)

        self._setDrawMode(right, 'boundingBox')
        blobs = self._snapshotBlobs()
        self.assertGreater(blobs['red'].count, 2000, 'the left prim keeps its splats')
        self.assertEqual(blobs['blue'].count, 0, 'blue pixels %d' % blobs['blue'].count)

        # The other way round: the right prim keeps its mode when the left one changes.
        self._setDrawMode(left, 'boundingBox')
        self._setDrawMode(right, 'splats')
        blobs = self._snapshotBlobs()
        self.assertEqual(blobs['red'].count, 0, 'red pixels %d' % blobs['red'].count)
        self.assertGreater(blobs['blue'].count, 2000, 'the right prim shows its splats again')

    def test_TP_37_draw_mode_change_after_the_stage_is_replaced(self):
        """The draw mode of a prim of a new stage, set on the proxy shape, shows on the next frame."""
        directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, directory, True)
        newPath = os.path.join(directory, 'newStage.usda')
        newStage = Usd.Stage.CreateNew(newPath)
        UsdGeom.SetStageUpAxis(newStage, UsdGeom.Tokens.y)
        self._defineRgbRow(newStage)
        newStage.GetRootLayer().Save()
        del newStage

        proxyShape, stage = mayaUtils.createProxyAndStage()
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        # The first stage is drawn, so the proxy has a render delegate that the swap resets.
        self._defineColoredSplat(stage, '/Other', 0.0, GREEN)
        self.assertGreater(self._snapshotBlobs()['green'].count, 2000)

        cmds.setAttr('%s.filePath' % proxyShape, newPath, type='string')
        stage = mayaUsdLib.GetPrim(proxyShape).GetStage()
        prim = stage.GetPrimAtPath('/Splat')
        self.assertTrue(prim)
        self.assertFalse(stage.GetPrimAtPath('/Other'))
        self._setExtent(prim, BOX_EXTENT)

        self._assertSplatsOnly()

        self._setDrawMode(prim, 'boundingBox')
        self._assertBoxOnly()

    def test_TP_38_draw_mode_changes_in_one_change_block_show_next_frame(self):
        """Prims whose draw modes change in one change block all show their new mode."""
        stage = self._createStage()
        first = self._defineColoredSplat(stage, '/First', -1.8, RED)
        second = self._defineColoredSplat(stage, '/Second', 0.0, GREEN)
        third = self._defineColoredSplat(stage, '/Third', 1.8, BLUE)
        self._setDrawMode(first, 'boundingBox')
        self._setDrawMode(third, 'boundingBox')

        blobs = self._snapshotBlobs()
        self.assertEqual(blobs['red'].count, 0)
        self.assertGreater(blobs['green'].count, 2000)
        self.assertEqual(blobs['blue'].count, 0)

        with Sdf.ChangeBlock():
            self._setDrawMode(first, 'splats')
            self._setDrawMode(second, 'boundingBox')
            self._setDrawMode(third, 'splats')

        blobs = self._snapshotBlobs()
        self.assertGreater(blobs['red'].count, 2000)
        self.assertEqual(blobs['green'].count, 0)
        self.assertGreater(blobs['blue'].count, 2000)

    def testDrawModeEditAfterResyncShowsNextFrame(self):
        """
        A draw mode removed by a resync, then authored again with the same value, shows on the
        next frame: the resync does not leave a stale value that hides the new edit.
        """
        stage = self._createStage()
        self._defineRgbRow(stage)
        self._setExtent(stage.GetPrimAtPath('/Splat'), BOX_EXTENT)

        # The prim specs exist before the draw mode edits, so these are info-only changes, the
        # ones the listener caches, rather than resyncs.
        sublayer = Sdf.Layer.CreateAnonymous()
        Sdf.CreatePrimInLayer(sublayer, '/Splat')
        Sdf.CreatePrimInLayer(stage.GetSessionLayer(), '/Splat')
        stage.GetRootLayer().subLayerPaths.append(sublayer.identifier)
        self._assertSplatsOnly()

        with Usd.EditContext(stage, sublayer):
            stage.GetPrimAtPath('/Splat').SetCustomDataByKey(DRAW_MODE_KEY, 'boundingBox')
        self._assertBoxOnly()

        # Removing the sublayer resyncs the stage: the prim follows the viewport again.
        stage.GetRootLayer().subLayerPaths.remove(sublayer.identifier)
        self._assertSplatsOnly()

        self._setDrawMode(stage.GetPrimAtPath('/Splat'), 'boundingBox')
        self._assertBoxOnly()

    # Points helpers

    def _definePoints(self, stage, mode='points', path='/Splat', **inputs):
        """
        Define a splat prim with the given inputs and draw mode, with a SH degree of 0 for the
        colors. The scales and the opacities default to values that draw the splats.
        """
        count = len(inputs['positions'])
        inputs.setdefault('scales', [(0.25, 0.25, 0.25)] * count)
        inputs.setdefault('opacities', [1.0] * count)
        prim = self._defineSplats(stage, path=path, **inputs)
        if mode is not None:
            self._setDrawMode(prim, mode)
        return prim

    def _definePointsRow(self, stage, mode='points', colors=(RED, GREEN, BLUE), xs=(-1.5, 0.0, 1.5)):
        """Define a prim with a colored splat at each x of the X axis, in the given draw mode."""
        return self._definePoints(
            stage,
            mode,
            positions=[(x, 0.0, 0.0) for x in xs],
            sh=shCoefficients(colors))

    def test_TP_10_points_mode_draws_a_point_per_splat_and_no_splats(self):
        """
        In points mode each splat is a point of 2 pixels, and no splat-sized blob is drawn. It
        checks that there is one point per splat and that the color stream binds (the points are
        red, green and blue).
        """
        stage = self._createStage()
        self._definePointsRow(stage)

        discs = self._snapshotDiscs()

        self._assertDiscs(discs, 3)
        self._assertDiscsAt(discs, [(-1.5, 0), (0, 0), (1.5, 0)])
        for disc, color in zip(discs, ('red', 'green', 'blue')):
            self.assertEqual(dominantColor(*disc.color), color, disc.color)

    def test_TP_11_gaussians_and_points_mode_draws_both(self):
        """
        In Gaussians and points mode the splats are drawn, and the points: a splat that is smaller
        than a point is still drawn with a point, and a large splat is still its own size.
        """
        stage = self._createStage()
        prim = self._definePoints(
            stage,
            'splats',
            positions=[(-1.5, 0.0, 0.0), (1.5, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25), (0.005, 0.005, 0.005)],
            sh=shCoefficients([RED, BLUE]))

        # Splats only: the large splat is drawn. The small one is about the size of a point.
        discs = self._snapshotDiscs()
        self.assertGreater(len([d for d in discs if d.width > 60]), 0, 'the large splat')

        self._setDrawMode(prim, 'splatsAndPoints')
        discs = self._snapshotDiscs()
        # The large splat is speckled, so it is not one connected set: it is measured by its blob.
        small = [d for d in discs if d.centerX > SNAPSHOT_WIDTH // 2]
        large = self._snapshotBlobs(box=(SIDE_MARGIN, 0, SNAPSHOT_WIDTH // 2, SNAPSHOT_HEIGHT))
        self.assertGreater(large['red'].count, 2000, 'the large splat is drawn')
        self.assertGreater(large['red'].width, 60)
        self.assertEqual(len(small), 1)
        self._assertDisc(small[0])
        self.assertEqual(dominantColor(*small[0].color), 'blue')

    def test_TP_24_points_mode_draws_each_disc_at_its_splat(self):
        """N splats give N discs, each centered on the projected position of its splat."""
        stage = self._createStage()
        points = [(-1.0, 0.5, 0.0), (-0.4, -0.8, 0.0), (0.0, 0.0, 0.0), (0.5, 0.8, 0.0),
                  (1.2, -0.5, 0.0)]
        self._definePoints(stage, positions=points, sh=shCoefficients([GREEN] * len(points)))

        discs = self._snapshotDiscs()

        self._assertDiscs(discs, len(points))
        self._assertDiscsAt(discs, points)

    def test_TP_25_points_keep_their_size_and_face_the_camera_when_it_orbits(self):
        """When the camera orbits the prim, the points keep their shape and size."""
        stage = self._createStage()
        self._definePointsRow(stage)

        # Around the Y axis, 60 degrees: the row is seen at an angle, so it is shorter.
        angle = math.radians(60)
        cmds.setAttr('persp.translate', CAMERA_DISTANCE * math.sin(angle), 0,
                     CAMERA_DISTANCE * math.cos(angle), type='float3')
        cmds.setAttr('persp.rotate', 0, 60, 0, type='float3')
        discs = self._snapshotDiscs()
        self._assertDiscs(discs, 3)
        spread = discs[2].centerX - discs[0].centerX
        self.assertGreater(spread, 2 * PIXELS_PER_UNIT * 1.5 * 0.5 * 0.8)
        self.assertLess(spread, 2 * PIXELS_PER_UNIT * 1.5 * 0.5 * 1.25)

        # Around the X axis, 40 degrees above the prim: the row is not shorter.
        angle = math.radians(40)
        cmds.setAttr('persp.translate', 0, CAMERA_DISTANCE * math.sin(angle),
                     CAMERA_DISTANCE * math.cos(angle), type='float3')
        cmds.setAttr('persp.rotate', -40, 0, 0, type='float3')
        discs = self._snapshotDiscs()
        self._assertDiscs(discs, 3)
        self._assertDiscsAt(discs, [(-1.5, 0), (0, 0), (1.5, 0)], delta=14)

    def test_TP_26_points_keep_their_pixel_radius_when_the_camera_dollies(self):
        """The discs have the same size in pixels near, far, and in between."""
        stage = self._createStage()
        self._definePointsRow(stage, xs=(-0.5, 0.0, 0.5))

        spreads = []
        for distance in (4.0, 8.0, 16.0):
            cmds.setAttr('persp.translate', 0, 0, distance, type='float3')
            discs = self._snapshotDiscs()
            self._assertDiscs(discs, 3)
            self.assertAlmostEqual(discs[0].width, discs[1].width, delta=2)
            self.assertAlmostEqual(discs[1].width, discs[2].width, delta=2)
            spreads.append(discs[2].centerX - discs[0].centerX)

        # The positions follow the distance, not the size of the discs.
        self.assertGreater(spreads[0], 1.6 * spreads[1])
        self.assertGreater(spreads[1], 1.6 * spreads[2])

    def test_TP_27_large_and_small_splats_give_discs_of_the_same_size(self):
        """Splats of very different scales have discs of the same size in pixels."""
        stage = self._createStage()
        self._definePoints(
            stage,
            positions=[(-1.0, 0.0, 0.0), (1.0, 0.0, 0.0)],
            scales=[(0.5, 0.5, 0.5), (0.01, 0.01, 0.01)],
            sh=shCoefficients([RED, RED]))

        discs = self._snapshotDiscs()

        self._assertDiscs(discs, 2)
        self.assertAlmostEqual(discs[0].width, discs[1].width, delta=2)
        self.assertAlmostEqual(discs[0].height, discs[1].height, delta=2)
        self.assertAlmostEqual(discs[0].count, discs[1].count, delta=12)

    def test_TP_28_discs_have_the_base_color_of_their_splat(self):
        """The disc of a splat is drawn with its zeroth-order color."""
        stage = self._createStage()
        mixed = (0.8, 0.4, 0.1)
        self._definePointsRow(stage, colors=(RED, mixed, BLUE))

        discs = self._snapshotDiscs()

        self._assertDiscs(discs, 3)
        self.assertEqual(dominantColor(*discs[0].color), 'red')
        self.assertEqual(dominantColor(*discs[2].color), 'blue')
        self._assertCenterColor(mixed)

    def test_TP_29_disc_of_a_transparent_splat_is_opaque(self):
        """The opacity of a splat is ignored: a splat that is nearly invisible has a solid disc."""
        stage = self._createStage()
        self._definePoints(
            stage,
            positions=[(0.0, 0.0, 0.0)],
            opacities=[0.01],
            sh=shCoefficients([RED]))

        discs = self._snapshotDiscs()

        self._assertDiscs(discs, 1)
        self._assertCenterColor(RED)

    def test_TP_30_points_mode_draws_the_bounding_box_when_the_data_is_invalid(self):
        """
        A prim whose data is invalid (here, too few scales) draws its bounding box in the points
        mode, and no disc.
        """
        stage = self._createStage()
        self._definePoints(
            stage,
            positions=[(-1.0, 0.0, 0.0), (0.0, 0.0, 0.0), (1.0, 0.0, 0.0)],
            scales=[(0.25, 0.25, 0.25)],
            sh=shCoefficients([RED, GREEN, BLUE]))

        self._assertFallbackBox()


    def test_TP_31_discs_follow_the_positions_when_they_are_edited(self):
        """The discs move to the new positions of the splats on the next frame."""
        stage = self._createStage()
        prim = self._definePointsRow(stage)
        self._assertDiscsAt(self._snapshotDiscs(), [(-1.5, 0), (0, 0), (1.5, 0)])

        moved = [(-1.0, 0.8, 0.0), (0.3, -0.7, 0.0), (1.2, 0.5, 0.0)]
        self._setSplatInput(prim, 'positions', moved)

        discs = self._snapshotDiscs()
        self._assertDiscs(discs, 3)
        self._assertDiscsAt(discs, moved)
        # The colors stay with their splats.
        for disc, color in zip(discs, ('red', 'green', 'blue')):
            self.assertEqual(dominantColor(*disc.color), color)

    def test_TP_32_discs_follow_the_prim_when_it_is_moved(self):
        """The discs move with the transform of the prim."""
        stage = self._createStage()
        prim = self._definePointsRow(stage, xs=(-1.0, 0.0, 1.0))
        origin = self._snapshotDiscs()
        self._assertDiscsAt(origin, [(-1, 0), (0, 0), (1, 0)])

        UsdGeom.Xformable(prim).AddTranslateOp().Set(Gf.Vec3d(0.6, 0.5, 0.0))

        discs = self._snapshotDiscs()
        self._assertDiscs(discs, 3)
        self._assertDiscsAt(discs, [(-0.4, 0.5), (0.6, 0.5), (1.6, 0.5)])

    def test_TP_33_splats_and_points_are_drawn_together_each_disc_at_its_splat(self):
        """
        With half opaque splats, the splats are speckled and the discs are solid: the center of
        each splat is solid in Gaussians and points mode, and not in Gaussians mode, and the splats
        have the same size in both modes.
        """
        stage = self._createStage()
        xs = (-1.5, 0.0, 1.5)
        prim = self._definePoints(
            stage,
            'splats',
            positions=[(x, 0.0, 0.0) for x in xs],
            opacities=[0.5] * 3,
            sh=shCoefficients([RED, GREEN, BLUE]))

        # The centers of the discs, as measured in points mode.
        self._setDrawMode(prim, 'points')
        centers = [(int(round(d.centerX)), int(round(d.centerY))) for d in self._snapshotDiscs()]
        self.assertEqual(len(centers), 3)

        self._setDrawMode(prim, 'splats')
        splats = self._snapshotBlobs(step=1)['all']
        for fraction in self._centerCoverage(centers, SPLAT_CENTER_RADIUS):
            self.assertLess(fraction, 0.9)

        self._setDrawMode(prim, 'splatsAndPoints')
        both = self._snapshotBlobs(step=1)['all']
        # A point is only a few pixels: its center pixel is the one that is solid.
        for fraction in self._centerCoverage(centers, 0):
            self.assertEqual(fraction, 1.0)
        self.assertAlmostEqual(both.count, splats.count, delta=0.1 * splats.count)

    def test_TP_34_points_are_drawn_again_when_the_mode_returns_to_points(self):
        """Leaving points mode and coming back draws the discs again, with their colors."""
        stage = self._createStage()
        prim = self._definePointsRow(stage)
        first = self._snapshotDiscs()
        self._assertDiscs(first, 3)

        self._setDrawMode(prim, 'splats')
        blobs = self._snapshotBlobs()
        for name in ('red', 'green', 'blue'):
            self.assertGreater(blobs[name].count, 2000, name)

        self._setDrawMode(prim, 'points')
        again = self._snapshotDiscs()
        self._assertDiscs(again, 3)
        for before, after, color in zip(first, again, ('red', 'green', 'blue')):
            self.assertAlmostEqual(before.centerX, after.centerX, delta=1)
            self.assertAlmostEqual(before.centerY, after.centerY, delta=1)
            self.assertEqual(dominantColor(*after.color), color)

    def test_TP_35_switching_to_points_shows_the_positions_changed_while_hidden(self):
        """Splat positions edited while the mode is splats show in points mode afterwards."""
        stage = self._createStage()
        prim = self._definePointsRow(stage, 'splats')
        self._snapshotBlobs()

        moved = [(-1.0, 0.8, 0.0), (0.3, -0.7, 0.0), (1.2, 0.5, 0.0)]
        self._setSplatInput(prim, 'positions', moved)
        self._snapshotBlobs()

        self._setDrawMode(prim, 'points')

        discs = self._snapshotDiscs()
        self._assertDiscs(discs, 3)
        self._assertDiscsAt(discs, moved)

    # Bounding box fallback tests

    def _defineBoxWithoutExtent(self, stage):
        """
        Define the splat prim of _defineRgbRow with no authored extent, in a viewport with the
        bounding box display style.
        """
        prim = self._defineRgbRow(stage)
        self.assertTrue(prim.GetAttribute('extent').Clear())
        self.assertFalse(prim.GetAttribute('extent').HasAuthoredValue())
        self._setDisplayStyle('boundingBox')
        return prim

    def test_TP_15_no_extent_draws_a_unit_box_at_the_local_origin(self):
        """Without an extent the box is 1 by 1 by 1, centered on the local origin of the prim."""
        stage = self._createStage()
        self._defineBoxWithoutExtent(stage)

        box = self._snapshotBlobs(step=1)['all']

        # One unit is about 115 pixels at the origin, and the front face of the box is a bit
        # closer to the camera.
        self.assertGreater(box.count, 100)
        self.assertGreater(box.width, 100)
        self.assertLess(box.width, 150)
        self.assertGreater(box.height, 100)
        self.assertLess(box.height, 150)
        self.assertAlmostEqual(box.centerX, self._center[0], delta=12)
        self.assertAlmostEqual(box.centerY, self._center[1], delta=12)

    def test_TP_16_no_extent_warning_is_not_repeated_per_frame(self):
        """The missing extent warning names the prim, and redraws do not repeat it."""
        # Write out the warnings of earlier tests first, so they are not counted.
        mayaUsdLib.DiagnosticDelegate.Flush()
        messages = []

        def onOutput(message, messageType, clientData):
            messages.append(message)

        callbackId = OpenMaya.MCommandMessage.addCommandOutputCallback(onOutput)
        self.addCleanup(OpenMaya.MMessage.removeCallback, callbackId)

        stage = self._createStage()
        self._defineBoxWithoutExtent(stage)

        def warningCount():
            # The diagnostic delegate batches the Tf warnings and writes them on idle: flush them.
            mayaUsdLib.DiagnosticDelegate.Flush()
            return len([m for m in messages if '/Splat' in m and 'extent' in m])

        self._snapshotBlobs()
        count = warningCount()
        self.assertGreaterEqual(count, 1, messages)

        # Many redraws, and moving the prim, do not repeat it: it is logged when the item is
        # updated, not once per frame.
        for _ in range(10):
            cmds.refresh(force=True)
        UsdGeom.Xformable(stage.GetPrimAtPath('/Splat')).AddTranslateOp().Set(Gf.Vec3d(0.5, 0.0, 0.0))
        for _ in range(10):
            cmds.refresh(force=True)
        self.assertEqual(warningCount(), count, messages)

    # Display-layer override tests

    def _addToDisplayLayer(self, prim):
        """Put the prim in a new display layer, and return the name of the layer."""
        cmds.select(clear=True)
        proxyShape = cmds.ls(type='mayaUsdProxyShapeBase', long=True)[0]
        layer = cmds.createDisplayLayer(name='splatLayer', empty=True, noRecurse=True)
        selection = OpenMaya.MSelectionList()
        selection.add(layer)
        displayLayer = OpenMaya.MFnDisplayLayer(selection.getDependNode(0))
        displayLayer.add('%s,%s' % (proxyShape, prim.GetPath()))
        return layer

    def _setupSplatsAndBox(self):
        """Return the prim of _defineRgbRow and the display layer holding it."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)
        return prim, self._addToDisplayLayer(prim)

    def test_TP_17_bounding_box_override_draws_only_the_box(self):
        """A display layer with the bounding box level of detail draws only the box, in any mode."""
        prim, layer = self._setupSplatsAndBox()
        self._assertSplatsOnly()

        cmds.setAttr('%s.levelOfDetail' % layer, 1)
        self._assertBoxOnly()

        for mode in ('splats', 'points', 'splatsAndPoints', 'boundingBox'):
            self._setDrawMode(prim, mode)
            self._assertBoxOnly()

    def test_TP_18_wireframe_override_draws_only_the_points(self):
        """
        A display layer with shading off (wireframe override) draws only the points in a shaded
        viewport, neither the splats nor the box.
        """
        prim, layer = self._setupSplatsAndBox()
        self._assertSplatsOnly()

        cmds.setAttr('%s.shading' % layer, False)
        self._assertDiscsOnly()

    def test_TP_18_wireframe_override_draws_nothing_in_explicit_modes(self):
        """
        A display layer with shading off (wireframe override) draws neither splats nor box, in the
        modes that do not follow the viewport.
        """
        prim, layer = self._setupSplatsAndBox()
        # The mode that follows the viewport draws the points, see TP_18 above and TP_45.
        self._setDrawMode(prim, 'splats')
        self._assertSplatsOnly()

        cmds.setAttr('%s.shading' % layer, False)
        self._assertNothingDrawn(self._snapshotBlobs())

        # Neither does the bounding box mode.
        self._setDrawMode(prim, 'boundingBox')
        self._assertNothingDrawn(self._snapshotBlobs())

    def test_TP_19_removed_override_draws_the_draw_mode_again(self):
        """When the override ends, the draw mode of the prim applies again."""
        prim, layer = self._setupSplatsAndBox()
        self._setDrawMode(prim, 'splats')

        # Bounding box override, then back to the splats mode.
        cmds.setAttr('%s.levelOfDetail' % layer, 1)
        self._assertBoxOnly()
        cmds.setAttr('%s.levelOfDetail' % layer, 0)
        self._assertSplatsOnly()

        # Wireframe override, then back to the splats mode.
        cmds.setAttr('%s.shading' % layer, False)
        self._assertNothingDrawn(self._snapshotBlobs())
        cmds.setAttr('%s.shading' % layer, True)
        self._assertSplatsOnly()

        # The box draws again in bounding box mode after each override.
        self._setDrawMode(prim, 'boundingBox')
        self._assertBoxOnly()
        cmds.setAttr('%s.levelOfDetail' % layer, 1)
        self._assertBoxOnly()
        cmds.setAttr('%s.levelOfDetail' % layer, 0)
        self._assertBoxOnly()
        cmds.setAttr('%s.shading' % layer, False)
        self._assertNothingDrawn(self._snapshotBlobs())
        cmds.setAttr('%s.shading' % layer, True)
        self._assertBoxOnly()

    # Display styles

    def test_TP_49_draw_modes_ignore_the_display_style(self):
        """
        Each draw mode draws the same in smooth shaded, wireframe, bounding box and wireframe on
        shaded viewports: the splats are drawn once, not again in the wireframe of wireframe on
        shaded.
        """
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)

        styles = (('smoothShaded', False), ('wireframe', False), ('boundingBox', False),
                  ('smoothShaded', True))
        for mode in ('splats', 'points', 'splatsAndPoints', 'boundingBox'):
            self._setDrawMode(prim, mode)
            shadedCount = None
            for appearance, wireframeOnShaded in styles:
                self._setDisplayStyle(appearance, wireframeOnShaded=wireframeOnShaded)
                style = '%s mode in %s%s' % (
                    mode, appearance, ' with wireframe on shaded' if wireframeOnShaded else '')
                if mode == 'boundingBox':
                    self._assertBoxOnly()
                elif mode == 'points':
                    discs = self._snapshotDiscs()
                    self._assertDiscs(discs, 3)
                    self._assertDiscsAt(discs, [(-1.5, 0), (0, 0), (1.5, 0)])
                else:
                    self._assertSplatsOnly()
                    count = self._snapshotBlobs()['all'].count
                    if shadedCount is None:
                        shadedCount = count
                    self.assertAlmostEqual(count, shadedCount, delta=0.1 * shadedCount, msg=style)

    @unittest.skipIf(mayaUtils.mayaMajorVersion() < 2025,
                     'Render items can be excluded from the default material from Maya 2025')
    def test_TP_50_draw_modes_ignore_the_default_material(self):
        """
        With the default material the splats and the discs keep their own colors, in every draw
        mode: they are not drawn black with the default material.
        """
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)

        panel = mayaUtils.activeModelPanel()
        self.addCleanup(
            cmds.modelEditor, panel, edit=True,
            useDefaultMaterial=cmds.modelEditor(panel, query=True, useDefaultMaterial=True))
        cmds.modelEditor(panel, edit=True, useDefaultMaterial=True)

        for mode in ('splats', 'splatsAndPoints', 'followViewport'):
            self._setDrawMode(prim, mode)
            self._assertSplatsOnly()

        self._setDrawMode(prim, 'points')
        discs = self._snapshotDiscs()
        self._assertDiscs(discs, 3)
        for disc, color in zip(discs, ('red', 'green', 'blue')):
            self.assertEqual(dominantColor(*disc.color), color, disc.color)

    def test_TP_41_follow_viewport_shaded_and_textured_draw_only_splats(self):
        """In smooth shaded and textured viewports the splats are drawn, not the discs or box."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)

        self._setDisplayStyle('smoothShaded', textures=False)
        self._assertSplatsOnly()

        self._setDisplayStyle('smoothShaded', textures=True)
        self._assertSplatsOnly()

    def test_TP_42_follow_viewport_wireframe_draws_default_color_discs(self):
        """
        In a wireframe viewport a disc is drawn per splat, in the default particle color even
        though the splats have colors, and no splat nor box.
        """
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)

        # A prim already synced in a shaded viewport draws its points when the viewport switches.
        self._setDisplayStyle('smoothShaded')
        self._assertSplatsOnly()

        self._setDisplayStyle('wireframe')
        self._assertDiscsOnly()

    def test_TP_43_follow_viewport_bounding_box_style_draws_only_the_box(self):
        """In a viewport with the bounding box display style only the box is drawn."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)

        self._setDisplayStyle('boundingBox')
        self._assertBoxOnly()

    def test_TP_44_follow_viewport_wireframe_on_shaded_draws_splats_and_discs(self):
        """
        With wireframe on shaded the splats are drawn, and the discs over them: with half opaque
        splats the center of each splat is solid, and it is not when the discs are not drawn.
        """
        stage = self._createStage()
        xs = (-1.5, 0.0, 1.5)
        self._definePoints(
            stage,
            positions=[(x, 0.0, 0.0) for x in xs],
            opacities=[0.5] * 3,
            sh=shCoefficients([RED, GREEN, BLUE]))

        # The centers of the discs, as measured in a wireframe viewport.
        self._setDisplayStyle('wireframe')
        centers = [(int(round(d.centerX)), int(round(d.centerY))) for d in self._snapshotDiscs()]
        self.assertEqual(len(centers), 3)

        self._setDisplayStyle('smoothShaded')
        splats = self._snapshotBlobs(step=1)['all']
        for fraction in self._centerCoverage(centers, SPLAT_CENTER_RADIUS):
            self.assertLess(fraction, 0.9)

        self._setDisplayStyle('smoothShaded', wireframeOnShaded=True)
        both = self._snapshotBlobs(step=1)['all']
        # A point is only a few pixels: its center pixel is the one that is solid.
        for fraction in self._centerCoverage(centers, 0):
            self.assertEqual(fraction, 1.0)
        self.assertAlmostEqual(both.count, splats.count, delta=0.1 * splats.count)

    def test_TP_45_follow_viewport_shading_off_layer_draws_discs_and_no_splats(self):
        """
        A display layer with shading off draws the discs in a shaded viewport, and no splats. The
        splats are drawn again, and not the discs, when the override ends.
        """
        prim, layer = self._setupSplatsAndBox()
        self._assertSplatsOnly()

        cmds.setAttr('%s.shading' % layer, False)
        self._assertDiscsOnly()

        cmds.setAttr('%s.shading' % layer, True)
        self._assertSplatsOnly()

    def test_TP_46_follow_viewport_bounding_box_layer_draws_only_the_box(self):
        """A display layer with the bounding box level of detail draws only the box."""
        prim, layer = self._setupSplatsAndBox()
        self._assertSplatsOnly()

        cmds.setAttr('%s.levelOfDetail' % layer, 1)
        self._assertBoxOnly()

        cmds.setAttr('%s.levelOfDetail' % layer, 0)
        self._assertSplatsOnly()

    def test_TP_47_follow_viewport_discs_disappear_and_return_when_the_mode_changes(self):
        """
        In a wireframe viewport the discs give way to the splats in splats mode and return in the
        mode that follows the viewport: the points stream is built again when the mode returns.
        """
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)
        self._setDrawMode(prim, 'followViewport')
        self._setDisplayStyle('wireframe')
        self._assertDiscsOnly()

        self._setDrawMode(prim, 'splats')
        self._assertSplatsOnly()

        self._setDrawMode(prim, 'followViewport')
        self._assertDiscsOnly()

        # The box is drawn in its own style when the mode is the bounding box one, and not after.
        self._setDrawMode(prim, 'boundingBox')
        self._assertBoxOnly()
        self._setDrawMode(prim, 'followViewport')
        self._assertDiscsOnly()

    def test_TP_48_follow_viewport_discs_follow_the_edited_positions(self):
        """In a wireframe viewport the discs move to the new positions of the splats."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setDisplayStyle('wireframe')
        self._assertDiscsAt(self._snapshotDiscs(), [(-1.5, 0), (0, 0), (1.5, 0)])

        moved = [(-1.0, 0.8, 0.0), (0.3, -0.7, 0.0), (1.2, 0.5, 0.0)]
        self._setSplatInput(prim, 'positions', moved)

        discs = self._snapshotDiscs()
        self._assertDiscs(discs, 3)
        self._assertDiscsAt(discs, moved)

    # Spherical harmonics view-dependent color tests

    def _setRadianceQuality(self, prim, quality):
        """Author the radiance quality customData of the prim, in the session layer, from a script."""
        stage = prim.GetStage()
        with Usd.EditContext(stage, stage.GetSessionLayer()):
            prim.SetCustomDataByKey(RADIANCE_QUALITY_KEY, quality)

    def _defineSHSplat(self, stage, degree=3, quality=None):
        """
        Define a prim with one opaque splat at the origin, with the coefficients of
        shViewCoefficients up to the SH degree, which is also the authored one. Its radiance
        quality is authored unless it is None.
        """
        prim = self._defineSplats(
            stage,
            shDegree=degree,
            positions=[(0.0, 0.0, 0.0)],
            scales=[(0.5, 0.5, 0.5)],
            opacities=[1.0],
            sh=shViewCoefficients(degree))
        if quality is not None:
            self._setRadianceQuality(prim, quality)
        return prim

    def _assertSnapshotColor(self, expected):
        """Snapshot the view and assert that the splat at its center has the expected color."""
        self._takeSnapshot()
        self._assertCenterColor(expected)

    def _moveCamera(self, camera, translate, rotate):
        cmds.setAttr('%s.translate' % camera, *translate, type='float3')
        cmds.setAttr('%s.rotate' % camera, *rotate, type='float3')

    def _differentPixels(self, image, other):
        """The number of sampled pixels that differ between two snapshots of the same size."""
        self.assertEqual((image.width(), image.height()), (other.width(), other.height()))
        return sum(1 for y in range(0, image.height(), STEP) for x in range(0, image.width(), STEP)
                   if image.pixel(x, y) != other.pixel(x, y))

    def testRadianceQualitiesDrawDifferentColors(self):
        """
        On a splat with degree 3 SH, each radiance quality evaluates the SH up to its degree:
        static, low, med and high each give their own color.
        """
        stage = self._createStage()
        prim = self._defineSHSplat(stage)

        colors = {}
        for quality, degree in QUALITY_DEGREES.items():
            self._setRadianceQuality(prim, quality)
            self._assertSnapshotColor(SH_VIEW_COLORS[degree])
            colors[quality] = self._centerColor()

        # The colors differ from each other.
        qualities = sorted(colors)
        for i, quality in enumerate(qualities):
            for other in qualities[i + 1:]:
                difference = max(abs(a - b) for a, b in zip(colors[quality], colors[other]))
                self.assertGreater(difference, 150, '%s %s and %s %s' % (
                    quality, colors[quality], other, colors[other]))

    def testRadianceQualityIsLimitedByTheAuthoredDegree(self):
        """
        A prim with fewer SH bands than the radiance quality asks for is drawn with its highest
        degree: a degree 1 prim is drawn at degree 1 at high and med, and a degree 2 prim at
        degree 2 at high. A lower quality still lowers the degree.
        """
        stage = self._createStage()
        prim = self._defineSHSplat(stage, degree=1)

        self._assertSnapshotColor(SH_VIEW_COLORS[1])
        self._setRadianceQuality(prim, 'med')
        self._assertSnapshotColor(SH_VIEW_COLORS[1])
        self._setRadianceQuality(prim, 'static')
        self._assertSnapshotColor(SH_VIEW_COLORS[0])

        stage.RemovePrim('/Splat')
        prim = self._defineSHSplat(stage, degree=2, quality='high')
        self._assertSnapshotColor(SH_VIEW_COLORS[2])
        self._setRadianceQuality(prim, 'low')
        self._assertSnapshotColor(SH_VIEW_COLORS[1])

    def testRadianceQualityChangeShowsNextFrame(self):
        """
        A radiance quality change shows on the next frame, going up and down, and the SH texture
        is never stale: an edit of the coefficients at the same quality shows too.
        """
        stage = self._createStage()
        prim = self._defineSHSplat(stage)

        self._assertSnapshotColor(SH_VIEW_COLORS[3])
        for quality in ('low', 'high', 'med', 'static', 'high', 'med'):
            self._setRadianceQuality(prim, quality)
            self._assertSnapshotColor(SH_VIEW_COLORS[QUALITY_DEGREES[quality]])

        # A change of band 3 at high gives white instead of yellow.
        self._setRadianceQuality(prim, 'high')
        self._assertSnapshotColor(SH_VIEW_COLORS[3])
        self._setSplatInput(prim, 'sh', shViewCoefficients(band3=(1.0, 1.0, 0.0)))
        self._assertSnapshotColor((1.0, 1.0, 1.0))

        # The same edit at a quality that does not read band 3 changes nothing.
        self._setRadianceQuality(prim, 'med')
        self._assertSnapshotColor(SH_VIEW_COLORS[2])
        self._setSplatInput(prim, 'sh', shViewCoefficients())
        self._assertSnapshotColor(SH_VIEW_COLORS[2])
        self._setRadianceQuality(prim, 'high')
        self._assertSnapshotColor(SH_VIEW_COLORS[3])

    def testRadianceQualityUndoAndRedoOfAPick(self):
        """
        Undo and redo of radiance quality picks through the handler of the Attribute Editor
        control show the matching color on the next frame.
        """
        from ufe_ae.usd.nodes.usdschemabase.parameterTable import GAUSSIAN_SPLAT_PARAMETERS
        from ufe_ae.usd.nodes.usdschemabase.parametersCustomControl import ParametersCustomControl

        stage = self._createStage()
        prim = self._defineSHSplat(stage)
        control = ParametersCustomControl(prim, GAUSSIAN_SPLAT_PARAMETERS)

        self._assertSnapshotColor(SH_VIEW_COLORS[3])
        control.onParameterChanged(RADIANCE_QUALITY_KEY, 'low')
        self.assertEqual(prim.GetCustomDataByKey(RADIANCE_QUALITY_KEY), 'low')
        self._assertSnapshotColor(SH_VIEW_COLORS[1])
        control.onParameterChanged(RADIANCE_QUALITY_KEY, 'static')
        self._assertSnapshotColor(SH_VIEW_COLORS[0])

        cmds.undo()
        self._assertSnapshotColor(SH_VIEW_COLORS[1])
        cmds.undo()
        self._assertSnapshotColor(SH_VIEW_COLORS[3])
        cmds.redo()
        self._assertSnapshotColor(SH_VIEW_COLORS[1])
        cmds.redo()
        self._assertSnapshotColor(SH_VIEW_COLORS[0])

    def testMissingOrUnknownRadianceQualityDrawsHigh(self):
        """
        A prim with no radiance quality authored is drawn at high, as is a value that is not a
        quality, or an empty value.
        """
        stage = self._createStage()
        prim = self._defineSHSplat(stage)
        self.assertIsNone(prim.GetCustomDataByKey(RADIANCE_QUALITY_KEY))

        self._assertSnapshotColor(SH_VIEW_COLORS[3])
        for quality in ('ultra', '', 'High'):
            self._setRadianceQuality(prim, 'low')
            self._assertSnapshotColor(SH_VIEW_COLORS[1])
            self._setRadianceQuality(prim, quality)
            self._assertSnapshotColor(SH_VIEW_COLORS[3])

    def testStaticRadianceQualityMatchesTheSH0Image(self):
        """
        At static, a splat with degree 3 SH draws the same image as the same splat with only its
        SH0 coefficient, which has no view dependent color to evaluate.
        """
        stage = self._createStage()
        prim = self._defineSHSplat(stage, quality='static')
        static = self._takeSnapshot()
        self._assertCenterColor(SH_VIEW_COLORS[0])

        self._setSplatInput(prim, 'sh', shViewCoefficients(degree=0))
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsDegree').Set(0))
        self._setRadianceQuality(prim, 'high')
        sh0 = self._takeSnapshot()
        self._assertCenterColor(SH_VIEW_COLORS[0])

        self.assertEqual(self._differentPixels(static, sh0), 0)

    def test_TP_55_camera_move_recolors_the_splats(self):
        """
        The SH color depends on the direction from the camera to the splat: at degree 1, the splat
        is green seen along -z and red seen along -x, and green again when the camera comes back.
        At degree 0, it is red from both.
        """
        stage = self._createStage()
        prim = self._defineSHSplat(stage, degree=1)

        self._assertSnapshotColor(SH_VIEW_COLORS[1])
        self._moveCamera('persp', (CAMERA_DISTANCE, 0.0, 0.0), (0.0, 90.0, 0.0))
        self._assertSnapshotColor(RED)
        self._moveCamera('persp', (0.0, 0.0, CAMERA_DISTANCE), (0.0, 0.0, 0.0))
        self._assertSnapshotColor(SH_VIEW_COLORS[1])

        self._setSplatInput(prim, 'sh', shViewCoefficients(degree=0))
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsDegree').Set(0))
        self._assertSnapshotColor(RED)
        self._moveCamera('persp', (CAMERA_DISTANCE, 0.0, 0.0), (0.0, 90.0, 0.0))
        self._assertSnapshotColor(RED)

    def test_TP_56_two_viewports_show_their_own_view_dependent_color(self):
        """
        Two viewports with cameras along -z and -x draw the same splat in their own color, the
        one of their camera direction, frame after frame.
        """
        stage = self._createStage()
        self._defineSHSplat(stage, degree=1)

        mainPanel = mayaUtils.activeModelPanel()
        sideCamera = cmds.camera()[0]
        self._moveCamera(sideCamera, (CAMERA_DISTANCE, 0.0, 0.0), (0.0, 90.0, 0.0))

        # A second viewport, in its own window, that looks through the side camera.
        window = cmds.window(widthHeight=(SNAPSHOT_WIDTH, SNAPSHOT_HEIGHT))
        self.addCleanup(cmds.deleteUI, window)
        self.addCleanup(cmds.modelEditor, mainPanel, edit=True, activeView=True)
        cmds.paneLayout()
        sidePanel = cmds.modelPanel(menuBarVisible=False)
        cmds.modelEditor(sidePanel, edit=True, camera=sideCamera, grid=False,
                         displayAppearance='smoothShaded', rendererName='vp2Renderer')
        cmds.showWindow(window)

        for _ in range(2):
            cmds.refresh(force=True)
            cmds.modelEditor(mainPanel, edit=True, activeView=True)
            self.assertEqual(mayaUtils.activeModelPanel(), mainPanel)
            self._assertSnapshotColor(SH_VIEW_COLORS[1])
            cmds.modelEditor(sidePanel, edit=True, activeView=True)
            self.assertEqual(mayaUtils.activeModelPanel(), sidePanel)
            self._assertSnapshotColor(RED)

    def test_TP_61_half_precision_sh_coefficients_draw_view_dependent_color(self):
        """
        SH coefficients authored as half precision (VtVec3hArray) are packed into the SH texture
        like float ones: at each degree from 1 to 3 the splat draws the color of its degree.
        """
        stage = self._createStage()
        for degree in (1, 2, 3):
            if stage.GetPrimAtPath('/Splat'):
                stage.RemovePrim('/Splat')
            self._defineSplats(
                stage,
                half=('sh',),
                shDegree=degree,
                positions=[(0.0, 0.0, 0.0)],
                scales=[(0.5, 0.5, 0.5)],
                opacities=[1.0],
                sh=shViewCoefficients(degree))
            self._assertSnapshotColor(SH_VIEW_COLORS[degree])

    def test_sh_texture_applies_in_explicit_draw_modes(self):
        """
        The splats keep their view-dependent SH color in the draw modes that draw them, whatever
        the display style: at degree 1 the splat is green seen along -z and red seen along -x.
        """
        stage = self._createStage()
        prim = self._defineSHSplat(stage, degree=1)

        for mode in ('splats', 'followViewport'):
            self._setDrawMode(prim, mode)
            for appearance in ('smoothShaded', 'wireframe'):
                if mode == 'followViewport' and appearance == 'wireframe':
                    continue
                self._setDisplayStyle(appearance)
                with self.subTest(mode=mode, appearance=appearance):
                    self._moveCamera('persp', (0.0, 0.0, CAMERA_DISTANCE), (0.0, 0.0, 0.0))
                    self._assertSnapshotColor(SH_VIEW_COLORS[1])
                    self._moveCamera('persp', (CAMERA_DISTANCE, 0.0, 0.0), (0.0, 90.0, 0.0))
                    self._assertSnapshotColor(RED)

    # Selection highlight tests

    def _defineSelectionHighlightSplat(self, stage):
        """
        Define a red splat prim at the origin, with a unit box extent: its front face is about
        2 * 115 * 8 / 7 = 260 pixels wide. Return the box of the pixels around it, to be sampled
        one by one, as the lines of the box are thin.
        """
        prim = self._defineSplats(
            stage,
            positions=[(0.0, 0.0, 0.0)],
            scales=[(0.2, 0.2, 0.2)],
            opacities=[1.0],
            sh=shCoefficients([RED]))
        self._setExtent(prim, ((-1, -1, -1), (1, 1, 1)))
        centerX, centerY = self._center
        return (centerX - 180, centerY - 180, centerX + 180, centerY + 180)

    def _selectSplatPrim(self, shapePath):
        """Select the splat prim, which is the lead selection."""
        item = ufe.Hierarchy.createItem(ufe.PathString.path(shapePath + ',/Splat'))
        ufe.GlobalSelection.get().append(item)

    def _assertHighlightBox(self, box):
        """Assert the selection highlight box is drawn in the lead color, which is green."""
        green = self._snapshotBlobs(box=box, step=1)['green']
        self.assertGreater(green.count, 500, 'green pixels')
        self.assertGreater(green.width, 200)
        self.assertGreater(green.height, 200)
        self.assertAlmostEqual(green.centerX, self._center[0], delta=20)

    def testInvalidDataKeepsTheSelectionHighlight(self):
        """A selected prim whose data is invalid draws its selection highlight box."""
        shapePath, stage = mayaUtils.createProxyAndStage()
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        box = self._defineSelectionHighlightSplat(stage)
        prim = stage.GetPrimAtPath('/Splat')
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsCoefficients').Clear())

        self._selectSplatPrim(shapePath)
        self._assertHighlightBox(box)
        self.assertEqual(self._snapshotBlobs(box=box, step=1)['red'].count, 0, 'red pixels')

    def _assertNoHighlightBox(self, box):
        """Assert the selection highlight box is not drawn."""
        green = self._snapshotBlobs(box=box, step=1)['green']
        self.assertEqual(green.count, 0, 'green pixels %d' % green.count)

    def testSelectionHighlightBoundingBox(self):
        """
        A selected splat prim draws its bounding box in the lead color, which is green by
        default. The box is not drawn when the prim is not selected.
        """
        shapePath, stage = mayaUtils.createProxyAndStage()
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        box = self._defineSelectionHighlightSplat(stage)

        blobs = self._snapshotBlobs(box=box, step=1)
        self.assertGreater(blobs['red'].count, 1000, 'red pixels')
        self.assertEqual(blobs['green'].count, 0, 'green pixels %d' % blobs['green'].count)

        self._selectSplatPrim(shapePath)
        self._assertHighlightBox(box)
        self.assertGreater(self._snapshotBlobs(box=box, step=1)['red'].count, 1000, 'red pixels')

        ufe.GlobalSelection.get().clear()
        self._assertNoHighlightBox(box)

    def testSelectionHighlightBoundingBoxInEveryDisplayStyle(self):
        """
        The selection highlight box is drawn in the shaded, textured, wireframe, wireframe on
        shaded and bounding box display styles, and is not drawn once the prim is deselected.
        """
        shapePath, stage = mayaUtils.createProxyAndStage()
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        box = self._defineSelectionHighlightSplat(stage)
        self._selectSplatPrim(shapePath)

        styles = (
            ('smoothShaded', dict(textures=False)),
            ('smoothShaded', dict(textures=True)),
            ('wireframe', dict()),
            ('smoothShaded', dict(wireframeOnShaded=True)),
            ('boundingBox', dict()),
        )
        for appearance, options in styles:
            self._setDisplayStyle(appearance, **options)
            with self.subTest(appearance=appearance, **options):
                self._assertHighlightBox(box)

        ufe.GlobalSelection.get().clear()
        for appearance, options in styles:
            self._setDisplayStyle(appearance, **options)
            with self.subTest(deselected=True, appearance=appearance, **options):
                self._assertNoHighlightBox(box)

    def testSelectionHighlightBoundingBoxWithDisplayLayerOverrides(self):
        """
        The selection highlight box stays drawn while a display layer override (bounding box or
        shading off) starts and ends on the selected prim.
        """
        shapePath, stage = mayaUtils.createProxyAndStage()
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        box = self._defineSelectionHighlightSplat(stage)
        layer = self._addToDisplayLayer(stage.GetPrimAtPath('/Splat'))
        self._selectSplatPrim(shapePath)
        self._assertHighlightBox(box)

        for attribute, overrideValue, defaultValue in (
                ('levelOfDetail', 1, 0), ('shading', False, True)):
            cmds.setAttr('%s.%s' % (layer, attribute), overrideValue)
            with self.subTest(attribute=attribute, override=True):
                self._assertHighlightBox(box)
            cmds.setAttr('%s.%s' % (layer, attribute), defaultValue)
            with self.subTest(attribute=attribute, override=False):
                self._assertHighlightBox(box)

    def testNoSelectionHighlightBoundingBoxInTemplateOrReferenceLayer(self):
        """A selected prim in a template or reference display layer draws no highlight box."""
        shapePath, stage = mayaUtils.createProxyAndStage()
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        box = self._defineSelectionHighlightSplat(stage)
        layer = self._addToDisplayLayer(stage.GetPrimAtPath('/Splat'))
        self._selectSplatPrim(shapePath)
        self._assertHighlightBox(box)

        for displayType, name in ((1, 'template'), (2, 'reference')):
            cmds.setAttr('%s.displayType' % layer, displayType)
            with self.subTest(displayType=name):
                self._assertNoHighlightBox(box)

    def testSelectionHighlightBoundingBoxInEveryDrawMode(self):
        """
        A selected splat prim keeps its selection highlight box in every draw mode, and the box
        goes when the prim is deselected.
        """
        shapePath, stage = mayaUtils.createProxyAndStage()
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        box = self._defineSelectionHighlightSplat(stage)
        prim = stage.GetPrimAtPath('/Splat')
        self._selectSplatPrim(shapePath)

        modes = ('splats', 'points', 'splatsAndPoints', 'boundingBox', 'followViewport')
        for mode in modes:
            self._setDrawMode(prim, mode)
            with self.subTest(mode=mode):
                self._assertHighlightBox(box)

        ufe.GlobalSelection.get().clear()
        for mode in modes:
            self._setDrawMode(prim, mode)
            with self.subTest(deselected=True, mode=mode):
                self._assertNoHighlightBox(box)

    # Visibility, empty prims and other prims

    def _assertSameBlobs(self, expected, actual):
        """Assert that two snapshots have the same pixels (within a small noise)."""
        for name in expected:
            self.assertAlmostEqual(
                actual[name].count, expected[name].count,
                delta=0.005 * expected['all'].count + 16, msg=name)

    def _recordErrors(self):
        """Return the list that receives the Maya errors logged from now on."""
        mayaUsdLib.DiagnosticDelegate.Flush()
        messages = []

        def onOutput(message, messageType, clientData):
            if messageType == OpenMaya.MCommandMessage.kError:
                messages.append(message)

        callbackId = OpenMaya.MCommandMessage.addCommandOutputCallback(onOutput)
        self.addCleanup(OpenMaya.MMessage.removeCallback, callbackId)
        return messages

    def _recordWarnings(self):
        """Return the list that receives the Maya warnings logged from now on."""
        mayaUsdLib.DiagnosticDelegate.Flush()
        messages = []

        def onOutput(message, messageType, clientData):
            if messageType == OpenMaya.MCommandMessage.kWarning:
                messages.append(message)

        callbackId = OpenMaya.MCommandMessage.addCommandOutputCallback(onOutput)
        self.addCleanup(OpenMaya.MMessage.removeCallback, callbackId)
        return messages

    def testCustomDataEditOnMeshChangesNothing(self):
        """A customData edit on a mesh re-syncs the mesh: its pixels are the same, with no error."""
        stage = self._createStage()
        cube = UsdGeom.Cube.Define(stage, '/Cube')
        cube.GetSizeAttr().Set(2.0)

        expected = self._snapshotBlobs()
        self.assertGreater(expected['all'].count, 10000)

        errors = self._recordErrors()
        for value in (1, 2):
            cube.GetPrim().SetCustomDataByKey('test:unrelated', value)
            self._assertSameBlobs(expected, self._snapshotBlobs())
        mayaUsdLib.DiagnosticDelegate.Flush()
        self.assertEqual(errors, [])

    def testUnrelatedCustomDataEditOnSplatPrimChangesNoPixels(self):
        """
        An edit of another customData key re-syncs the mesh and the splat prims (any prim with an
        rprim is marked), and their pixels do not change.
        """
        stage = self._createStage()
        cube = UsdGeom.Cube.Define(stage, '/Cube')
        cube.GetSizeAttr().Set(1.0)
        UsdGeom.XformCommonAPI(cube).SetTranslate(Gf.Vec3d(0.0, 1.5, 0.0))
        splat = self._defineRgbRow(stage)
        UsdGeom.XformCommonAPI(splat).SetTranslate(Gf.Vec3d(0.0, -1.2, 0.0))

        expected = self._snapshotBlobs()
        self.assertGreater(expected['all'].count, 10000)

        errors = self._recordErrors()
        for value in (1, 2):
            for prim in (cube.GetPrim(), splat):
                prim.SetCustomDataByKey('test:unrelated', value)
            self._assertSameBlobs(expected, self._snapshotBlobs())
        mayaUsdLib.DiagnosticDelegate.Flush()
        self.assertEqual(errors, [])

    def test_TP_20_hidden_prim_draws_nothing_in_any_draw_mode(self):
        """An invisible splat prim draws nothing in the four draw modes, and draws when visible."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)
        imageable = UsdGeom.Imageable(prim)
        imageable.MakeInvisible()

        for mode in ('splats', 'points', 'splatsAndPoints', 'boundingBox'):
            self._setDrawMode(prim, mode)
            self._assertNothingDrawn(self._snapshotBlobs())

        # The box mode is the last one: the prim draws its box again, then its splats.
        imageable.MakeVisible()
        self._assertBoxOnly()
        self._setDrawMode(prim, 'splats')
        self._assertSplatsOnly()

    def test_TP_21_prim_without_splats_draws_no_splat_and_no_point(self):
        """A splat prim with no positions draws nothing in splats and points mode."""
        stage = self._createStage()
        prim = self._defineSplats(stage)
        self._setDrawMode(prim, 'splatsAndPoints')
        self._assertNothingDrawn(self._snapshotBlobs())

        # The prim with an empty positions array draws nothing either.
        self._setSplatInput(prim, 'positions', [])
        self._assertNothingDrawn(self._snapshotBlobs())

        # It draws splats and points again when it gets a splat.
        self._setSplatInput(prim, 'positions', [(0.0, 0.0, 0.0)])
        self._setSplatInput(prim, 'scales', [(0.25, 0.25, 0.25)])
        self._setSplatInput(prim, 'opacities', [1.0])
        self._setSplatInput(prim, 'sh', shCoefficients([RED]))
        self.assertTrue(prim.GetAttribute('radiance:sphericalHarmonicsDegree').Set(0))
        self.assertGreater(self._snapshotBlobs()['red'].count, 2000)


    # Density tests

    def _setDensity(self, prim, value):
        """
        Author the density, a percentage, in the session layer as a script does, or clear it when
        the value is None.
        """
        stage = prim.GetStage()
        with Usd.EditContext(stage, stage.GetSessionLayer()):
            if value is None:
                prim.ClearCustomDataByKey(DENSITY_KEY)
            else:
                prim.SetCustomDataByKey(DENSITY_KEY, value)

    def _defineRow(self, stage, count=3, colors=(RED, GREEN, BLUE), path='/Splat', y=0.0,
                   scales=None, opacities=None, orientations=None, shDegree=0):
        """
        Define a row of splats of scale 0.25 (unless scales are given), spaced by 1.5 units and
        centered on X. The colors cycle through the given colors. The opacities default to 1.
        """
        positions = [(1.5 * (i - (count - 1) / 2.0), y, 0.0) for i in range(count)]
        inputs = dict(
            positions=positions,
            scales=scales or [(0.25, 0.25, 0.25)] * count,
            opacities=opacities or [1.0] * count,
            sh=shCoefficients([colors[i % len(colors)] for i in range(count)], shDegree))
        if orientations:
            inputs['orientations'] = orientations
        return self._defineSplats(stage, path=path, shDegree=shDegree, **inputs)

    def _assertDrawn(self, blobs, drawn, dropped=()):
        """Assert that the splats of the named colors are drawn, and those of the others not."""
        for name in drawn:
            self.assertGreater(blobs[name].count, 1500, '%s pixels' % name)
        for name in dropped:
            self.assertEqual(blobs[name].count, 0, '%s pixels %d' % (name, blobs[name].count))

    def _snapshotWithoutUndoItems(self):
        """
        Snapshot while the undo queue is not recorded: the snapshot sets attributes of Maya (the
        image format, the background), and their undo items would be on top of the edit.
        """
        cmds.undoInfo(stateWithoutFlush=False)
        try:
            return self._snapshotBlobs()
        finally:
            cmds.undoInfo(stateWithoutFlush=True)

    def testDensityTwoPrimsHaveIndependentDensities(self):
        """Each splat prim keeps the splats of its own density: A is above B in the view."""
        stage = self._createStage()
        primA = self._defineRow(stage, path='/SplatA', y=1.2)
        primB = self._defineRow(stage, path='/SplatB', y=-1.2)
        top = (SIDE_MARGIN, 0, SNAPSHOT_WIDTH - SIDE_MARGIN, SNAPSHOT_HEIGHT // 2)
        bottom = (SIDE_MARGIN, SNAPSHOT_HEIGHT // 2, SNAPSHOT_WIDTH - SIDE_MARGIN, SNAPSHOT_HEIGHT)

        # A keeps one splat (the first of the ties), B has no density: all its splats are drawn.
        self._setDensity(primA, 34)
        self._assertDrawn(self._snapshotBlobs(box=top), ('red',), ('green', 'blue'))
        self._assertDrawn(self._snapshotBlobs(box=bottom), ('red', 'green', 'blue'))

        # The densities are swapped: B keeps two splats, A draws all of them.
        self._setDensity(primA, None)
        self._setDensity(primB, 67)
        self._assertDrawn(self._snapshotBlobs(box=top), ('red', 'green', 'blue'))
        self._assertDrawn(self._snapshotBlobs(box=bottom), ('red', 'green'), ('blue',))

    def testDensityMissingKeyDrawsEverySplat(self):
        """A prim without the key draws every splat."""
        stage = self._createStage()
        self._defineRgbRow(stage)

        self._assertRgbRow(self._snapshotBlobs())

    def testDensityZeroOrNegativeDrawsNothing(self):
        """
        A density of 0 or less draws no splat. A density of 100 then brings every splat back: the
        buffers released at 0 are built again.
        """
        stage = self._createStage()
        prim = self._defineRgbRow(stage)

        for density in (0, -50.0):
            with self.subTest(density=density):
                self._setDensity(prim, density)
                blobs = self._snapshotBlobs()
                self.assertEqual(blobs['all'].count, 0, '%d pixels' % blobs['all'].count)

        self._setDensity(prim, 100)
        self._assertRgbRow(self._snapshotBlobs())

    def testDensityZeroDrawsNoDiscInPointsMode(self):
        """In points mode a density of 0 draws no disc, and a density of 100 brings them back."""
        stage = self._createStage()
        prim = self._definePointsRow(stage)
        self._assertDiscs(self._snapshotDiscs(), 3)

        self._setDensity(prim, 0)
        self._assertDiscs(self._snapshotDiscs(), 0)

        self._setDensity(prim, 100)
        self._assertDiscs(self._snapshotDiscs(), 3)

    def testDensityHalfKeepsHalfOfTheSplats(self):
        """A density of 50 keeps half of the splats: the first two of four of equal score."""
        stage = self._createStage()
        prim = self._defineRow(stage, count=4, colors=(RED, GREEN, BLUE, RED))
        full = self._snapshotBlobs()
        self._assertDrawn(full, ('red', 'green', 'blue'))

        self._setDensity(prim, 50)
        half = self._snapshotBlobs()

        self._assertDrawn(half, ('red', 'green'), ('blue',))
        # One of the two red splats is gone, the one at the right.
        self.assertLess(half['red'].centerX, self._center[0] - 100)
        ratio = half['all'].count / float(full['all'].count)
        self.assertGreater(ratio, 0.4, 'kept area ratio %f' % ratio)
        self.assertLess(ratio, 0.6, 'kept area ratio %f' % ratio)

    def testDensityVerySmallKeepsOneSplat(self):
        """A density that rounds to no splat still keeps one: the first of the ties."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)

        for density in (0.1, 1e-7):
            self._setDensity(prim, density)
            blobs = self._snapshotBlobs()
            self._assertDrawn(blobs, ('red',), ('green', 'blue'))
            self.assertLess(blobs['red'].centerX, self._center[0] - 100)

    def testDensityInvalidValuesDrawEverySplat(self):
        """A density of 100 or more, NaN, a string and a bool draw every splat."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)

        for density in (100, 150, float('nan'), 'abc', True):
            with self.subTest(density=density):
                self._setDensity(prim, density)
                self._assertRgbRow(self._snapshotBlobs())

    def testDensityHighestScoreWins(self):
        """The splats with the highest opacity (equal scales) are the ones that are kept."""
        stage = self._createStage()
        prim = self._defineRow(stage, opacities=[0.6, 1.0, 0.8])

        self._setDensity(prim, 34)
        self._assertDrawn(self._snapshotBlobs(), ('green',), ('red', 'blue'))

        self._setDensity(prim, 67)
        self._assertDrawn(self._snapshotBlobs(), ('green', 'blue'), ('red',))

    def testDensityLargerScalesRankHigher(self):
        """With equal opacities, the splats with the largest scale product are kept."""
        stage = self._createStage()
        prim = self._defineRow(
            stage, scales=[(0.15, 0.15, 0.15), (0.3, 0.3, 0.3), (0.2, 0.2, 0.2)])

        self._setDensity(prim, 34)
        self._assertDrawn(self._snapshotBlobs(), ('green',), ('red', 'blue'))

        self._setDensity(prim, 67)
        self._assertDrawn(self._snapshotBlobs(), ('green', 'blue'), ('red',))

    def testDensityTiesGoToTheLowerIndex(self):
        """Splats of equal score: the ones with the lower index are kept."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)

        self._setDensity(prim, 34)
        self._assertDrawn(self._snapshotBlobs(), ('red',), ('green', 'blue'))

        self._setDensity(prim, 67)
        self._assertDrawn(self._snapshotBlobs(), ('red', 'green'), ('blue',))

    def testDensityNanOpacityRanksLast(self):
        """
        A splat of opacity NaN is dropped first, even with the lowest index (which wins the ties).
        """
        stage = self._createStage()
        prim = self._defineRow(stage, opacities=[float('nan'), 1.0, 1.0])

        self._setDensity(prim, 67)
        self._assertDrawn(self._snapshotBlobs(), ('green', 'blue'), ('red',))

        self._setDensity(prim, 34)
        self._assertDrawn(self._snapshotBlobs(), ('green',), ('red', 'blue'))

    def testDensityKeptSplatsKeepTheirOwnData(self):
        """
        The kept splats keep their own position, color, opacity and orientation: green is a wide
        ellipse at the center, blue a tall one at the right, and red (the lowest score) is gone.
        """
        stage = self._createStage()
        # Each splat has its own scale. The scores (opacity times volume) keep green and blue:
        # red is the smallest. Green is a long wide ellipse, blue a shorter tall one.
        prim = self._defineRow(
            stage,
            opacities=[1.0, 1.0, 1.0],
            scales=[(0.1, 0.05, 0.05), (0.5, 0.06, 0.06), (0.3, 0.05, 0.05)],
            orientations=[ROTATE_90_Z, (1.0, 0.0, 0.0, 0.0), ROTATE_90_Z])

        self._setDensity(prim, 67)
        blobs = self._snapshotBlobs()

        self._assertDrawn(blobs, (), ('red',))
        green, blue = blobs['green'], blobs['blue']
        self.assertGreater(green.count, 500, 'green pixels')
        self.assertGreater(blue.count, 500, 'blue pixels')
        self.assertAlmostEqual(green.centerX, self._center[0], delta=20)
        self.assertGreater(green.width, 2 * green.height)
        self.assertGreater(blue.centerX, self._center[0] + 100)
        self.assertGreater(blue.height, 2 * blue.width)
        # The kept splats keep their own scale: green (0.5) is longer than blue (0.3).
        self.assertGreater(green.width, 1.3 * blue.height)

    def testDensitySphericalHarmonicsKeepTheirStride(self):
        """
        With 16 coefficients per splat (degree 3), the kept splats read their own first
        coefficient: a wrong stride would give other colors (the other coefficients are white).
        """
        stage = self._createStage()
        prim = self._defineRow(stage, opacities=[0.5, 1.0, 1.0], shDegree=3)

        self._setDensity(prim, 67)
        blobs = self._snapshotBlobs()

        self._assertDrawn(blobs, ('green', 'blue'), ('red',))
        self.assertAlmostEqual(blobs['green'].centerX, self._center[0], delta=20)
        self.assertGreater(blobs['blue'].centerX, self._center[0] + 100)
        self.assertLess(blobs['other'].count, 0.1 * blobs['all'].count)

    def testDensityAppliesWithViewDependentColors(self):
        """
        With a SH degree of 1 the colors come from the SH texture, whose rows follow the kept
        splats: each kept splat keeps its own color, and a new density packs the rows again.
        """
        stage = self._createStage()
        prim = self._defineRow(stage, opacities=[0.5, 1.0, 1.0], shDegree=1)
        self._assertDrawn(self._snapshotBlobs(), ('red', 'green', 'blue'))

        self._setDensity(prim, 67)
        blobs = self._snapshotBlobs()
        self._assertDrawn(blobs, ('green', 'blue'), ('red',))
        self.assertAlmostEqual(blobs['green'].centerX, self._center[0], delta=20)
        self.assertGreater(blobs['blue'].centerX, self._center[0] + 100)
        self.assertLess(blobs['other'].count, 0.1 * blobs['all'].count)

        # Only the best splat is kept now: its texture row is the first one.
        self._setDensity(prim, 34)
        blobs = self._snapshotBlobs()
        self._assertDrawn(blobs, ('green',), ('red', 'blue'))
        self.assertLess(blobs['other'].count, 0.1 * blobs['all'].count)

        # The same count of other splats is a different kept set: the texture changes with it.
        self._setSplatInput(prim, 'opacities', [1.0, 1.0, 0.5])
        blobs = self._snapshotBlobs()
        self._assertDrawn(blobs, ('red',), ('green', 'blue'))
        self.assertLess(blobs['other'].count, 0.1 * blobs['all'].count)

        self._setDensity(prim, None)
        self._assertDrawn(self._snapshotBlobs(), ('red', 'green', 'blue'))

    def testDensityAppliesInPointsMode(self):
        """In points mode only the kept splats are drawn, each with its own color."""
        stage = self._createStage()
        prim = self._definePoints(
            stage,
            positions=[(-1.5, 0.0, 0.0), (0.0, 0.0, 0.0), (1.5, 0.0, 0.0)],
            opacities=[0.6, 1.0, 0.8],
            sh=shCoefficients([RED, GREEN, BLUE]))
        self._assertDiscs(self._snapshotDiscs(), 3)

        self._setDensity(prim, 67)
        discs = self._snapshotDiscs()

        self._assertDiscs(discs, 2)
        self._assertDiscsAt(discs, [(0, 0), (1.5, 0)])
        for disc, color in zip(discs, ('green', 'blue')):
            self.assertEqual(dominantColor(*disc.color), color, disc.color)

    def testDensityShortArrayIsStillUnusable(self):
        """
        The opacities are for two splats of three. A density that keeps two splats must not make
        them look valid: the bounding box is drawn, as without the density, and the warning is
        reported both times.
        """
        stage = self._createStage()
        prim = self._defineRow(stage, opacities=[1.0, 1.0])
        warnings = self._recordWarnings()

        self._assertFallbackBox()
        self._assertWarned(warnings, 'opacities has 2 values, 3 expected')

        del warnings[:]
        self._setDensity(prim, 67)
        self._assertFallbackBox()
        self._assertWarned(warnings, 'opacities has 2 values, 3 expected')


    def testDensityOfOneHundredDoesNotChangeTheDraw(self):
        """The snapshot at a density of 100 is the one without the key."""
        stage = self._createStage()
        prim = self._defineRow(stage, opacities=[0.7] * 3)

        expected = self._snapshotBlobs()
        self._assertDrawn(expected, ('red', 'green', 'blue'))

        self._setDensity(prim, 100)
        self._assertSameBlobs(expected, self._snapshotBlobs())

    def testDensityChangeRedraws(self):
        """A new value of an existing density shows on the next frame."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setDensity(prim, 67)
        self._assertDrawn(self._snapshotBlobs(), ('red', 'green'), ('blue',))

        self._setDensity(prim, 34)
        self._assertDrawn(self._snapshotBlobs(), ('red',), ('green', 'blue'))

        self._setDensity(prim, 100)
        self._assertRgbRow(self._snapshotBlobs())

    def testDensityFirstEditCreatesTheKey(self):
        """The first authoring of the density, which had no key, shows on the next frame."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._assertRgbRow(self._snapshotBlobs())
        self.assertIsNone(prim.GetCustomDataByKey(DENSITY_KEY))

        self._setDensity(prim, 34)

        self.assertIsNotNone(prim.GetCustomDataByKey(DENSITY_KEY))
        self._assertDrawn(self._snapshotBlobs(), ('red',), ('green', 'blue'))

    def testDensityUndoRestoresThePreviousDraw(self):
        """An undo of the edit (as the Attribute Editor makes it) restores the full draw."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._assertRgbRow(self._snapshotBlobs())

        # The write function of the Attribute Editor, which makes the edit undoable.
        from ufe_ae.usd.nodes.usdschemabase.parameterTable import GAUSSIAN_SPLAT_DENSITY
        from ufe_ae.usd.nodes.usdschemabase.parametersCustomControl import setCustomDataParameter
        setCustomDataParameter(prim, GAUSSIAN_SPLAT_DENSITY, 34.0)
        self._assertDrawn(self._snapshotWithoutUndoItems(), ('red',), ('green', 'blue'))

        cmds.undo()
        self.assertIsNone(prim.GetCustomDataByKey(DENSITY_KEY))
        self._assertRgbRow(self._snapshotWithoutUndoItems())

        cmds.redo()
        self._assertDrawn(self._snapshotWithoutUndoItems(), ('red',), ('green', 'blue'))

    def testDensityClearingTheKeyRestoresTheFullDraw(self):
        """Clearing the key brings back every splat."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setDensity(prim, 34)
        self._assertDrawn(self._snapshotBlobs(), ('red',), ('green', 'blue'))

        self._setDensity(prim, None)

        self.assertIsNone(prim.GetCustomDataByKey(DENSITY_KEY))
        self._assertRgbRow(self._snapshotBlobs())

    def testDensityOnMeshIsUnaffected(self):
        """The density does nothing to a prim that is not a splat prim."""
        stage = self._createStage()
        cube = UsdGeom.Cube.Define(stage, '/Cube')
        cube.GetSizeAttr().Set(2.0)

        expected = self._snapshotBlobs()
        self.assertGreater(expected['all'].count, 10000)

        self._setDensity(cube.GetPrim(), 10)

        self.assertIsNotNone(cube.GetPrim().GetCustomDataByKey(DENSITY_KEY))
        self._assertSameBlobs(expected, self._snapshotBlobs())

    def testDensityDoesNotChangeTheBoundingBox(self):
        """The bounding box spans the whole extent, whatever the density."""
        stage = self._createStage()
        prim = self._defineRgbRow(stage)
        self._setExtent(prim, BOX_EXTENT)
        self._setDrawMode(prim, 'boundingBox')
        full = self._snapshotBlobs()
        self.assertGreater(full['all'].count, 100)

        self._setDensity(prim, 34)
        self._assertSameBlobs(full, self._snapshotBlobs())

    # Buffer release and rebuild tests: each crosses a transition that releases the GPU buffers
    # of the splats and builds them again.

    def _assertColoredDiscs(self, xs=(-1.5, 0.0, 1.5), colors=('red', 'green', 'blue')):
        """Assert the snapshot has one disc at each x, with the given dominant colors."""
        discs = self._snapshotDiscs()
        self._assertDiscs(discs, len(xs))
        self._assertDiscsAt(discs, [(x, 0) for x in xs])
        for disc, color in zip(discs, colors):
            self.assertEqual(dominantColor(*disc.color), color, disc.color)

    def test_TP_62_points_to_splats_brings_back_the_view_dependent_color(self):
        """
        A prim with SH degree 1 is drawn in splats mode, so its SH texture exists, then in points
        mode, which releases it, then in splats mode again: the splat has its view-dependent color
        back, green along -z and red along -x.
        """
        stage = self._createStage()
        prim = self._defineSHSplat(stage, degree=1)
        self._setDrawMode(prim, 'splats')
        self._assertSnapshotColor(SH_VIEW_COLORS[1])

        self._setDrawMode(prim, 'points')
        self._assertDiscs(self._snapshotDiscs(), 1)

        self._setDrawMode(prim, 'splats')

        self._assertSnapshotColor(SH_VIEW_COLORS[1])
        self._moveCamera('persp', (CAMERA_DISTANCE, 0.0, 0.0), (0.0, 90.0, 0.0))
        self._assertSnapshotColor(RED)

    def test_TP_63_points_to_follow_viewport_draws_the_splats(self):
        """A prim drawn in points mode, after splats, draws splats when it follows the viewport."""
        stage = self._createStage()
        prim = self._definePointsRow(stage, 'followViewport')
        self._setExtent(prim, BOX_EXTENT)
        self._assertSplatsOnly()

        self._setDrawMode(prim, 'points')
        self._assertColoredDiscs()

        self._setDrawMode(prim, 'followViewport')

        self._assertSplatsOnly()

    def test_TP_64_data_edited_in_bounding_box_mode_draws_when_the_mode_returns_to_splats(self):
        """The colors edited while only the box is drawn are the ones drawn in splats mode."""
        stage = self._createStage()
        prim = self._definePointsRow(stage, 'splats')
        self._setExtent(prim, BOX_EXTENT)
        self._assertSplatsOnly()

        self._setDrawMode(prim, 'boundingBox')
        self._assertBoxOnly()

        self._setSplatInput(prim, 'sh', shCoefficients([BLUE, GREEN, RED]))
        self._assertBoxOnly()
        self._setDrawMode(prim, 'splats')

        blobs = self._snapshotBlobs()
        centerX = self._center[0]
        for name in ('red', 'green', 'blue'):
            self.assertGreater(blobs[name].count, 2000, '%s pixels' % name)
        self.assertLess(blobs['blue'].centerX, centerX - 100)
        self.assertAlmostEqual(blobs['green'].centerX, centerX, delta=20)
        self.assertGreater(blobs['red'].centerX, centerX + 100)
        edges = self._boxEdgePixels()
        self.assertEqual(edges, 0, 'box pixels %d' % edges)

    def test_TP_65_positions_emptied_then_restored_draw_again(self):
        """Without positions nothing is drawn, and the splats or discs return with them."""
        positions = [(-1.5, 0.0, 0.0), (0.0, 0.0, 0.0), (1.5, 0.0, 0.0)]
        stage = self._createStage()
        for mode in ('splats', 'points'):
            with self.subTest(mode=mode):
                if stage.GetPrimAtPath('/Splat'):
                    stage.RemovePrim('/Splat')
                prim = self._definePointsRow(stage, mode)
                self._setExtent(prim, BOX_EXTENT)
                assertDrawn = (
                    self._assertSplatsOnly if mode == 'splats' else self._assertColoredDiscs)
                assertDrawn()

                self._setSplatInput(prim, 'positions', [])
                self._assertNothingDrawn(self._snapshotBlobs())

                self._setSplatInput(prim, 'positions', positions)
                assertDrawn()

    def test_TP_66_density_lowered_then_raised_brings_back_every_splat_and_disc(self):
        """
        In splats and points mode a lower density draws fewer splats and discs, and raising it
        draws all of them again.
        """
        stage = self._createStage()
        prim = self._definePoints(
            stage,
            'points',
            positions=[(x, 0.0, 0.0) for x in (-1.5, 0.0, 1.5)],
            opacities=[0.5] * 3,
            sh=shCoefficients([RED, GREEN, BLUE]))
        # The centers of the discs, as measured in points mode.
        centers = [(int(round(d.centerX)), int(round(d.centerY))) for d in self._snapshotDiscs()]
        self.assertEqual(len(centers), 3)
        self._setDrawMode(prim, 'splatsAndPoints')

        def assertKept(kept):
            """Assert the splats and the disc of the first kept colors are drawn, and no other."""
            names = ('red', 'green', 'blue')
            blobs = self._snapshotBlobs()
            self._assertDrawn(blobs, names[:kept], names[kept:])
            for i, fraction in enumerate(self._centerCoverage(centers, 0)):
                self.assertEqual(fraction, 1.0 if i < kept else 0.0, 'disc %d' % i)

        assertKept(3)

        # The highest scores win, and the ties go to the lower index.
        self._setDensity(prim, 34)
        assertKept(1)

        self._setDensity(prim, 100)
        assertKept(3)

    def test_TP_67_invalid_then_valid_data_in_points_mode_draws_the_discs_again(self):
        """In points mode, invalid data draws the box, and valid data the discs again."""
        stage = self._createStage()
        prim = self._definePointsRow(stage, 'points')
        self._assertColoredDiscs()

        self._setSplatInput(prim, 'scales', [(0.25, 0.25, 0.25)])
        self._assertFallbackBox()

        self._setSplatInput(prim, 'scales', [(0.25, 0.25, 0.25)] * 3)
        self._assertColoredDiscs()


if __name__ == '__main__':
    fixturesUtils.runTests(globals())
