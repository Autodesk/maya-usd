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
import testUtils

from maya import cmds

try:
    from PySide2 import QtCore
    from PySide2.QtWidgets import QWidget
    from shiboken2 import wrapInstance
except Exception:
    from PySide6 import QtCore
    from PySide6.QtWidgets import QWidget
    from shiboken6 import wrapInstance

from maya.api import OpenMayaUI as OMUI
import maya.OpenMaya as OM1
import maya.OpenMayaUI as OMUI1

import qtInputHelpers

from pxr import Gf, Sdf, Usd, UsdVol, Vt

import os

# Synthetic splat samples under test/testSamples/3dgs.
SAMPLES = {
    'twoOverlapping': 'twoOverlappingSplats.usda',
    'anisotropic': 'anisotropicSplat.usda',
    'noExtent': 'noExtentSplat.usda',
    'empty': 'emptySplat.usda',
}

SPLAT_PRIM_PATH = '/Splat'


def samplePath(key):
    return testUtils.getTestScene('3dgs', SAMPLES[key])


class testVP2RenderDelegateGaussianSplat(imageUtils.ImageDiffingTestCase):
    """
    Tests imaging of UsdVol ParticleField3DGaussianSplat prims using the
    Viewport 2.0 render delegate.
    """

    @classmethod
    def setUpClass(cls):
        inputPath = fixturesUtils.setUpClass(
            __file__, initializeStandalone=False, loadPlugin=False)
        cls._baselineDir = os.path.join(
            inputPath, 'VP2RenderDelegateGaussianSplatTest', 'baseline')
        cls._testDir = os.path.abspath('.')

    def setUp(self):
        cmds.file(force=True, new=True)
        mayaUtils.loadPlugin('mayaUsdPlugin')
        self._extraPanels = []
        self._snapshotCount = 0

    def tearDown(self):
        self.deleteExtraPanes()

    # ------------------------------------------------------------------
    # Scene helpers
    # ------------------------------------------------------------------

    def createProxy(self, filePath, name='stageShape'):
        """Create a proxy shape on a USD file and return its shape name."""
        shape = cmds.createNode('mayaUsdProxyShape', name=name)
        cmds.setAttr('{}.filePath'.format(shape), filePath, type='string')
        cmds.select(clear=True)
        return shape

    def createSplatStage(self, fileName, positions, scales=None,
                         orientations=None, opacities=None, colors=None,
                         shDegree=0, shCoeffs=None, extent=None):
        """
        Author a splat prim at SPLAT_PRIM_PATH from arrays and save the stage
        in the test directory. Returns the stage file path. Per-splat arrays
        default to unit scale, identity orientation, full opacity and white.
        Pass extent=None to author no extent.
        """
        count = len(positions)
        scales = scales or [(0.3, 0.3, 0.3)] * count
        orientations = orientations or [(1, 0, 0, 0)] * count
        opacities = opacities or [1.0] * count
        if shCoeffs is None:
            shCoeffs = colors or [(1, 1, 1)] * count

        path = os.path.join(self._testDir, fileName)
        stage = Usd.Stage.CreateNew(path)
        prim = stage.DefinePrim(SPLAT_PRIM_PATH, 'ParticleField3DGaussianSplat')
        stage.SetDefaultPrim(prim)

        prim.CreateAttribute('positions', Sdf.ValueTypeNames.Point3fArray).Set(
            Vt.Vec3fArray([Gf.Vec3f(*p) for p in positions]))
        prim.CreateAttribute('orientations', Sdf.ValueTypeNames.QuatfArray).Set(
            Vt.QuatfArray([Gf.Quatf(*q) for q in orientations]))
        prim.CreateAttribute('scales', Sdf.ValueTypeNames.Float3Array).Set(
            Vt.Vec3fArray([Gf.Vec3f(*s) for s in scales]))
        prim.CreateAttribute('opacities', Sdf.ValueTypeNames.FloatArray).Set(
            Vt.FloatArray(opacities))
        prim.CreateAttribute(
            'radiance:sphericalHarmonicsDegree', Sdf.ValueTypeNames.Int).Set(shDegree)
        prim.CreateAttribute(
            'radiance:sphericalHarmonicsCoefficients',
            Sdf.ValueTypeNames.Float3Array).Set(
                Vt.Vec3fArray([Gf.Vec3f(*c) for c in shCoeffs]))
        if extent is not None:
            prim.CreateAttribute('extent', Sdf.ValueTypeNames.Float3Array).Set(
                Vt.Vec3fArray([Gf.Vec3f(*extent[0]), Gf.Vec3f(*extent[1])]))

        stage.GetRootLayer().Save()
        del stage
        return path

    # ------------------------------------------------------------------
    # Camera, display style
    # ------------------------------------------------------------------

    def setCamera(self, camera='persp', translate=(0, 0, 5), rotate=(0, 0, 0),
                  panel=None):
        """Place a camera and make the panel look through it."""
        cmds.setAttr('{}.translate'.format(camera), *translate, type='float3')
        cmds.setAttr('{}.rotate'.format(camera), *rotate, type='float3')
        cmds.modelEditor(panel or mayaUtils.activeModelPanel(), edit=True,
                         grid=False)
        if panel:
            cmds.modelPanel(panel, edit=True, camera=camera)

    def setDisplayStyle(self, style, panel=None):
        """style: 'wireframe', 'bounds' or 'shaded'."""
        panel = panel or mayaUtils.activeModelPanel()
        cmds.modelEditor(
            panel, edit=True,
            displayAppearance={'shaded': 'smoothShaded'}.get(style, style))

    # ------------------------------------------------------------------
    # Model panes
    # ------------------------------------------------------------------

    def createModelPane(self, camera='persp'):
        """
        Create an additional model panel (floating window) looking through the
        given camera. Returns the panel name. Deleted in tearDown.
        """
        window = cmds.window(widthHeight=(400, 400))
        cmds.paneLayout()
        panel = cmds.modelPanel(camera=camera)
        cmds.showWindow(window)
        # A new panel starts in wireframe, where the splat item (shaded only) is not drawn.
        cmds.modelEditor(panel, edit=True, displayAppearance='smoothShaded',
                         displayTextures=True, grid=False)
        self._extraPanels.append((panel, window))
        return panel

    def createModelPanes(self, count, camera='persp'):
        return [self.createModelPane(camera) for _ in range(count)]

    def deleteExtraPanes(self):
        for panel, window in self._extraPanels:
            if cmds.window(window, exists=True):
                cmds.deleteUI(window, window=True)
        self._extraPanels = []

    def modelPanes(self):
        return cmds.getPanel(type='modelPanel') or []

    # ------------------------------------------------------------------
    # Frames and pixels
    # ------------------------------------------------------------------

    def captureOneFrame(self, panel=None):
        """
        Force exactly one refresh of the panel (or all panes) and return after
        the idle queue has been flushed, so the change under test is drawn
        once.
        """
        cmds.flushIdleQueue()
        if panel:
            cmds.refresh(panel, force=True)
        else:
            cmds.refresh(force=True)

    def snapshotImage(self, name=None, width=256, height=256):
        """Playblast the active pane to a PNG and return a loaded QImage."""
        try:
            from PySide2.QtGui import QImage
        except ImportError:
            from PySide6.QtGui import QImage
        self._snapshotCount += 1
        name = name or 'splat_{}.png'.format(self._snapshotCount)
        outPath = os.path.join(self._testDir, name)
        imageUtils.snapshot(outPath, width=width, height=height)
        image = QImage()
        self.assertTrue(image.load(outPath), 'cannot load ' + outPath)
        return image

    def samplePixels(self, image, points):
        """Return [(r, g, b)] for each (x, y) point, 0-255 per channel."""
        result = []
        for x, y in points:
            c = image.pixelColor(x, y)
            result.append((c.red(), c.green(), c.blue()))
        return result

    def samplePixel(self, image, x, y):
        return self.samplePixels(image, [(x, y)])[0]

    # ------------------------------------------------------------------
    # Placeholder tests: every sample loads. Real tests (testXxx)
    # come in later batches.
    # ------------------------------------------------------------------

    def testSamplesLoad(self):
        for key in sorted(SAMPLES):
            with self.subTest(sample=key):
                cmds.file(force=True, new=True)
                mayaUtils.loadPlugin('mayaUsdPlugin')
                path = samplePath(key)
                self.assertTrue(os.path.exists(path), path)

                shape = self.createProxy(path)
                stage = Usd.Stage.Open(path)
                prim = stage.GetPrimAtPath(SPLAT_PRIM_PATH)
                self.assertTrue(prim.IsValid())
                self.assertEqual(prim.GetTypeName(), 'ParticleField3DGaussianSplat')

                positions = prim.GetAttribute('positions').Get()
                self.assertEqual(len(positions), 0 if key == 'empty' else
                                 {'twoOverlapping': 2, 'noExtent': 2}.get(key, 1))
                self.assertEqual(
                    prim.GetAttribute('extent').HasAuthoredValue(),
                    key not in ('noExtent', 'empty'))

                self.captureOneFrame()
                self.assertTrue(cmds.objExists(shape))

    def testHelpersBuildStage(self):
        path = self.createSplatStage('helperSplat.usda', [(0, 0, 0)])
        shape = self.createProxy(path)
        self.setCamera(translate=(0, 0, 3))
        self.captureOneFrame()
        image = self.snapshotImage(width=64, height=64)
        self.assertEqual(len(self.samplePixels(image, [(32, 32), (0, 0)])), 2)
        self.assertTrue(cmds.objExists(shape))

    # ------------------------------------------------------------------
    # Shape and opacity (batch E+F)
    # ------------------------------------------------------------------

    # Raw SH coefficients that give a pure red splat: color = 0.5 + C0 * coeff,
    # clamped to 0..1.
    RED = (2.0, -2.0, -2.0)

    @staticmethod
    def isRed(pixel):
        r, g, b = pixel
        return r > 150 and g < 90 and b < 90 and r - g > 80

    def redExtents(self, image):
        """Return (width, height) of the red pixels through the image center."""
        cx, cy = image.width() // 2, image.height() // 2
        row = sum(1 for x in range(image.width())
                  if self.isRed(self.samplePixel(image, x, cy)))
        col = sum(1 for y in range(image.height())
                  if self.isRed(self.samplePixel(image, cx, y)))
        return row, col

    def drawSplat(self, fileName, distance=5, remove=(), **kwargs):
        """Author a one-splat stage (removing the given attributes), draw it
        and return the snapshot."""
        kwargs.setdefault('colors', [self.RED])
        path = self.createSplatStage(fileName, [(0, 0, 0)], **kwargs)
        if remove:
            stage = Usd.Stage.Open(path)
            prim = stage.GetPrimAtPath(SPLAT_PRIM_PATH)
            for name in remove:
                prim.RemoveProperty(name)
            stage.GetRootLayer().Save()
            del stage
        self.createProxy(path)
        self.setCamera(translate=(0, 0, distance))
        self.captureOneFrame()
        return self.snapshotImage(name=fileName.replace('.usda', '.png'))

    def testAnisotropicSplatFollowsOrientation(self):
        scales = [(0.4, 0.07, 0.07)]
        # Identity orientation: elongated along x.
        image = self.drawSplat('tp22_identity.usda', scales=scales)
        width, height = self.redExtents(image)
        self.assertGreater(width, 3 * height, (width, height))
        self.assertGreater(height, 0)

        # A quarter turn around z (USD quaternion order w, x, y, z): elongated along y.
        cmds.file(force=True, new=True)
        mayaUtils.loadPlugin('mayaUsdPlugin')
        half = 0.7071067811865476
        image = self.drawSplat('tp22_rotated.usda', scales=scales,
                               orientations=[(half, 0, 0, half)])
        width, height = self.redExtents(image)
        self.assertGreater(height, 3 * width, (width, height))
        self.assertGreater(width, 0)

    def testMissingShapeStreamsUseDefaults(self):
        # No scales and no orientations authored: a default isotropic splat is drawn.
        image = self.drawSplat('tp23.usda', distance=20,
                               remove=('scales', 'orientations'))
        width, height = self.redExtents(image)
        self.assertGreater(width, 5, (width, height))
        self.assertLessEqual(abs(width - height), 2, (width, height))

    def disableColorManagement(self):
        """With color management off the pixels are directly the splat colors, so they can be
        checked numerically."""
        enabled = cmds.colorManagementPrefs(query=True, cmEnabled=True)
        cmds.colorManagementPrefs(edit=True, cmEnabled=False)
        self.addCleanup(cmds.colorManagementPrefs, edit=True, cmEnabled=enabled)

    @staticmethod
    def near(pixel, expected, tolerance=14):
        return all(abs(p - e) <= tolerance for p, e in zip(pixel, expected))

    C0 = 0.28209479177387814

    def testBandZeroColor(self):
        # Color management is off: the pixel expectations are raw (unconverted) colors.
        self.disableColorManagement()
        scales = [(0.5, 0.5, 0.5)]
        # color = 0.5 + C0 * coeff: a coefficient of 0.25 / C0 gives 0.75 for every channel.
        coeff = 0.25 / self.C0
        image = self.drawSplat('tp55_gray.usda', scales=scales, colors=[(coeff, 0, -coeff)])
        pixel = self.samplePixel(image, 128, 128)
        self.assertTrue(self.near(pixel, (191, 128, 64), 10), pixel)

        # Higher bands are ignored: the same band 0 with degree 1 coefficients (4 per splat)
        # gives the same color.
        cmds.file(force=True, new=True)
        mayaUtils.loadPlugin('mayaUsdPlugin')
        self.disableColorManagement()
        image = self.drawSplat(
            'tp55_degree1.usda', scales=scales, shDegree=1,
            shCoeffs=[(coeff, 0, -coeff), (3, 3, 3), (-3, 0, 3), (3, -3, 0)])
        withBands = self.samplePixel(image, 128, 128)
        self.assertTrue(self.near(withBands, pixel, 4), (withBands, pixel))

        # Missing coefficients: the splat is still drawn, with the default points color.
        cmds.file(force=True, new=True)
        mayaUtils.loadPlugin('mayaUsdPlugin')
        self.disableColorManagement()
        image = self.drawSplat('tp55_missing.usda', scales=scales,
                               remove=('radiance:sphericalHarmonicsCoefficients',))
        missing = self.samplePixel(image, 128, 128)
        background = self.samplePixel(image, 2, 2)
        self.assertNotEqual(missing, background)
        self.assertFalse(self.isRed(missing), missing)

    def testPartialOpacityBlends(self):
        # Color management is off: the pixel expectations are raw (unconverted) colors.
        self.disableColorManagement()
        scales = [(0.5, 0.5, 0.5)]
        opaque = self.drawSplat('tp24_opaque.usda', scales=scales, opacities=[1.0])
        cmds.file(force=True, new=True)
        mayaUtils.loadPlugin('mayaUsdPlugin')
        self.disableColorManagement()
        half = self.drawSplat('tp24_half.usda', scales=scales, opacities=[0.5])
        cx = cy = 128
        r1, g1, _ = self.samplePixel(opaque, cx, cy)
        r2, g2, _ = self.samplePixel(half, cx, cy)
        # Opaque center is (almost) pure red, the half opaque one is red mixed with the grey
        # background (92): less red, some green.
        self.assertGreater(r1, 230)
        self.assertLess(g1, 20)
        self.assertTrue(130 < r2 < 215, r2)
        self.assertTrue(20 < g2 < 80, g2)

    def testMissingOpacityIsOpaque(self):
        # Color management is off: the pixel expectations are raw (unconverted) colors.
        self.disableColorManagement()
        image = self.drawSplat('tp25.usda', scales=[(0.5, 0.5, 0.5)],
                               remove=('opacities',))
        r, g, _ = self.samplePixel(image, 128, 128)
        self.assertGreater(r, 230)
        self.assertLess(g, 20)

    # ------------------------------------------------------------------
    # Empty prim and teardown (batch G1)
    # ------------------------------------------------------------------

    def testEmptyPrimDrawsNothing(self):
        # Empty prim: nothing is drawn in any style, neither splats nor a box (no positions).
        emptyStage = self.createSplatStage(
            'tp39_empty.usda', [], extent=((-1, -1, -1), (1, 1, 1)))
        emptyShape = self.createProxy(emptyStage, name='emptyShape')
        panel = mayaUtils.activeModelPanel()
        self.setCamera(translate=(0, 0, 5))
        for style in ('shaded', 'wireframe', 'boundingBox'):
            self.setStyle(panel, style)
            self.captureOneFrame()
            image = self.snapshotPanel(panel, 'tp39_empty_{}.png'.format(style))
            self.assertEqual(self.countColor(image, self.isRed), 0, style)
            self.assertEqual(self.boxBounds(image), None, style)
        cmds.delete(cmds.listRelatives(emptyShape, parent=True)[0])
        self.setStyle(panel, 'shaded')

        # Smoke part: deleting the node and "file -new" after a draw must not
        # crash (the render items leave the registry of the pre-draw callback).
        path = self.createSplatStage('tp39.usda', [(0, 0, 0)], colors=[self.RED])
        shape = self.createProxy(path)
        self.captureOneFrame()
        cmds.delete(cmds.listRelatives(shape, parent=True)[0])
        self.captureOneFrame()
        self.captureOneFrame()

        shape = self.createProxy(path, name='stageShape2')
        self.captureOneFrame()
        cmds.file(force=True, new=True)
        self.captureOneFrame()
        self.assertFalse(cmds.objExists(shape))

    # ------------------------------------------------------------------
    # Pre-draw callback: sort per pane (batch G2)
    # ------------------------------------------------------------------

    # Camera on the +z axis looking down -z, and its mirror on the -z axis.
    FRONT = {'translate': (0, 0, 5), 'rotate': (0, 0, 0)}
    BACK = {'translate': (0, 0, -5), 'rotate': (0, 180, 0)}

    def createCamera(self, name, placement):
        """Create a camera with the given placement and return its transform."""
        transform = cmds.camera(name=name)[0]
        cmds.setAttr('{}.translate'.format(transform), *placement['translate'],
                     type='float3')
        cmds.setAttr('{}.rotate'.format(transform), *placement['rotate'],
                     type='float3')
        cmds.select(clear=True)
        return transform

    def snapshotPanel(self, panel, name):
        """Read back the color buffer of a given panel (a playblast would only render the
        active one) and return it as a QImage. The panel is refreshed first."""
        try:
            from PySide2.QtGui import QImage
        except ImportError:
            from PySide6.QtGui import QImage
        cmds.setFocus(panel)
        cmds.modelEditor(panel, edit=True, grid=False)
        cmds.flushIdleQueue()
        view = OMUI1.M3dView()
        OMUI1.M3dView.getM3dViewFromModelEditor(panel, view)
        view.refresh(False, True)
        mimage = OM1.MImage()
        view.readColorBuffer(mimage, True)
        outPath = os.path.join(self._testDir, name)
        mimage.writeToFile(outPath, 'png')
        image = QImage()
        self.assertTrue(image.load(outPath), 'cannot load ' + outPath)
        return image

    def overlapPixel(self, image):
        """Color in the overlap of the two splats."""
        return self.samplePixel(image, image.width() // 2, image.height() * 5 // 8)

    def assertImagesEqual(self, a, b, tolerance=8):
        """Same size and every pixel within `tolerance` per channel."""
        self.assertEqual((a.width(), a.height()), (b.width(), b.height()))
        worst = 0
        where = None
        for y in range(0, a.height(), 2):
            for x in range(0, a.width(), 2):
                pa = self.samplePixel(a, x, y)
                pb = self.samplePixel(b, x, y)
                diff = max(abs(i - j) for i, j in zip(pa, pb))
                if diff > worst:
                    worst, where = diff, (x, y, pa, pb)
        self.assertLessEqual(worst, tolerance, where)

    def drawOverlapping(self):
        path = samplePath('twoOverlapping')
        return self.createProxy(path)

    def testTwoPanesMatchSinglePaneReferences(self):
        # Splat 0 (red) is at z=0, splat 1 (blue) at z=0.2: from the front the blue one is
        # on top, from the back the red one.
        self.drawOverlapping()
        mainPanel = mayaUtils.activeModelPanel()
        front = self.createCamera('camFront', self.FRONT)
        back = self.createCamera('camBack', self.BACK)

        # Two panes. A playblast depends on the aspect of its pane, so each reference is taken
        # in the same pane as the image it is compared to, with both panes looking through
        # the same camera (one view only: no other camera can interfere).
        otherPanel = self.createModelPane(camera=front)
        cmds.modelPanel(mainPanel, edit=True, camera=front)
        cmds.modelPanel(otherPanel, edit=True, camera=front)
        self.captureOneFrame()
        refFront = self.snapshotPanel(mainPanel, 'tp26_ref_front.png')
        cmds.modelPanel(mainPanel, edit=True, camera=back)
        cmds.modelPanel(otherPanel, edit=True, camera=back)
        self.captureOneFrame()
        refBack = self.snapshotPanel(otherPanel, 'tp26_ref_back.png')

        # The two cameras must see a different order.
        rf, _, bf = self.overlapPixel(refFront)
        rb, _, bb = self.overlapPixel(refBack)
        self.assertGreater(bf, rf, (rf, bf))
        self.assertGreater(rb, bb, (rb, bb))

        # Two cameras at once, drawn alternately: each pane must still match its reference.
        cmds.modelPanel(mainPanel, edit=True, camera=front)
        cmds.modelPanel(otherPanel, edit=True, camera=back)
        self.captureOneFrame()
        for round_ in range(2):
            paneFront = self.snapshotPanel(mainPanel, 'tp26_pane_front{}.png'.format(round_))
            paneBack = self.snapshotPanel(otherPanel, 'tp26_pane_back{}.png'.format(round_))
            self.assertImagesEqual(paneFront, refFront)
            self.assertImagesEqual(paneBack, refBack)

    # ------------------------------------------------------------------
    # Display styles and items (batch H)
    # ------------------------------------------------------------------

    def setStyle(self, panel, style, textures=True, wireOnShaded=False,
                 defaultMaterial=False):
        """style: 'shaded', 'wireframe' or 'boundingBox'."""
        appearance = {'shaded': 'smoothShaded'}.get(style, style)
        cmds.modelEditor(panel, edit=True, displayAppearance=appearance,
                         displayTextures=textures, wireframeOnShaded=wireOnShaded,
                         useDefaultMaterial=defaultMaterial, grid=False)

    @staticmethod
    def isBlue(pixel):
        r, g, b = pixel
        return b > 140 and r < 90 and g < 90

    @staticmethod
    def interior(image):
        """Pixel ranges of the image without the corner widgets (axis tripod, view cube) and
        the camera name at the bottom."""
        return (range(150, image.width() - 150), range(60, image.height() - 70))

    def center(self, image):
        return image.width() // 2, image.height() // 2

    def countColor(self, image, test):
        xr, yr = self.interior(image)
        return sum(1 for y in yr for x in xr if test(self.samplePixel(image, x, y)))

    def boxBounds(self, image, minPixels=20):
        """Bounding rectangle (x0, y0, x1, y1) of the blue box lines, or None."""
        xs, ys = [], []
        xr, yr = self.interior(image)
        for y in yr:
            for x in xr:
                if self.isBlue(self.samplePixel(image, x, y)):
                    xs.append(x)
                    ys.append(y)
        if len(xs) < minPixels:
            return None
        return min(xs), min(ys), max(xs), max(ys)

    BOX = ((-1, -1, -1), (1, 1, 1))

    def centerPixel(self, image):
        return self.samplePixel(image, *self.center(image))

    def shot(self, panel, name):
        self.captureOneFrame()
        return self.snapshotPanel(panel, name)

    def testCountChangeKeepsSortedOrder(self):
        # Splat 0 (red) is at z=0, splat 1 (blue) at z=0.2. From the back the red one is on
        # top, which is the reverse of the index order: an index buffer left in its identity
        # order would put the blue one on top.
        self.drawOverlapping()
        panel = mayaUtils.activeModelPanel()
        cmds.modelPanel(panel, edit=True, camera=self.createCamera('camBack', self.BACK))
        self.captureOneFrame()
        r, _, b = self.overlapPixel(self.snapshotPanel(panel, 'tp51_before.png'))
        self.assertGreater(r, b, (r, b))

        # A third, green splat, away from the overlap. The count change resizes the index
        # buffer, which must then be sorted again.
        import mayaUsd.lib
        stage = mayaUsd.lib.GetPrim(cmds.ls('stageShape', long=True)[0]).GetStage()
        prim = stage.GetPrimAtPath(SPLAT_PRIM_PATH)
        with Sdf.ChangeBlock():
            for name, value in (
                    ('positions', Gf.Vec3f(0, 0.8, 0.1)),
                    ('orientations', Gf.Quatf(1, 0, 0, 0)),
                    ('scales', Gf.Vec3f(0.2, 0.2, 0.2)),
                    ('opacities', 0.8),
                    ('radiance:sphericalHarmonicsCoefficients', Gf.Vec3f(0, 1, 0))):
                attr = prim.GetAttribute(name)
                values = list(attr.Get())
                values.append(value)
                attr.Set(values)
        self.captureOneFrame()
        after = self.snapshotPanel(panel, 'tp51_after.png')

        r, _, b = self.overlapPixel(after)
        self.assertGreater(r, b, (r, b))
        # The new splat is drawn. Its blended green is pale, so the margin is small: none of
        # the pixels before the edit has any.
        isGreen = lambda p: p[1] > max(p[0], p[2]) + 10
        self.assertGreater(self.countColor(after, isGreen), 100)

    def testTogglingStylesDrawsOneSet(self):
        # Half opaque splats: a set drawn twice would visibly change the blended color.
        path = self.createSplatStage(
            'tp38.usda', [(0, 0, 0)], colors=[self.RED], opacities=[0.5],
            scales=[(0.5, 0.5, 0.5)], extent=self.BOX)
        self.createProxy(path)
        self.setCamera(translate=(0, 0, 5))
        panel = mayaUtils.activeModelPanel()

        self.setStyle(panel, 'shaded', textures=True)
        reference = self.shot(panel, 'tp38_ref_textured.png')
        centerRef = self.samplePixel(reference, *self.center(reference))

        # Toggle back and forth; several reprs are alive during the next frames.
        for round_ in range(3):
            self.setStyle(panel, 'shaded', textures=False)
            untextured = self.shot(panel, 'tp38_untextured{}.png'.format(round_))
            self.assertImagesEqual(untextured, reference)
            self.setStyle(panel, 'shaded', textures=True)
            textured = self.shot(panel, 'tp38_textured{}.png'.format(round_))
            self.assertImagesEqual(textured, reference)
        # And the blend is the single-draw one (not more red than the first frame).
        self.assertEqual(self.samplePixel(textured, *self.center(textured)), centerRef)

    def testStyleSwitchShowsRightColorNextFrame(self):
        path = self.createSplatStage(
            'tp27.usda', [(0, 0, 0)], colors=[self.RED], scales=[(0.5, 0.5, 0.5)],
            extent=self.BOX)
        self.createProxy(path)
        self.setCamera(translate=(0, 0, 5))
        panel = mayaUtils.activeModelPanel()
        self.setStyle(panel, 'shaded', textures=True)
        first = self.shot(panel, 'tp27_textured.png')
        self.assertTrue(self.isRed(self.samplePixel(first, *self.center(first))))
        # The first frame after each switch draws the new item with the right color.
        self.setStyle(panel, 'shaded', textures=False)
        self.assertTrue(self.isRed(self.centerPixel(self.shot(panel, 'tp27_untextured.png'))))
        self.setStyle(panel, 'wireframe')
        self.shot(panel, 'tp27_wire.png')
        self.setStyle(panel, 'shaded', textures=True)
        self.assertTrue(self.isRed(self.centerPixel(self.shot(panel, 'tp27_back.png'))))
        self.setStyle(panel, 'shaded', textures=True, defaultMaterial=True)
        self.shot(panel, 'tp27_default.png')
        self.setStyle(panel, 'shaded', textures=True)
        self.assertTrue(self.isRed(self.centerPixel(self.shot(panel, 'tp27_back2.png'))))

    # ------------------------------------------------------------------
    # View cache: a cached order must never be drawn for another view
    # ------------------------------------------------------------------

    def assertBlueOnTop(self, image):
        r, _, b = self.overlapPixel(image)
        self.assertGreater(b, r, (r, b))

    def assertRedOnTop(self, image):
        r, _, b = self.overlapPixel(image)
        self.assertGreater(r, b, (r, b))

    def testTransformEditResorts(self):
        # Same camera before and after: only the new data can make the cached order stale.
        shape = self.drawOverlapping()
        panel = mayaUtils.activeModelPanel()
        cmds.modelPanel(panel, edit=True, camera=self.createCamera('camFront', self.FRONT))
        self.assertBlueOnTop(self.shot(panel, 'vc_transform_before.png'))

        # Turned around, the red splat (z=0) is in front of the blue one (now z=-0.2). The
        # overlap stays at the centre: the two splats swap their x.
        transform = cmds.listRelatives(shape, parent=True)[0]
        cmds.setAttr('{}.rotateY'.format(transform), 180)
        self.assertRedOnTop(self.shot(panel, 'vc_transform_after.png'))

    def testCameraMoveAndReturnResorts(self):
        # One camera, moved: the slot of the view is the same, only its matrix changes.
        self.drawOverlapping()
        panel = mayaUtils.activeModelPanel()
        camera = self.createCamera('camMoving', self.FRONT)
        cmds.modelPanel(panel, edit=True, camera=camera)
        reference = self.shot(panel, 'vc_move_ref.png')
        self.assertBlueOnTop(reference)

        cmds.setAttr('{}.translate'.format(camera), *self.BACK['translate'], type='float3')
        cmds.setAttr('{}.rotate'.format(camera), *self.BACK['rotate'], type='float3')
        self.assertRedOnTop(self.shot(panel, 'vc_move_back.png'))

        cmds.setAttr('{}.translate'.format(camera), *self.FRONT['translate'], type='float3')
        cmds.setAttr('{}.rotate'.format(camera), *self.FRONT['rotate'], type='float3')
        self.assertImagesEqual(self.shot(panel, 'vc_move_return.png'), reference)

    def testMoreViewsThanSlotsDrawSorted(self):
        # More cameras than the cache keeps slots for (kMaxSlots, 6), front and back
        # alternately. Each pane is drawn on its own, in turn: every draw then needs a slot that
        # was evicted, and must still get the order of its own camera.
        self.drawOverlapping()
        panes = []
        for i in range(7):
            placement = self.FRONT if i % 2 == 0 else self.BACK
            camera = self.createCamera('cam{}'.format(i), placement)
            panes.append((self.createModelPane(camera=camera), placement))
        for round_ in range(2):
            for i, (panel, placement) in enumerate(panes):
                image = self.snapshotPanel(panel, 'vc_slots{}_{}.png'.format(round_, i))
                if placement is self.FRONT:
                    self.assertBlueOnTop(image)
                else:
                    self.assertRedOnTop(image)


if __name__ == '__main__':
    fixturesUtils.runTests(globals())
