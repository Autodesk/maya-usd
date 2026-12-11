# Mesh conversion API

The mesh conversion API turns Maya meshes into USD Mesh prims from a script or
from C++, without running a full `mayaUSDExport`:
- Each mesh is written exactly where you ask: at a prim path on a stage you
  give, or on a new in-memory stage. The Maya DAG hierarchy above the mesh is
  not reproduced.
- Optionally, the points are the mesh's rest pose (see
  [Rest pose](#rest-pose)).

`mayaUSDExport` writes meshes with the same code, so a converted mesh carries
the same geometry data as an exported one with the same options.

## What is written

For each mesh, the converter writes:
- points, extent, face-vertex counts and indices;
- the subdivision scheme, then normals (polygonal meshes) or subdivision
  interpolation and creases (subdivision surfaces);
- holes (Maya invisible faces);
- UV sets, color sets, display color and opacity;
- component tags, as GeomSubsets;
- `doubleSided`, `orientation` and the reference object (pref), at the default
  time only.

It does not write:
- transforms: the Mesh prim has no xformOps, and its points are in the mesh's
  object space;
- materials, material bindings or per-face material GeomSubsets;
- skinning (UsdSkel) or blend shape data;
- visibility, instancing, user-tagged attributes or Maya custom data.

Use `mayaUSDExport` when you need any of those.

## Exporting meshes from Python

`mayaUsd.lib.meshExport.exportMeshes()` covers the common case:

```python
from mayaUsd.lib import meshExport

# The selected meshes, in their rest pose, at the root of a new in-memory stage.
stage, paths = meshExport.exportMeshes()

# Given meshes under /asset/geo of an existing stage, without UVs.
stage, paths = meshExport.exportMeshes(
    ['char_par|geos|tube', 'body'], stage=myStage, primPath='/asset/geo',
    options={'exportUVs': False})
```

Arguments:
- `meshes`: Maya mesh transforms, mesh shapes or groups. A group exports every
  mesh below it. `None` uses the current selection.
- `stage`: the target `Usd.Stage`, written in its current edit target. `None`
  creates an in-memory stage, with `metersPerUnit` and `upAxis` metadata
  matching the points.
- `primPath`: the parent prim of the meshes. It's defined as a typeless prim
  if it doesn't exist. Defaults to the root, `/`.
- `options`: a dictionary of export options (see [Options](#options)).
  `restPose` defaults to `True` here.

It returns the stage and the list of created Mesh prim paths.

Each mesh becomes a prim named after its Maya transform, without namespace.
A prim already at that path is replaced, with a warning.

Errors:
- `ValueError` is raised before anything is written if there is no mesh to
  export, if a transform has several mesh shapes, if two meshes would get the
  same name or if `primPath` isn't an absolute prim path.
- `RuntimeError` is raised if a mesh fails to convert. The meshes converted
  before it are kept, and a prim it was replacing is restored.

## Converting a single mesh

`mayaUsd.lib.MeshConverter` converts one mesh at a given path:

```python
from pxr import Usd
from mayaUsd import lib as mayaUsdLib

stage = Usd.Stage.CreateInMemory()
mesh = mayaUsdLib.MeshConverter.convertToUsdMesh(
    'char_par|geos|tube',        # a mesh transform or shape
    stage, '/tube',
    options={'restPose': True},
    time=Usd.TimeCode.Default())
```

- `convertToUsdMesh(mayaPath, stage, path, options={}, time=Default)` returns
  the `UsdGeom.Mesh`. Ancestor prims missing on the stage are defined as
  typeless prims. On failure, it raises `Tf.ErrorException` and removes the prim it
  created. It never removes a prim spec that was already in the edit target.
- `convertToUsdMesh()` authors no stage metadata. Set `metersPerUnit` and
  `upAxis` with `UsdGeom.SetStageMetersPerUnit()` and
  `UsdGeom.SetStageUpAxis()`.

Unlike `exportMeshes()`, `convertToUsdMesh()` defaults `restPose` to `False`,
like `mayaUSDExport`.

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

## Rest pose

With `restPose` on, the points and topology come from the start of the mesh's
deformer chain (for example the `...Orig` intermediate shape) instead of the
deformed mesh. All deformer types are walked through: skinCluster, blendShape,
tweak, cluster, lattice, nonlinear, wire and others. UVs, color sets and
component tags still come from the final mesh.

The search stops at the first node upstream of the mesh that isn't a
deformer:
- A mesh shape, typically the `...Orig` shape: its points are used.
- Mesh-editing history, such as `polySmooth`: the mesh data at that node is
  used. If deformers sit further upstream, their effect stays in the points,
  and a warning says so.

If the rest mesh doesn't have the same topology as the final mesh, a warning
is issued and the deformed mesh is used instead.

`restPose` is also a `mayaUSDExport` flag (`-restPose`/`-rp`). In an export:
- The meshes are written at the default time only.
- Skinned meshes and meshes with exported blend shapes keep the input mesh of
  their skinCluster or blendShape. The skinning and blend shape data are bound
  to that mesh, so points from further up the chain wouldn't match them, and
  UsdSkel wouldn't reproduce the Maya deformation. Their animation is still
  exported.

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
