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
import mayaUtils

from maya import cmds
from maya import OpenMaya as OM

from mayaUsd import lib as mayaUsdLib

import os
import platform
import shutil
import struct
import tempfile
import unittest
import zlib


_MALFORMED_TOPOLOGY_USDA = '''#usda 1.0
(
    defaultPrim = "Root"
    upAxis = "Y"
)

def Xform "Root"
{
    def Mesh "ValidMesh"
    {
        float3[] extent = [(-1, -1, 0), (1, 1, 0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        uniform token subdivisionScheme = "none"
    }

    def Mesh "NegativeIndexMesh"
    {
        float3[] extent = [(-1, -1, 0), (1, 1, 0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, -1]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        color3f[] primvars:displayColor = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 0)] (
            interpolation = "faceVarying"
        )
        uniform token subdivisionScheme = "none"
        double3 xformOp:translate = (3, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "IndexCountMismatchMesh"
    {
        float3[] extent = [(-1, -1, 0), (1, 1, 0)]
        int[] faceVertexCounts = [4, 4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        uniform token subdivisionScheme = "none"
        double3 xformOp:translate = (6, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "NegativeCountMesh"
    {
        float3[] extent = [(-1, -1, 0), (1, 1, 0)]
        int[] faceVertexCounts = [5, -1]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        uniform token subdivisionScheme = "none"
        double3 xformOp:translate = (9, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "CountOverflowMesh"
    {
        float3[] extent = [(-1, -1, 0), (1, 1, 0)]
        int[] faceVertexCounts = [2147483647, 2147483647, 6]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        uniform token subdivisionScheme = "none"
        double3 xformOp:translate = (12, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "IndexOutOfRangeMesh"
    {
        float3[] extent = [(-1, -1, 0), (1, 1, 0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 1000000]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        uniform token subdivisionScheme = "none"
        double3 xformOp:translate = (15, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
'''

_TEXTURED_PLANE_USDA = '''#usda 1.0
(
    defaultPrim = "Root"
    upAxis = "Y"
)

def Xform "Root"
{
    def Mesh "Plane" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        float3[] extent = [(-1, -1, 0), (1, 1, 0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
        uniform token subdivisionScheme = "none"
        rel material:binding = </Root/Material>
    }

    def Material "Material"
    {
        token outputs:surface.connect = </Root/Material/Surface.outputs:surface>

        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor.connect = </Root/Material/Texture.outputs:rgb>
            token outputs:surface
        }

        def Shader "Texture"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @./TEXTURE_FILE_NAME@
            float2 inputs:st.connect = </Root/Material/StReader.outputs:result>
            float3 outputs:rgb
        }

        def Shader "StReader"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
}
'''

_INJECTION_MARKER = 'mayaUsdTestMelInjectionMarker'


def _writePng(path):
    """Writes a 1x1 white RGB PNG file."""
    def chunk(tag, data):
        crc = zlib.crc32(tag + data) & 0xffffffff
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', crc)

    header = struct.pack('>IIBBBBB', 1, 1, 8, 2, 0, 0, 0)
    pixels = zlib.compress(b'\x00\xff\xff\xff')
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n')
        f.write(chunk(b'IHDR', header))
        f.write(chunk(b'IDAT', pixels))
        f.write(chunk(b'IEND', b''))


class testVP2RenderDelegateMalformedInput(unittest.TestCase):
    """
    Test that VP2 handles hostile or malformed USD data safely.
    """

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__, initializeStandalone=False, loadPlugin=False)
        mayaUtils.loadPlugin("mayaUsdPlugin")
        cmds.flushIdleQueue(resume=True)

    def setUp(self):
        cmds.file(force=True, new=True)
        self._tempDir = tempfile.mkdtemp(prefix='mayaUsdMalformedInput')
        self._messages = []
        self._callback = None

    def tearDown(self):
        self._stopRecording()
        cmds.file(force=True, new=True)
        shutil.rmtree(self._tempDir, ignore_errors=True)

    def _onCommandOutput(self, message, messageType, _):
        if messageType == OM.MCommandMessage.kWarning:
            self._messages.append(message)

    def _startRecording(self):
        mayaUsdLib.DiagnosticDelegate.Flush()
        self._messages = []
        self._callback = OM.MCommandMessage.addCommandOutputCallback(self._onCommandOutput)

    def _stopRecording(self):
        if self._callback is None:
            return list(self._messages)
        mayaUsdLib.DiagnosticDelegate.Flush()
        OM.MMessage.removeCallback(self._callback)
        self._callback = None
        return list(self._messages)

    def _writeLayer(self, fileName, contents):
        path = os.path.join(self._tempDir, fileName)
        with open(path, 'w') as f:
            f.write(contents)
        return path

    def _drawStage(self, usdFile):
        mayaUtils.createProxyFromFile(usdFile)
        cmds.viewFit(all=True)
        cmds.refresh(force=True)

    def testInvalidFaceVertexData(self):
        """Meshes with negative or out of range face vertex indices, negative face vertex
        counts, or counts that do not add up to the number of indices (including when their
        sum overflows an int) are not drawn, with a warning, instead of being used to size and
        index the mesh lookup tables and buffers. Valid meshes are unaffected."""
        usdFile = self._writeLayer('malformedTopology.usda', _MALFORMED_TOPOLOGY_USDA)

        self._startRecording()
        self._drawStage(usdFile)
        warnings = self._stopRecording()

        invalidTopologyWarnings = [w for w in warnings if 'Not drawing mesh' in w]
        for meshName in ('NegativeIndexMesh', 'IndexCountMismatchMesh', 'NegativeCountMesh',
                         'CountOverflowMesh', 'IndexOutOfRangeMesh'):
            self.assertTrue(
                any(meshName in w for w in invalidTopologyWarnings),
                'No invalid topology warning for {}. Warnings: {}'.format(meshName, warnings))
        self.assertFalse(
            any('ValidMesh' in w for w in invalidTopologyWarnings),
            'Valid mesh reported as invalid. Warnings: {}'.format(warnings))

    @unittest.skipIf(
        platform.system() == 'Windows', 'Windows file names cannot contain double quotes.')
    @unittest.skipUnless(
        os.getenv('MAYA_HAS_COLOR_MANAGEMENT_SUPPORT_API', 'FALSE') == 'TRUE',
        'Test requires OCIO API in Maya SDK.')
    def testTextureFileRuleIsEscaped(self):
        """A texture path is passed to colorManagementFileRules as a single MEL string,
        so quotes in the file name cannot end the string and run other commands."""
        cmds.optionVar(remove=_INJECTION_MARKER)
        cmEnabled = cmds.colorManagementPrefs(query=True, cmEnabled=True)
        cmds.colorManagementPrefs(edit=True, cmEnabled=True)
        self.addCleanup(cmds.colorManagementPrefs, edit=True, cmEnabled=cmEnabled)
        self.addCleanup(cmds.optionVar, remove=_INJECTION_MARKER)

        textureName = (
            'texture";optionVar -iv ' + _INJECTION_MARKER
            + ' 1;string $mayaUsdTestTail = ".png')
        _writePng(os.path.join(self._tempDir, textureName))
        usdFile = self._writeLayer(
            'texturedPlane.usda', _TEXTURED_PLANE_USDA.replace('TEXTURE_FILE_NAME', textureName))

        panel = mayaUtils.activeModelPanel()
        cmds.modelEditor(panel, edit=True, displayTextures=True)
        self._drawStage(usdFile)
        cmds.flushIdleQueue()

        self.assertFalse(
            cmds.optionVar(exists=_INJECTION_MARKER),
            'The texture file name was executed as MEL by the color management file rules.')


if __name__ == '__main__':
    fixturesUtils.runTests(globals())
