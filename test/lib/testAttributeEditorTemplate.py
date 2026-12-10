#!/usr/bin/env python

#
# Copyright 2023 Autodesk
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

from __future__ import print_function
import unittest

import mayaUtils
import fixturesUtils
import testUtils

from maya import cmds
from maya import mel
import maya.internal.common.ufe_ae.template as ufeAeTemplate

from mayaUsdLibRegisterStrings import getMayaUsdLibString
import mayaUsd_createStageWithNewLayer
import mayaUsd.lib
import mayaUsd.ufe

import ufe

try:
    from pxr import UsdVol
except ImportError:
    UsdVol = None

SPLAT_SCHEMA_NAME = 'ParticleField3DGaussianSplat'
DRAW_MODE_KEY = 'AdskMayaGSplats:drawMode'
DENSITY_KEY = 'AdskMayaGSplats:density'
RADIANCE_QUALITY_KEY = 'AdskMayaGSplats:radianceQuality'

class AttributeEditorTemplateTestCase(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        fixturesUtils.readOnlySetUpClass(__file__, initializeStandalone=False)

    def setUp(self):
        cmds.file(new=True, force=True)
        cmds.select(clear=True)

    def searchForMayaControl(self, controlOrLayout, mayaControlCmd, labelToFind):
        '''Helper function to search for a Maya control or layout with the label
        matching the input string <p labelToFind>. The type of the control being
        searched for is also given as input <p mayaControlCmd>.
        '''
        if mayaControlCmd(controlOrLayout, exists=True):
            if mayaControlCmd(controlOrLayout, q=True, label=True) == labelToFind:
                return controlOrLayout

        if controlOrLayout:
            childrenOfLayout = cmds.layout(controlOrLayout, q=True, ca=True)
            if childrenOfLayout:
                for child in childrenOfLayout:
                    child = controlOrLayout + '|' + child
                    if cmds.layout(child, exists=True):
                        foundControl = self.searchForMayaControl(child, mayaControlCmd, labelToFind)
                        if foundControl:
                            return foundControl
                    elif mayaControlCmd(child, exists=True):
                        if mayaControlCmd(child, q=True, label=True) == labelToFind:
                            return child
        return None
    
    def findAllFrameLayoutLabels(self, startLayout):
        '''
        Find all child frame layout and return a list of their labels.
        '''
        found = []
        
        if not startLayout:
            return found
            
        childrenOfLayout = cmds.layout(startLayout, q=True, ca=True)
        if not childrenOfLayout:
            return found
            
        for child in childrenOfLayout:
            child = startLayout + '|' + child
            if cmds.frameLayout(child, exists=True):
                found.append(cmds.frameLayout(child, q=True, label=True))
            elif cmds.layout(child, exists=True):
                found += self.findAllFrameLayoutLabels(child)
                    
        return found

    def findExpandedFrameLayout(self, startLayout, labelToFind, primPath):
        '''
        Find and expand the given frame layout and return the new updated layout.
        We unfortunately need to explicitly update the AE for this to work.
        '''
        frameLayout = self.searchForMayaControl(startLayout, cmds.frameLayout, labelToFind)
        self.assertIsNotNone(frameLayout, 'Could not find "%s" frameLayout' % labelToFind)
        self.expandFrameLayout(frameLayout, primPath)
        return self.searchForMayaControl(startLayout, cmds.frameLayout, labelToFind)
    
    def expandFrameLayout(self, frameLayout, primPath):
        '''
        Expand the given frame layout and refresh the AE.
        You will need to find the layout again after that since it might have changed name.
        '''
        cmds.frameLayout(frameLayout, edit=True, collapse=False)
        mel.eval('''updateAE "%s"''' % primPath)

    def findAllNonLayout(self, startLayout):
        '''
        Find all child non-layout controls and return them as a list.
        '''
        found = []
        
        if not startLayout:
            return found
            
        childrenOfLayout = cmds.layout(startLayout, q=True, ca=True)
        if not childrenOfLayout:
            return found
            
        for child in childrenOfLayout:
            child = startLayout + '|' + child
            if cmds.layout(child, exists=True):
                found += self.findAllNonLayout(child)
            else:
                found.append(child)
                    
        return found

    def attrEdFormLayoutName(self, obj):
        # Ufe runtime name (USD) was added to formLayout name in 2022.2.
        attrEdLayout = 'AttrEdUSD%sFormLayout' if mayaUtils.mayaMajorMinorVersions() >= (2022, 2) else 'AttrEd%sFormLayout'
        formLayoutName = attrEdLayout % obj
        return formLayoutName
    
    def testAETemplate(self):
        '''Simple test to check the Attribute Editor template has no scripting errors
        which prevent it from being used. When that happens there is no layout in AE
        for USD prims. All attributes are just listed one after another.'''

        # Create a simple USD scene with a single prim.
        cmds.file(new=True, force=True)

        proxyShape = mayaUsd_createStageWithNewLayer.createStageWithNewLayer()
        proxyShapePath = ufe.PathString.path(proxyShape)
        proxyShapeItem = ufe.Hierarchy.createItem(proxyShapePath)

        # Create a Capsule via contextOps menu. Not all versions of Maya automatically
        # select the prim from 'Add New Prim', so always select it here.
        proxyShapeContextOps = ufe.ContextOps.contextOps(proxyShapeItem)
        proxyShapeContextOps.doOp(['Add New Prim', 'Capsule'])
        fullPrimPath = proxyShape + ",/Capsule1"
        cmds.select(fullPrimPath)

        # Enable the display of Array Attributes.
        cmds.optionVar(intValue=('mayaUSD_AEShowArrayAttributes', 1))

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        # --------------------------------------------------------------------------------
        # Test the 'buildUI' method of template.
        # --------------------------------------------------------------------------------
        
        # In the AE there is a formLayout for each USD prim type. We start
        # by making sure we can find the one for capsule.
        capsuleFormLayout = self.attrEdFormLayoutName('Capsule')
        self.assertTrue(cmds.formLayout(capsuleFormLayout, exists=True))
        startLayout = cmds.formLayout(capsuleFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Capsule formLayout')

        # We should have a frameLayout called 'Capsule' in the template.
        # If there is a scripting error in the template, this layout will be missing.
        frameLayout = self.findExpandedFrameLayout(startLayout, 'Capsule', fullPrimPath)
        self.assertIsNotNone(frameLayout, 'Could not find Capsule frameLayout')

        # We should also have float slider controls for 'Height' & 'Radius'.
        # Note: During Maya 2024 the controls were switched from floatFieldGrp to floatSliderGrp.
        heightControl1 = self.searchForMayaControl(frameLayout, cmds.floatSliderGrp, 'Height')
        heightControl2 = self.searchForMayaControl(frameLayout, cmds.floatFieldGrp, 'Height')
        self.assertTrue(heightControl1 or heightControl2, 'Could not find Capsule Height control')
        radiusControl1 = self.searchForMayaControl(frameLayout, cmds.floatSliderGrp, 'Radius')
        radiusControl2 = self.searchForMayaControl(frameLayout, cmds.floatFieldGrp, 'Radius')
        self.assertIsNotNone(radiusControl1 or radiusControl2, 'Could not find Capsule Radius control')

        # Since we enabled array attributes we should have an 'Extent' attribute.
        if mayaUtils.mayaMajorVersion() <= 2022:
            # In maya 2022, Python 2, the Extent attribute is now in a Boundable section.
            #
            # Note: in Maya 2022, in preflight, the layout cannot be found for some reaon,
            #       even though it works when run locally.
            pass

            # boundableLayout = self.findExpandedFrameLayout(startLayout, 'Boundable', fullPrimPath)
            # self.assertIsNotNone(boundableLayout, 'Could not find "Boundable" frameLayout')

            # self.expandFrameLayout(boundableLayout, fullPrimPath)
            # capsuleFormLayout = self.attrEdFormLayoutName('Capsule')
            # self.assertTrue(cmds.formLayout(capsuleFormLayout, exists=True))
            # startLayout = cmds.formLayout(capsuleFormLayout, query=True, fullPathName=True)
            # self.assertIsNotNone(startLayout, 'Could not get full path for Capsule formLayout')
            # boundableLayout = self.findExpandedFrameLayout(startLayout, 'Boundable', fullPrimPath)
            # self.assertIsNotNone(boundableLayout, 'Could not find "Boundable" frameLayout')

            # extentControl = self.searchForMayaControl(boundableLayout, cmds.text, 'Extent')
            # self.assertIsNotNone(extentControl, 'Could not find Capsule Extent control')
        else:
            extentControl = self.searchForMayaControl(frameLayout, cmds.text, 'Extent')
            self.assertIsNotNone(extentControl, 'Could not find Capsule Extent control')

        # --------------------------------------------------------------------------------
        # Test the 'createMetadataSection' method of template.
        # --------------------------------------------------------------------------------

        # We should have a frameLayout called 'Metadata' in the template.
        # If there is a scripting error in the template, this layout will be missing.
        frameLayout = self.findExpandedFrameLayout(startLayout, getMayaUsdLibString('kLabelMetadata'), fullPrimPath)
        self.assertIsNotNone(frameLayout, 'Could not find Metadata frameLayout')

        # Create a SphereLight via contextOps menu.
        # This prim type has applied schemas.
        proxyShapeContextOps = ufe.ContextOps.contextOps(proxyShapeItem)
        proxyShapeContextOps.doOp(['Add New Prim', 'SphereLight'])
        cmds.select(proxyShape + ",/SphereLight1")
        maya.mel.eval('openAEWindow')

        # Make sure we can find formLayout for the SphereLight.
        lightFormLayout = self.attrEdFormLayoutName('SphereLight')
        self.assertTrue(cmds.formLayout(lightFormLayout, exists=True))
        startLayout = cmds.formLayout(lightFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for SphereLight formLayout')

        # --------------------------------------------------------------------------------
        # Test the 'createCustomExtraAttrs' method of template.
        # --------------------------------------------------------------------------------

        # Create a PhysicsScene via contextOps menu.
        # This prim type has extra attributes.
        proxyShapeContextOps = ufe.ContextOps.contextOps(proxyShapeItem)
        proxyShapeContextOps.doOp(['Add New Prim', 'PhysicsScene'])

        # due to changes in EMSUSD-2948 we now populate based on the concrete prim definition (primDef.GetPropertyNames())
        # so we add a custom attr so it appears in the Extra Attributes section
        from pxr import Sdf
        usdPrim = mayaUsd.ufe.ufePathToPrim(proxyShape + ",/PhysicsScene1")
        usdAttr = usdPrim.CreateAttribute("testExtraAttr", Sdf.ValueTypeNames.String, True)
        usdAttr.Set("testValue")

        cmds.select(proxyShape + ",/PhysicsScene1")
        maya.mel.eval('openAEWindow')

        # Make sure we can find formLayout for the PhysicsScene.
        lightFormLayout = self.attrEdFormLayoutName('PhysicsScene')
        self.assertTrue(cmds.formLayout(lightFormLayout, exists=True))
        startLayout = cmds.formLayout(lightFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for PhysicsScene formLayout')

        sectionName = maya.mel.eval("uiRes(\"s_TPStemplateStrings.rExtraAttributes\");")
        frameLayout = self.searchForMayaControl(startLayout, cmds.frameLayout, sectionName)
        self.assertIsNotNone(frameLayout, 'Could not find Extra Attributes frameLayout')

    def testCreateDisplaySection(self):
        '''Simple test for the createDisplaySection in AE template.'''

        # Create a simple USD scene with a single prim.
        cmds.file(new=True, force=True)

        proxyShape = mayaUsd_createStageWithNewLayer.createStageWithNewLayer()
        proxyShapePath = ufe.PathString.path(proxyShape)
        proxyShapeItem = ufe.Hierarchy.createItem(proxyShapePath)

        # Create a Capsule via contextOps menu. Not all versions of Maya automatically
        # select the prim from 'Add New Prim', so always select it here.
        proxyShapeContextOps = ufe.ContextOps.contextOps(proxyShapeItem)
        proxyShapeContextOps.doOp(['Add New Prim', 'Capsule'])
        fullPrimPath = proxyShape + ",/Capsule1"
        cmds.select(fullPrimPath)

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        def findDisplayLayout():
            capsuleFormLayout = self.attrEdFormLayoutName('Capsule')
            startLayout = cmds.formLayout(capsuleFormLayout, query=True, fullPathName=True)
            kDisplay = maya.mel.eval('uiRes(\"m_AEdagNodeTemplate.kDisplay\");')
            return self.findExpandedFrameLayout(startLayout, kDisplay, fullPrimPath)


        # --------------------------------------------------------------------------------
        # Test the 'createDisplaySection' method of template.
        # --------------------------------------------------------------------------------
        displayLayout = findDisplayLayout()
        self.assertIsNotNone(displayLayout, 'Could not find Display frameLayout')

        # Maya 2022 doesn't remember and restore the expand/collapse state,
        # so skip this part of the test.
        if mayaUtils.mayaMajorVersion() > 2022:
            # We should have 'Visibility' optionMenuGrp (which is a label (text) and optionMenu).
            visControl = self.searchForMayaControl(displayLayout, cmds.text, 'Visibility')
            self.assertIsNotNone(visControl)

            # We should have a 'Use Outliner Color' checkBoxGrp (which is a label(text) and checkBox).
            useOutlinerColorControl = self.searchForMayaControl(displayLayout, cmds.checkBox, 'Use Outliner Color')
            self.assertIsNotNone(useOutlinerColorControl)

    def testAECustomMaterialControl(self):
        '''Simple test for the MaterialCustomControl in AE template.'''

        cmds.file(new=True, force=True)
        testFile = testUtils.getTestScene("MaterialX", "MayaSurfaces.usda")
        shapeNode,shapeStage = mayaUtils.createProxyFromFile(testFile)

        # Select this prim which has a custom material control attribute.
        fullPrimPath = shapeNode + ',/pCube1'
        cmds.select(fullPrimPath, r=True)

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        # In the AE there is a formLayout for each USD prim type. We start
        # by making sure we can find the one for the mesh.
        meshFormLayout = self.attrEdFormLayoutName('Mesh')
        self.assertTrue(cmds.formLayout(meshFormLayout, exists=True))
        startLayout = cmds.formLayout(meshFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Mesh formLayout')

        # In the AE there is a formLayout for each USD prim type. We start
        # by making sure we can find the one for the mesh.
        materialFormLayout = self.findExpandedFrameLayout(startLayout, 'Material', fullPrimPath)
        self.assertIsNotNone(materialFormLayout, 'Could not find "Material" frameLayout')

        # We can now search for the control for the material.
        assignedMaterialControl = self.searchForMayaControl(materialFormLayout, cmds.text, 'Default')
        self.assertIsNotNone(assignedMaterialControl, 'Could not find the "Default" control')
        strengthControl = self.searchForMayaControl(materialFormLayout, cmds.optionMenuGrp, 'Strength')
        self.assertIsNotNone(strengthControl, 'Could not find the "Strength" control')

    def testAECustomCollectionMaterialControl(self):
        '''Simple test for the CollectionMaterialCustomControl in AE template.'''

        cmds.file(new=True, force=True)

        proxyShape = mayaUsd_createStageWithNewLayer.createStageWithNewLayer()
        proxyShapePath = ufe.PathString.path(proxyShape)
        proxyShapeItem = ufe.Hierarchy.createItem(proxyShapePath)

        # Create an Xform prim and give it a named collection.
        proxyShapeContextOps = ufe.ContextOps.contextOps(proxyShapeItem)
        proxyShapeContextOps.doOp(['Add New Prim', 'Xform'])
        fullPrimPath = proxyShape + ",/Xform1"
        cmds.select(fullPrimPath, r=True)

        from pxr import Usd, UsdShade
        usdPrim = mayaUsd.ufe.ufePathToPrim(fullPrimPath)
        stage = usdPrim.GetStage()
        UsdShade.Material.Define(stage, '/mtl/Material1')

        collectionName = 'myColl'
        Usd.CollectionAPI.Apply(usdPrim, collectionName)

        # Author the (initially unbound) collection material binding, which is
        # what the "Assign Material" menu item does, so the AE section appears.
        cmd = mayaUsd.ufe.CreateCollectionMaterialBindingCommand(fullPrimPath, collectionName)
        cmd.execute()

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        xformFormLayout = self.attrEdFormLayoutName('Xform')
        self.assertTrue(cmds.formLayout(xformFormLayout, exists=True))
        startLayout = cmds.formLayout(xformFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Xform formLayout')

        collectionMaterialLayout = self.findExpandedFrameLayout(
            startLayout, '%s Collection Material' % collectionName, fullPrimPath)
        self.assertIsNotNone(
            collectionMaterialLayout,
            'Could not find "%s Collection Material" frameLayout' % collectionName)

        assignedMaterialControl = self.searchForMayaControl(collectionMaterialLayout, cmds.text, 'Default')
        self.assertIsNotNone(assignedMaterialControl, 'Could not find the "Default" control')
        strengthControl = self.searchForMayaControl(collectionMaterialLayout, cmds.optionMenuGrp, 'Strength')
        self.assertIsNotNone(strengthControl, 'Could not find the "Strength" control')

    def testAECustomImageControl(self):
        '''Simple test for the customImageControlCreator in AE template.'''
        cmds.file(new=True, force=True)
        testFile = testUtils.getTestScene("MaterialX", "MtlxValueTypes.usda")
        shapeNode,shapeStage = mayaUtils.createProxyFromFile(testFile)

        # Select this prim which has a custom image control attribute.
        fullPrimPath = shapeNode + ',/TypeSampler/MaterialX/D_filename'
        cmds.select(fullPrimPath, r=True)

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        # In the AE there is a formLayout for each USD prim type. We start
        # by making sure we can find the one for shader.
        shaderFormLayout = self.attrEdFormLayoutName('Shader')
        self.assertTrue(cmds.formLayout(shaderFormLayout, exists=True))
        startLayout = cmds.formLayout(shaderFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Shader formLayout')

        if mayaUtils.mayaMajorVersion() > 2024:
            # We should have a frameLayout called 'Shader: Dot' in the template.
            # If there is a scripting error in the template, this layout will be missing.
            frameLayout = self.findExpandedFrameLayout(startLayout, 'Shader: Dot', fullPrimPath)
            self.assertIsNotNone(frameLayout, 'Could not find "Shader: Dot" frameLayout')

            # We should also have custom image control for 'In'.
            InputsInControl = self.searchForMayaControl(frameLayout, cmds.text, 'In')
            self.assertIsNotNone(InputsInControl, 'Could not find D_filename "In" control')

    def testAECustomEnumControl(self):
        '''Simple test for the EnumCustomControl.creator in AE template.'''

        from ufe_ae.usd.nodes.usdschemabase.ae_template import AETemplate
        from ufe_ae.usd.nodes.usdschemabase.enumCustomControl import EnumCustomControl
        if EnumCustomControl.creator not in AETemplate._controlCreators:
            self.skipTest('Test only available if AE template has EnumCustomControl.creator.')

        cmds.file(new=True, force=True)
        testFile = testUtils.getTestScene("MaterialX", "int_enum.usda")
        shapeNode,shapeStage = mayaUtils.createProxyFromFile(testFile)

        # Select this prim which has a custom image control attribute.
        fullPrimPath = shapeNode + ',/Material1/gltf_pbr1'
        cmds.select(fullPrimPath, r=True)

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        # In the AE there is a formLayout for each USD prim type. We start
        # by making sure we can find the one for Shader.
        shaderFormLayout = self.attrEdFormLayoutName('Shader')
        self.assertTrue(cmds.formLayout(shaderFormLayout, exists=True))
        startLayout = cmds.formLayout(shaderFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Shader formLayout')

        frameLayout = self.searchForMayaControl(startLayout, cmds.frameLayout, 'Shader: glTF PBR')
        self.assertIsNotNone(frameLayout, 'Could not find "Shader: glTF PBR" frameLayout')

        self.expandFrameLayout(frameLayout, fullPrimPath)

        shaderFormLayout = self.attrEdFormLayoutName('Shader')
        self.assertTrue(cmds.formLayout(shaderFormLayout, exists=True))
        startLayout = cmds.formLayout(shaderFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Shader formLayout')
        frameLayout = self.searchForMayaControl(startLayout, cmds.frameLayout, 'Shader: glTF PBR')
        self.assertIsNotNone(frameLayout, 'Could not find "Shader: glTF PBR" frameLayout')

        # We should have a frameLayout called 'Alpha' in the template.
        # If there is a scripting error in the template, this layout will be missing.
        frameLayout = self.searchForMayaControl(startLayout, cmds.frameLayout, 'Alpha')
        self.assertIsNotNone(frameLayout, 'Could not find "Alpha" frameLayout')

        self.expandFrameLayout(frameLayout, fullPrimPath)

        shaderFormLayout = self.attrEdFormLayoutName('Shader')
        self.assertTrue(cmds.formLayout(shaderFormLayout, exists=True))
        startLayout = cmds.formLayout(shaderFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Shader formLayout')
        frameLayout = self.searchForMayaControl(startLayout, cmds.frameLayout, 'Shader: glTF PBR')
        self.assertIsNotNone(frameLayout, 'Could not find "Shader: glTF PBR" frameLayout')
        frameLayout = self.searchForMayaControl(startLayout, cmds.frameLayout, 'Alpha')
        self.assertIsNotNone(frameLayout, 'Could not find "Alpha" frameLayout')

        # We should also have custom enum control for 'Inputs Alpha Mode'.
        InputsAlphaModeControl = self.searchForMayaControl(frameLayout, cmds.text, 'Alpha Mode')
        self.assertIsNotNone(InputsAlphaModeControl, 'Could not find gltf_pbr1 "Alpha Mode" control')

    def testAEConnectionsCustomControl(self):
        '''Simple test for the ConnectionsCustomControl.creator in AE template.'''

        cmds.file(new=True, force=True)
        testFile = testUtils.getTestScene('MaterialX', 'multiple_connections.usda')
        testPath,shapeStage = mayaUtils.createProxyFromFile(testFile)

        # Select this prim which has an attribute with a connection.
        fullPrimPath = testPath + ',/Material1/fractal3d1'
        cmds.select(fullPrimPath, r=True)

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        # In the AE there is a formLayout for each USD prim type. We start
        # by making sure we can find the one for Shader.
        shaderFormLayout = self.attrEdFormLayoutName('Shader')
        self.assertTrue(cmds.formLayout(shaderFormLayout, exists=True))
        startLayout = cmds.formLayout(shaderFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Shader formLayout')
        
        if mayaUtils.mayaMajorVersion() > 2024:
            # We should have a frameLayout called 'Shader: 3D Fractal Noise' in the template.
            # If there is a scripting error in the template, this layout will be missing.
            frameLayout = self.findExpandedFrameLayout(startLayout, 'Shader: 3D Fractal Noise', fullPrimPath)
            self.assertIsNotNone(frameLayout, 'Could not find "Shader: 3D Fractal Noise" frameLayout')
            
            # We should also have an attribute called 'Amplitude' which has a connection.
            AmplitudeControl = self.searchForMayaControl(frameLayout, cmds.text, 'Amplitude')
            self.assertIsNotNone(AmplitudeControl, 'Could not find fractal3d1 "Amplitude" control')

    def testAEConnectionsCustomControlWithComponents(self):
        '''Test that ConnectionsCustomControl.creator in AE template navigates component connections correctly.'''
        cmds.file(new=True, force=True)
        testFile = testUtils.getTestScene('MaterialX', 'multiple_connections.usda')
        testPath,shapeStage = mayaUtils.createProxyFromFile(testFile)

        # Select this prim which has an attribute with a connection.
        fullPrimPath = testPath + ',/Material1/component_add'
        cmds.select(fullPrimPath, r=True)

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        # In the AE there is a formLayout for each USD prim type. We start
        # by making sure we can find the one for Shader.
        shaderFormLayout = self.attrEdFormLayoutName('Shader')
        self.assertTrue(cmds.formLayout(shaderFormLayout, exists=True))
        startLayout = cmds.formLayout(shaderFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Shader formLayout')
        
        if mayaUtils.mayaMajorVersion() > 2024:
            # We should have a frameLayout called 'Shader: Add' in the template.
            # If there is a scripting error in the template, this layout will be missing.
            frameLayout = self.findExpandedFrameLayout(startLayout, 'Shader: Add', fullPrimPath)
            self.assertIsNotNone(frameLayout, 'Could not find "Shader: Add" frameLayout')
            
            # We should also have an attribute called 'In1' which has component connections.
            in1Label = self.searchForMayaControl(frameLayout, cmds.text, 'In1')
            self.assertIsNotNone(in1Label, 'Could not find component_add "In1" control')

            # We are interested in the popup menu which should lead to two constant nodes:
            in1Text = in1Label.removesuffix("|nameTxt") + "|attrTypeFld"
            popupMenu = in1Text + "|" + cmds.textField(in1Text, q=True, popupMenuArray=True)[0]
            self.assertEqual(2, cmds.popupMenu(popupMenu, q=True, numberOfItems=True))
            expectedLabels = ['constant1.outputs:out...', 'constant2.outputs:out...']
            for menuItem in cmds.popupMenu(popupMenu, q=True, itemArray=True):
                self.assertIn(cmds.menuItem(popupMenu + "|" + menuItem, q=True, l=True), expectedLabels)

    def testAEForLight(self):
        '''Test that the expected sections are created for lights.'''
        proxyShape = mayaUsd_createStageWithNewLayer.createStageWithNewLayer()
        proxyShapePath = ufe.PathString.path(proxyShape)
        proxyShapeItem = ufe.Hierarchy.createItem(proxyShapePath)

        # Create a cylinder light via contextOps menu. Not all versions of Maya automatically
        # select the prim from 'Add New Prim', so always select it here.
        proxyShapeContextOps = ufe.ContextOps.contextOps(proxyShapeItem)
        proxyShapeContextOps.doOp(['Add New Prim', 'All Registered', 'Lighting', 'CylinderLight'])
        primName = 'CylinderLight1'
        fullPrimPath = proxyShape + ',/%s' % primName
        cmds.select(fullPrimPath)

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        primFormLayout = self.attrEdFormLayoutName('CylinderLight')
        self.assertTrue(cmds.formLayout(primFormLayout, exists=True), 'Layout for %s was not found\n' % primName)
            
        startLayout = cmds.formLayout(primFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for %s formLayout' % primName)

        # Augment the maximum diff size to get better error message when comparing the lists.
        self.maxDiff = 2000
        
        actualSectionLabels = self.findAllFrameLayoutLabels(startLayout)

        # Note: different version of USD can have different schemas,
        #       so we only compare the ones we are interested in verifying.
        expectedInitialSectionLabels = [
            'Light ',
            'Cylinder Light',
            'Light Link Collection ',
            'Shadow Link Collection ']
        self.assertListEqual(
            actualSectionLabels[0:len(expectedInitialSectionLabels)],
            expectedInitialSectionLabels)

        # Note: the extra attributes sometimes show up, especially
        #       in older versions of Maya, so we don't compare an exact list.
        self.assertIn('Transforms', actualSectionLabels[-4:])
        self.assertIn('Display', actualSectionLabels[-4:])
        self.assertIn('Metadata', actualSectionLabels[-4:])

    def testAEForDefWithSchema(self):
        '''Test that the expected sections are created for def with added schema.'''
        proxyShape = mayaUsd_createStageWithNewLayer.createStageWithNewLayer()
        proxyShapePath = ufe.PathString.path(proxyShape)
        proxyShapeItem = ufe.Hierarchy.createItem(proxyShapePath)

        # Create a Def prim via contextOps menu. Not all versions of Maya automatically
        # select the prim from 'Add New Prim', so always select it here.
        proxyShapeContextOps = ufe.ContextOps.contextOps(proxyShapeItem)
        proxyShapeContextOps.doOp(['Add New Prim', 'Def'])
        primName = 'Def1'
        fullPrimPath = proxyShape + ',/%s' % primName
        cmds.select(fullPrimPath)

        # Add Light schema to the Def prim.
        cmds.mayaUsdSchema(fullPrimPath, schema='LightAPI')

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        # Note: for Def, the nodeType command returns ''.
        primFormLayout = self.attrEdFormLayoutName('')
        self.assertTrue(cmds.formLayout(primFormLayout, exists=True), 'Layout for %s was not found\n' % primName)
            
        startLayout = cmds.formLayout(primFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for %s formLayout' % primName)

        # Augment the maximum diff size to get better error message when comparing the lists.
        self.maxDiff = 2000
        
        actualSectionLabels = self.findAllFrameLayoutLabels(startLayout)

        # Note: different version of USD can have different schemas,
        #       so we only compare the ones we are interested in verifying.
        expectedInitialSectionLabels = [
            'Light ',
            'Light Link Collection ',
            'Shadow Link Collection ']
        self.assertListEqual(
            actualSectionLabels[0:len(expectedInitialSectionLabels)],
            expectedInitialSectionLabels)
        self.assertIn('Metadata', actualSectionLabels)

    def testAECustomAttributeCallback(self):
        '''Test that the custm atribute callbacks work.'''

        # AE template UI callback function.
        self.templateUseCount = 0
        customSectionName ='UnlikelySectionName'

        # Callback function which receives two params as input: callback context and
        # callback data (empty).
        def onBuildAETemplateCallback(context, data):
            # In the callback context you can retrieve the ufe path string.
            ufe_path_string = context.get('ufe_path_string')
            ufePath = ufe.PathString.path(ufe_path_string)
            ufeItem = ufe.Hierarchy.createItem(ufePath)
            self.assertTrue(ufeItem)

            # The callback data is empty.

            # Note: do not import this globally, because at unit test startup time
            #       the Python search path is not setup to find it. Once Maya runs,
            #       we can import it.
            from ufe_ae.usd.nodes.usdschemabase.ae_template import AETemplate as mayaUsd_AETemplate

            mayaUsdAETemplate = mayaUsd_AETemplate.getAETemplateForCustomCallback()
            self.assertTrue(mayaUsdAETemplate)
            if mayaUsdAETemplate:
                # Create a new section and add attributes to it.
                with ufeAeTemplate.Layout(mayaUsdAETemplate, customSectionName, collapse=False):
                    pass
            
            self.templateUseCount = self.templateUseCount + 1

        # Register your callback so it will be called during the MayaUsd AE
        # template UI building code. This would probably done during plugin loading.
        # The first param string 'onBuildAETemplate' is the callback operation and the
        # second is the name of your callback function.
        mayaUsd.lib.registerUICallback('onBuildAETemplate', onBuildAETemplateCallback)

        try:
            proxyShape = mayaUsd_createStageWithNewLayer.createStageWithNewLayer()
            proxyShapePath = ufe.PathString.path(proxyShape)
            proxyShapeItem = ufe.Hierarchy.createItem(proxyShapePath)

            # Create a capsule prim.
            proxyShapeContextOps = ufe.ContextOps.contextOps(proxyShapeItem)
            proxyShapeContextOps.doOp(['Add New Prim', 'Capsule'])
            fullPrimPath = proxyShape + ",/Capsule1"
            cmds.select(fullPrimPath)

            # Make sure the AE is visible.
            import maya.mel
            maya.mel.eval('openAEWindow')

            capsuleFormLayout = self.attrEdFormLayoutName('Capsule')
            self.assertTrue(cmds.formLayout(capsuleFormLayout, exists=True))
            startLayout = cmds.formLayout(capsuleFormLayout, query=True, fullPathName=True)
            self.assertIsNotNone(startLayout, 'Could not get full path for Capsule formLayout')

            # Augment the maixmum diff size to get better error message when comparing the lists.
            self.maxDiff = 2000
            
            actualSectionLabels = self.findAllFrameLayoutLabels(startLayout)

            # Verify we got the custom section.
            self.assertIn(customSectionName, actualSectionLabels)
            self.assertGreater(self.templateUseCount, 0)
        except:
            # During your plugin unload you should unregister the callback (and any attribute
            # nice naming function you also added).
            mayaUsd.lib.unregisterUICallback('onBuildAETemplate', onBuildAETemplateCallback)
            raise
        else:
            mayaUsd.lib.unregisterUICallback('onBuildAETemplate', onBuildAETemplateCallback)

        
    def testAERelationshipAttribute(self):
        '''Test that the relationship attribute is displayed in the AE.'''
        proxyShape = mayaUsd_createStageWithNewLayer.createStageWithNewLayer()
        proxyShapePath = ufe.PathString.path(proxyShape)
        proxyShapeItem = ufe.Hierarchy.createItem(proxyShapePath)

        # Create a capsule prim.
        proxyShapeContextOps = ufe.ContextOps.contextOps(proxyShapeItem)
        proxyShapeContextOps.doOp(['Add New Prim', 'Capsule'])
        fullPrimPath = proxyShape + ",/Capsule1"

        # check for a proxyPrim relationship property in the AE,
        # for now these will appear in the Extra attributes section

        # Make sure the AE is visible.
        import maya.mel
        maya.mel.eval('openAEWindow')

        # Make sure we can find formLayout for the PhysicsScene.
        capsuleFormLayout = self.attrEdFormLayoutName('Capsule')
        self.assertTrue(cmds.formLayout(capsuleFormLayout, exists=True))
        startLayout = cmds.formLayout(capsuleFormLayout, query=True, fullPathName=True)
        self.assertIsNotNone(startLayout, 'Could not get full path for Capsule formLayout')

        sectionName = maya.mel.eval("uiRes(\"s_TPStemplateStrings.rExtraAttributes\");")
        frameLayout = self.findExpandedFrameLayout(startLayout, sectionName, fullPrimPath)
        self.assertIsNotNone(frameLayout, 'Could not find Extra Attributes frameLayout')

        # check for the proxyPrim relationship property in the Extra attributes section
        proxyPrimControl = self.searchForMayaControl(frameLayout, cmds.text, 'Proxy Prim')
        self.assertIsNotNone(proxyPrimControl, 'Could not find Proxy Prim relationship property in Extra attributes section')

    # Gaussian splat section

    def _requireSplatSchema(self):
        if UsdVol is None or not hasattr(UsdVol, SPLAT_SCHEMA_NAME):
            self.skipTest('Test only available if USD has the %s schema.' % SPLAT_SCHEMA_NAME)

    def _showPrimInAE(self, proxyShape, primPath, typeName):
        '''Select the prim, show the AE, and return the start layout of the prim type.'''
        cmds.select(proxyShape + ',' + primPath, r=True)
        mel.eval('openAEWindow')
        formLayout = self.attrEdFormLayoutName(typeName)
        self.assertTrue(cmds.formLayout(formLayout, exists=True))
        return cmds.formLayout(formLayout, query=True, fullPathName=True)

    def _findSplatSection(self, startLayout):
        '''Return the Gaussian splat section frame layout, or None.'''
        sectionName = getMayaUsdLibString('kLabelGaussianSplat')
        return self.searchForMayaControl(startLayout, cmds.frameLayout, sectionName)

    def testGaussianSplatSectionShownForSplatPrim(self):
        '''The Gaussian splat section is shown for a splat prim.'''
        self._requireSplatSchema()
        cmds.file(new=True, force=True)
        proxyShape, stage = mayaUtils.createProxyAndStage()
        stage.DefinePrim('/Splat', SPLAT_SCHEMA_NAME)
        startLayout = self._showPrimInAE(proxyShape, '/Splat', SPLAT_SCHEMA_NAME)
        self.assertIsNotNone(self._findSplatSection(startLayout))

    def testGaussianSplatSectionNotShownForMesh(self):
        '''The Gaussian splat section is not shown for a prim that is not a splat.'''
        self._requireSplatSchema()
        cmds.file(new=True, force=True)
        proxyShape, stage = mayaUtils.createProxyAndStage()
        stage.DefinePrim('/Mesh', 'Mesh')
        startLayout = self._showPrimInAE(proxyShape, '/Mesh', 'Mesh')
        self.assertIsNone(self._findSplatSection(startLayout))

    def testSetCustomDataParameterWritesToSessionLayerAndUndoes(self):
        '''A customData row is written to the session layer only, and one undo removes it.'''
        from ufe_ae.usd.nodes.usdschemabase.parameterTable import ParameterRow, STORAGE_CUSTOM_DATA
        from ufe_ae.usd.nodes.usdschemabase.parametersCustomControl import setCustomDataParameter

        cmds.file(new=True, force=True)
        proxyShape, stage = mayaUtils.createProxyAndStage()
        prim = stage.DefinePrim('/Prim', 'Xform')
        row = ParameterRow(
            name='Test:value', usdType='string', widget=None, choices=(), range=None, default='a',
            storage=STORAGE_CUSTOM_DATA, labelKey='', annKey='')
        self.assertIsNone(prim.GetCustomDataByKey(row.name))

        setCustomDataParameter(prim, row, 'b')

        self.assertEqual('b', prim.GetCustomDataByKey(row.name))
        sessionSpec = stage.GetSessionLayer().GetPrimAtPath('/Prim')
        self.assertIsNotNone(sessionSpec)
        self.assertEqual('b', sessionSpec.customData['Test']['value'])
        rootSpec = stage.GetRootLayer().GetPrimAtPath('/Prim')
        self.assertNotIn('Test', rootSpec.customData)

        cmds.undo()
        self.assertIsNone(prim.GetCustomDataByKey(row.name))

    def _findSplatSectionControl(self, startLayout):
        '''Return the Draw mode drop-down in the Gaussian splat section, or None.'''
        sectionName = getMayaUsdLibString('kLabelGaussianSplat')
        # The section is open by default, so the AE is not rebuilt here.
        frameLayout = self.searchForMayaControl(startLayout, cmds.frameLayout, sectionName)
        if not frameLayout:
            return None
        return self.searchForMayaControl(
            frameLayout, cmds.optionMenuGrp, getMayaUsdLibString('kLabelSplatDrawMode'))

    def _createSplatInAE(self):
        '''Create a stage with a splat prim shown in the AE. Return the proxy, the stage, the prim and its draw mode drop-down.'''
        cmds.file(new=True, force=True)
        proxyShape, stage = mayaUtils.createProxyAndStage()
        prim = stage.DefinePrim('/Splat', SPLAT_SCHEMA_NAME)
        startLayout = self._showPrimInAE(proxyShape, '/Splat', SPLAT_SCHEMA_NAME)
        dropDown = self._findSplatSectionControl(startLayout)
        # Let the AE delete the controls of its previous build, so their listeners are gone.
        cmds.flushIdleQueue()
        return proxyShape, stage, prim, dropDown

    def _findParametersControl(self, prim):
        '''Return the live parameters control that was created for the prim by the AE.'''
        import gc
        from ufe_ae.usd.nodes.usdschemabase.parametersCustomControl import ParametersCustomControl
        found = [o for o in gc.get_objects()
                 if isinstance(o, ParametersCustomControl) and o.prim == prim
                 and any(cmds.optionMenuGrp(w, exists=True) for w in o._widgets.values())]
        self.assertTrue(found, 'Could not find the parameters control of the prim')
        return found[-1]

    def _shownDrawMode(self, dropDown):
        return cmds.optionMenuGrp(dropDown, query=True, value=True)

    def _label(self, choiceValue):
        from ufe_ae.usd.nodes.usdschemabase.parameterTable import GAUSSIAN_SPLAT_DRAW_MODE
        for value, labelKey in GAUSSIAN_SPLAT_DRAW_MODE.choices:
            if value == choiceValue:
                return getMayaUsdLibString(labelKey)

    def test_TP_01_draw_mode_control_shown_for_splat_prim(self):
        '''The draw mode drop-down is shown for a splat prim, with the default selected.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        self.assertIsNotNone(dropDown, 'Could not find the Draw mode control of the splat prim')
        self.assertEqual(self._label('followViewport'), self._shownDrawMode(dropDown))

        # Follow viewport is the first item of the menu.
        items = cmds.optionMenuGrp(dropDown, query=True, itemListLong=True)
        labels = [cmds.menuItem(item, query=True, label=True) for item in items]
        self.assertEqual(
            ['Follow viewport', 'Gaussians', 'Points', 'Gaussians and points', 'Bounding box'],
            labels)

    def test_TP_03_pick_is_written_to_session_layer(self):
        '''A pick is saved in the session layer only, and a second pick updates the value.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        self.assertIsNotNone(dropDown)
        self.assertIsNone(prim.GetCustomDataByKey(DRAW_MODE_KEY))

        control = self._findParametersControl(prim)
        control.onParameterChanged(DRAW_MODE_KEY, 'points')

        sessionSpec = stage.GetSessionLayer().GetPrimAtPath('/Splat')
        self.assertIsNotNone(sessionSpec)
        self.assertEqual('points', sessionSpec.customData['AdskMayaGSplats']['drawMode'])
        rootSpec = stage.GetRootLayer().GetPrimAtPath('/Splat')
        self.assertNotIn('AdskMayaGSplats', rootSpec.customData)
        self.assertEqual(self._label('points'), self._shownDrawMode(dropDown))

        control.onParameterChanged(DRAW_MODE_KEY, 'boundingBox')
        self.assertEqual('boundingBox', stage.GetSessionLayer().GetPrimAtPath('/Splat').customData['AdskMayaGSplats']['drawMode'])
        self.assertNotIn('AdskMayaGSplats', stage.GetRootLayer().GetPrimAtPath('/Splat').customData)
        self.assertEqual(self._label('boundingBox'), self._shownDrawMode(dropDown))

    def test_TP_04_undo_restores_drop_down_and_custom_data(self):
        '''Undo of the first pick restores the drop-down and the customData.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        self.assertIsNotNone(dropDown)

        self._findParametersControl(prim).onParameterChanged(DRAW_MODE_KEY, 'points')
        self.assertEqual('points', prim.GetCustomDataByKey(DRAW_MODE_KEY))

        cmds.undo()
        self.assertIsNone(prim.GetCustomDataByKey(DRAW_MODE_KEY))
        self.assertEqual(self._label('followViewport'), self._shownDrawMode(dropDown))

    def test_TP_36_redo_shows_mode_again(self):
        '''Redo of the first pick shows the mode again in the drop-down and the customData.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        self.assertIsNotNone(dropDown)

        self._findParametersControl(prim).onParameterChanged(DRAW_MODE_KEY, 'splatsAndPoints')
        cmds.undo()
        self.assertIsNone(prim.GetCustomDataByKey(DRAW_MODE_KEY))
        cmds.redo()
        self.assertEqual('splatsAndPoints', prim.GetCustomDataByKey(DRAW_MODE_KEY))
        self.assertEqual(self._label('splatsAndPoints'), self._shownDrawMode(dropDown))

    def testDrawModeMenuPickWritesTheSelectedChoice(self):
        '''A menu pick writes the choice of the selected item; picking the shown one writes nothing.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        self.assertIsNotNone(dropDown)
        control = self._findParametersControl(prim)
        from ufe_ae.usd.nodes.usdschemabase.parameterTable import GAUSSIAN_SPLAT_DRAW_MODE

        # Points is the third item of the menu.
        cmds.optionMenuGrp(dropDown, edit=True, select=3)
        control._onMenuChanged(GAUSSIAN_SPLAT_DRAW_MODE)
        self.assertEqual('points', prim.GetCustomDataByKey(DRAW_MODE_KEY))

        # Picking the default again on a prim with no opinion writes no session-layer opinion.
        cmds.undo()
        self.assertIsNone(prim.GetCustomDataByKey(DRAW_MODE_KEY))
        cmds.optionMenuGrp(dropDown, edit=True, select=1)
        control._onMenuChanged(GAUSSIAN_SPLAT_DRAW_MODE)
        sessionSpec = stage.GetSessionLayer().GetPrimAtPath('/Splat')
        self.assertTrue(sessionSpec is None or 'AdskMayaGSplats' not in sessionSpec.customData)

    def _densitySlider(self, prim):
        '''Return the density slider of the live parameters control of the prim, and its row.'''
        from ufe_ae.usd.nodes.usdschemabase.parameterTable import GAUSSIAN_SPLAT_DENSITY
        control = self._findParametersControl(prim)
        return control, control._widgets[GAUSSIAN_SPLAT_DENSITY.name], GAUSSIAN_SPLAT_DENSITY

    def testDensitySliderShownWithDefaultAndRange(self):
        '''The density slider is shown in the splat section with the default 100 and a 0 to 100 range.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        self.assertIsNotNone(dropDown)
        control, slider, row = self._densitySlider(prim)

        self.assertTrue(cmds.floatSliderGrp(slider, exists=True))
        self.assertEqual(getMayaUsdLibString('kLabelSplatDensity'), cmds.floatSliderGrp(slider, query=True, label=True))
        self.assertAlmostEqual(100.0, cmds.floatSliderGrp(slider, query=True, value=True))
        self.assertAlmostEqual(0.0, cmds.floatSliderGrp(slider, query=True, minValue=True))
        self.assertAlmostEqual(100.0, cmds.floatSliderGrp(slider, query=True, maxValue=True))
        self.assertIsNone(prim.GetCustomDataByKey(DENSITY_KEY))

    def testDensitySliderValueIsWrittenToSessionLayer(self):
        '''A value set on the slider is written, in 0 to 100, to the session layer only.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        control, slider, row = self._densitySlider(prim)

        cmds.floatSliderGrp(slider, edit=True, value=25.0)
        control._onChanged(row, 25.0)

        sessionSpec = stage.GetSessionLayer().GetPrimAtPath('/Splat')
        self.assertIsNotNone(sessionSpec)
        self.assertAlmostEqual(25.0, sessionSpec.customData['AdskMayaGSplats']['density'])
        self.assertNotIn('AdskMayaGSplats', stage.GetRootLayer().GetPrimAtPath('/Splat').customData)
        self.assertAlmostEqual(25.0, cmds.floatSliderGrp(slider, query=True, value=True))

        # A value out of the range is clamped.
        control._onChanged(row, 250.0)
        self.assertAlmostEqual(100.0, prim.GetCustomDataByKey(DENSITY_KEY))

        cmds.undo()
        cmds.undo()
        self.assertIsNone(prim.GetCustomDataByKey(DENSITY_KEY))
        self.assertAlmostEqual(100.0, cmds.floatSliderGrp(slider, query=True, value=True))

    def testDensitySliderDragIsOneUndoStep(self):
        '''Several preview values then a final one leave exactly one undo step.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        control, slider, row = self._densitySlider(prim)

        # Start from an authored value, so that the undo has something to go back to.
        control._onChanged(row, 80.0)
        self.assertAlmostEqual(80.0, prim.GetCustomDataByKey(DENSITY_KEY))

        for value in (70.0, 50.0, 30.0):
            control._onDrag(row, value)
            self.assertAlmostEqual(value, prim.GetCustomDataByKey(DENSITY_KEY))
        control._onChanged(row, 20.0)
        self.assertAlmostEqual(20.0, prim.GetCustomDataByKey(DENSITY_KEY))
        self.assertAlmostEqual(20.0, cmds.floatSliderGrp(slider, query=True, value=True))

        # One undo returns to the value from before the drag, not to a preview.
        cmds.undo()
        self.assertAlmostEqual(80.0, prim.GetCustomDataByKey(DENSITY_KEY))
        self.assertAlmostEqual(80.0, cmds.floatSliderGrp(slider, query=True, value=True))

        # The next undo is the first edit: the drag added nothing else.
        cmds.undo()
        self.assertIsNone(prim.GetCustomDataByKey(DENSITY_KEY))

        cmds.redo()
        cmds.redo()
        self.assertAlmostEqual(20.0, prim.GetCustomDataByKey(DENSITY_KEY))

    def testDensitySliderReadValueValidatesTheCustomData(self):
        '''A value that is not a number shows the default, and one out of range is clamped.'''
        from pxr import Usd
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        control, slider, row = self._densitySlider(prim)

        with Usd.EditContext(stage, stage.GetSessionLayer()):
            prim.SetCustomDataByKey(DENSITY_KEY, 'half')
            self.assertAlmostEqual(100.0, control.readValue(row))
            prim.SetCustomDataByKey(DENSITY_KEY, float('nan'))
            self.assertAlmostEqual(100.0, control.readValue(row))
            prim.SetCustomDataByKey(DENSITY_KEY, -5.0)
            self.assertAlmostEqual(0.0, control.readValue(row))
            prim.SetCustomDataByKey(DENSITY_KEY, 400)
            self.assertAlmostEqual(100.0, control.readValue(row))
            prim.SetCustomDataByKey(DENSITY_KEY, 40)
            self.assertAlmostEqual(40.0, control.readValue(row))

    def testDensitySliderFollowsOutsideChanges(self):
        '''A script edit of the density, then clearing it, updates the slider.'''
        from pxr import Usd
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        control, slider, row = self._densitySlider(prim)

        with Usd.EditContext(stage, stage.GetSessionLayer()):
            prim.SetCustomDataByKey(DENSITY_KEY, 75.0)
        self.assertAlmostEqual(75.0, cmds.floatSliderGrp(slider, query=True, value=True))

        with Usd.EditContext(stage, stage.GetSessionLayer()):
            prim.ClearCustomDataByKey(DENSITY_KEY)
        self.assertAlmostEqual(100.0, cmds.floatSliderGrp(slider, query=True, value=True))

    def _findRadianceQualityControl(self, startLayout):
        '''Return the Radiance quality drop-down in the Gaussian splat section, or None.'''
        frameLayout = self.searchForMayaControl(
            startLayout, cmds.frameLayout, getMayaUsdLibString('kLabelGaussianSplat'))
        if not frameLayout:
            return None
        return self.searchForMayaControl(
            frameLayout, cmds.optionMenuGrp, getMayaUsdLibString('kLabelSplatRadianceQuality'))

    def testRadianceQualityControlShownForSplatPrimOnly(self):
        '''The Radiance quality drop-down shows Full by default on a splat prim, and is absent on a mesh.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        startLayout = self._showPrimInAE(proxyShape, '/Splat', SPLAT_SCHEMA_NAME)
        quality = self._findRadianceQualityControl(startLayout)
        self.assertIsNotNone(quality, 'Could not find the Radiance quality control of the splat prim')
        self.assertEqual('Full', cmds.optionMenuGrp(quality, query=True, value=True))
        items = cmds.optionMenuGrp(quality, query=True, itemListLong=True)
        self.assertEqual(
            ['Diffuse only', 'Low', 'Medium', 'Full'],
            [cmds.menuItem(i, query=True, label=True) for i in items])

        stage.DefinePrim('/Mesh', 'Mesh')
        meshLayout = self._showPrimInAE(proxyShape, '/Mesh', 'Mesh')
        self.assertIsNone(self._findRadianceQualityControl(meshLayout))

    def testRadianceQualityPickIsWrittenToSessionLayer(self):
        '''A Radiance quality pick is saved in the session layer customData only.'''
        self._requireSplatSchema()
        proxyShape, stage, prim, dropDown = self._createSplatInAE()
        self.assertIsNone(prim.GetCustomDataByKey(RADIANCE_QUALITY_KEY))

        self._findParametersControl(prim).onParameterChanged(RADIANCE_QUALITY_KEY, 'low')

        sessionSpec = stage.GetSessionLayer().GetPrimAtPath('/Splat')
        self.assertIsNotNone(sessionSpec)
        self.assertEqual('low', sessionSpec.customData['AdskMayaGSplats']['radianceQuality'])
        rootSpec = stage.GetRootLayer().GetPrimAtPath('/Splat')
        self.assertNotIn('AdskMayaGSplats', rootSpec.customData)

if __name__ == '__main__':
    fixturesUtils.runTests(globals())
