# Mesh conversion API

The mesh conversion API turns Maya meshes into USD Mesh prims from a script or
from C++, without running a full `mayaUSDExport`:
- Each mesh is written exactly where you ask, at a prim path on a stage you
  give. The Maya DAG hierarchy above the mesh is not reproduced.
- Optionally, the points are the mesh's rest pose, with the `restPose` option
  (see [Rest pose](../../commands/Readme.md#rest-pose)).

`mayaUSDExport` writes meshes with the same code, so a converted mesh carries
the same geometry data as an exported one with the same options.

## What is written

For each mesh, the converter writes:
- points, extent, face-vertex counts and indices;
- the subdivision scheme, then normals (polygonal meshes) or subdivision
  interpolation and creases (subdivision surfaces);
- holes (Maya invisible faces);
- UV sets, color sets, display color and opacity;
- component tags, as GeomSubsets (`familyName = "componentTag"`);
- `doubleSided`, `orientation` and the reference object (pref). These can't be
  animated, so they are written at the default time whatever time you pass.

It does not write:
- transforms: the Mesh prim has no xformOps, and its points are in the mesh's
  object space;
- materials or material bindings, including the per-face material binding
  GeomSubsets (`familyName = "materialBind"`) that shading export writes;
- skinning (UsdSkel) or blend shape data;
- visibility, instancing, user-tagged attributes or Maya custom data.

Use `mayaUSDExport` when you need any of those.

## Converting meshes from Python

`mayaUsd.lib.MeshConverter.convertToUsdMesh()` converts one mesh at a given
prim path. For example, to write a mesh in its rest pose at the root of a new
USD file:

```python
from maya import cmds
from pxr import Usd, UsdGeom
from mayaUsd import lib as mayaUsdLib

stage = Usd.Stage.CreateInMemory()
UsdGeom.SetStageMetersPerUnit(stage, UsdGeom.LinearUnits.centimeters)
UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.z if cmds.upAxis(q=True, axis=True) == 'z'
                       else UsdGeom.Tokens.y)

mesh = mayaUsdLib.MeshConverter.convertToUsdMesh(
    'char_par|geos|tube',        # a mesh transform or shape
    stage, '/tube',
    options={'restPose': True},
    time=Usd.TimeCode.Default())

stage.GetRootLayer().Export('tube.usda')
```

To convert the selected meshes, call it once per mesh:

```python
for shape in cmds.ls(selection=True, dag=True, type='mesh', noIntermediate=True, long=True):
    name = shape.split('|')[-2].split(':')[-1]   # transform name, without namespace
    mayaUsdLib.MeshConverter.convertToUsdMesh(shape, stage, '/' + name, {'restPose': True})
```

- `convertToUsdMesh(mayaPath, stage, path, options={}, time=Default)` returns
  the `UsdGeom.Mesh`, written in the stage's current edit target. Ancestor
  prims missing on the stage are defined as typeless prims. If the Maya path
  or mesh is invalid, it raises `Tf.ErrorException` before authoring anything.
- `convertToUsdMesh()` authors no stage metadata. Set `metersPerUnit` and
  `upAxis` with `UsdGeom.SetStageMetersPerUnit()` and
  `UsdGeom.SetStageUpAxis()`. The points are in Maya's working unit
  (centimeters by default) unless you set the `unit` or `metersPerUnit`
  option, and they are not converted to a different up axis.

### Time samples

`convertToUsdMesh()` writes the time you give it. To write animation, call it
once per time code. Indexed primvars written as time samples keep an extra,
unused value at index 0, which `mayaUSDExport` removes at the end of an export.
The values the indices point to are the same.

```python
for frame in range(1, 25):
    mesh = mayaUsdLib.MeshConverter.convertToUsdMesh(
        'tube', stage, '/tube', time=Usd.TimeCode(frame))
```

With `restPose` on, every time sample gets the same rest points.

## Options

The options use the same names and values as the `mayaUSDExport` flags (see
[the command documentation](../../commands/Readme.md)):

| Option                | Default         |
|-----------------------|-----------------|
| `exportUVs`           | `True`          |
| `preserveUVSetNames`  | `False`         |
| `remapUVSetsTo`       | `[]`            |
| `exportColorSets`     | `True`          |
| `exportDisplayColor`  | `False`         |
| `exportComponentTags` | `True`          |
| `defaultMeshScheme`   | `catmullClark`  |
| `referenceObjectMode` | `none`          |
| `geomSidedness`       | `derived`       |
| `restPose`            | `False`         |
| `writeDefaults`       | `False`         |
| `unit`                | `mayaPrefs` (Maya's working unit) |
| `metersPerUnit`       | `0.0` (use `unit`) |

Job contexts given with `jobContext` apply as they do for `mayaUSDExport`.
Unknown keys are ignored. A value of the wrong type issues a warning and keeps
the default. Integers are accepted for booleans and floats.

## C++

The same API is in `mayaUsd/fileio/utils/meshConverter.h`:

```cpp
#include <mayaUsd/fileio/jobs/jobArgs.h>
#include <mayaUsd/fileio/utils/meshConverter.h>

VtDictionary options;
options[UsdMayaJobExportArgsTokens->restPose] = true;
options[UsdMayaJobExportArgsTokens->exportUVs] = false;
const UsdMayaJobExportArgs args = UsdMayaJobExportArgs::CreateFromDictionary(
    options, UsdMayaUtil::MDagPathSet(), MSelectionList());

UsdGeomMesh mesh = UsdMayaMeshConverter::convertToUsdMesh(
    meshDagPath, stage, SdfPath("/tube"), args);
```

- The conversion is configured with the export job arguments,
  `UsdMayaJobExportArgs`, as a `mayaUSDExport` is. Only the
  [options](#options) listed above are used. Inside a prim writer, pass the
  export's own arguments.
- `CreateFromDictionary()` is stricter than the Python binding: a value of
  the wrong type is a coding error, and a boolean option then reads as
  `false`, not as its default. Pass booleans as `bool`, not `int`.
- `UsdMayaMeshConverter::convertToUsdMesh()` defines and writes a mesh.
- `UsdMayaMeshWriteUtils::getRestPoseMesh()` (in `meshWriteUtils.h`) finds the
  rest mesh used by `restPose`.
