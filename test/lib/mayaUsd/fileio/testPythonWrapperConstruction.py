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

import mayaUsd.lib as mayaUsdLib

from maya import cmds
from maya import standalone

import fixturesUtils
import os
import unittest

# Classes that only their registry may construct, as paths under mayaUsd.lib. SchemaAdaptor has no
# registry, so it cannot be constructed from Python at all.
_REGISTRY_WRAPPER_CLASS_PATHS = [
    'PrimReader',
    'ShaderReader',
    'PrimWriter',
    'ShaderWriter',
    'SchemaApiAdaptor',
    'Adaptor.SchemaAdaptor',
]

# Only built in some configurations.
_OPTIONAL_REGISTRY_WRAPPER_CLASS_PATHS = [
    'PrimUpdater',
]

_FORGED_ADDRESSES = [0, 12345]


def _findClass(path):
    found = mayaUsdLib
    for name in path.split('.'):
        found = getattr(found, name, None)
        if found is None:
            return None
    return found


def _raisesRuntimeError(construct):
    try:
        construct()
    except RuntimeError:
        return True
    return False


class _ForgingExportChaser(mayaUsdLib.ExportChaser):
    Results = {}

    def __init__(self, factoryContext, *args, **kwargs):
        results = _ForgingExportChaser.Results
        results['forged'] = _raisesRuntimeError(
            lambda: mayaUsdLib.ExportChaser(factoryContext, 12345))
        super(_ForgingExportChaser, self).__init__(factoryContext, *args, **kwargs)
        results['replayed'] = _raisesRuntimeError(
            lambda: mayaUsdLib.ExportChaser(factoryContext, *args, **kwargs))


class _ForgingImportChaser(mayaUsdLib.ImportChaser):
    Results = {}

    def __init__(self, factoryContext, *args, **kwargs):
        results = _ForgingImportChaser.Results
        results['forged'] = _raisesRuntimeError(
            lambda: mayaUsdLib.ImportChaser(factoryContext, 12345))
        super(_ForgingImportChaser, self).__init__(factoryContext, *args, **kwargs)
        results['replayed'] = _raisesRuntimeError(
            lambda: mayaUsdLib.ImportChaser(factoryContext, *args, **kwargs))


class testPythonWrapperConstruction(unittest.TestCase):
    """
    Test that registry wrapper classes can only be constructed by their registry, so Python
    code cannot make them dereference an arbitrary address.
    """

    @classmethod
    def setUpClass(cls):
        fixturesUtils.setUpClass(__file__)
        cls.temp_dir = os.path.abspath('.')

    @classmethod
    def tearDownClass(cls):
        standalone.uninitialize()

    def setUp(self):
        cmds.file(new=True, force=True)

    def testDirectConstructionIsRejected(self):
        for path in _REGISTRY_WRAPPER_CLASS_PATHS + _OPTIONAL_REGISTRY_WRAPPER_CLASS_PATHS:
            wrapperClass = _findClass(path)
            if wrapperClass is None:
                self.assertIn(path, _OPTIONAL_REGISTRY_WRAPPER_CLASS_PATHS,
                              'mayaUsd.lib.{} not found'.format(path))
                continue

            subclass = type('Python' + wrapperClass.__name__, (wrapperClass,), {})
            for cls in (wrapperClass, subclass):
                for address in _FORGED_ADDRESSES:
                    with self.subTest(cls=cls.__name__, address=address):
                        with self.assertRaises(RuntimeError):
                            cls(address)

    def testExportChaserRejectsForgedAddresses(self):
        _ForgingExportChaser.Results = {}
        mayaUsdLib.ExportChaser.Register(_ForgingExportChaser, 'forgingExportChaser')
        self.addCleanup(
            mayaUsdLib.ExportChaser.Unregister, _ForgingExportChaser, 'forgingExportChaser')

        cmds.polySphere(name='sphere')
        usdFilePath = os.path.join(self.temp_dir, 'testPythonWrapperConstructionExport.usda')
        cmds.usdExport(file=usdFilePath, chaser=['forgingExportChaser'], shadingMode='none')

        self.assertEqual(
            _ForgingExportChaser.Results, {'forged': True, 'replayed': True})

    def testImportChaserRejectsForgedAddresses(self):
        cmds.polySphere(name='sphere')
        usdFilePath = os.path.join(self.temp_dir, 'testPythonWrapperConstructionImport.usda')
        cmds.usdExport(file=usdFilePath, shadingMode='none')
        cmds.file(new=True, force=True)

        _ForgingImportChaser.Results = {}
        mayaUsdLib.ImportChaser.Register(_ForgingImportChaser, 'forgingImportChaser')
        self.addCleanup(
            mayaUsdLib.ImportChaser.Unregister, _ForgingImportChaser, 'forgingImportChaser')

        cmds.mayaUSDImport(file=usdFilePath, chaser=['forgingImportChaser'])

        self.assertEqual(
            _ForgingImportChaser.Results, {'forged': True, 'replayed': True})


if __name__ == '__main__':
    unittest.main(verbosity=2)
