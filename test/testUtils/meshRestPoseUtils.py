#!/usr/bin/env python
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

"""Scene builders and helpers for the mesh rest-pose export tests."""

from maya import cmds
from maya import OpenMaya
import maya.api.OpenMaya as om

from mayaUsd import lib as mayaUsdLib


def buildTube():
    """A polyCylinder 'tube' in the hierarchy char_par|geos|tube, bent by a
    nonlinear bend deformer. Returns (transform full path, bend deformer)."""
    tube = cmds.polyCylinder(name='tube', height=4, subdivisionsHeight=10)[0]
    geos = cmds.group(tube, name='geos')
    cmds.group(geos, name='char_par')
    cmds.setAttr('geos.translateY', 2)
    bend, _ = cmds.nonLinear('char_par|geos|tube', type='bend', curvature=90)
    return '|char_par|geos|tube', bend


def buildClusterSkinCube():
    """A cube deformed by a cluster and then a skinCluster on two joints, one
    of them rotated. Returns the transform full path."""
    cube = cmds.polyCube(name='cube', height=2, subdivisionsHeight=4)[0]
    cmds.select(clear=True)
    j1 = cmds.joint(position=(0, -1, 0), name='rootJoint')
    j2 = cmds.joint(position=(0, 1, 0), name='tipJoint')
    _, clusterHandle = cmds.cluster(cube + '.vtx[0:1]')
    cmds.move(0, 0, 1, clusterHandle, relative=True)
    cmds.skinCluster(j1, j2, cube, toSelectedBones=True)
    cmds.setAttr(j1 + '.rotateZ', 30)
    # UsdSkel requires the skinned mesh and its skeleton under a common SkelRoot.
    group = cmds.group(cube, j1, name='skinnedGroup')
    return cmds.ls(group + '|' + cube, long=True)[0]


def buildSkinSmooth():
    """A skinned cube (rotated joint) followed by a polySmooth, so mesh-editing
    history sits after the deformer. Returns the transform full path."""
    cube = cmds.polyCube(name='smoothCube', height=2, subdivisionsHeight=2)[0]
    cmds.select(clear=True)
    j1 = cmds.joint(position=(0, -1, 0), name='smoothRoot')
    cmds.joint(position=(0, 1, 0), name='smoothTip')
    cmds.skinCluster(j1, cube, toSelectedBones=True)
    cmds.setAttr(j1 + '.rotateZ', 30)
    cmds.polySmooth(cube)
    return cmds.ls(cube, long=True)[0]


def buildDeformerCycle():
    """A cube deformed by two clusters whose geometry feeds each other: the
    second cluster's output drives both the mesh and the first cluster's input.
    Maya allows (and warns about) such cycles. Returns the transform full path."""
    cube = cmds.polyCube(name='cycleCube')[0]
    clusterA, handleA = cmds.cluster(cube + '.vtx[0:1]', name='cycleClusterA')
    cmds.move(0, 0, 1, handleA, relative=True)
    clusterB, handleB = cmds.cluster(cube + '.vtx[2:3]', name='cycleClusterB')
    cmds.move(0, 1, 0, handleB, relative=True)
    cmds.connectAttr(
        clusterB + '.outputGeometry[0]', clusterA + '.input[0].inputGeometry', force=True)
    return cmds.ls(cube, long=True)[0]


def _dagPath(name):
    sel = om.MSelectionList()
    sel.add(name)
    return sel.getDagPath(0)


def finalShape(transform):
    return cmds.listRelatives(transform, shapes=True, noIntermediate=True, fullPath=True)[0]


def origShape(transform):
    """The intermediate (Orig) mesh shape at the start of the deformer chain."""
    shape = finalShape(transform)
    origs = cmds.ls(cmds.listHistory(shape), type='mesh', intermediateObjects=True, long=True)
    if len(origs) != 1:
        raise RuntimeError('Expected one Orig shape for %s, found %s' % (transform, origs))
    return origs[0]


def mayaPoints(shape):
    """Object-space points of a Maya mesh shape, as a list of 3-tuples."""
    points = om.MFnMesh(_dagPath(shape)).getPoints(om.MSpace.kObject)
    return [(p.x, p.y, p.z) for p in points]


def deformerInputPoints(deformer, index=0):
    """Object-space points of a deformer's input[index].inputGeometry mesh, which
    is what a skinCluster or blendShape binds to."""
    sel = om.MSelectionList()
    sel.add('%s.input[%d].inputGeometry' % (deformer, index))
    meshData = sel.getPlug(0).asMObject()
    points = om.MFnMesh(meshData).getPoints(om.MSpace.kObject)
    return [(p.x, p.y, p.z) for p in points]


def assertPointsAlmostEqual(testCase, usdPoints, expected, places=4):
    testCase.assertEqual(len(usdPoints), len(expected))
    for i, (a, b) in enumerate(zip(usdPoints, expected)):
        for j in range(3):
            testCase.assertAlmostEqual(a[j], b[j], places=places, msg='point %d' % i)


def pointsDiffer(usdPoints, expected, tolerance=1e-3):
    if len(usdPoints) != len(expected):
        return True
    return any(abs(a[j] - b[j]) > tolerance
               for a, b in zip(usdPoints, expected) for j in range(3))


class WarningRecorder(object):
    """Context manager recording the Maya warnings issued in its scope."""

    def __enter__(self):
        # Flush warnings issued before entering, so they are not recorded.
        mayaUsdLib.DiagnosticDelegate.Flush()
        self.warnings = []

        def _onOutput(message, messageType, _):
            if messageType == OpenMaya.MCommandMessage.kWarning:
                self.warnings.append(message)

        self._callbackId = OpenMaya.MCommandMessage.addCommandOutputCallback(_onOutput, None)
        return self

    def __exit__(self, *args):
        mayaUsdLib.DiagnosticDelegate.Flush()
        OpenMaya.MMessage.removeCallback(self._callbackId)
        return False

    def contains(self, text):
        return any(text in w for w in self.warnings)
