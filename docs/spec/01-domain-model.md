# CCEDA Domain Model

Status: Draft  
Version: 0.1  
Depends on: [00-prd.md](00-prd.md)

## 1. Purpose and Boundaries

The domain represents projects, assemblies, geometry references, issues, healing history, meshing settings, and a neutral mesh. It MUST remain independent of Qt, OCCT, Gmsh, Win32, and storage formats.

Domain objects MUST NOT own `TopoDS_Shape`, TDF/AIS handles, Gmsh tags, Qt objects, native pointers, or process-local callbacks.

```text
cceda-ui -> cceda-application -> cceda-domain
                         |-----> cceda-geometry-api
                         |-----> cceda-mesh-api
                         `-----> cceda-project-api

cceda-geometry-occ -> geometry-api + domain
cceda-mesh-gmsh    -> mesh-api + domain
cceda-project      -> project-api + domain
```

Dependencies point inward only.

## 2. Identifier Policy

| Identifier | Lifetime | Rule |
| --- | --- | --- |
| `ProjectId` | Permanent | UUID generated when the project is created |
| `AssemblyNodeId` | Permanent in a project | UUID persisted in `.cceda`; never a row index |
| `GeometryRevision` | Monotonic | Increment after every committed B-Rep change |
| `GeometryId` | One geometry revision | Revision plus persistent XCAF label and subshape locator |
| `GeometryIssueId` | One validation report | UUID tied to report and revision |
| `HealingOperationId` | Permanent | UUID used by history and undo snapshots |
| `MeshRevision` | Monotonic | Positive integer assigned when a new mesh is committed |
| `MeshNodeId` | One current mesh | Unsigned 64-bit value, unique in that mesh |
| `MeshElementId` | One current mesh | Unsigned 64-bit value, unique in that mesh |
| `MeshJobId` | Permanent summary | UUID used by protocol, logs, and job history |

Top-level XCAF definitions and assembly instances SHOULD retain permanent IDs. Face, Edge, and Vertex IDs are stable only within one `GeometryRevision`. Healing MUST produce a best-effort old-to-new map and list unmapped objects. UI code MUST NOT treat OCCT hash values, traversal order, or Gmsh tags as persistent IDs.

## 3. `Project` Aggregate Root

The aggregate contains:

- `projectId`, name, format version, created/modified times.
- `sourceArtifact`: original STEP name, digest, unit, and package reference.
- `unitSystem`: source unit, millimeter canonical unit, and scale.
- `geometryRevision` and XCAF document resource reference.
- `assemblyRoot` and assembly nodes.
- current geometry report and healing history.
- current meshing settings.
- optional current neutral mesh.
- `meshState`: `Missing`, `Ready`, `Stale`, or `Invalid`.
- lightweight mesh job summaries without old mesh arrays.

## 4. Assembly and Geometry

### 4.1 `AssemblyNode`

Required fields:

- ID, optional parent ID, and ordered child IDs.
- Kind: `Assembly`, `Component`, or `Part`.
- STEP/XCAF name or stable fallback display name.
- Optional RGBA color.
- Local transform relative to the parent.
- Referenced part definition and top-level geometry ID.
- Project visibility state.

Part definitions and component instances MUST be separate. Repeated instances share one geometry definition but retain separate IDs and transforms.

### 4.2 `GeometryEntityRef`

This is a lightweight domain reference containing:

- `GeometryId` and owning part ID.
- Kind: `Compound`, `CompSolid`, `Solid`, `Shell`, `Face`, `Wire`, `Edge`, or `Vertex`.
- Optional topological parent ID.
- Display name, effective color, validity, and `isMeshable`.

Only valid Solids have `isMeshable=true` in the first release. Detailed geometry data is queried on demand from `IGeometryQueryService`.

### 4.3 Property DTOs

| Kind | Required properties |
| --- | --- |
| Solid | unique Face/Edge/Vertex counts, volume, bounds, closure, validity |
| Shell | Face/Edge/Vertex counts, area, open-edge count, closure |
| Face | unique and usage Edge/Vertex counts, area, surface type, orientation, bounds |
| Wire | Edge/Vertex counts, total length, closure |
| Edge | endpoint count, length, curve type, degeneration |
| Vertex | 3D position and tolerance |

All values use millimeter-derived units. A failure to compute one property returns a field-level status rather than failing the entire query.

## 5. Units

`UnitSystem` contains the source length unit, canonical `Millimeter`, a finite positive scale, canonical model bounds, and scale warnings. All persisted geometry and mesh dimensions use millimeters. UI display conversion MUST NOT change storage semantics.

## 6. Geometry Issues and Healing

### 6.1 `GeometryIssue`

Required fields:

- ID, geometry revision, and target geometry IDs.
- Stable English code and category.
- Severity: `Info`, `Warning`, `Error`, or `Fatal`.
- Localizable summary key and structured numeric evidence.
- Repairability: `None`, `SafeAutomatic`, or `NeedsConfirmation`.

Categories include validity, topology, tolerance, small feature, intersection, and scale.

### 6.2 `HealingOperation`

Required fields:

- operation ID, action type, target IDs, and input parameters.
- before/after geometry revisions.
- addressed issue IDs and result.
- ID mapping summary and unmapped objects.
- automatic/confirmed flag and undo snapshot resource.

Only successfully committed operations enter the undo stack. Undo and redo restore geometry snapshots, create a new current revision, rerun validation, and mark the mesh stale.

## 7. Meshing Settings

Settings have two layers.

Common settings:

- mode: `IndependentSolids` or `ConformalMultiRegion`.
- Triangle3 surface and Tetrahedron4 volume generation.
- global, minimum, and maximum size in millimeters.
- curvature adaptation and optimization flags.
- volume algorithm: the protocol-0.1 whitelist is `Delaunay` and `Hxt`, with
  `Delaunay` as the default.
- automatic retry policy: disabled by default, with an explicit bounded
  attempt count in `[1, 2]` and no hidden size changes.
- resource budget shared by all attempts of one logical job.

Backend settings:

- backend ID (`gmsh` initially).
- backend settings schema version.
- typed, validated values; never arbitrary command-line text.

Local sizing constraints (`MeshConstraint`):

- `targetKind`: `Solid` or `Face`.
- `targetGeometryId`: stable `GeometryId` of the target Solid or Face in the current geometry revision (at most 1,000 constraints; no duplicate `(targetKind, targetGeometryId)` pairs).
- `targetSizeMm`: strictly positive finite millimeter size `<= MaximumMeshSizeMm`.
- `transitionDistanceMm`: finite non-negative millimeter gradation distance (`0` applies direct entity sizing without an extended distance-threshold ramp).
- `enabled`: boolean flag allowing users to toggle a constraint without deleting it.
- Across committed geometry healing or undo/redo, `remapMeshConstraints` performs best-effort remapping via `IdMappingSummary`, retaining the finer size on target collisions and reporting dropped unmapped targets.

Named material and boundary groups (`MeshNamedGroup`):

- `name`: user-authored bounded group name (`<= 128` bytes, no leading/trailing whitespace, control characters, or quotes).
- `kind`: `Material` (targeting `Solid` `GeometryId`s, exported as 3D Volume Physical Groups) or `Boundary` (targeting `Face` `GeometryId`s, exported as 2D Surface Physical Groups).
- `targetGeometryIds`: non-empty, deduplicated, canonicalized list of `GeometryId`s (`<= 10,000` per group; at most `1,000` groups with unique `(kind, name)` keys).
- Across committed geometry healing or undo/redo, `remapMeshNamedGroups` performs best-effort remapping via `IdMappingSummary` (including 1-to-many splits), dropping unmapped targets and any group whose target list becomes empty.

### 7.1 Export Settings

Export settings are dependency-free typed values and have no implementation
defaults until the decisions in the PRD are frozen. A request is structurally
valid only when it explicitly contains:

- a stable canonical format identifier (`formatId`);
- a format major/minor version with a positive major value;
- an encoding value of `Ascii` or `Binary`;
- a stable region-writing policy ID.

Format IDs and region policy IDs use at most 64 ASCII characters and match
`[a-z][a-z0-9]*(?:[.-][a-z0-9]+)*`. They are identifiers, never command-line
text. Domain validation checks only structural completeness; each concrete
exporter MUST separately whitelist supported format IDs, versions, encodings,
and policy IDs before it writes a file.

## 8. Neutral Mesh

`MeshModel` contains:

- positive `MeshRevision` and source `GeometryRevision`.
- creation time and trace-only backend information.
- millimeter-coordinate nodes.
- Triangle3 surface elements and Tetrahedron4 volume elements.
- regions and original-Solid mappings.
- necessary node/element to geometry associations.
- quality summaries and issue-element indexes.
- conformal/non-conformal status.

`MeshNode` contains ID, 3D coordinates, and an optional 1-based interned geometry-ID table index (`0` means unassociated). `MeshElement` contains ID, type, 1-based interned geometry-ID table index into `MeshModel::geometryIds`, ordered node IDs, and region ID. Storing geometry IDs in a per-mesh string table avoids per-node and per-element heap allocations at million-element scale. New element types require new enum values and a format version extension.

Export starts from a revision-bound read-only snapshot of the current neutral
mesh. Snapshot capture succeeds only while the mesh is `Ready`, has a positive
`MeshRevision`, and its source `GeometryRevision` equals the current project
revision. Before atomically publishing an exported file, the application MUST
recheck that the same shared mesh and both captured revisions are still
current. Geometry changes and successful remeshing invalidate an earlier
snapshot; a failed or rejected mesh commit does not.

`IMeshExporter` is a staged writer, not a publication service. It accepts only
a structurally valid committed `MeshModel`, structurally valid explicit export
settings, and a caller-generated absolute, lexically normalized staging-file
path. It writes only that staging file and reports one typed status:
`Succeeded`, `InvalidRequest`, `UnsupportedSettings`, or `WriteFailed`.
Exporter diagnostics are for logs and MUST NOT be treated as stable identifiers
or shown directly to users. The writer is no-throw and its result explicitly
states whether ownership of a created staging file is transferred to the
application. A failed exclusive create does not transfer ownership.

The application owns final publication. After a successful staged write it MUST
recheck the captured export snapshot against `ProjectState`, then atomically
replace the final file from the staging file in the same directory. If the
snapshot is no longer current, or staging/publication fails, the application
MUST leave the final file unchanged and remove the staging file. The exporter
MUST whitelist supported format versions, encodings, and region policies; it
MUST NOT interpret a policy ID as executable text or construct commands from it.

### 8.1 Concrete Mesh Exporter Capabilities

Concrete staged exporters are statically composed behind `CompositeMeshExporter`
at the UI composition root. Each adapter whitelists its supported
`(formatId, formatVersion, encoding, regionPolicyId)` tuple and returns
`UnsupportedSettings` without creating a staging file for any other request:

- **Gmsh MSH 4.1 (`GmshMsh41MeshExporter`)**: supports `formatId="gmsh-msh"`,
  version `4.1`, `Ascii` or `Binary`, and region policy `physical-groups`. The
  writer preserves positive neutral node and element IDs as MSH tags, emits
  region Physical Groups (`region-<id>-surface`, `region-<id>-volume`),
  deterministic 2D Surface Physical Groups (`surface-<sanitizedFaceId>` and
  conformal `interface-<regionA>-<regionB>`), and user-authored `Material`
  (3D) / `Boundary` (2D) `MeshNamedGroup` Physical Groups.
- **VTK XML UnstructuredGrid (`VtkVtuMeshExporter`)**: supports
  `formatId="vtk-vtu"`, version `1.0`, `Ascii` (`format="ascii"`) or `Binary`
  (`format="appended"` with raw little-endian `<AppendedData encoding="raw">`
  and `header_type="UInt64"`), and region policy `cell-data`. Emits sorted
  nodes (`Float64` `Points`, `UInt64` `NodeId`), sorted `VTK_TRIANGLE` (5) /
  `VTK_TETRA` (10) cells, `CellData` (`ElementId`, `RegionId`,
  `GeometryIdIndex`, optional conformal `InterfaceRegionA`/`InterfaceRegionB`,
  and `UInt8` indicator arrays for matched `MeshNamedGroup`s), and `FieldData`
  revision metadata.
- **CalculiX / Abaqus Deck (`AbaqusInpMeshExporter`)**: supports
  `formatId="abaqus-inp"`, version `1.0`, `Ascii`, and region policy `elsets`.
  Emits `*HEADING`, `*NODE, NSET=NALL`, `*ELEMENT` blocks (`TYPE=S3` for
  `Triangle3` under `REGION_<id>_SURFACE`, `TYPE=C3D4` for `Tetrahedron4`
  under `REGION_<id>_VOLUME`), deterministic `SURFACE_*` and conformal
  `INTERFACE_*` `*ELSET` blocks, and sanitized user-authored `MeshNamedGroup`
  `*ELSET`s (plus matching `*_NODES` `*NSET`s for `Boundary` groups), wrapped
  at 16 IDs per line.

For every adapter, the staging path MUST not already exist. Each concrete
exporter uses an operating-system exclusive create operation, streams output
without building a second full-mesh copy, and removes only the file it created
if writing or flushing fails. A pre-existing path is never truncated or removed.

### 8.2 Revision-Checked Final Publication

Beginning an export and publishing it MUST run on the single owner thread of
the corresponding `ProjectState`. The sealed, move-only transaction MAY be
moved to a background thread for staging, but the successful staged result is
also a move-only, one-use capability. Replaying a moved or consumed capability
fails closed. Destroying an unpublished successful capability performs
best-effort cleanup; explicit stale and publication failures report cleanup
failure as a distinct typed result.

`ProjectState` is a non-copyable aggregate. This preserves the identity of the
aggregate whose revisions are sealed by an export transaction; moving the
aggregate transfers that identity, while creating a separate aggregate cannot
duplicate a current-snapshot proof.

The application does not repeat committed-mesh structural validation during
orchestration. `ProjectState` already sealed an immutable, validated committed
mesh; the concrete exporter retains the one defensive full validation at its
adapter boundary.

Final publication accepts only distinct absolute normalized paths in exactly
the same directory. The Windows adapter also rejects case-insensitive aliases,
directories, and reparse points
and calls `MoveFileExW` without `MOVEFILE_COPY_ALLOWED`, using
`MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH`. A non-success publisher
result or exception MUST leave both final and staging paths unchanged. The
publisher is synchronous and MUST NOT re-enter project mutation between the
revision check and replacement.

The local user-selected directory namespace is trusted against deliberate
same-user path substitution during this short transaction. The path-based
`IMeshExporter` port does not retain an open file handle across adapter and
application layers; hardening that threat requires a future handle-bearing
port revision rather than pathname-only checks.

## 9. Mesh Quality

Every metric definition includes a stable English ID, applicable element kinds, numeric direction, valid range, default and user thresholds, and handling for invalid values.

Summaries contain minimum, maximum, mean, selected percentiles, and failed-element count. Issue lookup MUST use an index keyed by `MeshElementId`; selecting an issue must not scan the entire mesh.

## 10. State Models

Project lifecycle:

```text
Empty -> Importing -> GeometryReady
                    -> GeometryHasErrors
GeometryReady -> Meshing -> MeshReady
GeometryHasErrors -> healing -> GeometryReady
MeshReady -> geometry change -> MeshStale
```

Job lifecycle:

```text
Created -> Validating -> Queued -> Running
Running -> Cancelling -> Cancelled
Running -> Succeeded | Failed | WorkerLost
```

Only `Succeeded` may atomically replace the current mesh.

## 11. Invalidation Matrix

| Change | Geometry report | Current mesh | Quality report |
| --- | --- | --- | --- |
| View/visibility only | keep | keep | keep |
| Meshing settings | keep | keep for viewing; mark settings mismatch | keep with mismatch marker |
| Commit/undo/redo healing | recompute | `Stale` | `Stale` |
| Successful new mesh | keep | atomically replace as `Ready` | replace |
| Failed/cancelled job | keep | unchanged | unchanged |

## 12. Service Boundaries

- `IProjectService`: create, open, save, close.
- `IGeometryImportService`: STEP to XCAF and assembly domain.
- `IGeometryQueryService`: tree, properties, adjacency, and location.
- `IGeometryValidationService`: structured geometry issues.
- `IGeometryHealingService`: plan, confirm, apply, undo, redo.
- `IMeshingService`: validate settings, submit, cancel, and commit results.
- `IMeshQualityService`: metrics, filtering, and issue indexes.
- `IMeshExporter`: write one validated neutral mesh to a caller-owned staging file.
- `IStagedFilePublisher`: consume one owned staging file into a same-directory final path.

Names describe responsibilities and do not require one C++ class per interface.

## 13. Domain Events

Required events include geometry imported, validation completed, healing committed/undone, geometry revision changed, mesh job progress/completion/failure, current mesh replaced/stale, and project saved. Events carry only IDs and small DTOs; large geometry and mesh data is queried through services.

## 14. Invariants

1. A `Ready` mesh source revision equals the project geometry revision.
2. A project has at most one current mesh.
3. Failed, cancelled, or lost jobs never replace that mesh.
4. Non-solid first-release objects are never meshable.
5. Persisted lengths are millimeters.
6. Healing cannot mutate the aggregate before commit.
7. Every confirmation-required action stores confirmation evidence.
8. Domain code contains no Qt, OCCT, Gmsh, or platform types.

## 15. Deferred Design

Dynamic plugin ABI, multiple STEP inputs, source synchronization, user groups, local constraints/remeshing, solver models, materials, and multiple mesh alternatives are deferred.
