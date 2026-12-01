#include "domain/MeshConstraint.h"

#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace
{
int failures = 0;

void expect(bool condition, const char* message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}
}

int main()
{
  using namespace cceda::domain;

  const MeshConstraint solidConstraint{
    MeshConstraintTargetKind::Solid,
    "rev1/0:1:1:1/solid:1",
    0.25,
    0.0,
    true,
  };
  const MeshConstraint faceConstraint{
    MeshConstraintTargetKind::Face,
    "rev1/0:1:1:1/solid:1/face:3",
    0.05,
    0.5,
    true,
  };
  expect(isValidMeshConstraint(solidConstraint), "valid Solid constraint passes");
  expect(isValidMeshConstraint(faceConstraint), "valid Face constraint with transition passes");
  expect(isValidMeshConstraintList({solidConstraint, faceConstraint}),
    "list with distinct targets passes");

  // Invalid cases
  {
    auto bad = solidConstraint;
    bad.targetKind = static_cast<MeshConstraintTargetKind>(99);
    expect(!isValidMeshConstraint(bad), "unknown target kind is rejected");

    bad = solidConstraint;
    bad.targetGeometryId.clear();
    expect(!isValidMeshConstraint(bad), "empty target ID is rejected");

    bad = solidConstraint;
    bad.targetGeometryId = " leading-space";
    expect(!isValidMeshConstraint(bad), "leading whitespace in target ID is rejected");

    bad = solidConstraint;
    bad.targetGeometryId = "bad\nid";
    expect(!isValidMeshConstraint(bad), "control character in target ID is rejected");

    bad = solidConstraint;
    bad.targetGeometryId = std::string(MaximumMeshConstraintTargetIdBytes + 1, 'a');
    expect(!isValidMeshConstraint(bad), "oversized target ID is rejected");

    bad = solidConstraint;
    bad.targetSizeMm = 0.0;
    expect(!isValidMeshConstraint(bad), "zero target size is rejected");

    bad = solidConstraint;
    bad.targetSizeMm = -0.1;
    expect(!isValidMeshConstraint(bad), "negative target size is rejected");

    bad = solidConstraint;
    bad.targetSizeMm = std::numeric_limits<double>::infinity();
    expect(!isValidMeshConstraint(bad), "infinite target size is rejected");

    bad = solidConstraint;
    bad.targetSizeMm = MaximumMeshSizeMm + 1.0;
    expect(!isValidMeshConstraint(bad), "target size above max is rejected");

    bad = faceConstraint;
    bad.transitionDistanceMm = -1.0;
    expect(!isValidMeshConstraint(bad), "negative transition distance is rejected");

    bad = faceConstraint;
    bad.transitionDistanceMm = std::numeric_limits<double>::quiet_NaN();
    expect(!isValidMeshConstraint(bad), "NaN transition distance is rejected");

    bad = faceConstraint;
    bad.transitionDistanceMm = MaximumMeshSizeMm + 0.5;
    expect(!isValidMeshConstraint(bad), "transition distance above max is rejected");
  }

  // Duplicate target rejection
  {
    auto dup = solidConstraint;
    dup.targetSizeMm = 0.5;
    expect(!isValidMeshConstraintList({solidConstraint, dup}),
      "duplicate (kind, targetGeometryId) is rejected");
  }

  // Maximum count enforcement
  {
    std::vector<MeshConstraint> tooMany;
    tooMany.reserve(MaximumMeshConstraints + 1);
    for (std::size_t i = 0; i <= MaximumMeshConstraints; ++i)
    {
      tooMany.push_back({
        MeshConstraintTargetKind::Face,
        "face:" + std::to_string(i),
        0.5,
        0.0,
        true,
      });
    }
    expect(!isValidMeshConstraintList(tooMany),
      "constraint lists exceeding MaximumMeshConstraints are rejected");
  }

  // Canonical deterministic ordering
  {
    const auto sorted = canonicalizeMeshConstraints({
      faceConstraint,
      {MeshConstraintTargetKind::Solid, "z-solid", 1.0, 0.0, true},
      {MeshConstraintTargetKind::Solid, "a-solid", 0.5, 0.0, true},
    });
    expect(sorted.size() == 3
      && sorted[0].targetGeometryId == "a-solid"
      && sorted[1].targetGeometryId == "z-solid"
      && sorted[2].targetKind == MeshConstraintTargetKind::Face,
      "canonicalizeMeshConstraints orders by kind then geometry ID");
  }

  // Remapping across geometry healing
  {
    GeometryDocument newDoc;
    newDoc.revision = 2;
    GeometryEntity s1;
    s1.id = "rev2/solid:1";
    s1.kind = GeometryKind::Solid;
    GeometryEntity f1;
    f1.id = "rev2/face:1";
    f1.kind = GeometryKind::Face;
    newDoc.entities = {s1, f1};

    IdMappingSummary mapping;
    mapping.mappings = {
      {"rev1/solid:1", "rev2/solid:1"},
      {"rev1/face:1", "rev2/face:1"},
      {"rev1/face:2", "rev2/face:1"},
    };
    mapping.mappedCount = 3;

    const std::vector<MeshConstraint> oldConstraints{
      {MeshConstraintTargetKind::Solid, "rev1/solid:1", 0.5, 0.0, true},
      {MeshConstraintTargetKind::Face, "rev1/face:1", 0.2, 0.4, false},
      {MeshConstraintTargetKind::Face, "rev1/face:2", 0.1, 0.2, true},
      {MeshConstraintTargetKind::Face, "rev1/face:missing", 0.3, 0.0, true},
    };
    const auto remapped = remapMeshConstraints(oldConstraints, mapping, newDoc);
    expect(remapped.constraints.size() == 2,
      "remapping retains mapped solid and merges colliding faces");
    expect(remapped.droppedTargetIds.size() == 1
      && remapped.droppedTargetIds[0] == "rev1/face:missing",
      "unmapped missing target is reported in droppedTargetIds");
    expect(remapped.constraints[0].targetGeometryId == "rev2/solid:1"
      && remapped.constraints[0].targetSizeMm == 0.5,
      "solid constraint remapped cleanly");
    expect(remapped.constraints[1].targetGeometryId == "rev2/face:1"
      && remapped.constraints[1].targetSizeMm == 0.1
      && remapped.constraints[1].transitionDistanceMm == 0.4
      && remapped.constraints[1].enabled,
      "colliding face constraints keep finer size, larger transition, and enabled state");
  }

  // Unchanged-owner prefix remapping and 1->N face split propagation
  {
    GeometryDocument newDoc;
    newDoc.revision = 5;
    GeometryEntity unchangedSolid;
    unchangedSolid.id = "geometry/5/0:1:1:2/solid/1";
    unchangedSolid.kind = GeometryKind::Solid;
    GeometryEntity unchangedFace;
    unchangedFace.id = "geometry/5/0:1:1:2/face/3";
    unchangedFace.kind = GeometryKind::Face;
    GeometryEntity splitA;
    splitA.id = "geometry/5/0:1:1:3/face/1";
    splitA.kind = GeometryKind::Face;
    GeometryEntity splitB;
    splitB.id = "geometry/5/0:1:1:3/face/2";
    splitB.kind = GeometryKind::Face;
    newDoc.entities = {unchangedSolid, unchangedFace, splitA, splitB};

    IdMappingSummary mapping;
    mapping.beforeRevision = 4;
    mapping.afterRevision = 5;
    mapping.unchangedOwnerIds = {"0:1:1:2"};
    mapping.mappings = {
      {"geometry/4/0:1:1:3/face/1", "geometry/5/0:1:1:3/face/1"},
      {"geometry/4/0:1:1:3/face/1", "geometry/5/0:1:1:3/face/2"},
    };

    const std::vector<MeshConstraint> existing{
      {MeshConstraintTargetKind::Solid, "geometry/4/0:1:1:2/solid/1", 0.5, 0.1, true},
      {MeshConstraintTargetKind::Face, "geometry/4/0:1:1:2/face/3", 0.2, 0.3, true},
      {MeshConstraintTargetKind::Face, "geometry/4/0:1:1:3/face/1", 0.15, 0.25, true},
    };
    const auto remapped = remapMeshConstraints(existing, mapping, newDoc);
    expect(remapped.droppedTargetIds.empty(),
      "unchanged-owner and 1->N split constraints must not drop any targets");
    expect(remapped.constraints.size() == 4,
      "1 unchanged solid + 1 unchanged face + 2 split child faces produce 4 constraints");
    expect(remapped.constraints[0].targetGeometryId == "geometry/5/0:1:1:2/solid/1"
      && remapped.constraints[1].targetGeometryId == "geometry/5/0:1:1:2/face/3"
      && remapped.constraints[2].targetGeometryId == "geometry/5/0:1:1:3/face/1"
      && remapped.constraints[3].targetGeometryId == "geometry/5/0:1:1:3/face/2"
      && remapped.constraints[2].targetSizeMm == 0.15
      && remapped.constraints[3].targetSizeMm == 0.15,
      "unchanged-owner prefix rewrite and 1->N split propagation preserve settings");
  }

  return failures == 0 ? 0 : 1;
}
