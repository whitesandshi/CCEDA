# Implementation Plan: Quality-Gated Mesh Commit

## Overview

The protocol-0.1 Worker path produces a solver-neutral `MeshRevision=0`
artifact and a bounded quality artifact that the main process independently
recomputes. The Controller now commits a quality-valid mesh through
`ProjectState`; the Qt workbench now exposes the bounded independent-Solid submission workflow.

## Current Progress

- STEP/XCAF import, hierarchy inspection, properties, and OCCT display are implemented.
- Revision-bound BREP snapshots and stable geometry maps are implemented.
- The executable Gmsh Worker, cancellation, MSH 4.1 conversion, neutral meshbin publication, and main-process validation are implemented.
- The executable Gmsh Worker publishes canonical `quality.json` with a SHA-256 digest after neutral mesh evaluation.
- The main process strictly parses the quality artifact and compares it with an independent evaluation of the decoded neutral mesh.
- The Controller commits the verified neutral mesh on the project-owning thread and exposes its positive mesh revision.
- The Qt workbench exposes minimum/maximum size, asynchronous snapshot preparation, Worker stage/progress, cancellation, terminal quality-valid mesh summaries, and asynchronous committed-mesh surface display.
- The workbench retains accepted quality summaries and exact issue records against the committed mesh revision and exposes them through a scalable inspection view.
- Selecting an accepted quality issue reveals and frames its exact Triangle3 or Tetrahedron4 element only when the displayed mesh revision matches.
- The Quality view shows direct-keyed metadata and applicable metric values for only the unique accepted issue elements.
- The Quality view can filter the displayed committed mesh to the bounded accepted issue set after its revision-matched presentation is ready.
- The project aggregate captures revision-bound immutable export snapshots and can recheck their shared identity and revisions before publication.
- Export settings require an explicit format version, encoding, and bounded canonical region-policy ID; no product defaults are encoded.
- The application exposes a staged neutral-mesh exporter port with committed-mesh, explicit-settings, and normalized-path validation; final publication remains application-owned.
- The first concrete exporter streams deterministic ASCII MSH 4.1 with stable neutral tags and region Physical Groups to an exclusively created staging file.
- The workbench exposes typed advanced Gmsh controls and validated live/terminal elapsed-time and combined working-set telemetry.
- Explicit wall-clock and combined-working-set limits now round-trip through the Worker protocol, terminate the contained process tree on timeout, and preserve any existing current mesh on failure.
- Bounded automatic Delaunay/HXT meshing retry (up to two attempts in a fresh Worker workspace under the remaining time budget) and multi-region independent-Solid / conformal Fragment/Imprint reconciliation are implemented.
- Surface quality coloring (`Triangle3` metrics, `surface-balanced/1` and `surface-strict/1` presets, normal consistency) and volume quality coloring (`Tetrahedron4` metrics with exterior `Good` boundary faces and full `Warning`/`Critical`/`Unavailable` tetrahedron faces) are implemented with Previous/Next issue navigation.
- `.cceda` project persistence saves and restores original STEP, canonical XCAF, mesh settings, revision-bound mesh and accepted quality, geometry healing history, paired undo/redo snapshots, and the geometry validation report.
- Extended read-only geometry validation (11 `GEO_*` check codes), rich topology indexing/queries (`Solid`, `Shell`, `Face`, `Wire`, `Edge`, `Vertex`) with canonical millimeter bounds and scale warnings, 3D viewport picking synchronized with the model tree, `Shaded`/`Wireframe`/`Transparent` display modes, and isolated XCAF geometry healing with confirmation gating and `undo()`/`redo()` are implemented.

## Architecture Decisions

- Quality evaluation consumes only `domain::MeshModel`; it does not depend on Qt, OCCT, or Gmsh.
- Metric identifiers and formulas are versioned in the product specification before implementation.
- Structural mesh validation remains owned by `domain`; the quality module reports geometric invalidity such as zero-area triangles and non-positive tetrahedra.
- Worker quality JSON is a strict Qt protocol adapter over the dependency-free report; mesh optimization remains a later slice.

## Task List

### Phase 1: Contract

- [x] Specify metric IDs, formulas, orientation rules, and invalidity semantics.
- [x] Define a small C++17 quality result contract over neutral mesh IDs.

### Phase 2: Evaluator

- [x] Add failing tests for reference elements, orientation consistency, and invalid elements.
- [x] Implement the dependency-free evaluator and make focused tests pass.

### Checkpoint: Quality Foundation

- [x] Release build succeeds.
- [x] Full Release test suite passes.
- [x] No Qt, OCCT, or Gmsh type crosses into the quality module.

### Phase 3: Worker Quality Artifact

- [x] Freeze the bounded `cceda.mesh-quality-worker/0.1` JSON contract.
- [x] Add strict codec boundary tests before implementation.
- [x] Publish canonical `quality.json` and its SHA-256 from the Worker.
- [x] Validate and independently recompute quality in the main process.
- [x] Run focused, integration, and full Release verification.

### Phase 4: Quality-Gated Project Commit

- [x] Add a failing Controller integration test for a successful project commit.
- [x] Move the decoded neutral mesh from background validation without a large copy.
- [x] Commit through `ProjectState` only after canonical quality recomputation.
- [x] Preserve the prior current mesh when output validation fails or cancellation wins.
- [x] Run code review, Release build, and full Release verification.

### Phase 5: Workbench Mesh Submission

- [x] Add the meshing task panel component test before implementation.
- [x] Expose validated minimum and maximum mesh sizes.
- [x] Create a revision-bound snapshot asynchronously and submit it through the Controller.
- [x] Show Worker stage/progress, cancellation, failure, and committed mesh counts.
- [x] Configure deterministic Worker, Gmsh, and job-root paths in the application composition root.

### Phase 6: Committed Mesh Surface Visualization

- [x] Expose a stable read-only handle to the current committed neutral mesh.
- [x] Convert Triangle3 elements to an OCCT triangulation outside the UI thread.
- [x] Display the prepared mesh through the viewport port without exposing OCCT types to UI or domain.
- [x] Add a mesh-surface visibility toggle and clear stale presentations after geometry changes.
- [x] Run focused, full Release, and desktop runtime verification.

### Phase 7: Accepted Mesh Quality Inspection

- [x] Retain the bounded, independently verified quality artifact as an immutable application snapshot.
- [x] Bind the accepted quality snapshot to the positive committed mesh revision.
- [x] Add a non-editable quality inspection view for metric summaries and exact element issues.
- [x] Clear stale inspection state when geometry changes and replace it only after a successful mesh commit.
- [x] Run focused, full Release, and desktop runtime verification.

### Phase 8: Advanced Meshing Controls And Resource Reporting

- [x] Define one dependency-free mesh-generation settings contract with validated defaults.
- [x] Seal curvature sampling, tetrahedron optimization, and thread limits into the Worker request.
- [x] Add compact common/advanced controls and reset-to-default behavior to the task panel.
- [x] Report monotonic elapsed time and current/peak working set through progress and success results.
- [x] Validate telemetry in the main process and expose it in the task panel without blocking the UI.
- [x] Run focused and full Release verification.
- [x] Verify advanced controls, reset defaults, and terminal resource telemetry in the desktop workbench.

### Phase 9: Explicit Meshing Resource Limits

- [x] Define a dependency-free wall-clock and combined-working-set limit contract.
- [x] Seal configured limits into the Worker request and successful result audit trail.
- [x] Enforce wall-clock limits in the main process with cooperative Worker checkpoints.
- [x] Enforce sampled combined-working-set limits without confusing them with committed-memory limits.
- [x] Expose disabled-by-default time and memory limits in the advanced task controls.
- [x] Prove resource-limit failure preserves the existing project mesh and removes formal output.
- [x] Run focused and full Release verification.

### Phase 10: Accepted Quality Issue Location

- [x] Freeze the revision-bound issue-location contract without exposing OCCT types.
- [x] Add failing tests for exact Triangle3/Tetrahedron4 locator geometry and issue selection.
- [x] Prepare locator geometry only for accepted issue element IDs.
- [x] Highlight and fit the exact element through the viewport port.
- [x] Connect quality-row selection to revision-checked workbench location.
- [x] Run focused and full Release verification.
- [x] Verify accepted warning location in the desktop workbench.

### Phase 11: Accepted Quality Issue Properties

- [x] Freeze the revision-bound, issue-bounded property snapshot contract.
- [x] Add failing tests for direct issue-detail lookup and selected-row presentation.
- [x] Build detail records from the verified neutral mesh and recomputed quality report.
- [x] Retain details only for unique accepted issue element IDs through project commit.
- [x] Show type, nodes, region, geometry association, and applicable metric values.
- [x] Run focused and full Release verification.
- [x] Verify accepted warning properties in the desktop workbench.

### Phase 12: Accepted Issue-Only Display

- [x] Freeze the revision-bound issue-only display contract without thresholds or color maps.
- [x] Add failing tests for issue-set triangulation and disabled/cleared filter controls.
- [x] Prepare a bounded aggregate presentation from accepted issue locators only.
- [x] Add the quality-panel filter and connect it through revision-checked viewport behavior.
- [x] Restore the full mesh surface when the filter is disabled or stale state is cleared.
- [x] Run focused and full Release verification.
- [x] Verify filter toggling and issue location while filtered in the desktop workbench.

### Phase 13: Revision-Bound Export Snapshot

- [x] Freeze the two-phase current-mesh export snapshot contract.
- [x] Add failing domain tests for missing, ready, stale, replaced, and rejected-commit states.
- [x] Capture one immutable mesh with its exact geometry and mesh revisions.
- [x] Recheck shared-mesh identity and both revisions before future export publication.
- [x] Run focused and full Release verification.

### Phase 14: Explicit Mesh Export Settings

- [x] Freeze the dependency-free export settings contract without defaults.
- [x] Add failing tests for missing fields, invalid encodings, versions, and policy IDs.
- [x] Validate explicit format version, encoding, and bounded policy identifier values.
- [x] Keep exporter capability whitelists and command construction outside the domain.
- [x] Run focused and full Release verification.

### Phase 15: Staged Mesh Exporter Port

- [x] Freeze the application-layer staged writer and typed result contract.
- [x] Add failing contract tests for committed meshes, explicit settings, staging paths, and result states.
- [x] Define the dependency-free `IMeshExporter` port and boundary validation.
- [x] Keep final atomic publication and export-snapshot recheck outside the exporter.
- [x] Run focused and full Release verification.

### Phase 16: Initial Gmsh MSH 4.1 ASCII Exporter

- [x] Freeze the explicit `4.1/Ascii/physical-groups` adapter capability.
- [x] Add failing tests for deterministic sections, unsupported settings, exclusive staging creation, and Gmsh readback.
- [x] Stream region- and geometry-grouped Triangle3/Tetrahedron4 blocks with stable neutral tags.
- [x] Create staging files exclusively and clean up only exporter-created partial files.
- [x] Run focused and full Release verification with the configured Gmsh executable.

### Phase 17: Revision-Checked Final Mesh Export Publication

- [x] Freeze the move-only staged-export transaction and typed publication contract.
- [x] Add failing tests for missing/current meshes, stale/remeshed snapshots, replay, cleanup, and final-file preservation.
- [x] Separate owner-thread begin/publish from background-capable staging without repeated full-mesh validation.
- [x] Add the Windows same-directory replacement adapter with explicit staging ownership and fail-closed path checks.
- [x] Run focused and full Release verification and update implementation documentation.

### Phase 18: Workbench Current-Mesh Export

- [x] Freeze the workbench command around the approved MSH 4.1 ASCII capability.
- [x] Add asynchronous controller tests for unavailable, active, stale, and successful exports first.
- [x] Compose the Gmsh exporter and Windows publisher only at the UI composition root.
- [x] Add an accessible export action, save dialog, busy state, and typed user feedback.
- [x] Run focused and full Release verification and update implementation documentation.

### Phase 19: Bounded Automatic Meshing Retry

- [x] Freeze the Delaunay/HXT whitelist, opt-in default, two-attempt limit, and retryable error set.
- [x] Add failing protocol, controller, resource-failure, and workbench-control tests first.
- [x] Seal the selected algorithm through request, Worker execution, result, and main-process validation.
- [x] Retry only generation failures in a fresh Worker workspace with the remaining total time budget.
- [x] Expose typed algorithm/retry controls and concise attempt summaries in the workbench.
- [x] Run focused and full Release verification and update implementation documentation.

### Phase 20: Multi-Region Reconciliation And Conformal Meshing

- [x] Generalize main-process Worker artifact validation to an exact bounded set of region-to-Solid expectations.
- [x] Freeze geometry signatures that can prove Gmsh entities against snapshot regions without import-order assumptions.
- [x] Add failing multi-Solid Worker and Controller integration tests before generation changes.
- [x] Reconcile every independent Solid to its generated surface and volume entities.
- [x] Publish and independently validate the complete multi-region result map.
- [x] Add task-only Fragment/Imprint for explicit conformal mode without mutating canonical geometry.
- [x] Verify shared interface topology on touching Solids and exact source provenance on touching and overlapping Solids.
- [x] Gate conformal interface quality using tetrahedron connectivity while retaining non-manifold edge checks.
- [x] Run focused and full Release verification.
- [x] Verify conformal meshing in the desktop workbench and check the generated interface connectivity.

### Later Slices

- [x] Add quality coloring and approved threshold profiles.
  - [x] Add an explicit dependency-free threshold and color-band contract.
  - [x] Connect validated bands to the OCCT viewport preparation and display port.
  - [x] Expose surface metrics, explicit user thresholds, Apply, and the applied legend.
  - [x] Verify Release build and all 24 tests with unrestricted temporary-file access.
  - [x] Verify explicit thresholds and the applied legend in the desktop workbench.
  - [x] Verify approved preset selection and applied legend in the desktop workbench.
  - [x] Approve preset threshold profiles.
- [x] Persist mesh settings, the current neutral mesh, and accepted quality results.
  - [x] Implement and test the versioned mesh/settings.json entry codec.
  - [x] Add committed mesh/quality.json storage with independent recomputation and paired meshbin tests.
  - [x] Add deterministic manifest JSON with bounded safe logical paths and entry hashes.
  - [x] Add streaming package-resource integrity checks, feature compatibility gates, and total-size budgets.
  - [x] Add bounded ZIP32/ZIP64 container I/O, exclusive verified staging writes, and independent interoperability tests.
  - [x] Integrate settings with consistent project snapshots and package Save/Open.
  - [x] Verify desktop import, mesh, save, reopen without the external STEP, remesh, and resave.

### Geometry Validation Foundation

- [x] Specify a read-only, revision-bound B-Rep check for one indexed Solid.
- [x] Add valid, malformed, unavailable, unsupported, and stale-target tests before implementation.
- [x] Implement a dependency-free validation port and its OCCT adapter without changing meshing policy.
- [x] Verify Release x64: focused geometry tests (3/3), full suite (32/32).
- [x] Aggregate checks into a revision-bound report.
- [x] Display the report in the workbench and locate Solids by geometry ID.

### Accepted Quality Issue Navigation

- [x] Add Previous and Next actions to the accepted issue table.
- [x] Reuse revision-checked location and properties for navigation.
- [x] Verify endpoints, report replacement, and exact issue identity in Release tests.
- [x] Verify navigation with the issue-only filter off and on in the desktop workbench.

### Phase 21: Geometry Query Service, Rich Topology Tree & Unit/Scale Bounds

- [x] Define dependency-free `GeometryProperties` DTOs with field-level property status and model bounds/scale warnings in `domain`.
- [x] Index `Shell` and `Wire` entities alongside `Solid`/`Face`/`Edge`/`Vertex` while preserving existing Solid/Face/Edge/Vertex parent invariants.
- [x] Add `IGeometryQueryService` and `OccGeometryQueryService` for revision-checked Solid, Shell, Face, Wire, Edge, and Vertex properties.
- [x] Compute canonical millimeter bounds and abnormal-scale warnings on STEP import and XCAF restore.
- [x] Add focused query/import tests and wire rich property and unit/scale presentation into `MainWindow`.

### Phase 22: Viewport Picking Synchronization, Subshape Highlight & Display Modes

- [x] Support highlighting all topology kinds (`Solid`, `Shell`, `Face`, `Wire`, `Edge`, `Vertex`) in `OccViewportController`.
- [x] Add geometry `Shaded`, `Wireframe`, and `Transparent` display modes to `IViewportController` and the `View` menu.
- [x] Add 3D left-click picking in `OccViewportController` / `OccViewportWidget` synchronized with `MainWindow` tree selection and properties.
- [x] Add viewport widget and controller tests covering display modes, picking callbacks, and subshape highlighting.

### Phase 23: Volume Quality Coloring (Tetrahedron4 Metrics)

- [x] Extend `OccMeshTriangulation` and `OccViewportController` to classify and render `Tetrahedron4` quality bands (exterior boundary for `Good` with translucency when defects exist; all 4 faces for `Warning`/`Critical`/`Unavailable`).
- [x] Expose the four Tetrahedron4 metrics in `QualityInspectionPanel` with proper handling of `PositiveRequired` (`tetrahedron.signed-volume.mm3`) and explicit thresholds.
- [x] Add triangulation and UI panel tests for volume quality coloring.

### Phase 24: Extended Geometry Validation

- [x] Extend `GeometryValidation` domain contract with topology, tolerance, small-feature, and scale categories, structured issues, and numeric evidence while preserving `solidChecks`.
- [x] Implement read-only checks for `GEO_OPEN_SHELL`, `GEO_NON_MANIFOLD`, `GEO_DEGENERATED_EDGE`, `GEO_SMALL_EDGE`, `GEO_SMALL_FACE`, `GEO_EXCESSIVE_TOLERANCE`, and `GEO_ABNORMAL_SCALE` in `OccGeometryValidationService`.
- [x] Present document issues in `GeometryValidationPanel` and allow activating any issue target to locate it in the tree and 3D view.
- [x] Add focused validation and UI panel tests and run full Release build and verification.

### Phase 25: Geometry Intersection, Overlap, and Interface Gap Validation

- [x] Extend `GeometryIssue` with multi-target `targetIds` for multi-solid diagnostic evidence.
- [x] Implement read-only `GEO_SELF_INTERSECTION` (`BRepAlgoAPI_Check`), `GEO_SOLID_OVERLAP` (`Bnd_Box` + `BRepAlgoAPI_Common`), and `GEO_INTERFACE_GAP` (`BRepExtrema_DistShapeShape`) checks in `OccGeometryValidationService`.
- [x] Update `GeometryValidationPanel` to display multi-target issue IDs and verify with focused validation and panel tests.

### Phase 26: Geometry Healing Contract, OCCT Adapter, and Undo/Redo

- [x] Define dependency-free `GeometryHealing.h` contract (`HealingPlan`, `HealingActionKind`, `HealingClassification`, `HealingOperation`, `IdMappingSummary`, `HealingHistory`) and `IGeometryHealingService` port.
- [x] Extract shared XCAF serialization and description helpers into `OccXcafHelpers` inside `cceda_geometry_occ`.
- [x] Implement `OccGeometryHealingService` operating on isolated XCAF document copies with `SafeAutomatic` vs `NeedsConfirmation` gating, validity regression rollback, best-effort `IdMappingSummary`, and monotonic-revision `undo()`/`redo()`.
- [x] Verify safe healing, confirmation gating, sewing/solidification, undo/redo, and redo-branch truncation in `geometry.healing`.

### Phase 27: Workbench Geometry Healing, Confirmation, and Stale-Mesh Integration

- [x] Add `Auto-Heal Safe`, `Repair Issue...`, `Undo Repair`, and `Redo Repair` controls to `GeometryValidationPanel` and `Edit` menu shortcuts (`Ctrl+Z` / `Ctrl+Y`) in `MainWindow`.
- [x] Execute healing and undo/redo asynchronously off the UI thread (`MainWindowHealing.cpp`), require confirmation for topology-changing repairs, mark prior meshes `Stale` via `ProjectState::commitGeometryChange()`, and re-run validation.

### Phase 28: Healing History, Undo Snapshot, and Validation Report Persistence

- [x] Persist non-empty `geometry/healing-history.json`, paired `geometry/snapshots/<operationId>.xbf` / `-after.xbf` undo snapshots, and `geometry/report.json` in `ProjectPackage`.
- [x] Restore healing history and reachable undo snapshots on project open in `MainWindowProject.cpp` and verify undo after `.cceda` reopen without external STEP in `persistence.project_package`.
- [x] Verify Release x64 build and full Release test suite (35/35 tests passing).

### Phase 29: Standalone Mesh Optimization With Quality Rollback

- [x] Define dependency-free `MeshOptimizationSettings.h` contract (`MeshOptimizationRequest`, `MeshOptimizationQualitySummary`, `MeshOptimizationResult`, and rollback policy).
- [x] Add `GmshMsh41Writer` and Worker optimization execution mode preserving regions and geometry associations while recomputing all metrics before and after optimization.
- [x] Wire `MeshingJobController::optimize()`, `MainWindow::startMeshOptimization()`, and `MeshingTaskPanel` optimization controls with automatic rollback on quality degradation.

### Phase 30: Qt Internationalization And Simplified Chinese Localization

- [x] Wrap workbench user-facing strings in Qt `tr()` and add `qt_add_translations` (`translations/cceda_zh_CN.ts`) with deployed `.qm` artifacts.
- [x] Verify English fallback and Simplified Chinese runtime translation loading in `ui.i18n`.

### Phase 31: Lightweight Meshing Task History Persistence And Inspection

- [x] Define dependency-free `MeshTaskHistory.h` contract (`MeshJobKind`, `MeshJobOutcome`, `MeshJobSummary`, `MeshTaskHistory`) bounded to 500 lightweight entries without mesh arrays.
- [x] Implement strict bounded `MeshTaskHistoryJson` (`cceda.mesh-task-history/0.1`) codec and deterministic `computeMeshSettingsDigest` with dedicated codec tests (`persistence.mesh_task_history_json`).
- [x] Persist and validate optional `mesh/task-history.json` in `ProjectPackage`, record job outcomes in `MainWindowMeshing.cpp`, and expose a collapsible Task History table in `MeshingTaskPanel`.

### Phase 32: Settings-Mismatch Markers (Invalidation Matrix)

- [x] Add equality operators on meshing settings structs and track committed mesh settings in `MainWindow`.
- [x] Display non-blocking settings-mismatch indicators on `MeshingTaskPanel` and `QualityInspectionPanel` when meshing settings diverge from the current committed mesh, clearing them on revert or remesh.

### Phase 33: Approved Volume Quality Threshold Presets

- [x] Freeze `volume-balanced/1` and `volume-strict/1` presets in `docs/spec/07-mesh-quality.md` and `MeshQualityColoring.cpp` for dimensionless Tetrahedron4 metrics.
- [x] Enable applicable surface and volume presets in `QualityInspectionPanelColoring.cpp` and verify in `mesh.quality_coloring` and `ui.quality_inspection_panel`.

### Phase 34: Third-Party License Inventory And Release Verification

- [x] Add `THIRD_PARTY_NOTICES.md` (`LIC-005`) and deploy it beside `CCEDA.exe` in `CMakeLists.txt`.
- [x] Update `translations/cceda_zh_CN.ts`, specs, `README.md`, and run Release x64 build and full verification.

### Phase 35: Persisted Mesh Quality Coloring Policy

- [x] Add dependency-free `MeshQualityColoringSelection`, `parseStableMetricId`, and `isValidColoringSelection` in `cceda_mesh_quality`.
- [x] Add strict bounded `QualityColoringJson` (`cceda.mesh-quality-coloring/0.1`, 16 KiB limit, nesting depth 4) codec with dedicated tests (`persistence.quality_coloring_json`).
- [x] Persist optional `mesh/quality-coloring.json` in `ProjectPackage` and restore active coloring selections and thresholds in `QualityInspectionPanel` and `MainWindowProject.cpp`.

### Phase 36: Graceful Undo-Snapshot Recovery

- [x] Allow damaged or missing `geometry/snapshots/*.xbf` (`undo-snapshot`) entries in `ProjectResourceVerification` and `ProjectZipReader` to report recovery warnings while keeping saves strict.
- [x] Retain the maximal contiguous intact undo/redo window around `currentIndex` in `ProjectPackage`, disabling affected undo steps without preventing current `geometry/model.xbf` load.
- [x] Verify damaged/missing undo-snapshot recovery in `persistence.project_resources` and `persistence.project_package`.

### Phase 37: Binary MSH 4.1 Mesh Export And Workbench Selection

- [x] Extend `GmshMsh41MeshExporter` to stream deterministic little-endian Binary MSH 4.1 (`4.1/Binary/physical-groups`) alongside ASCII MSH 4.1, verified via Gmsh executable readback and conversion.
- [x] Expose ASCII and Binary MSH 4.1 format selection in the workbench export dialog (`MainWindowMeshExport.cpp`).

### Phase 38: Validation-Gated Meshing Policy And Dock Panel Toggles

- [x] Add dependency-free `MeshingValidationGate.h` enforcing `Fatal` and conformal `Error` blocking plus explicit confirmation before skipping blocked Solids in independent mode (`domain.meshing_validation_gate`).
- [x] Wire validation gating into `MainWindowMeshing.cpp` and add `View -> Panels` dock visibility toggle actions in `MainWindow.cpp` (`UI-003`).
- [x] Update `translations/cceda_zh_CN.ts`, specs, and run full Release x64 build and test suite.

## Next Work: Short-Term Achievable Slices

The following phases address immediate debugging ergonomics, million-element memory/CPU scaling, large-assembly CAD responsiveness, Gmsh Worker topology robustness, and solver-ready boundary associations without altering core architectural boundaries.

### Phase 39: Build Ergonomics, `RelWithDebInfo` Debugging, And Spec Sync

- [x] Enable `RelWithDebInfo` alongside `Release` in `CMakeLists.txt` and `CMakePresets.json` (both link MSVC `/MD` Release CRT, preserving full binary compatibility with Release OCCT/Qt DLLs while emitting `.pdb` symbols for Visual Studio source-level debugging).
- [x] Allow environment-variable / `CMakeUserPresets.json` overrides for local Qt, OCCT, and Gmsh paths while keeping current defaults intact.
- [x] Synchronize outdated statements in `docs/spec/00-prd.md` and `docs/spec/05-manual-acceptance.md` with the current codebase (automated CTest suite, Binary MSH 4.1 export, and persisted healing/coloring/task-history state).

### Phase 40: `MeshModel` Memory Compaction And Quality/Validation Hot-Path Optimization

- [x] Replace per-node and per-element `std::string geometryId` fields in `domain::MeshModel` with compact interned string-table indices (`uint32_t` into a per-mesh `geometryIds` table) to eliminate millions of heap allocations on 3M–10M tetrahedron meshes; bump `meshbin` codec mapping cleanly while keeping domain dependency-free.
- [x] Eliminate per-element `std::unordered_set<MeshNodeId>` allocations inside `domain::validateMeshModel` (`src/domain/MeshModel.cpp`) in favor of inline 3/4-node comparisons and flat/dense ID indexing where applicable.
- [x] Reuse cached per-element metrics from `AcceptedMeshQuality` during viewport quality coloring (`OccMeshTriangulation` / `MainWindowMeshing`) instead of recomputing all triangle/tetrahedron metrics when thresholds or presets change.

### Phase 41: Large-Assembly CAD Import, Lazy Model Tree, And Pairwise Validation Scaling

- [x] Remove redundant per-subshape (`Face`/`Wire`/`Edge`/`Vertex`) `BRepCheck_Analyzer` and repeated `TopExp::MapShapes` calls in `OccXcafHelpers.cpp`; derive validity from Part/Solid-level checks and single-pass topology indexing.
- [x] Replace eager `QStandardItemModel` population of all subshapes and recursive `model_->match(..., Qt::MatchRecursive)` lookups in `MainWindow.cpp` with a lazy-expanding `QAbstractItemModel` and an `O(1)` `GeometryId` lookup table.
- [x] Optimize `OccGeometryValidationService::checkSolidPairs` broad-phase and touching-interface checks so multi-hundred-solid BGA/package assemblies avoid serial `BRepAlgoAPI_Common` boolean bottlenecks on clean touching interfaces.

### Phase 42: Gmsh SDK Worker Adapter, Exact Provenance, And True Independent-Solid Meshing

- [x] Build local Gmsh with `ENABLE_BUILD_LIB=ON` / `ENABLE_BUILD_SHARED=ON` and link the Gmsh C/C++ API strictly inside `cceda_gmsh_worker` (preserving process isolation and `domain` neutrality).
- [x] Replace CLI process spawning, multi-pass ASCII `.msh` text scanning, and fragile `1e-6 mm` AABB bounds-matching (`resolveGeometryMapMapping`) with direct OCCT/BREP import via Gmsh SDK `dimTag` provenance—resolving nested, concentric, or identical-AABB package Solids.
- [x] Execute `IndependentSolids` mode with true per-Solid fault isolation so a single defective Solid reports its exact `GeometryId` without aborting meshing of remaining valid Solids (`docs/spec/04-meshing-protocol.md` §10).

### Phase 43: Face-Level Geometry Association And Surface Boundary Physical Groups

- [x] Retain stable source `Face` `GeometryId` associations on `Triangle3` boundary and conformal-interface elements across Worker generation, `MeshModel`, `meshbin`, and `.cceda` persistence.
- [x] Extend `GmshMsh41MeshExporter` and workbench inspection to emit deterministic 2D Surface Physical Groups mapped to source CAD Faces/interfaces for downstream solver boundary conditions.

### Phase 44: Core Large-File Modularization

- [x] Split oversized implementation files (`GmshExecutableWorker.cpp`, `MeshingJobController.cpp`, `ProjectPackage.cpp`) into focused internal modules (protocol framing, job state machine, artifact verification, archive resource codecs) with zero behavior regression across all CTest targets.

### Phase 45: Local Mesh Sizing (`MeshConstraint`)

- [x] Define dependency-free `domain::MeshConstraint` (`Solid`/`Face` target kind, target size, transition distance, enabled toggle, canonical ordering, bounded list validation, and `remapMeshConstraints` across geometry healing) with unit tests (`domain.mesh_constraint`).
- [x] Add strict bounded `MeshConstraintsJson` (`cceda.mesh-constraints/0.1`, 512 KiB budget, duplicate-key rejection) and persist optional `mesh/constraints.json` in `ProjectPackage` with geometry-target validation and combined settings-digest support (`persistence.mesh_constraints_json`, `persistence.project_package`).
- [x] Seal `localConstraints` through `MeshConstraintProtocol`, `GmshExecutableJobWorkspace`, `GmshWorkerClient` (constant-size count + SHA-256 summary), `MeshingJobController`, and `MeshingArtifactVerifier`.
- [x] Implement deterministic Gmsh SDK local size fields (`GmshWorkerSizeFields.cpp`: `Constant` + optional `Distance`/`Threshold` combined under a `Min` background field, covering `IndependentSolids` per-Solid isolation and `ConformalMultiRegion` fragments/imprinted faces, failing closed on unknown targets) and verify with real Gmsh integration tests (`application.meshing_job_controller`).
- [x] Add collapsible Local Sizing UI in `MeshingTaskPanelConstraints.cpp` synchronized with model tree / 3D selection, settings-mismatch markers, project Save/Open, geometry-healing remapping, and Simplified Chinese translations (`ui.meshing_task_panel`, `ui.i18n`).

### Phase 46: User-Named Material & Boundary Groups (`MeshNamedGroup`)

- [x] Define dependency-free `domain::MeshNamedGroup` (`Material` targeting `Solid`, `Boundary` targeting `Face`, canonical ordering, bounded list validation, and `remapMeshNamedGroups` across geometry healing) with unit tests (`domain.mesh_named_group`).
- [x] Add strict bounded `MeshNamedGroupsJson` (`cceda.mesh-named-groups/0.1`, 1 MiB budget, duplicate-key rejection) and persist optional `mesh/named-groups.json` in `ProjectPackage` (`persistence.mesh_named_groups_json`, `persistence.project_package`).
- [x] Carry `namedGroups` in `domain::MeshExportSettings` and emit deterministic 3D Volume and 2D Surface Physical Groups in `GmshMsh41MeshExporter` (ASCII & Binary MSH 4.1, verified via Gmsh executable readback in `meshing.gmsh_msh41_mesh_exporter`).
- [x] Add `NamedGroupsPanel` (`Groups` tab in `MainWindow`) synchronized with model tree / 3D selection, geometry-healing remapping, `.cceda` Save/Open, MSH 4.1 export, and Simplified Chinese translations (`ui.named_groups_panel`, `ui.i18n`).

### Phase 47: Multi-Solver Mesh Exporters (VTK `.vtu` & CalculiX/Abaqus `.inp`)

- [x] Extend `domain::MeshExportSettings` with explicit canonical `formatId` validation (`isValidMeshExportFormatId`) while keeping concrete format whitelists inside adapters (`domain.mesh_export_settings`).
- [x] Add `application::CompositeMeshExporter` dispatching staged writes across statically registered `IMeshExporter` adapters with fail-closed `UnsupportedSettings` handling (`application.composite_mesh_exporter`).
- [x] Implement `meshing::VtkVtuMeshExporter` (`vtk-vtu` 1.0, `cell-data`, ASCII XML & raw little-endian appended Binary with `UInt64` headers, `PointData`/`CellData`/`FieldData`, conformal interface tags, and `MeshNamedGroup` membership arrays) with exclusive staging creation (`meshing.vtk_vtu_mesh_exporter`).
- [x] Implement `meshing::AbaqusInpMeshExporter` (`abaqus-inp` 1.0, `elsets`, ASCII `S3`/`C3D4` deck with region/face/interface `*ELSET`s, named Material `*ELSET`s, Boundary `*ELSET` + `*_NODES` `*NSET`s, 16-ID wrapping, and identifier sanitization) (`meshing.abaqus_inp_mesh_exporter`).
- [x] Compose `GmshMsh41MeshExporter`, `VtkVtuMeshExporter`, and `AbaqusInpMeshExporter` at `src/ui/main.cpp`, expose all formats in `MainWindowMeshExport.cpp`, update `translations/cceda_zh_CN.ts` and specifications, and run full Release x64 build & CTest verification.

### Phase 48: Native 3D Tetrahedral Mesh Optimizer (`cceda_mesh_optimizer` & `cceda_native_worker`)

- [x] Extend `domain::MeshOptimizationSettings` with `MeshOptimizationBackend` (`Gmsh` and `Native`) and domain contract validation (`domain.mesh_optimization_settings`).
- [x] Implement dependency-free `cceda_mesh_optimizer` (`NativeTetrahedralOptimizer.h`/`.cpp`) combining boundary-pinned interior quality-driven smoothing (smart Laplacian + max-min directional search over Scaled Jacobian, minimum dihedral angle, and aspect ratio) with interior 2-3 and 3-2 bistellar flips preserving exact boundary/interface `Triangle3` topology, regions, and Solid associations (`mesh.native_tetrahedral_optimizer`).
- [x] Add isolated `cceda_native_worker` executable behind protocol 0.1 (`NativeOptimizerWorker.cpp`) with zero Gmsh or OCCT dependencies.
- [x] Wire `Native` optimization dispatch, protocol validation, and boundary/region-preserving artifact verification into `GmshExecutableJobWorkspace`, `GmshWorkerClient`, `MeshingJobController`, and `MeshingOptimizationVerifier`, verified end-to-end in `application.meshing_job_controller`.
- [x] Expose Optimizer backend (`Native (Smooth + Flips)` / `Gmsh (Relocate3D)`) and mode (`Standard` / `Multi-pass`) controls in `MeshingTaskPanel`, wire `MainWindowMeshing.cpp` and `src/ui/main.cpp`, update `translations/cceda_zh_CN.ts`, and verify full Release build & 50/50 CTest suite.

### Phase 49: Large-Assembly Meshing Gate, Default Quality Presets & Persistent Part Healing IDs

- [x] Decouple `GEO_SOLID_OVERLAP` by generation mode in `domain::evaluateMeshingValidationGate` (`IndependentSolids` downgrades overlaps to non-blocking warnings with `overlapWarningCount`/`overlapTargetIds`; `ConformalMultiRegion` remains strictly blocked) and log non-blocking warnings in `MainWindowMeshing.cpp` (`domain.meshing_validation_gate`).
- [x] Add dependency-free `countMetricBands` and `summarizeProfileViolations` in `cceda_mesh_quality`, activate `volume-balanced/1` (`tetrahedron.scaled-jacobian`) or `surface-balanced/1` (`triangle.aspect-ratio`) by default in `QualityInspectionPanel`, split geometric validity issues from threshold warning/critical element counts, surface `Optimize Mesh` shortcut on critical tetrahedra, add non-blocking pre-mesh degenerated/small-edge guidance in `MeshingTaskPanel`, and switch `qualityIssueTable` headers to `Interactive` fixed widths (`mesh.quality_coloring`, `ui.quality_inspection_panel`, `ui.meshing_task_panel`).
- [x] Replace whole-document `BinXCAF` deserialization cloning in `OccGeometryHealingService::commitPlan` with Part-level copy-on-write + RAII rollback guard and composed `BRepBuilderAPI_Copy`/`BRepTools_History` tracking, introduce `IdMappingSummary::unchangedOwnerIds` zero-allocation prefix remapping and `1->N` split propagation in `MeshConstraint`/`MeshNamedGroup`, return direction-accurate `undo()`/`redo()` transition mappings, and persist optional `unchangedOwnerIds` in `healing-history.json` (`domain.mesh_constraint`, `domain.mesh_named_group`, `geometry.healing`, `persistence.project_package`).
- [x] Update Simplified Chinese translations (`translations/cceda_zh_CN.ts`), specifications (`docs/spec/03-geometry-service.md`, `docs/spec/07-mesh-quality.md`), and verify full Release x64 build & CTest suite.

## Future Expansion Considerations (Mid- to Long-Term)

Capabilities below are intentionally deferred beyond the short-term engineering backlog and tracked as strategic extensions (see [`docs/roadmap.md`](../docs/roadmap.md)):

- **Chip-Package Local Sizing & Hybrid Elements**: Per-Solid/per-Face local sizing controls (`MeshConstraint`), narrow-gap/proximity fields, user-authored named material/boundary groups, CSR variable-node element storage (`Prism6`, `Hex8`, `Quad4`, `Tet10`) for high-aspect-ratio (`1000:1`) thin package layers, and additional neutral exporters (`.vtu`, `.inp`, `.cdb`).
- **Permissive-License Backend Option (`LIC-002`)**: Additional isolated Worker backend based on `Netgen` (LGPL v2.1) and `MMG` (LGPL v3) to enable closed-source redistribution without GPL obligations.
- **In-House Native Meshing & Optimization Track (`cceda_native_worker`)**:
  1. Evolve `learning/delaunay-2d` with Shewchuk adaptive exact predicates, half-edge/DCEL topology, and 2D Constrained Delaunay Triangulation (CDT) + planar polygon overlay.
  2. Implement a native 3D tetrahedral mesh optimizer (energy/Laplacian smoothing + bistellar flips) behind the existing `Optimize Mesh` Worker contract and rollback gate.
  3. Build a domain-specific **2.5D layered/extruded package mesher** (multi-layer 2D CDT imprint + vertical prism/tetrahedron extrusion) tailored to stacked dies, substrates, interposers, and PCBs.
  4. Explore general 3D B-Rep surface meshing and 3D PLC constrained boundary recovery only as a long-horizon R&D track after the 2.5D mesher and 3D optimizer mature.

## Risks and Mitigations

| Risk | Impact | Mitigation |
| --- | --- | --- |
| Ambiguous metric formulas | Results differ across modules or releases | Freeze formulas and stable IDs before code |
| Scale-dependent degeneracy tolerance | Valid small geometry is rejected | Treat exact zero/non-finite geometry as invalid; thresholds remain explicit policy |
| Surface adjacency cost | Excess memory on large meshes | Index only unordered triangle edges with bounded, linear expected complexity |
| Premature project commit | Invalid mesh becomes exportable | Commit only after bounded artifact validation and independent quality recomputation |

## Open Questions Deferred By This Slice

- Default warning thresholds and percentile set for volume metrics.
- Quality evaluation time and memory budgets beyond JSON boundary limits.
