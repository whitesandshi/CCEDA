# Neutral Mesh Quality Tasks

- [x] Freeze neutral quality metric formulas and stable IDs.
- [x] Add the dependency-free quality contract.
- [x] Add reference-element and invalidity tests first.
- [x] Implement triangle and tetrahedron metric evaluation.
- [x] Implement triangle normal-consistency detection.
- [x] Run focused quality tests.
- [x] Run the full Release build and test suite.

## Worker Quality Artifact

- [x] Freeze the 0.1 JSON schema and resource limits.
- [x] Add strict read/write boundary tests.
- [x] Emit and hash `quality.json` in the Worker.
- [x] Validate and recompute it in the main process.
- [x] Run the full Release build and test suite.

## Quality-Gated Project Commit

- [x] Add the Controller commit integration test first.
- [x] Return the decoded mesh from asynchronous artifact validation.
- [x] Commit through `ProjectState` and expose the assigned mesh revision.
- [x] Prove rejected quality output preserves the existing current mesh.
- [x] Run code review, Release build, and the full test suite.
## Workbench Mesh Submission

- [x] Add the meshing task panel test first.
- [x] Add minimum/maximum size controls and inline validation.
- [x] Prepare revision-bound geometry snapshots without blocking the UI.
- [x] Submit through `MeshingJobController` and show stage/progress.
- [x] Support cancellation during snapshot preparation and Worker execution.
- [x] Show committed revision and element counts only after quality validation.
- [x] Configure and build the Worker with the desktop application.
- [x] Expose a stable read-only handle to the current committed neutral mesh.
- [x] Convert and render committed Triangle3 surface elements without blocking the UI.
- [x] Add mesh-surface visibility and stale-presentation handling.
- [x] Retain the accepted quality result with its committed mesh revision.
- [x] Expose quality summaries and exact issue records in the workbench.
- [x] Clear stale quality inspection state when geometry changes.
- [x] Verify the quality inspection workflow in Release and the desktop runtime.

## Advanced Meshing Controls And Resource Reporting

- [x] Add the shared validated settings contract and request encoding.
- [x] Apply typed advanced settings in the executable Worker.
- [x] Add common/advanced option groups and reset defaults in the workbench.
- [x] Publish and validate elapsed-time and working-set telemetry.
- [x] Show live and terminal resource summaries in the workbench.
- [x] Run focused and full Release verification.
- [x] Verify advanced controls, reset defaults, and terminal telemetry on desktop.

## Explicit Meshing Resource Limits

- [x] Add the shared validated resource-limit contract.
- [x] Round-trip configured limits through request and success artifacts.
- [x] Enforce wall-clock and sampled combined-working-set limits.
- [x] Add advanced time and memory limit controls with disabled defaults.
- [x] Prove limit failure cannot replace the current mesh.
- [x] Run focused and full Release verification.

## Accepted Quality Issue Location

- [x] Freeze revision-bound issue-location behavior.
- [x] Add locator-geometry and quality-selection tests first.
- [x] Prepare only accepted issue element locators.
- [x] Highlight and fit the exact element through the viewport port.
- [x] Connect the quality issue table to the current mesh presentation.
- [x] Run focused and full Release verification.
- [x] Verify accepted warning location on desktop.

## Accepted Quality Issue Properties

- [x] Freeze the bounded issue-property snapshot contract.
- [x] Add issue-detail lookup and selected-row UI tests first.
- [x] Build direct-keyed details from the independently recomputed report.
- [x] Carry the bounded details through accepted mesh commit.
- [x] Present element metadata and applicable metrics in the Quality view.
- [x] Run focused and full Release verification.
- [x] Verify accepted warning properties on desktop.

## Accepted Issue-Only Display

- [x] Freeze revision-bound issue-only display behavior without thresholds or color maps.
- [x] Add issue-set triangulation and filter-control tests first.
- [x] Prepare an aggregate only from accepted issue element locators.
- [x] Add the Quality view filter and revision-checked viewport connection.
- [x] Reset the filter when quality or the mesh presentation is cleared.
- [x] Run focused and full Release verification.
- [x] Verify filter toggling and location while filtered on desktop.

## Revision-Bound Export Snapshot

- [x] Freeze the two-phase export snapshot contract.
- [x] Add missing, ready, stale, replaced, and rejected-commit tests first.
- [x] Capture the immutable current mesh and both exact revisions.
- [x] Recheck snapshot identity and revisions before future export publication.
- [x] Run focused and full Release verification.

## Explicit Mesh Export Settings

- [x] Freeze a dependency-free export settings contract with no defaults.
- [x] Add missing-field, invalid-enum, version, and policy-ID tests first.
- [x] Validate explicit format version, encoding, and bounded policy IDs.
- [x] Leave exporter capability whitelists and command construction to adapters.
- [x] Run focused and full Release verification.

## Staged Mesh Exporter Port

- [x] Freeze the staged writer and typed result contract.
- [x] Add committed-mesh, settings, path, and result-state tests first.
- [x] Add the dependency-free application port and boundary validation.
- [x] Require application-owned snapshot recheck and final atomic publication.
- [x] Run focused and full Release verification.

## Initial Gmsh MSH 4.1 ASCII Exporter

- [x] Freeze the explicit `4.1/Ascii/physical-groups` capability.
- [x] Add deterministic output, unsupported-settings, exclusive-create, and Gmsh readback tests first.
- [x] Stream stable neutral tags and region Physical Groups through the concrete exporter.
- [x] Remove exporter-created partial staging files without touching pre-existing paths.
- [x] Run focused and full Release verification with the configured Gmsh executable.

## Revision-Checked Final Mesh Export Publication

- [x] Freeze the move-only staged-export transaction and typed publication contract.
- [x] Add missing/current, stale/remeshed, replay, cleanup, and final-preservation tests first.
- [x] Keep begin and publish on the ProjectState owner thread while allowing staging in the background.
- [x] Publish only owned same-directory staging files through the fail-closed Windows adapter.
- [x] Run focused and full Release verification and update implementation documentation.

## Workbench Current-Mesh Export

- [x] Freeze the workbench command around the approved MSH 4.1 ASCII capability.
- [x] Add unavailable, active, stale, and successful asynchronous controller tests first.
- [x] Inject the Gmsh exporter and Windows publisher at the UI composition root.
- [x] Add the export action, save dialog, busy state, and typed user feedback.
- [x] Run focused and full Release verification and update implementation documentation.

## Bounded Automatic Meshing Retry

- [x] Freeze the Delaunay/HXT whitelist and opt-in two-attempt policy.
- [x] Add protocol, controller, resource-failure, and workbench RED tests.
- [x] Carry the selected algorithm through the strict Worker protocol.
- [x] Launch the approved fallback in a fresh workspace under the remaining time budget.
- [x] Add algorithm/retry controls and attempt-count summaries.
- [x] Run focused and full Release verification and update implementation documentation.

## Multi-Region Reconciliation And Conformal Meshing

- [x] Validate an exact bounded region-to-Solid expectation set in the main process.
- [x] Freeze verifiable snapshot-region geometry signatures.
- [x] Add multi-Solid Worker and Controller RED tests.
- [x] Reconcile and publish every independent-Solid region mapping.
- [x] Add explicit task-only conformal Fragment/Imprint mode.
- [x] Resolve fragment provenance using OCCT history and verify exact shared interface facets on touching boxes.
- [x] Verify that the quality gate accepts valid conformal junctions and still flags non-manifold surface edges.
- [x] Run focused and full Release verification.
- [x] Rerun desktop conformal meshing on the corrected Release build.

## Quality Coloring And Threshold Profiles

- [x] Add an explicit dependency-free threshold and color-band contract.
- [x] Add direction-aware validation and fail-closed classification tests.
- [x] Connect validated bands to the OCCT viewport preparation and display port.
- [x] Expose surface metrics, explicit user thresholds, Apply, and the applied legend.
- [x] Verify Release build and all 24 tests with unrestricted temporary-file access.
- [x] Verify explicit threshold coloring and the applied legend on desktop.
- [x] Verify approved preset selection and applied legend on desktop.
- [x] Approve preset threshold profiles.

## Project Persistence

- [x] Specify mesh/settings.json 0.1 with explicit complete fields and bounded parsing.
- [x] Implement deterministic serialization and validated deserialization over existing domain types.
- [x] Test full-field roundtrip and malformed, duplicate, incompatible, and oversized input.
- [x] Store committed quality under a dedicated project schema and verify it against the decoded mesh.
- [x] Test paired meshbin/quality restoration, accepted warnings, revision mismatches, tampering, and budgets.
- [x] Add deterministic manifest JSON with safe logical paths, unique entries, hashes, and size limits.
- [x] Test malformed, duplicate, oversized input and normalization of valid JSON ordering/whitespace.
- [x] Add bounded streaming resource verification with required declarations, feature gates, sizes, and SHA-256.
- [x] Test tampering, resource pairs, pre-I/O budgets, optional logs, sequential reads, I/O failures, and real files.
- [x] Add the pinned miniz ZIP32/ZIP64 adapter with bounded directory parsing and streaming resources.
- [x] Add exclusively owned staging writes, source revalidation, reopen verification, and handle-based cleanup.
- [x] Test hostile containers, file locks, source changes, true 64-bit offsets, and Python ZIP interoperability.
- [x] Integrate settings with consistent project snapshots and package Save/Open.
- [x] Verify desktop import, mesh, save, reopen without the external STEP, remesh, and resave.
- [x] Verify package round trips for empty, geometry-only, and meshed projects. Check embedded STEP bytes, XCAF instance placement and color, meshing settings, accepted quality, and exact revisions.
- [x] Reject incompatible XCAF, mismatched mesh revisions, and invalid committed quality even when ZIP integrity checks pass.
- [x] Simulate a locked destination. Check that the original package stays byte-for-byte intact and readable, the staging file is cleaned up, and reopening after a successful retry returns the changed settings.
- [x] Build Release x64 and run the focused persistence, project-state, and meshing-panel tests (9/9), then the full Release suite (31/31, including ZIP interoperability) on 2026-11-20.

The checked desktop smoke test was recorded with the Save/Open implementation in
`35b082a`. The broader release cases, including healing-history restoration and
desktop save-failure reporting, are tracked in [manual acceptance](../docs/spec/05-manual-acceptance.md#scope-of-the-current-saveopen-checks).

## Geometry Validation Foundation

- [x] Define the scoped Solid B-Rep check and structured issue contract.
- [x] Test a valid box, an open-shell Solid, invalid requests, missing and unsupported targets, and revision replacement.
- [x] Implement read-only lookup and checking behind the OCCT adapter.
- [x] Verify Release x64: focused geometry tests (3/3), full suite (32/32).
- [x] Add a revision-bound B-Rep report covering all indexed Solids.
- [x] Present the B-Rep report in the workbench after import and reopen.
- [x] Test report replacement at the same numeric revision, revision mismatch,
  unavailable Solid outcomes, and row activation.
- [x] Verify Release x64 (33/33) and smoke-test STEP import, Solid row location,
  and report recalculation on project reopen in the desktop workbench.

## Accepted Quality Issue Navigation

- [x] Add Previous and Next controls backed by the existing issue selection.
- [x] Cover list boundaries, empty results, and revision replacement in the panel test.
- [x] Verify Release x64 (33/33) and exercise the controls on a restored warning mesh.

Desktop smoke results are recorded in [manual acceptance](../docs/spec/05-manual-acceptance.md#2026-11-21-desktop-smoke-results).

## Geometry Query Service, Rich Topology & Unit/Scale Bounds

- [x] Add dependency-free `GeometryProperties` DTOs, `GeometryBounds`, and scale warnings to `domain`.
- [x] Index `Shell` and `Wire` entities in `OccGeometryService` while keeping `Face`/`Edge`/`Vertex` parent contracts intact.
- [x] Add `IGeometryQueryService` and `OccGeometryQueryService` with revision-checked, field-level property queries.
- [x] Add `geometry.query_properties` tests and update `MainWindow` to display full topology properties and unit/scale metadata.

## Viewport Picking Synchronization & Display Modes

- [x] Extend `OccViewportController::highlight` to all topology kinds (`Solid`, `Shell`, `Face`, `Wire`, `Edge`, `Vertex`).
- [x] Add `Shaded`, `Wireframe`, and `Transparent` geometry view modes in `IViewportController` and `MainWindow`.
- [x] Add 3D view left-click picking in `OccViewportWidget` / `OccViewportController` synchronized with the model tree.
- [x] Update viewport tests and verify UI synchronization.

## Volume Quality Coloring

- [x] Add `buildOccQualityVolumeTriangulations` in `OccMeshTriangulation` and integrate into `OccViewportController`.
- [x] Expose Tetrahedron4 metrics and `PositiveRequired` handling in `QualityInspectionPanel`.
- [x] Add triangulation and panel tests for volume quality coloring.

## Extended Geometry Validation

- [x] Extend `GeometryValidation` domain types with `GeometryIssueCategory` values, target IDs, and numeric evidence.
- [x] Implement `GEO_OPEN_SHELL`, `GEO_NON_MANIFOLD`, `GEO_DEGENERATED_EDGE`, `GEO_SMALL_EDGE`, `GEO_SMALL_FACE`, `GEO_EXCESSIVE_TOLERANCE`, and `GEO_ABNORMAL_SCALE` checks in `OccGeometryValidationService`.
- [x] Update `GeometryValidationPanel` and `MainWindow` to display and locate all geometry issues.
- [x] Add validation and panel tests and run full Release verification (`cmake --build --preset release` and `ctest --preset release`).

## Geometry Intersection, Overlap & Gap Validation

- [x] Add `targetIds` to `GeometryIssue` and multi-target display in `GeometryValidationPanel`.
- [x] Implement `GEO_SELF_INTERSECTION`, `GEO_SOLID_OVERLAP`, and `GEO_INTERFACE_GAP` in `OccGeometryValidationService`.
- [x] Verify with `geometry.solid_validation` and `ui.geometry_validation_panel`.

## Geometry Healing, Confirmation & Undo/Redo

- [x] Add dependency-free `GeometryHealing.h`, `IGeometryHealingService.h`, and shared `OccXcafHelpers`.
- [x] Implement `OccGeometryHealingService` with isolated XCAF cloning, `SafeAutomatic` vs `NeedsConfirmation` enforcement, validity rollback, `IdMappingSummary`, and `undo()`/`redo()`.
- [x] Wire healing, confirmation dialog, and undo/redo into `GeometryValidationPanel` and `MainWindowHealing.cpp` with `ProjectState::commitGeometryChange()`.
- [x] Verify with `geometry.healing`, `ui.geometry_validation_panel`, and full Release build.

## Healing History & Validation Report Persistence

- [x] Persist `geometry/healing-history.json`, reachable `geometry/snapshots/<operationId>.xbf` pairs, and `geometry/report.json` in `ProjectPackage`.
- [x] Restore healing history and undo snapshots in `MainWindowProject.cpp` on `.cceda` open.
- [x] Verify `.cceda` roundtrip with healing undo after reopen in `persistence.project_package`.
- [x] Verify Release x64 build and full Release test suite (35/35 tests passing).

## Standalone Mesh Optimization & i18n

- [x] Add dependency-free `MeshOptimizationSettings.h`, `GmshMsh41Writer`, Worker optimization path, rollback policy, and `Optimize Mesh` workbench workflow (`domain.mesh_optimization_settings`, `application.meshing_job_controller`, `ui.meshing_task_panel`).
- [x] Add Qt Linguist `translations/cceda_zh_CN.ts`, runtime `.qm` loading, and `ui.i18n` verification.

## Lightweight Meshing Task History, Settings Mismatch & Volume Presets

- [x] Add `src/domain/MeshTaskHistory.h` and strict bounded `MeshTaskHistoryJson` codec (`persistence.mesh_task_history_json`).
- [x] Persist and restore `mesh/task-history.json` in `ProjectPackage` and display recent job summaries in `MeshingTaskPanel`.
- [x] Add settings-mismatch markers to `MeshingTaskPanel` and `QualityInspectionPanel` when settings diverge from the current committed mesh.
- [x] Add approved volume threshold presets (`volume-balanced/1`, `volume-strict/1`) in `MeshQualityColoring` and `QualityInspectionPanelColoring`.
- [x] Add `THIRD_PARTY_NOTICES.md` deployment (`LIC-005`), update `translations/cceda_zh_CN.ts` and docs, and run full Release x64 build and test suite.

## Persisted Quality Coloring, Undo-Snapshot Recovery, Binary MSH 4.1 & Meshing Validation Gate

- [x] Add `MeshQualityColoringSelection` contract, strict bounded `QualityColoringJson` codec (`persistence.quality_coloring_json`), and `mesh/quality-coloring.json` roundtrip in `ProjectPackage` and `QualityInspectionPanel`.
- [x] Implement graceful `undo-snapshot` damage recovery in `ProjectResourceVerification`, `ProjectZipArchive`, and `ProjectPackage` so damaged snapshots disable affected undo steps without blocking current geometry load.
- [x] Add deterministic little-endian Binary MSH 4.1 support to `GmshMsh41MeshExporter` (verified by Gmsh readback) and expose ASCII/Binary filter selection in `MainWindowMeshExport.cpp`.
- [x] Add dependency-free `MeshingValidationGate.h` (`domain.meshing_validation_gate`), wire validation gating into `MainWindowMeshing.cpp`, and add `View -> Panels` dock visibility toggles in `MainWindow.cpp`.
- [x] Update `translations/cceda_zh_CN.ts`, specifications, and verify full Release x64 build and all 39 tests.

---

## Next Work (Short-Term Achievable Backlog)

### 1. Build Ergonomics, `RelWithDebInfo` Debugging & Spec Sync
- [x] Add `RelWithDebInfo` configuration/preset alongside `Release` (`/MD` + `/Zi` + `/DEBUG` `.pdb` generation compatible with Release OCCT/Qt DLLs).
- [x] Support environment-variable / `CMakeUserPresets.json` overrides for local Qt, OCCT, and Gmsh paths.
- [x] Sync outdated clauses in `docs/spec/00-prd.md` and `docs/spec/05-manual-acceptance.md` with implemented tests, Binary MSH 4.1 export, and persistence capabilities.

### 2. `MeshModel` Memory Compaction & Hot-Path Performance
- [x] Intern `geometryId` strings in `domain::MeshModel` (`uint32_t` table indices instead of per-node/per-element `std::string` heap allocations).
- [x] Remove per-element `std::unordered_set<MeshNodeId>` allocations in `domain::validateMeshModel` (`src/domain/MeshModel.cpp`).
- [x] Reuse cached per-element quality metrics from `AcceptedMeshQuality` in `OccMeshTriangulation` when re-classifying quality color bands instead of re-running full `evaluateMeshQuality`.

### 3. Large-Assembly CAD Import, Lazy Model Tree & Validation Scaling
- [x] Eliminate redundant per-subshape (`Face`/`Wire`/`Edge`/`Vertex`) `BRepCheck_Analyzer` and repeated `TopExp::MapShapes` calls in `OccXcafHelpers.cpp`.
- [x] Replace eager `QStandardItemModel` subshape creation and recursive `model_->match` in `MainWindow.cpp` with a lazy `QAbstractItemModel` + `O(1)` `GeometryId` index.
- [x] Accelerate `OccGeometryValidationService::checkSolidPairs` on dense touching Solid arrays before falling back to `BRepAlgoAPI_Common`.

### 4. Gmsh SDK Worker Upgrade, Exact Entity Mapping & True Independent Meshing
- [x] Build local Gmsh with `ENABLE_BUILD_LIB=ON` and link the Gmsh C/C++ SDK strictly inside `cceda_gmsh_worker`.
- [x] Replace CLI invocation, multi-pass ASCII `.msh` scanning, and `1e-6 mm` AABB volume-bounds guessing with direct Gmsh SDK `dimTag` entity provenance (fixing nested/identical-AABB Solids).
- [x] Implement per-Solid fault isolation in `IndependentSolids` mode so individual Solid failures report exact `GeometryId` diagnostics without failing healthy Solids.

### 5. Face-Level Association & Boundary Physical Groups
- [x] Preserve source `Face` `GeometryId` associations on `Triangle3` surface and interface elements across Worker output, `MeshModel`, `meshbin`, and `.cceda` packages.
- [x] Emit deterministic 2D Surface Physical Groups in `GmshMsh41MeshExporter` for downstream solver boundary-condition assignment.

### 6. Core Large-File Modularization
- [x] Refactor `GmshExecutableWorker.cpp`, `MeshingJobController.cpp`, and `ProjectPackage.cpp` into focused sub-modules while keeping all existing CTest suites green.

### 7. Local Mesh Sizing (`MeshConstraint`)
- [x] Add dependency-free `src/domain/MeshConstraint.h` (`Solid`/`Face` target sizing, transition distance, enabled flag, canonical sorting, validation, healing remap) and `domain.mesh_constraint` tests.
- [x] Add strict `MeshConstraintsJson` (`cceda.mesh-constraints/0.1`) codec and optional `mesh/constraints.json` persistence in `ProjectPackage` (`persistence.mesh_constraints_json`, `persistence.project_package`).
- [x] Wire `localConstraints` through `MeshConstraintProtocol`, `GmshExecutableJobWorkspace`, `GmshWorkerClient`, `MeshingJobController`, and `MeshingArtifactVerifier`.
- [x] Implement Gmsh SDK `Constant` + optional `Distance`/`Threshold` + `Min` local size fields in `GmshWorkerSizeFields.cpp` and verify Independent & Conformal refinement + fail-closed unknown targets in `application.meshing_job_controller`.
- [x] Add collapsible Local Sizing controls in `MeshingTaskPanelConstraints.cpp`, wire tree/3D selection, settings mismatch, Save/Open, healing remap, `zh_CN` translations, and `ui.meshing_task_panel` tests.

### 8. User-Named Material & Boundary Groups (`MeshNamedGroup`)
- [x] Add dependency-free `src/domain/MeshNamedGroup.h` (`Material`/`Boundary` kinds, bounded names/targets, canonical sorting, validation, healing remap) and `domain.mesh_named_group` tests.
- [x] Add strict `MeshNamedGroupsJson` (`cceda.mesh-named-groups/0.1`) codec and optional `mesh/named-groups.json` persistence in `ProjectPackage` (`persistence.mesh_named_groups_json`, `persistence.project_package`).
- [x] Carry `namedGroups` in `MeshExportSettings` and emit 3D/2D Physical Groups in `GmshMsh41MeshExporter` (ASCII & Binary, verified with Gmsh readback).
- [x] Add `NamedGroupsPanel` (`Groups` tab), wire tree/3D selection, healing remap, `.cceda` Save/Open, MSH 4.1 export, `zh_CN` translations, and `ui.named_groups_panel` tests.

### 9. Multi-Solver Mesh Exporters (VTK `.vtu` & CalculiX/Abaqus `.inp`)
- [x] Add explicit canonical `formatId` validation to `domain::MeshExportSettings` and whitelist `"gmsh-msh"` inside `GmshMsh41MeshExporter`.
- [x] Add `application::CompositeMeshExporter` (`application.composite_mesh_exporter`) to dispatch staged exports across registered `IMeshExporter` adapters.
- [x] Add `meshing::VtkVtuMeshExporter` (ASCII & raw appended Binary `.vtu` with `PointData`/`CellData`/`FieldData`, conformal interface tags, and `MeshNamedGroup` membership arrays; `meshing.vtk_vtu_mesh_exporter`).
- [x] Add `meshing::AbaqusInpMeshExporter` (ASCII `S3`/`C3D4` `.inp` deck with region/face/interface `*ELSET`s and `MeshNamedGroup` `*ELSET`/`*NSET` blocks; `meshing.abaqus_inp_mesh_exporter`).
- [x] Wire `CompositeMeshExporter` into `src/ui/main.cpp`, expose MSH/VTU/INP filters in `MainWindowMeshExport.cpp`, update `translations/cceda_zh_CN.ts`, and verify full Release build and CTest suite.

### 10. Native 3D Tetrahedral Mesh Optimizer (`cceda_mesh_optimizer` & `cceda_native_worker`)
- [x] Add `MeshOptimizationBackend` (`Gmsh` / `Native`) to `src/domain/MeshOptimizationSettings.h` and verify in `domain.mesh_optimization_settings`.
- [x] Implement dependency-free `src/mesh_optimizer/NativeTetrahedralOptimizer.h`/`.cpp` (boundary-pinned interior quality smoothing + 2-3/3-2 bistellar flips + conformal interface protection; `mesh.native_tetrahedral_optimizer`).
- [x] Build Gmsh-free isolated `cceda_native_worker` (`src/meshing/NativeOptimizerWorker.cpp`) speaking protocol 0.1.
- [x] Wire multi-backend optimization dispatch and verification in `GmshExecutableJobWorkspace`, `GmshWorkerClient`, `MeshingJobController`, and `MeshingOptimizationVerifier` (`application.meshing_job_controller`).
- [x] Add optimizer backend & mode controls in `MeshingTaskPanel`, wire `MainWindowMeshing.cpp` and `src/ui/main.cpp`, update `translations/cceda_zh_CN.ts`, and verify full Release build & 50/50 CTest suite.

### 11. Large-Assembly Robustness, Meshing Gate, Quality UX & Performance
- [x] Implement surgical `RepairInvalidBrep` (periodic face rebuild, planar cap sewing, degenerate solid pruning) and B-Spline single-axis pole budget (`kMaxBsplineAxisPolesForAutomaticBopCheck = 32`, reducing validation from `129.6 s` to `8.1 s`) with `Interactive` column resizing on `GeometryValidationPanel::issuesTable_`.
- [x] Fix `EXCLUDED_BY_USER` exclusion validation in `GeometryMap.cpp`, add `Skip Blocked Solids?` deduplication and accurate remaining-solid counts in `MainWindowMeshing.cpp`, add `Retain Successful Solids?` partial-retention flow, and verify end-to-end on `00005641` in `CCEDA.exe` + 50/50 CTest.
- [x] **[P0] Relax `IndependentSolids` validation gate for assembly overlaps**: Downgrade `GEO_SOLID_OVERLAP` to warning or opt-in override in `IndependentSolids` mode (avoiding hard-blocking 51/144 valid solids while keeping `ConformalMultiRegion` strict) in `MeshingValidationGate.h` / `MainWindowMeshing.cpp`. ([对标调研](../docs/research/p0-meshing-gate-quality-presets-and-persistent-ids.md#11-议题一独立多体干涉校验的阻断--放行策略))
- [x] **[P0] Default mesh-quality threshold presets & pre-mesh edge healing guidance**: Surface a sensible default engineering quality threshold preset in `QualityInspectionPanel` (preventing false "0 issues" on extreme aspect-ratio/angle/volume elements) and prompt/guide `Auto-Heal Safe` or tetrahedral optimization when small/degenerated edges exist. ([对标调研](../docs/research/p0-meshing-gate-quality-presets-and-persistent-ids.md#12-议题二开箱默认网格质量阈值预设体系--网格前小特征--退化边修复引导))
- [x] **[P0] Preserve unmodified Part `GeometryId` mappings across healing**: Avoid losing ID mappings on unmodified Parts after `BinXCAF` round-trip cloning in `OccGeometryHealingService::commitPlan` (preventing ~1.6M unmodified entities from reporting unmapped and preserving `MeshConstraint` / `MeshNamedGroup` bindings). ([对标调研](../docs/research/p0-meshing-gate-quality-presets-and-persistent-ids.md#13-议题三局部修复后未修改实体拓扑-id--约束组的持久保持机制))
- [ ] **[P1] Incremental single-part healing & faster snapshot bounds**: Cache/reuse unmodified Part analysis and pre-tessellation during `OccGeometryHealingService::commitPlan` (~36.6 s -> ~1–3 s target), and parallelize or triangulation-accelerate `BRepBndLib::AddOptimal` in `OccGeometrySnapshotService.cpp` (cutting ~31 s snapshot prep).
- [ ] **[P1] Non-solid diagnostic aggregation & validation table filters**: Aggregate repeated per-Part `GEO_OPEN_SHELL` diagnostics (e.g., 177,279 open shells on `NURBS To Poly #2`) to reduce memory footprint (~4.64 GB peak) and add severity/entity-kind filters in `GeometryValidationPanel`.
- [x] **[P1] Prevent UI freeze on `QualityInspectionPanel::issues_` (`qualityIssueTable`)**: Replace `QHeaderView::ResizeToContents` with `QHeaderView::Interactive` plus fixed initial column widths in `QualityInspectionPanel.cpp`.
- [ ] **[P2] End-to-end `excludedSolidIds` meshing integration test**: Add a full `MeshingJobController` integration test covering `excludedSolidIds` -> `OccGeometrySnapshotService` (`EXCLUDED_BY_USER`) -> `GeometryMap` parsing -> worker execution and mesh commit.

---

## Future Expansion Considerations (Mid- to Long-Term)

See [`docs/roadmap.md`](../docs/roadmap.md) for architectural context and rationale.

- **Chip-Package Advanced Preprocessing**: Local per-Solid/per-Face mesh sizing (`MeshConstraint`), proximity/curvature fields, persistent user-named material & boundary groups, CSR connectivity with `Prism6`/`Hex8`/`Quad4`/`Tet10` support for high-aspect-ratio thin layers, and additional solver exporters (`.vtu`, `.inp`, `.cdb`).
- **Permissive-License Worker Backend (`LIC-002`)**: Optional `Netgen` (LGPL v2.1) + `MMG` (LGPL v3) Worker backend behind `04-meshing-protocol.md` for GPL-free commercial distribution.
- **In-House Native Mesher & Optimizer Track (`cceda_native_worker`)**:
  - Extend `learning/delaunay-2d` with Shewchuk exact geometric predicates, DCEL/half-edge structures, and 2D Constrained Delaunay Triangulation (CDT) + PSLG overlay.
  - Build a native 3D tetrahedral mesh optimizer (smoothing + bistellar flips) integrated with the existing `Optimize Mesh` rollback pipeline.
  - Build a specialized **2.5D layered/extruded package mesher** (2D multi-region CDT imprint + layer extrusion into `Prism6` / `Tetrahedron4`) for substrates, interposers, and stacked dies.
  - Long-horizon R&D: general 3D B-Rep surface meshing and 3D PLC constrained boundary recovery.
