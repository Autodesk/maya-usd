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

import os
import unittest

from maya import cmds
from maya import standalone

import maya.internal.common.utils.componenttag as ctag_utils
import maya.internal.common.utils.geometry as geo_utils

from pxr import Sdf, Tf, Usd, UsdGeom, UsdUtils

from mayaUsd import lib as mayaUsdLib

import fixturesUtils
import meshRestPoseUtils as rp


# Properties written by the prim writer base class or the transform writer,
# not by the mesh converter.
_SKIPPED_PROPERTY_PREFIXES = ('xformOp', 'visibility', 'purpose', 'material:binding')


class testMeshConverter(unittest.TestCase):
    """Tests the UsdMayaMeshConverter Python bindings and that the converter
    writes the same mesh data as mayaUSDExport."""

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__)
        cls.temp_dir = os.path.abspath('.')

    @classmethod
    def tearDownClass(cls):
        standalone.uninitialize()

    def setUp(self):
        cmds.file(new=True, force=True)

    # ---------------------------------------------------------------- helpers

    def _export(self, mayaNode, name, **options):
        usdFile = os.path.join(self.temp_dir, 'testMeshConverter_%s.usda' % name)
        cmds.mayaUSDExport(file=usdFile, exportRoots=[mayaNode], shadingMode='none', **options)
        return Usd.Stage.Open(usdFile)

    def _comparableProperties(self, prim):
        """Returns {relative property path: {time: value}} for a prim and its
        GeomSubset children, skipping the properties the converter does not own."""
        result = {}
        prims = [prim] + [c for c in prim.GetChildren() if c.IsA(UsdGeom.Subset)]
        for p in prims:
            relPrim = p.GetPath().MakeRelativePath(prim.GetPath())
            for attr in p.GetAttributes():
                name = attr.GetName()
                if name.startswith(_SKIPPED_PROPERTY_PREFIXES) or not attr.HasAuthoredValue():
                    continue
                samples = {'default': attr.Get(Usd.TimeCode.Default())}
                for t in attr.GetTimeSamples():
                    samples[t] = attr.Get(t)
                result[str(relPrim) + '.' + name] = samples
        return result

    def _assertConvertedMatchesExport(self, mayaNode, name, **options):
        exported = self._export(mayaNode, name, **options)
        exportedPrim = exported.GetPrimAtPath('/' + mayaNode.split('|')[-1])
        self.assertTrue(exportedPrim.IsValid())

        stage = Usd.Stage.CreateInMemory()
        mesh = mayaUsdLib.MeshConverter.convertToUsdMesh(mayaNode, stage, '/m', options)
        self.assertTrue(mesh.GetPrim().IsValid())

        expected = self._comparableProperties(exportedPrim)
        actual = self._comparableProperties(mesh.GetPrim())
        self.assertEqual(sorted(expected.keys()), sorted(actual.keys()))
        for key in expected:
            self.assertEqual(expected[key], actual[key], key)

    # ------------------------------------------------------------ equivalence

    def testEquivalencePolyCube(self):
        cube = cmds.polyCube(name='cube')[0]
        self._assertConvertedMatchesExport(cube, 'polyCube')

    def testEquivalenceSubdiv(self):
        cube = cmds.polyCube(name='cube')[0]
        self._assertConvertedMatchesExport(cube, 'subdiv', defaultMeshScheme='catmullClark')

    def testEquivalenceOppositeAndSidedness(self):
        cube = cmds.polyCube(name='cube')[0]
        shape = cmds.listRelatives(cube, shapes=True)[0]
        cmds.setAttr(shape + '.doubleSided', 0)
        cmds.setAttr(shape + '.opposite', 1)
        self._assertConvertedMatchesExport(cube, 'opposite')

    def testEquivalenceUVsAndColorSets(self):
        cube = cmds.polyCube(name='cube')[0]
        cmds.polyUVSet(cube, create=True, uvSet='secondUVs')
        cmds.polyProjection(cube + '.f[*]', type='Planar', uvSetName='secondUVs')
        cmds.polyColorSet(cube, create=True, colorSet='rgbaSet', representation='RGBA')
        cmds.polyColorPerVertex(cube + '.vtx[0:3]', rgb=(1.0, 0.5, 0.25), a=0.5,
                                colorDisplayOption=True)
        self._assertConvertedMatchesExport(cube, 'uvsColorSets', exportColorSets=True)

    def testEquivalenceHoles(self):
        plane = cmds.polyPlane(name='plane', sx=3, sy=3)[0]
        cmds.polyHole(plane + '.f[4]', assignHole=True)
        self._assertConvertedMatchesExport(plane, 'holes')

    def testEquivalenceComponentTags(self):
        sphere = cmds.polySphere(name='sphere', sx=6, sy=6)[0]
        shape = geo_utils.extendToShape(sphere)
        ctag_utils.createTag(shape, 'top', ['f[18:23]', 'f[30:35]'])
        ctag_utils.createTag(shape, 'bottom', ['f[0:5]', 'f[24:29]'])
        self._assertConvertedMatchesExport(sphere, 'componentTags', exportComponentTags=True)

    # ---------------------------------------------------------------- options

    def testOptionsFromDictionary(self):
        cube = cmds.polyCube(name='cube')[0]
        stage = Usd.Stage.CreateInMemory()

        noUVs = mayaUsdLib.MeshConverter.convertToUsdMesh(
            cube, stage, '/noUVs', {'exportUVs': False})
        self.assertFalse(noUVs.GetPrim().HasAttribute('primvars:st'))

        # A value of the wrong type keeps the default (UVs exported), with a warning.
        with rp.WarningRecorder() as recorder:
            wrongType = mayaUsdLib.MeshConverter.convertToUsdMesh(
                cube, stage, '/wrongType', {'exportUVs': 'yes'})
        self.assertTrue(wrongType.GetPrim().HasAttribute('primvars:st'))
        self.assertTrue(
            recorder.contains("Mesh conversion option 'exportUVs'"), recorder.warnings)

        # Unknown keys are ignored.
        unknown = mayaUsdLib.MeshConverter.convertToUsdMesh(
            cube, stage, '/unknown', {'notAnOption': 1})
        self.assertTrue(unknown.GetPrim().HasAttribute('primvars:st'))

    def testIntOptionValues(self):
        # Python callers often pass ints for booleans and doubles, as mayaUSDExport accepts.
        cube = cmds.polyCube(name='cube')[0]
        stage = Usd.Stage.CreateInMemory()

        noUVs = mayaUsdLib.MeshConverter.convertToUsdMesh(cube, stage, '/noUVs', {'exportUVs': 0})
        self.assertFalse(noUVs.GetPrim().HasAttribute('primvars:st'))

        intUnit = mayaUsdLib.MeshConverter.convertToUsdMesh(
            cube, stage, '/intUnit', {'metersPerUnit': 1})
        doubleUnit = mayaUsdLib.MeshConverter.convertToUsdMesh(
            cube, stage, '/doubleUnit', {'metersPerUnit': 1.0})
        self.assertEqual(list(intUnit.GetPointsAttr().Get()),
                         list(doubleUnit.GetPointsAttr().Get()))

        # The int value took effect: meters, not the default centimeters.
        default = mayaUsdLib.MeshConverter.convertToUsdMesh(cube, stage, '/default')
        self.assertTrue(rp.pointsDiffer(intUnit.GetPointsAttr().Get(),
                                        default.GetPointsAttr().Get()))

    # ----------------------------------------------------------------- errors

    def testInvalidShapeCount(self):
        # In Python, the runtime errors issued by the converter are raised as
        # Tf.ErrorException, and no prim is created.
        stage = Usd.Stage.CreateInMemory()

        group = cmds.group(empty=True, name='emptyGroup')
        with self.assertRaises(Tf.ErrorException):
            mayaUsdLib.MeshConverter.convertToUsdMesh(group, stage, '/empty')
        self.assertFalse(stage.GetPrimAtPath('/empty'))

        cubeA = cmds.polyCube(name='cubeA')[0]
        cubeB = cmds.polyCube(name='cubeB')[0]
        shapeB = cmds.listRelatives(cubeB, shapes=True, fullPath=True)[0]
        cmds.parent(shapeB, cubeA, add=True, shape=True)
        with self.assertRaises(Tf.ErrorException):
            mayaUsdLib.MeshConverter.convertToUsdMesh(cubeA, stage, '/twoShapes')
        self.assertFalse(stage.GetPrimAtPath('/twoShapes'))

        with self.assertRaises(Tf.ErrorException):
            mayaUsdLib.MeshConverter.convertToUsdMesh('doesNotExist', stage, '/missing')
        self.assertFalse(stage.GetPrimAtPath('/missing'))

    def testFailureAuthorsNothing(self):
        # The input is validated before anything is authored: no ancestor is
        # left behind, and a spec that was already there is untouched.
        group = cmds.group(empty=True, name='emptyGroup')

        stage = Usd.Stage.CreateInMemory()
        with self.assertRaises(Tf.ErrorException):
            mayaUsdLib.MeshConverter.convertToUsdMesh(group, stage, '/a/b/m')
        self.assertFalse(stage.GetRootLayer().GetPrimAtPath('/a'))

        stage = Usd.Stage.CreateInMemory()
        stage.DefinePrim('/a', 'Xform')
        layerBefore = stage.GetRootLayer().ExportToString()
        with self.assertRaises(Tf.ErrorException):
            mayaUsdLib.MeshConverter.convertToUsdMesh(group, stage, '/a/b/m')
        self.assertEqual(stage.GetRootLayer().ExportToString(), layerBefore)

    def testMissingParents(self):
        cmds.polyCylinder(name='tube')
        stage = Usd.Stage.CreateInMemory()
        mesh = mayaUsdLib.MeshConverter.convertToUsdMesh('tube', stage, Sdf.Path('/a/b/tube'))
        prim = mesh.GetPrim()
        self.assertTrue(prim.IsValid())
        self.assertEqual(prim.GetTypeName(), 'Mesh')
        self.assertEqual(UsdGeom.Xformable(prim).GetOrderedXformOps(), [])
        self.assertFalse(prim.GetAttribute('xformOpOrder').HasAuthoredValue())

    def testTimeSampleOnlyWritesGprimAttrs(self):
        # A call that never passes the default time still gets the attributes
        # that can't be animated. Maya meshes are double-sided by default, and
        # the USD fallback is single-sided.
        cube = cmds.polyCube(name='cube')[0]
        flipped = cmds.polyCube(name='flipped')[0]
        flippedShape = cmds.listRelatives(flipped, shapes=True)[0]
        cmds.setAttr(flippedShape + '.doubleSided', 0)
        cmds.setAttr(flippedShape + '.opposite', 1)

        stage = Usd.Stage.CreateInMemory()
        mesh = mayaUsdLib.MeshConverter.convertToUsdMesh(
            cube, stage, '/cube', {'referenceObjectMode': 'defaultToMesh'},
            time=Usd.TimeCode(1))
        self.assertTrue(mesh.GetDoubleSidedAttr().Get(Usd.TimeCode.Default()))
        self.assertTrue(mesh.GetPrim().HasAttribute('primvars:' + UsdUtils.GetPrefName()))

        mesh = mayaUsdLib.MeshConverter.convertToUsdMesh(
            flipped, stage, '/flipped', time=Usd.TimeCode(1))
        self.assertEqual(mesh.GetOrientationAttr().Get(Usd.TimeCode.Default()),
                         UsdGeom.Tokens.leftHanded)

    # -------------------------------------------------------------- rest pose

    def testConverterRestPose(self):
        tube, _ = rp.buildTube()
        stage = Usd.Stage.CreateInMemory()
        mesh = mayaUsdLib.MeshConverter.convertToUsdMesh(
            tube, stage, '/tube', {'restPose': True})
        rp.assertPointsAlmostEqual(
            self, mesh.GetPointsAttr().Get(), rp.mayaPoints(rp.origShape(tube)))
        self.assertFalse(stage.GetPrimAtPath('/char_par'))

        deformed = mayaUsdLib.MeshConverter.convertToUsdMesh(tube, stage, '/deformed')
        rp.assertPointsAlmostEqual(
            self, deformed.GetPointsAttr().Get(), rp.mayaPoints(rp.finalShape(tube)))

    def testSkinSmoothWarns(self):
        cube = rp.buildSkinSmooth()
        stage = Usd.Stage.CreateInMemory()
        with rp.WarningRecorder() as recorder:
            mesh = mayaUsdLib.MeshConverter.convertToUsdMesh(
                cube, stage, '/smoothCube', {'restPose': True})
        self.assertTrue(recorder.contains('mesh-editing history'), recorder.warnings)

        finalPoints = rp.mayaPoints(rp.finalShape(cube))
        rp.assertPointsAlmostEqual(self, mesh.GetPointsAttr().Get(), finalPoints)
        finalMesh = mayaUsdLib.MeshConverter.convertToUsdMesh(cube, stage, '/final')
        self.assertEqual(list(mesh.GetFaceVertexCountsAttr().Get()),
                         list(finalMesh.GetFaceVertexCountsAttr().Get()))

    def testDeformerCycleWarns(self):
        cube = rp.buildDeformerCycle()
        stage = Usd.Stage.CreateInMemory()
        with rp.WarningRecorder() as recorder:
            mesh = mayaUsdLib.MeshConverter.convertToUsdMesh(
                cube, stage, '/cycleCube', {'restPose': True})
        self.assertTrue(recorder.contains('cycle in the deformer chain'), recorder.warnings)

        # No rest pose to find: the deformed mesh is written.
        rp.assertPointsAlmostEqual(
            self, mesh.GetPointsAttr().Get(), rp.mayaPoints(rp.finalShape(cube)))


if __name__ == '__main__':
    unittest.main(verbosity=2)
