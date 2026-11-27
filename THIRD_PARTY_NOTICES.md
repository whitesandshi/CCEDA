# Third-Party Component and License Inventory

This inventory lists third-party software components used by CCEDA and deployed
with or invoked by the Windows Release x64 build (`LIC-005`).

| Component | Version | Role | License | Reference |
| --- | --- | --- | --- | --- |
| Qt 6 (`QtCore`, `QtWidgets`, `QtConcurrent`, `LinguistTools`) | 6.8.3 | Desktop UI framework, concurrency, and localization | LGPL v3 / GPL v3 / Qt Commercial | https://www.qt.io/licensing/ |
| Open CASCADE Technology (OCCT) | 8.0.0 | STEP/XCAF CAD import, B-Rep queries, validation, healing, AIS/V3d 3D viewport | LGPL 2.1 with Open CASCADE exception (or commercial) | https://dev.opencascade.org/resources/licensing |
| Gmsh | 4.15.x executable | Isolated `MeshingWorker` backend for Triangle3/Tetrahedron4 generation and optimization | GPL v2+ (or Gmsh commercial license for closed-source distribution) | https://gmsh.info/LICENSE.txt |
| miniz | 3.1.2 (vendored under `third_party/miniz`) | Bounded ZIP32/ZIP64 container I/O for `.cceda` project packages | MIT License | `third_party/miniz/LICENSE` |

## Licensing Notes

- Process isolation of the Gmsh Worker (`cceda_gmsh_worker.exe`) is an engineering
  reliability boundary, not a license exemption. Any closed-source redistribution
  requires an appropriate Gmsh commercial license or a replacement mesher adapter.
- Redistribution of OCCT binaries must comply with LGPL 2.1 plus the Open CASCADE
  exception, or be covered by an OCCT commercial license.
- The vendored `miniz` source files retain their upstream copyright and MIT
  license text in `third_party/miniz/LICENSE` and provenance notes in
  `third_party/miniz/README.cceda.md`.
