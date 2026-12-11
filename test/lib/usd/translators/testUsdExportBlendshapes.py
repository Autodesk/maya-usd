#!/pxrpythonsubst
#
# Copyright 2020 Apple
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

import fixturesUtils
import maya.OpenMaya as om
from maya import cmds
from maya import standalone
from pxr import Usd
from pxr import UsdGeom
from pxr import UsdSkel


class TestUsdExportBlendshapes(unittest.TestCase):
    """
    Verify that exporting blend shapes from Maya works.
    """

    @classmethod
    def setUpClass(cls):
        cls.input_dir = fixturesUtils.setUpClass(__file__)
        cls.temp_dir = os.path.abspath('.')
        cls.scene_path = os.path.join(cls.input_dir, "UsdExportBlendShapesTest", "blendShapesExport.ma").replace("\\", "/")

    @classmethod
    def tearDownClass(cls):
        standalone.uninitialize()

    def testBlendShapesExport(self):
        # NOTE: (yliangsiew) Basic blendshape export test.
        om.MFileIO.newFile(True)
        parent = cmds.group(name="root", empty=True)
        base, _ = cmds.polyCube(name="base")
        cmds.parent(base, parent)
        target, _ = cmds.polyCube(name="blend")
        cmds.parent(target, parent)
        cmds.polyMoveVertex('{}.vtx[0:2]'.format(target), s=(1.0, 1.5, 1.0))

        cmds.blendShape(target, base, automatic=True)

        cmds.select(base, replace=True)
        temp_file = os.path.join(self.temp_dir, 'blendshape.usda')
        cmds.mayaUSDExport(f=temp_file, v=True, sl=True, ebs=True, skl="auto")

        stage = Usd.Stage.Open(temp_file)
        prim = stage.GetPrimAtPath("/root/base/blendShape")
        offsets = prim.GetAttribute("offsets").Get()

        for i, coords in enumerate(offsets):
            coords = list(coords)  # convert from GfVec3
            self.assertEqual(coords, [0, -0.25 if i < 2 else 0.25, 0])

        """
        Sample BlendShape prim:

        def BlendShape "blendShape"
        {
            uniform vector3f[] normalOffsets = [(0, 0, 0), (0, 0, 0), (0, 0, 0)]
            uniform vector3f[] offsets = [(0, -0.25, 0), (0, -0.25, 0), (0, 0.25, 0)]
            uniform int[] pointIndices = [0, 1, 2]
        }
        """

        # NOTE: (yliangsiew) Test simple inbetween setup.
        om.MFileIO.open(self.scene_path, None, True)
        cmds.select("basic_cube_2_inbetweens_no_anim|base", r=True)
        cmds.mayaUSDExport(f=temp_file, v=True, sl=True, ebs=True, skl="auto", skn="auto")
        stage = Usd.Stage.Open(temp_file)
        prim = stage.GetPrimAtPath("/basic_cube_2_inbetweens_no_anim/base/pCube2")
        blendShape = UsdSkel.BlendShape(prim)
        inbetweens = blendShape.GetInbetweens()
        self.assertEqual(len(inbetweens), 2)  # NOTE: (yliangsiew) This particular setup has two additional inbetweens.

        # NOTE: (yliangsiew) Test simple multiple targets setup.
        cmds.select("basic_cube_4_blendshapes_no_anim|base", r=True)
        cmds.mayaUSDExport(f=temp_file, v=True, sl=True, ebs=True, skl="auto", skn="auto")
        stage = Usd.Stage.Open(temp_file)
        prim = stage.GetPrimAtPath("/basic_cube_4_blendshapes_no_anim/base")
        blendShapes = prim.GetChildren()
        for bs in blendShapes:
            self.assertIn(bs.GetTypeName(), ['BlendShape', 'GeomSubset'])

        # NOTE: (yliangsiew) Test exporting empty blendshape targets.
        om.MFileIO.open(self.scene_path, None, True)
        cmds.select("cube_empty_blendshape_targets|base", r=True)
        cmds.mayaUSDExport(f=temp_file, v=True, sl=True, ebs=True, skl="auto", skn="auto", ignoreWarnings=True)
        stage = Usd.Stage.Open(temp_file)
        prim = stage.GetPrimAtPath("/cube_empty_blendshape_targets/base")
        blendShapes = prim.GetChildren()
        for bs in blendShapes:
            self.assertIn(bs.GetTypeName(), ['BlendShape', 'GeomSubset'])
            if bs.GetTypeName() == 'BlendShape':
                skelBS = UsdSkel.BlendShape(bs)
                normalsAttr = skelBS.GetNormalOffsetsAttr()
                offsetsAttr = skelBS.GetOffsetsAttr()
                normals = normalsAttr.Get()
                offsets = offsetsAttr.Get()
                self.assertEqual(len(normals), 0)
                self.assertEqual(len(offsets), 0)

        # NOTE: (yliangsiew) Test duplicate shape names across multiple meshes.
        cmds.select("basic_skinned_cube_duplicate_targets_names_across_meshes", r=True)
        cmds.mayaUSDExport(f=temp_file, v=True, sl=True, ebs=True, skl="auto", skn="auto", ignoreWarnings=True)
        stage = Usd.Stage.Open(temp_file)
        prim = stage.GetPrimAtPath("/basic_skinned_cube_duplicate_targets_names_across_meshes/base0")
        blendShapes = prim.GetChildren()
        self.assertEqual(len(blendShapes), 2)
        self.assertEqual(blendShapes[0].GetName(), "tgt1")
        self.assertEqual(blendShapes[1].GetName(), "tgt0")
        prim = stage.GetPrimAtPath("/basic_skinned_cube_duplicate_targets_names_across_meshes/base1")
        blendShapes = prim.GetChildren()
        self.assertEqual(len(blendShapes), 2)
        self.assertEqual(blendShapes[0].GetName(), "tgt1")
        self.assertEqual(blendShapes[1].GetName(), "tgt0")

    def testBlendShapesExportWithWeightFeedback(self):
        # A weight driven by other weights of the same deformer (combination shape) connects
        # the blendshape to itself. The base points must still be found and written.
        om.MFileIO.newFile(True)
        parent = cmds.group(name="root", empty=True)
        base, _ = cmds.polyCube(name="base")
        cmds.parent(base, parent)
        targets = []
        for i in range(3):
            target = cmds.duplicate(base, name="target{}".format(i))[0]
            cmds.move(0.0, 0.25 * (i + 1), 0.0, '{}.vtx[0]'.format(target), relative=True)
            targets.append(target)
        blendShape = cmds.blendShape(*(targets + [base]))[0]
        cmds.delete(targets)

        cmds.select(clear=True)
        joint = cmds.joint(name="joint")
        cmds.parent(joint, parent)
        cmds.skinCluster(joint, base, toSelectedBones=True)

        combo = cmds.createNode("multDoubleLinear")
        cmds.connectAttr('{}.weight[1]'.format(blendShape), '{}.input1'.format(combo))
        cmds.connectAttr('{}.weight[2]'.format(blendShape), '{}.input2'.format(combo))
        cmds.connectAttr('{}.output'.format(combo), '{}.weight[0]'.format(blendShape))

        cmds.select(parent, replace=True)
        temp_file = os.path.join(self.temp_dir, 'blendshapeWeightFeedback.usda')
        cmds.mayaUSDExport(f=temp_file, v=True, sl=True, ebs=True, skl="auto", skn="auto")

        stage = Usd.Stage.Open(temp_file)
        mesh = UsdGeom.Mesh(stage.GetPrimAtPath("/root/base"))
        self.assertTrue(mesh)
        points = mesh.GetPointsAttr().Get()
        self.assertIsNotNone(points)
        self.assertEqual(len(points), 8)
        self.assertEqual(list(mesh.GetFaceVertexCountsAttr().Get()), [4] * 6)
        self.assertEqual(len(mesh.GetFaceVertexIndicesAttr().Get()), 24)

        blendShapes = [
            child for child in mesh.GetPrim().GetChildren() if child.IsA(UsdSkel.BlendShape)]
        self.assertEqual(len(blendShapes), 3)

if __name__ == '__main__':
    unittest.main(verbosity=2)
