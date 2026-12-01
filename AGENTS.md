# CCEDA Agent Context

## Product

CCEDA is a solver-neutral geometry and mesh preprocessor for Windows. Read docs/spec/README.md before changing product behavior. The current implementation slice imports one STEP file, shows the XCAF hierarchy, exposes geometry properties, and renders OCCT geometry in a Qt workbench.

## Architecture Boundaries

- src/domain owns plain C++ state and contracts. It must not depend on Qt, OCCT, or Gmsh.
- src/geometry implements geometry contracts with OCCT. Keep OCCT types inside this adapter boundary.
- src/visualization implements the viewport port with OCCT AIS/V3d.
- src/ui owns Qt widgets and application composition. UI behavior should use domain and port types rather than TopoDS_Shape or AIS_InteractiveObject.
- Gmsh must run behind the versioned worker protocol in docs/spec/04-meshing-protocol.md. Do not couple Gmsh objects to UI or project-domain types.
- A successful mesh belongs to one exact geometry revision. Geometry changes must make prior mesh results stale.

## Local Dependencies

- Visual Studio 2022: D:/Visual Studio/2022/Community
- Qt 6.8.3: E:/Qt/6.8.3/msvc2022_64
- OCCT 8.0.0: D:/Projects/OpenCASCADE-8.0.0/install
- Gmsh SDK root: D:/Projects/gmsh/install (`ENABLE_BUILD_LIB=ON` and `ENABLE_BUILD_SHARED=ON`; linked strictly inside `cceda_gmsh_worker`).
- Gmsh executable (used for exporter readback tests): D:/Projects/gmsh/install/bin/gmsh.exe

## Build And Verify

In PowerShell, use Visual Studio's bundled CMake when `cmake` and `ctest`
are not on PATH:

    $cmakeBin = 'D:\Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
    & "$cmakeBin\cmake.exe" --preset vs2022-x64
    & "$cmakeBin\cmake.exe" --build --preset release
    & "$cmakeBin\ctest.exe" --preset release

For source-level debugging with `.pdb` symbols (compatible with Release OCCT/Qt DLLs via MSVC `/MD`), use the `relwithdebinfo` presets:

    & "$cmakeBin\cmake.exe" --build --preset relwithdebinfo
    & "$cmakeBin\ctest.exe" --preset relwithdebinfo

Local dependency paths default to the paths above and can be overridden via environment variables (`CCEDA_QT_ROOT`, `OpenCASCADE_DIR` / `CCEDA_OCCT_ROOT`, `CCEDA_GMSH_ROOT`, `CCEDA_GMSH_EXECUTABLE`, `CCEDA_TEST_STEP_FILE`) or an untracked `CMakeUserPresets.json`.

Integration tests create job workspaces and temporary files. If a restricted
sandbox prevents those writes, check the reported paths and permissions before
attributing the failures to product code. A read-only `.git` also prevents
commits; do not work around that restriction without authorization.

The generated solution is build-vs2022/CCEDA.sln. Both `Release | x64` and `RelWithDebInfo | x64` are supported (both link `/MD` Release CRT against the installed Release OCCT/Qt libraries); `Debug | x64` (`/MDd`) is not supported.

## Industry Benchmarking & Deep Research

- **Tiered Trigger**: Trigger `deep-research` before design/planning for new product features, UX/gating/validation paradigms, non-trivial algorithm selection, or P0 architectural/performance refactors. Skip for isolated code bugs, clear profiler hotspots, and trivial UI/copy fixes.
- **Hybrid Benchmark Scope**:
  - General CAD geometry & mesh preprocessing: benchmark against commercial CAE preprocessors (`Ansys Meshing` / `SpaceClaim`, `BETA CAE ANSA`, `Altair HyperMesh`, `COMSOL`, `Coreform Cubit`), plus open-source/kernel references (`OCCT`, `Gmsh`, `Netgen`, `MMG`, `Salome`) when evaluating implementation feasibility.
  - Chip-package, thin-layer, and multiphysics preprocessing: benchmark against EDA/chip-package tools (`Ansys Icepak` / `HFSS` / `SIwave`, `Cadence Celsius` / `Clarity`, `Siemens Simcenter Flotherm`).
- **Confirmation Before Execution**: When a task meets the trigger criteria, propose a concise one-sentence research goal and obtain user confirmation before launching `deep-research`.
- **Persistence & Linking**: Save completed benchmark reports to `docs/research/<topic>.md` using the template in `docs/research/README.md` (2-sentence summary, commercial comparison matrix with primary citations, CCEDA adopted vs. rejected decisions, and unresolved gaps), register them in `docs/research/README.md`, and link them from the corresponding items in `tasks/todo.md`.


