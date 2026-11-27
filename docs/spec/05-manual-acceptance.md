# CCEDA First-Release Manual Acceptance

Status: Draft  
Version: 0.1  
Depends on: [00-prd.md](00-prd.md), [01-domain-model.md](01-domain-model.md), [02-project-format.md](02-project-format.md), [03-geometry-service.md](03-geometry-service.md), [04-meshing-protocol.md](04-meshing-protocol.md)

## 1. Principles

- Manual click-driven desktop acceptance complements the automated CTest suite (`ctest --preset release` / `ctest --preset relwithdebinfo`, 40 tests); manual acceptance remains required for full end-to-end visual and large-model release gates.
- Every candidate build uses the same model set and steps.
- Failures record stage, stable code, model, settings, and log path.
- "No crash" is not functional success.
- Mesh success requires topology, counts, quality, mapping, and project-state checks.

## 2. Environment Record

Freeze and record the actual versions before acceptance:

- Windows version and architecture.
- Visual Studio/MSVC toolset.
- Qt 6 kit under `E:\Qt`.
- OCCT version and build configuration.
- Gmsh version and Worker build ID.
- CPU, memory, GPU, and free disk space.

Use a clean task directory; never use the build output directory as a project workspace.

## 3. Model Set

- M-01 Valid package assembly: repeated instances, names, colors, and at least two Solids.
- M-02 Unit/scale model: explicit source unit plus an abnormal-scale file.
- M-03 Non-solid model: Shell, independent Face, Wire, or Edge.
- M-04 Safe-healing model: defects covered by automatic safe repair.
- M-05 Confirmation-healing model: sewing, solidification, small-feature, or Fragment candidates.
- M-06 Independent assembly: touching, gapped, or overlapping Solid candidates.
- M-07 Conformal assembly: valid shared-interface multi-region model.
- M-08 Quality model: low angle, high aspect, and negative-volume risk elements.
- M-09 Failure model: irreparable geometry or extreme scale.
- M-10 Scale model: near the product baseline, approximately 200 MB STEP, thousands of Solids, or millions of tetrahedra.

## 4. Acceptance Cases

### AC-001 Import and Units

Create a project, select M-01, confirm the unit dialog, and wait for validation.  
Expected: assembly, names, colors, transforms, counts, millimeter dimensions, embedded original STEP, and warnings are correct.

### AC-002 Geometry Properties

Select a Solid, Face, Edge, and Vertex from both tree and view.  
Expected: both paths highlight the same object and the property panel shows the required topology counts and derived values.

### AC-003 Non-solids

Open M-03, inspect each non-solid kind, and attempt to submit a mesh job.  
Expected: objects remain visible/inspectable, are marked non-meshable, and the job is rejected with a concise reason.

### AC-004 Issue Location

Open M-04/M-05 and click issue-list entries.  
Expected: view zooms/highlights the target; issue shows stable code, severity, summary, and repairability.

### AC-005 Safe Healing

Run the default safe repair on M-04, save, undo, and redo.  
Expected: revisions and history update, snapshots restore consistent geometry, and old mesh becomes stale.

### AC-006 Confirmation Healing

Plan a topology-changing action on M-05, cancel it, then confirm it.  
Expected: cancel leaves project unchanged; confirmation shows impact and ID mapping; failure rolls back.

### AC-007 Gmsh Settings

Browse common/advanced dialog groups, change size/algorithm, and restore defaults.  
Expected: values are typed/validated, units are clear, defaults restore, and final settings are recorded in the job.

### AC-008 Independent Meshing

Run M-06 in default independent mode for surface and volume mesh.  
Expected: Worker runs separately, every Solid has a region mapping, current mesh becomes Ready, and non-conformal interfaces are explicit.

### AC-009 Conformal Meshing

Run M-07 in conformal mode.  
Expected: task-only fragmentation does not mutate canonical geometry; interface nodes/facets are shared; source-to-region mapping is available.

### AC-010 Quality and Location

Run M-08, enable quality colors, set thresholds, show issues only, and visit previous/next issue.  
Expected: legend direction is correct; issue list and view stay linked; element properties include ID, nodes, metric, and source geometry.

### AC-011 Optimization

Optimize M-08 and compare summaries.  
Expected: geometry is unchanged, all metrics recompute, invalid or worse results roll back, and no manual node editor exists.

### AC-012 Failure and Retry

Run M-09 with automatic retry enabled.  
Expected: attempt count is bounded; final summary is concise; each attempt is traceable in logs; old mesh is not replaced.

### AC-013 Cancel and Worker Loss

Cancel an M-10 job; in a separate run terminate the Worker.  
Expected: main UI stays responsive, job becomes Cancelled/WorkerLost, project/current mesh remain valid, and incomplete output is quarantined.

### AC-014 Save and Reopen

Import, heal, mesh, inspect, save `.cceda`, close, and reopen without the source STEP path.  
Expected: assembly, metadata, geometry, current mesh, settings, reports, and revision state recover.

### AC-015 Export

Export a Ready mesh to `.msh` (verifying both ASCII MSH 4.1 and Binary MSH 4.1 options in the export dialog) and read it back with Gmsh or a compatible reader.  
Expected: node/triangle/tetra/region counts agree, coordinates are millimeters, region Physical Groups match, and stale/failed meshes cannot export.

### AC-016 Save Failure Protection

Simulate an unwritable target or insufficient disk during save.  
Expected: previous `.cceda` remains readable, temporary file does not replace it, and UI identifies the error/log.

#### Scope of the Current Save/Open Checks

- For the current desktop smoke test, import a copy of a STEP file, generate a mesh, and save the project. Close the workbench and move the STEP copy out of the import path. Reopen the `.cceda` and check the assembly, meshing settings, current mesh, and accepted quality. Remesh, save to the same project, and reopen it again to verify that the new mesh and quality were saved.
- Automated `.cceda` persistence tests (`persistence.project_package`, `persistence.project_resources`, `persistence.mesh_task_history_json`, and `persistence.quality_coloring_json`) now verify full roundtrip restoration of healing history (`geometry/healing-history.json`), reachable paired undo snapshots (`geometry/snapshots/*.xbf`, including graceful recovery when snapshots are damaged), geometry validation reports (`geometry/report.json`), lightweight meshing task history (`mesh/task-history.json`), and persisted quality coloring policy (`mesh/quality-coloring.json`) without the external STEP file. Full AC-014 desktop sign-off still requires interactive GUI confirmation of those restored panels on the candidate model set.
- The automated `persistence.project_package` test simulates a locked destination and checks that the previous archive remains readable, the staging file is removed, and a retry publishes new settings. AC-016 also requires a desktop check of the error dialog and workbench log after a failed save.

## 5. Evidence

Record build/dependency versions, model digest and ID, mode/settings digest, expected/actual result, screenshot path, error code/log path, elapsed time, peak memory, and node/element counts.

### 2026-11-21 Desktop Smoke Results

Release x64 from `db4b219` and the accepted-issue navigation change, on Windows
25H2 build 26200.9974 with Qt 6.8.3, OCCT 8.0.0, and Gmsh
`4.15.2-git-657c8e9`.

- **Advanced controls and telemetry.** Enabled tetrahedron optimization, then
  verified that Reset Defaults clears it and restores independent meshing.
  The successful conformal task showed 0.29 s, 25.2 MiB peak working set, and
  one attempt.
- **Conformal meshing.** Imported two 10 mm cubes touching at `x = 10 mm`
  (STEP SHA-256 `afe8ad80a65a3da68d97eee836c93f7285150c09d71bd0db54b079edcb586b2c`).
  Automatic sizes and Delaunay produced 426 nodes, 740 triangles, and 1,423
  tetrahedra. The workbench displayed accepted mesh revision 1 on geometry
  revision 1 with zero quality issues. In job
  `mesh-5700cd14-0e0f-4438-a50f-9b2558eb6dec` under `%TEMP%/CCEDA/jobs`,
  the result map associated two volume entities with distinct source Solids.
  Intermediate mesh connectivity showed 68 shared triangular facets using
  45 shared nodes.
- **Surface coloring.** On the conformal mesh, applied minimum-angle boundaries
  of 55° (warning) and 45° (critical). The viewport showed green, amber, and
  red bands, and the legend showed green for angles at least 55° and red below
  45°. The approved preset profiles are `surface-balanced/1` and
  `surface-strict/1`. On the desktop-touching fixture, selecting Surface
  balanced and Triangle minimum angle filled 30° warning and 20° critical
  boundaries. Applying the preset produced the expected green, amber, red,
  and gray legend.
- **Accepted issue inspection.** Reopened a synthetic package based on the
  persistence test fixture with orientation warnings on triangles 101 and 102.
  Next and Previous framed the corresponding triangle and updated its element
  properties. The detail table showed node IDs, region, geometry association,
  and metrics. Toggling issue-only mode switched the workbench display status,
  and location worked while the filter was active. Both fixture triangles
  have warnings. The automated triangulation test verifies exclusion of
  elements without issues.

## 6. Release Gates

- AC-001 through AC-006 MUST pass.
- AC-007 through AC-011 MUST pass on one valid assembly and one issue model.
- AC-012 through AC-016 MUST not corrupt projects, crash main, or silently accept invalid results.
- M-10 may exceed soft performance targets, but must provide warning, cancellation, and a comprehensible failure.
- Any OCCT or Gmsh version change reruns affected cases.
- The checklist and evidence ship with the candidate build record.

## 7. Accepted Risks

- Automated CTest coverage (40 tests) guards core domain, geometry, persistence, quality, Worker protocol, and UI panel logic, while interactive 3D OpenGL rendering and large-scale (M-10) desktop workflows still rely on manual acceptance.
- No autosave means unsaved work can be lost after abnormal exit.
- No local remeshing means a local quality defect may require full remeshing.
- Complex gaps, slivers, and non-manifold interfaces can still defeat conformal meshing.
