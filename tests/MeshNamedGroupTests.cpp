#include "domain/MeshNamedGroup.h"

#include <cassert>
#include <string>
#include <vector>

using namespace cceda::domain;

namespace
{
void testValidation()
{
  assert(isValidMeshNamedGroupName("Copper_Trace"));
  assert(isValidMeshNamedGroupName("Die 1"));
  assert(!isValidMeshNamedGroupName(""));
  assert(!isValidMeshNamedGroupName(" leading"));
  assert(!isValidMeshNamedGroupName("trailing "));
  assert(!isValidMeshNamedGroupName("has\"quote"));
  assert(!isValidMeshNamedGroupName("has\nnewline"));
  assert(!isValidMeshNamedGroupName(
    std::string(MaximumMeshNamedGroupNameBytes + 1, 'a')));

  MeshNamedGroup validMat{
    "Silicon_Die",
    MeshNamedGroupKind::Material,
    {"solid-2", "solid-1"},
  };
  assert(isValidMeshNamedGroup(validMat));

  MeshNamedGroup emptyTargets{
    "Empty",
    MeshNamedGroupKind::Material,
    {},
  };
  assert(!isValidMeshNamedGroup(emptyTargets));

  MeshNamedGroup dupTargets{
    "Dup",
    MeshNamedGroupKind::Boundary,
    {"face-1", "face-1"},
  };
  assert(!isValidMeshNamedGroup(dupTargets));

  MeshNamedGroup invalidKind{
    "BadKind",
    static_cast<MeshNamedGroupKind>(99),
    {"solid-1"},
  };
  assert(!isValidMeshNamedGroup(invalidKind));

  // Same name in different kinds is allowed; same (kind, name) is rejected.
  MeshNamedGroup sameNameBoundary{
    "Silicon_Die",
    MeshNamedGroupKind::Boundary,
    {"face-1"},
  };
  assert(isValidMeshNamedGroupList({validMat, sameNameBoundary}));
  assert(!isValidMeshNamedGroupList({validMat, validMat}));
}

void testCanonicalization()
{
  std::vector<MeshNamedGroup> groups{
    {"Z_Boundary", MeshNamedGroupKind::Boundary, {"face-3", "face-1", "face-3"}},
    {"B_Material", MeshNamedGroupKind::Material, {"solid-2", "solid-1"}},
    {"A_Boundary", MeshNamedGroupKind::Boundary, {"face-2"}},
    {"A_Material", MeshNamedGroupKind::Material, {"solid-3"}},
  };

  const auto canonical = canonicalizeMeshNamedGroups(groups);
  assert(canonical.size() == 4);
  assert(canonical[0].kind == MeshNamedGroupKind::Material);
  assert(canonical[0].name == "A_Material");
  assert(canonical[1].kind == MeshNamedGroupKind::Material);
  assert(canonical[1].name == "B_Material");
  assert(canonical[1].targetGeometryIds == (std::vector<std::string>{"solid-1", "solid-2"}));
  assert(canonical[2].kind == MeshNamedGroupKind::Boundary);
  assert(canonical[2].name == "A_Boundary");
  assert(canonical[3].kind == MeshNamedGroupKind::Boundary);
  assert(canonical[3].name == "Z_Boundary");
  assert(canonical[3].targetGeometryIds == (std::vector<std::string>{"face-1", "face-3"}));
}

void testHealingRemap()
{
  GeometryDocument newDoc;
  newDoc.entities.push_back(GeometryEntity{"solid-10", "", "Solid10", GeometryKind::Solid});
  newDoc.entities.push_back(GeometryEntity{"face-10a", "", "Face10a", GeometryKind::Face});
  newDoc.entities.push_back(GeometryEntity{"face-10b", "", "Face10b", GeometryKind::Face});
  newDoc.entities.push_back(GeometryEntity{"face-keep", "", "FaceKeep", GeometryKind::Face});

  IdMappingSummary mapping;
  mapping.mappings.push_back({"solid-1", "solid-10"});
  mapping.mappings.push_back({"face-1", "face-10a"});
  mapping.mappings.push_back({"face-1", "face-10b"});
  mapping.mappings.push_back({"face-deleted", "face-missing"});

  std::vector<MeshNamedGroup> existing{
    {"Copper", MeshNamedGroupKind::Material, {"solid-1"}},
    {"Heater", MeshNamedGroupKind::Boundary, {"face-1", "face-keep", "face-deleted"}},
    {"Vanished", MeshNamedGroupKind::Boundary, {"face-deleted"}},
  };

  const auto remapped = remapMeshNamedGroups(existing, mapping, newDoc);
  assert(remapped.groups.size() == 2);
  assert(remapped.groups[0].name == "Copper");
  assert(remapped.groups[0].targetGeometryIds == (std::vector<std::string>{"solid-10"}));
  assert(remapped.groups[1].name == "Heater");
  assert(remapped.groups[1].targetGeometryIds
    == (std::vector<std::string>{"face-10a", "face-10b", "face-keep"}));
  assert(remapped.droppedTargetIds.size() == 2);
  assert(remapped.droppedGroupNames == (std::vector<std::string>{"Vanished"}));

  // Unchanged-owner prefix remapping without explicit per-entity entries
  GeometryDocument revDoc;
  revDoc.revision = 8;
  revDoc.entities.push_back(GeometryEntity{"geometry/8/0:1:1:1/solid/1", "", "S1", GeometryKind::Solid});
  revDoc.entities.push_back(GeometryEntity{"geometry/8/0:1:1:1/face/2", "", "F2", GeometryKind::Face});

  IdMappingSummary unchangedMap;
  unchangedMap.beforeRevision = 7;
  unchangedMap.afterRevision = 8;
  unchangedMap.unchangedOwnerIds = {"0:1:1:1"};

  std::vector<MeshNamedGroup> revGroups{
    {"Silicon", MeshNamedGroupKind::Material, {"geometry/7/0:1:1:1/solid/1"}},
    {"BottomPad", MeshNamedGroupKind::Boundary, {"geometry/7/0:1:1:1/face/2"}},
  };
  const auto remappedRev = remapMeshNamedGroups(revGroups, unchangedMap, revDoc);
  assert(remappedRev.droppedTargetIds.empty());
  assert(remappedRev.droppedGroupNames.empty());
  assert(remappedRev.groups.size() == 2);
  assert(remappedRev.groups[0].targetGeometryIds == (std::vector<std::string>{"geometry/8/0:1:1:1/solid/1"}));
  assert(remappedRev.groups[1].targetGeometryIds == (std::vector<std::string>{"geometry/8/0:1:1:1/face/2"}));
}
}

int main()
{
  testValidation();
  testCanonicalization();
  testHealingRemap();
  return 0;
}
