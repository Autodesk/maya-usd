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

"""Pipeline helpers to export Maya meshes as standalone USD Mesh prims.

Example:

    from mayaUsd.lib import meshExport

    # Export the selected meshes, in their rest pose, at the root of a new
    # in-memory stage.
    stage, paths = meshExport.exportMeshes()

    # Export a given mesh under /asset/geo of an existing stage.
    stage, paths = meshExport.exportMeshes(['char_par|geos|tube'], stage=myStage,
                                           primPath='/asset/geo')
"""

from maya import cmds

from pxr import Sdf, Usd

from mayaUsd.lib import MeshConverter


def exportMeshes(meshes=None, stage=None, primPath='/', options=None):
    """Convert Maya meshes to transform-free USD Mesh prims under primPath.

    Each mesh becomes a Mesh prim named after its Maya transform (without
    namespace), directly under primPath: the Maya hierarchy above it is not
    exported, and no transform, material or skinning data is written.

    meshes:  list of Maya mesh transforms, shapes or groups. A group exports
             every mesh below it. None: the current Maya selection.
    stage:   target Usd.Stage, written in its current edit target.
             None: a new in-memory stage.
    primPath: Sdf.Path or string of the parent prim of the meshes. It is
             defined as a typeless prim if missing. Defaults to the root '/'.
    options: dict of mayaUSDExport-style options, e.g. {'exportUVs': False}.
             'restPose' defaults to True here: the points are taken from the
             start of the deformer chain. The meshes are written at the
             default time; to write time samples, call
             MeshConverter.convertToUsdMesh() per time (with restPose on, every
             time gets the same points).

    Returns: (stage, [Sdf.Path of each created mesh prim])

    A stage created here gets the metersPerUnit and upAxis metadata matching
    the exported points.

    Raises ValueError, before writing anything, if there is no mesh to export,
    if a mesh transform has several mesh shapes, if two meshes would get the
    same prim name, or if primPath is not a valid prim path.

    Raises RuntimeError if a mesh fails to convert. The meshes converted before
    it are kept, and a prim it was replacing is restored.
    """
    if meshes is None:
        meshes = cmds.ls(selection=True, long=True, objectsOnly=True) or []

    transforms = _resolveMeshTransforms(meshes)
    if not transforms:
        raise ValueError('No Maya mesh to export.')

    names = _primNames(transforms)

    primPath = Sdf.Path(primPath)
    if not primPath.IsAbsoluteRootOrPrimPath() or not primPath.IsAbsolutePath():
        raise ValueError('"%s" is not an absolute prim path.' % primPath)

    conversionOptions = dict(options or {})
    conversionOptions.setdefault('restPose', True)

    if stage is None:
        stage = Usd.Stage.CreateInMemory()
        MeshConverter._setStageMetadata(stage, conversionOptions)

    if primPath != Sdf.Path.absoluteRootPath and not stage.GetPrimAtPath(primPath):
        stage.DefinePrim(primPath)

    paths = []
    for transform, name in zip(transforms, names):
        dstPath = primPath.AppendChild(name)
        backup = None
        if stage.GetPrimAtPath(dstPath):
            cmds.warning('Replacing the existing prim %s with the mesh %s.' % (dstPath, transform))
            backup = _backupPrimSpec(stage, dstPath)
            stage.RemovePrim(dstPath)
        mesh = MeshConverter.convertToUsdMesh(transform, stage, dstPath, conversionOptions)
        if not mesh:
            if backup:
                _restorePrimSpec(stage, dstPath, backup)
            raise RuntimeError('Could not convert the mesh %s to %s.' % (transform, dstPath))
        paths.append(mesh.GetPath())

    return stage, paths


def _backupPrimSpec(stage, path):
    """Copies the edit target's prim spec at path to an anonymous layer.
    Returns None if the edit target has no prim spec there."""
    editTarget = stage.GetEditTarget()
    layer = editTarget.GetLayer()
    specPath = editTarget.MapToSpecPath(path)
    if not layer.GetPrimAtPath(specPath):
        return None
    backup = Sdf.Layer.CreateAnonymous()
    Sdf.CreatePrimInLayer(backup, specPath)
    Sdf.CopySpec(layer, specPath, backup, specPath)
    return backup


def _restorePrimSpec(stage, path, backup):
    """Puts back in the edit target the prim spec saved by _backupPrimSpec()."""
    editTarget = stage.GetEditTarget()
    layer = editTarget.GetLayer()
    specPath = editTarget.MapToSpecPath(path)
    Sdf.CreatePrimInLayer(layer, specPath)
    Sdf.CopySpec(backup, specPath, layer, specPath)


def _meshShapesBelow(transform, directOnly):
    shapes = cmds.listRelatives(
        transform, shapes=directOnly, allDescendents=not directOnly, type='mesh',
        noIntermediate=True, fullPath=True) or []
    return [s for s in shapes if not cmds.getAttr(s + '.intermediateObject')]


def _checkedMeshTransform(transform):
    """Raises ValueError, before anything is written, if the transform does not
    have exactly one mesh shape, since it could not be converted."""
    shapes = _meshShapesBelow(transform, directOnly=True)
    if len(shapes) != 1:
        raise ValueError('"%s" has %d mesh shapes; exactly one is required.'
                         % (transform, len(shapes)))
    return transform


def _resolveMeshTransforms(nodes):
    """Returns the unique full paths of the mesh transforms designated by the
    given Maya nodes, in order."""
    transforms = []

    def add(transform):
        if transform not in transforms:
            transforms.append(transform)

    for node in nodes:
        fullNames = cmds.ls(node, long=True)
        if not fullNames:
            cmds.warning('Skipping "%s": no such Maya node.' % node)
            continue
        node = fullNames[0]

        if cmds.objectType(node, isAType='mesh'):
            if cmds.getAttr(node + '.intermediateObject'):
                cmds.warning('Skipping "%s": it is an intermediate mesh.' % node)
                continue
            add(_checkedMeshTransform(cmds.listRelatives(node, parent=True, fullPath=True)[0]))
        elif cmds.objectType(node, isAType='transform'):
            if _meshShapesBelow(node, directOnly=True):
                add(_checkedMeshTransform(node))
                continue
            descendants = _meshShapesBelow(node, directOnly=False)
            if not descendants:
                cmds.warning('Skipping "%s": there is no mesh under it.' % node)
            for shape in sorted(descendants):
                add(_checkedMeshTransform(
                    cmds.listRelatives(shape, parent=True, fullPath=True)[0]))
        else:
            cmds.warning('Skipping "%s": it is not a mesh or a transform.' % node)

    return transforms


def _primNames(transforms):
    """Returns the USD prim name of each transform: its short name without
    namespace, as mayaUSDExport names prims with stripNamespaces on. Maya node
    names are already valid prim names. Raises ValueError if two transforms get
    the same name."""
    names = [t.split('|')[-1].split(':')[-1] for t in transforms]

    byName = {}
    for transform, name in zip(transforms, names):
        byName.setdefault(name, []).append(transform)
    duplicates = {name: ts for name, ts in byName.items() if len(ts) > 1}
    if duplicates:
        details = '; '.join('%s: %s' % (name, ', '.join(ts)) for name, ts in sorted(duplicates.items()))
        raise ValueError('Several meshes would be exported with the same name (%s).' % details)

    return names
