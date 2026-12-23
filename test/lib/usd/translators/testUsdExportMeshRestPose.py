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

from pxr import Usd, UsdGeom

from mayaUsd import lib as mayaUsdLib

import fixturesUtils
import meshRestPoseUtils as rp


class testUsdExportMeshRestPose(unittest.TestCase):
    """Tests the restPose export option: mesh points come from the start of
    the deformer chain instead of the deformed result."""

    @classmethod
    def setUpClass(cls):
        cls.inputPath = fixturesUtils.setUpClass(__file__)
        cls.temp_dir = os.path.abspath('.')

    @classmethod
    def tearDownClass(cls):
        standalone.uninitialize()

    def setUp(self):
        cmds.file(new=True, force=True)
        self._stages = []

    def _usdFile(self, name):
        return os.path.join(self.temp_dir, 'UsdExportMeshRestPose_%s.usda' % name)

    def testRestPoseFlagAccepted(self):
        cmds.polyCube(name='pCube1')
        usdFile = self._usdFile('flagAccepted')
        cmds.mayaUSDExport(file=usdFile, restPose=True, shadingMode='none')
        stage = Usd.Stage.Open(usdFile)
        self.assertTrue(stage.GetPrimAtPath('/pCube1').IsValid())

    def testRestPoseInPythonExportArgs(self):
        # Python prim writers must be able to read the option, like every other
        # export option.
        seen = []

        class RestPoseProbeWriter(mayaUsdLib.PrimWriter):
            @classmethod
            def CanExport(cls, exportArgs, exportObj=None):
                seen.append(exportArgs.restPose)
                return mayaUsdLib.PrimWriter.ContextSupport.Unsupported

        mayaUsdLib.PrimWriter.Register(RestPoseProbeWriter, 'locator')
        cmds.spaceLocator(name='probe')
        for restPose in (True, False):
            del seen[:]
            cmds.mayaUSDExport(file=self._usdFile('pythonArgs'), restPose=restPose,
                               shadingMode='none')
            self.assertEqual(set(seen), {restPose})

    def _exportMesh(self, name, meshName, **options):
        """Exports the scene and returns the Mesh prim named meshName."""
        usdFile = self._usdFile(name)
        options.setdefault('shadingMode', 'none')
        cmds.mayaUSDExport(file=usdFile, mergeTransformAndShape=True, **options)
        stage = Usd.Stage.Open(usdFile)
        # Keep the stage alive for as long as the test uses the returned prim.
        self._stages.append(stage)
        for prim in stage.Traverse():
            if prim.GetName() == meshName and prim.IsA(UsdGeom.Mesh):
                return UsdGeom.Mesh(prim)
        self.fail('No Mesh prim named %s in %s' % (meshName, usdFile))

    def _subsetIndices(self, mesh):
        return {s.GetPrim().GetName(): list(s.GetIndicesAttr().Get())
                for s in UsdGeom.Subset.GetAllGeomSubsets(mesh)}

    def testTubeRestPose(self):
        tube, _ = rp.buildTube()
        restPoints = rp.mayaPoints(rp.origShape(tube))

        rest = self._exportMesh('tubeRest', 'tube', restPose=True, exportComponentTags=True)
        restUsdPoints = rest.GetPointsAttr().Get()
        rp.assertPointsAlmostEqual(self, restUsdPoints, restPoints)
        self.assertEqual(
            list(rest.GetExtentAttr().Get()),
            list(UsdGeom.PointBased.ComputeExtent(restUsdPoints)))

        deformed = self._exportMesh('tubeDeformed', 'tube', restPose=False,
                                    exportComponentTags=True)
        self.assertTrue(rp.pointsDiffer(deformed.GetPointsAttr().Get(), restPoints))

        self.assertEqual(list(rest.GetPrim().GetAttribute('primvars:st').Get()),
                         list(deformed.GetPrim().GetAttribute('primvars:st').Get()))
        self.assertEqual(self._subsetIndices(rest), self._subsetIndices(deformed))
        self.assertEqual(sorted(self._subsetIndices(rest).keys()), ['bottom', 'sides', 'top'])

    def testClusterSkinRestPose(self):
        # The skinning is bound to the skinCluster input, past the cluster, so the
        # rest pose must keep those points: points from the Orig shape would not
        # match the binding and UsdSkel would not reproduce the Maya deformation.
        cube = rp.buildClusterSkinCube()
        skinCluster = cmds.ls(cmds.listHistory(cube), type='skinCluster')[0]
        bindPoints = rp.deformerInputPoints(skinCluster)
        self.assertTrue(rp.pointsDiffer(bindPoints, rp.mayaPoints(rp.origShape(cube))),
                        'the cluster must move points before the skinCluster')

        mesh = self._exportMesh('clusterSkin', 'cube', restPose=True,
                                exportSkin='auto', exportSkels='auto')
        rp.assertPointsAlmostEqual(self, mesh.GetPointsAttr().Get(), bindPoints)
        self.assertTrue(mesh.GetPrim().HasAttribute('primvars:skel:jointIndices'))

        plain = self._exportMesh('clusterSkinPlain', 'cube', restPose=False,
                                 exportSkin='auto', exportSkels='auto')
        self.assertEqual(list(mesh.GetPointsAttr().Get()), list(plain.GetPointsAttr().Get()))
        self.assertEqual(list(mesh.GetPrim().GetAttribute('primvars:skel:geomBindTransform').Get()),
                         list(plain.GetPrim().GetAttribute('primvars:skel:geomBindTransform').Get()))

    def testClusterBlendShapeRestPose(self):
        # Blend shape offsets are relative to the blendShape input, so the rest
        # pose must keep the same points as a plain blend shape export.
        base = cmds.polyCube(name='base', subdivisionsHeight=2)[0]
        target = cmds.polyCube(name='target', subdivisionsHeight=2)[0]
        cmds.polyMoveVertex(target + '.vtx[0:2]', translate=(0, 0.5, 0))
        _, clusterHandle = cmds.cluster(base + '.vtx[4:5]')
        cmds.move(0, 0, 1, clusterHandle, relative=True)
        blendShape = cmds.blendShape(target, base)[0]
        cmds.setAttr(blendShape + '.w[0]', 1.0)
        cmds.delete(target)
        # UsdSkel requires the mesh under a group that becomes the SkelRoot.
        group = cmds.group(base, name='blendGroup')
        cmds.select(group, replace=True)

        # The cluster upstream of the blendShape fails the blend shape pre-export
        # checks unless they are skipped.
        options = dict(exportBlendShapes=True, exportSkels='auto', selection=True,
                       ignoreWarnings=True)
        rest = self._exportMesh('clusterBlendShapeRest', 'base', restPose=True, **options)
        plain = self._exportMesh('clusterBlendShapePlain', 'base', restPose=False, **options)
        rp.assertPointsAlmostEqual(
            self, rest.GetPointsAttr().Get(), rp.deformerInputPoints(blendShape))
        self.assertEqual(list(rest.GetPointsAttr().Get()), list(plain.GetPointsAttr().Get()))
        self.assertTrue(rest.GetPrim().HasAttribute('skel:blendShapes'))

    def testAnimatedRestPoseIsStatic(self):
        tube, bend = rp.buildTube()
        cmds.setKeyframe(bend, attribute='curvature', time=1, value=0)
        cmds.setKeyframe(bend, attribute='curvature', time=10, value=90)

        animated = self._exportMesh('animatedDeformed', 'tube', frameRange=(1, 10))
        self.assertGreater(animated.GetPointsAttr().GetNumTimeSamples(), 0)

        mesh = self._exportMesh('animatedRest', 'tube', frameRange=(1, 10), restPose=True)
        self.assertEqual(mesh.GetPointsAttr().GetNumTimeSamples(), 0)
        self.assertEqual(mesh.GetPrim().GetAttribute('primvars:st').GetNumTimeSamples(), 0)
        rp.assertPointsAlmostEqual(
            self, mesh.GetPointsAttr().Get(), rp.mayaPoints(rp.origShape(tube)))

    def testNoDeformers(self):
        cmds.polyCube(name='plainCube')
        with rp.WarningRecorder() as recorder:
            rest = self._exportMesh('noDeformersRest', 'plainCube', restPose=True)
        self.assertEqual(recorder.warnings, [])
        plain = self._exportMesh('noDeformersPlain', 'plainCube', restPose=False)
        self.assertEqual(list(rest.GetPointsAttr().Get()), list(plain.GetPointsAttr().Get()))

    def testNoDeformersHistoryAnimationKept(self):
        # Without deformers there is no rest pose to take, so animated
        # mesh-editing history exports as it does without restPose.
        cube = cmds.polyCube(name='bevelCube')[0]
        bevel = cmds.polyBevel3(cube + '.e[0]', offset=0.1)[0]
        cmds.setKeyframe(bevel, attribute='offset', time=1, value=0.1)
        cmds.setKeyframe(bevel, attribute='offset', time=10, value=0.4)

        plain = self._exportMesh('bevelPlain', 'bevelCube', frameRange=(1, 10))
        rest = self._exportMesh('bevelRest', 'bevelCube', frameRange=(1, 10), restPose=True)
        points = rest.GetPointsAttr()
        self.assertEqual(points.GetNumTimeSamples(), plain.GetPointsAttr().GetNumTimeSamples())
        self.assertGreater(points.GetNumTimeSamples(), 1)
        self.assertNotEqual(list(points.Get(1)), list(points.Get(10)))

    def testUnits(self):
        rp.buildTube()
        restCm = self._exportMesh('unitsRestCm', 'tube', restPose=True, unit='cm')
        restM = self._exportMesh('unitsRestM', 'tube', restPose=True, unit='m')
        scaled = [(p[0] * 0.01, p[1] * 0.01, p[2] * 0.01) for p in restCm.GetPointsAttr().Get()]
        rp.assertPointsAlmostEqual(self, restM.GetPointsAttr().Get(), scaled, places=6)

    def testLegacyGroupPartsChain(self):
        # Without component tags, Maya puts groupParts nodes between deformers.
        # The rest pose walk must pass through them.
        previous = cmds.optionVar(q='deformationUseComponentTags')
        cmds.optionVar(iv=('deformationUseComponentTags', 0))
        try:
            tube = cmds.polyCylinder(name='tube', height=4, subdivisionsHeight=10)[0]
            _, clusterHandle = cmds.cluster(tube + '.vtx[0:9]')
            cmds.move(0, 0, 1, clusterHandle, relative=True)
            cmds.nonLinear(tube, type='bend', curvature=90)
        finally:
            cmds.optionVar(iv=('deformationUseComponentTags', previous))
        tube = cmds.ls(tube, long=True)[0]
        shape = rp.finalShape(tube)

        # The bend input must come from a groupParts node fed by the cluster.
        bend = cmds.ls(cmds.listHistory(shape), type='nonLinear')[0]
        bendInput = cmds.listConnections(bend + '.input[0].inputGeometry', source=True)
        self.assertEqual(cmds.nodeType(bendInput[0]), 'groupParts',
                         'expected a legacy deformer chain with groupParts nodes')

        with rp.WarningRecorder() as recorder:
            mesh = self._exportMesh('legacyGroupParts', 'tube', restPose=True)
        rp.assertPointsAlmostEqual(
            self, mesh.GetPointsAttr().Get(), rp.mayaPoints(rp.origShape(tube)))
        self.assertFalse(recorder.contains('mesh-editing history'), recorder.warnings)

    def testRestPoseSkelRootExtentsAnimate(self):
        # The skeleton animation is still exported with the rest pose, so the
        # SkelRoot bounds must keep following it.
        rp.buildClusterSkinCube()
        cmds.setKeyframe('rootJoint', attribute='rotateZ', time=1, value=0)
        cmds.setKeyframe('rootJoint', attribute='rotateZ', time=10, value=60)

        mesh = self._exportMesh('skelExtents', 'cube', restPose=True, frameRange=(1, 10),
                                exportSkin='auto', exportSkels='auto')
        skelRoot = mesh.GetPrim().GetStage().GetPrimAtPath('/skinnedGroup')
        self.assertTrue(skelRoot.IsValid())
        self.assertGreater(UsdGeom.Boundable(skelRoot).GetExtentAttr().GetNumTimeSamples(), 0)


if __name__ == '__main__':
    unittest.main(verbosity=2)
