# CCEDA Specifications

Status: Draft  
Version: 0.1  
Updated: 2026-11-27

This directory specifies the CCEDA geometry and mesh preprocessing product. The current implementation covers STEP/XCAF inspection with Shell/Wire topology indexing and canonical millimeter bounds, synchronized 3D viewport picking and Shaded/Wireframe/Transparent geometry display modes, an isolated Gmsh Worker path for meshing and standalone tetrahedral mesh optimization (with quality recomputation and automatic rollback on degradation), bounded Worker quality artifacts with main-process recomputation, quality-gated current-mesh commit, typed common/advanced meshing controls, validated resource telemetry and explicit limits, an opt-in two-attempt Delaunay/HXT fallback profile with fresh Worker workspaces and a shared time budget, bounded independent-Solid and conformal multi-region reconciliation, task-only OCCT Fragment/Imprint on snapshot copies, asynchronous committed-mesh surface display, accepted-quality inspection, settings-mismatch indicators when meshing settings change after a committed mesh, revision-checked issue-element location and Previous/Next navigation, issue-bounded element properties and metric values, revision-checked issue-only mesh display, two-phase revision-bound current-mesh export snapshots, explicit default-free export settings validation, a staged neutral-mesh exporter port, an exclusively created ASCII or Binary MSH 4.1 writer with region Physical Groups, move-only same-directory final export publication after exact revision recheck, a workbench command that stages current-mesh export off the UI thread before owner-thread publication, validation-gated meshing submission (`Fatal` and conformal `Error` blocking plus explicit confirmation before skipping blocked Solids in independent mode), dockable panel visibility toggles, and Qt internationalization with Simplified Chinese (`zh_CN`) translations. The Quality panel supports Triangle3 surface coloring (with explicit user thresholds, approved `surface-balanced/1` and `surface-strict/1` presets, normal consistency, and an applied legend) as well as Tetrahedron4 volume quality coloring across `tetrahedron.signed-volume.mm3` (positive-required), `tetrahedron.aspect-ratio`, `tetrahedron.minimum-dihedral-angle.deg`, and `tetrahedron.scaled-jacobian` (with explicit thresholds and approved `volume-balanced/1` and `volume-strict/1` presets, rendering exterior boundary faces for `Good` elements with translucency when defects exist, and all four faces for `Warning`/`Critical`/`Unavailable` elements). Extended read-only geometry validation covers 11 check codes across validity, topology, tolerance, small features, self-intersection, solid overlap, interface gap, and abnormal scale, paired with isolated XCAF geometry healing (`SafeAutomatic` vs `NeedsConfirmation` gating, validity-regression rollback, monotonic-revision `undo()`/`redo()`, and stale-mesh invalidation).

Persistence foundations include validated settings, task-history, and committed-quality codecs,
deterministic manifest JSON, bounded streaming resource integrity verification,
and a verified ZIP32/ZIP64 container adapter with exclusive staging writes.
The workbench now saves and opens self-contained project snapshots with the
original STEP, canonical XCAF, mesh settings, revision-bound mesh and quality,
lightweight meshing task history (`mesh/task-history.json`),
quality coloring threshold selections (`mesh/quality-coloring.json`),
geometry healing history (`geometry/healing-history.json`), paired undo snapshots
(`geometry/snapshots/<operationId>.xbf` and `-after.xbf`, with graceful recovery
that disables only affected undo steps on snapshot damage), and the geometry
validation report (`geometry/report.json`), restoring undo, coloring, and task
history without the external STEP file.

The workbench Issues tab shows the revision-bound results of extended read-only
geometry validation (11 check codes) after STEP import, project reopen, and
geometry healing. Activating a result locates its target(s) in the model tree and
3D geometry view, and the panel provides `Auto-Heal Safe`, `Repair Issue...`,
`Undo Repair`, and `Redo Repair` actions.

The sealed `cceda.geometry-map/0.2` input records deterministic 1-based `brepSolidIndex` entries, finite canonical-millimeter bounds, and contiguous 1-based `brepFaces` provenance (preserving source CAD `Face` `GeometryId`s and conformal interface region pairs via OCCT `BRepAlgoAPI_Splitter` history) for every located snapshot Solid or conformal fragment. The isolated `cceda_gmsh_worker` links the Gmsh C/C++ SDK directly, imports `input.brep` in-process with exact `dimTag` provenance for both volumes and faces (supporting nested, concentric, and identical-AABB Solids without ASCII `.msh` scanning or AABB guessing), preserves source CAD `Face` `GeometryId` associations on boundary and conformal-interface `Triangle3` elements across `MeshModel`, `meshbin`, mesh optimization, and `.cceda` packages, executes `IndependentSolids` mode with per-Solid fault isolation reporting exact failed and healthy `GeometryId`s, and streams verified `result.meshbin` and `quality.json` outputs back to the main process. Standalone tetrahedral mesh optimization supports both `cceda_gmsh_worker` (`Relocate3D`) and the Gmsh-free isolated `cceda_native_worker` backed by the dependency-free `cceda_mesh_optimizer` library (boundary-pinned interior smoothing plus 2-3 and 3-2 bistellar flips under the same quality recomputation and automatic rollback gate). `GmshMsh41MeshExporter` emits deterministic 2D Surface Physical Groups (`surface-<faceId>` and conformal `interface-<regionA>-<regionB>`) alongside region Physical Groups in both ASCII and Binary MSH 4.1. Per-Solid and per-Face local mesh sizing constraints (`MeshConstraint`, with optional smooth transition distances) are validated in `domain`, persisted in optional `mesh/constraints.json` (`cceda.mesh-constraints/0.1`), sealed into Worker requests and translated to Gmsh SDK `Constant` / `Distance`+`Threshold` / `Min` background size fields, remapped across geometry healing, and configured directly from selected Solid/Face targets in the workbench. User-authored named material (`Solid`) and boundary (`Face`) groups (`MeshNamedGroup`) are validated in `domain`, persisted in optional `mesh/named-groups.json` (`cceda.mesh-named-groups/0.1`), remapped across geometry healing, configured via the workbench `Groups` tab, and exported across three statically composed staged `IMeshExporter` adapters behind `CompositeMeshExporter` using explicit `MeshExportSettings::formatId`: Gmsh MSH 4.1 (`gmsh-msh`, ASCII & Binary with 3D/2D `$PhysicalNames`), VTK XML UnstructuredGrid (`.vtu`, `vtk-vtu` 1.0 ASCII & raw appended Binary with `PointData`/`CellData`/`FieldData` and named-group membership flags), and CalculiX/Abaqus (`.inp`, `abaqus-inp` 1.0 ASCII with `S3`/`C3D4` elements, region/face/interface `*ELSET`s, and named Material `*ELSET` / Boundary `*ELSET`+`*NSET` blocks).

## Documents

| Document | Purpose |
| --- | --- |
| [00-prd.md](00-prd.md) | Product goals, first-release scope, workflows, and non-functional requirements |
| [01-domain-model.md](01-domain-model.md) | Domain entities, identifiers, states, invariants, and module boundaries |
| [02-project-format.md](02-project-format.md) | `.cceda` package layout, versioning, checksums, and compatibility |
| [03-geometry-service.md](03-geometry-service.md) | STEP/XCAF import, geometry queries, validation, healing, and undo |
| [04-meshing-protocol.md](04-meshing-protocol.md) | Main application to Gmsh Worker job and result protocol |
| [05-manual-acceptance.md](05-manual-acceptance.md) | Manual acceptance models, procedures, evidence, and release gates |
| [06-neutral-mesh-binary.md](06-neutral-mesh-binary.md) | Versioned neutral mesh binary layout, limits, and compatibility |
| [07-mesh-quality.md](07-mesh-quality.md) | Solver-neutral metric formulas, identifiers, orientation rules, and validity gates |

## Normative Language

- MUST is required for first-release acceptance.
- SHOULD is the default expectation and requires a recorded reason to deviate.
- MAY describes an optional or future-compatible capability.
- OUT OF SCOPE means the first release must not expose a partial implementation.

When specifications conflict, the PRD takes precedence, then topic-specific invariants, then implementation and prototype behavior.
