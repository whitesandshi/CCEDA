#include "meshing/GeometryMap.h"

#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <iostream>
#include <limits>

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

QJsonArray identityMatrix()
{
  return QJsonArray{
    1.0, 0.0, 0.0, 0.0,
    0.0, 1.0, 0.0, 0.0,
    0.0, 0.0, 1.0, 0.0,
    0.0, 0.0, 0.0, 1.0,
  };
}

QJsonArray validBounds()
{
  return QJsonArray{-1.0, -2.0, -3.0, 4.0, 5.0, 6.0};
}

QJsonObject validMap()
{
  return {
    {"schema", QJsonObject{
      {"name", "cceda.geometry-map"},
      {"major", 0},
      {"minor", 2},
    }},
    {"sourceGeometryRevision", 42},
    {"mode", "independent-solids"},
    {"canonicalUnit", "mm"},
    {"transformsBaked", false},
    {"regions", QJsonArray{
      QJsonObject{
        {"regionId", 1},
        {"brepSolidIndex", 1},
        {"sourceAssemblyGeometryIds", QJsonArray{"assembly/1"}},
        {"sourcePartGeometryId", "part/1"},
        {"sourceSolidGeometryId", "solid/1"},
        {"sourceFaceGeometryIds", QJsonArray{"face/shared", "face/1"}},
        {"brepBoundsMm", validBounds()},
        {"brepLocation", QJsonObject{
          {"transformsBaked", false},
          {"matrixRowMajor", identityMatrix()},
        }},
      },
      QJsonObject{
        {"regionId", 2},
        {"brepSolidIndex", 2},
        {"sourceAssemblyGeometryIds", QJsonArray{"assembly/1"}},
        {"sourcePartGeometryId", "part/2"},
        {"sourceSolidGeometryId", "solid/2"},
        {"sourceFaceGeometryIds", QJsonArray{"face/shared", "face/2"}},
        {"brepBoundsMm", QJsonArray{10.0, 20.0, 30.0, 40.0, 50.0, 60.0}},
        {"brepLocation", QJsonObject{
          {"transformsBaked", false},
          {"matrixRowMajor", identityMatrix()},
        }},
      },
    }},
    {"sharedFaceCandidates", QJsonArray{
      QJsonObject{
        {"sourceFaceGeometryId", "face/shared"},
        {"regionIds", QJsonArray{1, 2}},
      },
    }},
    {"excluded", QJsonArray{
      QJsonObject{
        {"geometryId", "part/surface"},
        {"reasonCode", "NON_SOLID_PART"},
      },
    }},
  };
}

cceda::meshing::GeometryMapReadLimits limits()
{
  return {
    1024 * 1024,
    100,
    1000,
    100,
    100,
    4096,
  };
}

cceda::meshing::GeometryMapReadResult read(
  const QJsonObject& object,
  cceda::meshing::GeometryMapReadLimits readLimits = limits())
{
  QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
  QBuffer input(&bytes);
  input.open(QIODevice::ReadOnly);
  return cceda::meshing::readGeometryMap(input, readLimits);
}
}

int main()
{
  using namespace cceda::meshing;

  const GeometryMapReadResult valid = read(validMap());
  expect(valid.succeeded(), "a protocol-0.2 independent geometry map is accepted");
  expect(valid.map.has_value(), "a valid map returns typed data");
  if (valid.map)
  {
    expect(valid.map->sourceGeometryRevision == 42,
      "the source geometry revision is retained");
    expect(valid.map->regions.size() == 2,
      "all independent regions are retained");
    expect(valid.map->regions.at(0).regionId == 1
        && valid.map->regions.at(0).solidGeometryId == "solid/1"
        && valid.map->regions.at(0).brepBoundsMm
          == std::array<double, 6>{-1.0, -2.0, -3.0, 4.0, 5.0, 6.0},
      "stable region identity and geometry signature are retained");
    expect(valid.map->sharedFaceCandidates.size() == 1,
      "validated shared-Face candidates are retained");
  }

  QJsonObject conformalMap = validMap();
  conformalMap.insert("mode", "conformal-multi-region");
  QJsonArray conformalRegions = conformalMap.value("regions").toArray();
  QJsonObject conformalFirst = conformalRegions.at(0).toObject();
  conformalFirst.insert("sourceSolidGeometryIds",
    QJsonArray{"solid/1", "solid/2"});
  conformalFirst.insert("sourceSolidGeometryId", "solid/1");
  conformalRegions = QJsonArray{conformalFirst};
  conformalMap.insert("regions", conformalRegions);
  conformalMap.insert("sharedFaceCandidates", QJsonArray{});
  const GeometryMapReadResult conformal = read(conformalMap);
  expect(conformal.succeeded(),
    "a conformal geometry map accepts one fragment mapped to multiple source Solids");
  if (conformal.map)
  {
    expect(conformal.map->mode == "conformal-multi-region"
        && conformal.map->regions.front().sourceSolidGeometryIds.size() == 2,
      "conformal source Solid mappings are retained");
  }

  QJsonObject unknownField = validMap();
  unknownField.insert("futureGuess", true);
  expect(read(unknownField).error == GeometryMapReadErrorCode::InvalidStructure,
    "unknown root fields are rejected");

  QJsonObject duplicateRegion = validMap();
  QJsonArray duplicateRegions = duplicateRegion.value("regions").toArray();
  QJsonObject secondRegion = duplicateRegions.at(1).toObject();
  secondRegion.insert("regionId", 1);
  duplicateRegions.replace(1, secondRegion);
  duplicateRegion.insert("regions", duplicateRegions);
  expect(read(duplicateRegion).error == GeometryMapReadErrorCode::InvalidRegion,
    "duplicate stable region IDs are rejected");

  QJsonObject missingBounds = validMap();
  QJsonArray missingBoundsRegions = missingBounds.value("regions").toArray();
  QJsonObject missingBoundsRegion = missingBoundsRegions.at(0).toObject();
  missingBoundsRegion.remove("brepBoundsMm");
  missingBoundsRegions.replace(0, missingBoundsRegion);
  missingBounds.insert("regions", missingBoundsRegions);
  expect(read(missingBounds).error == GeometryMapReadErrorCode::InvalidRegion,
    "every region must provide its BREP bounds signature");

  QJsonObject nonFiniteBounds = validMap();
  QJsonArray nonFiniteBoundsRegions = nonFiniteBounds.value("regions").toArray();
  QJsonObject nonFiniteBoundsRegion = nonFiniteBoundsRegions.at(0).toObject();
  nonFiniteBoundsRegion.insert("brepBoundsMm",
    QJsonArray{0.0, 0.0, 0.0,
      std::numeric_limits<double>::infinity(), 1.0, 1.0});
  nonFiniteBoundsRegions.replace(0, nonFiniteBoundsRegion);
  nonFiniteBounds.insert("regions", nonFiniteBoundsRegions);
  expect(read(nonFiniteBounds).error == GeometryMapReadErrorCode::InvalidRegion,
    "region BREP bounds must be finite");

  QJsonObject reversedBounds = validMap();
  QJsonArray reversedBoundsRegions = reversedBounds.value("regions").toArray();
  QJsonObject reversedBoundsRegion = reversedBoundsRegions.at(0).toObject();
  reversedBoundsRegion.insert(
    "brepBoundsMm", QJsonArray{2.0, -2.0, -3.0, 1.0, 5.0, 6.0});
  reversedBoundsRegions.replace(0, reversedBoundsRegion);
  reversedBounds.insert("regions", reversedBoundsRegions);
  expect(read(reversedBounds).error == GeometryMapReadErrorCode::InvalidRegion,
    "region BREP bounds must be ordered on every axis");

  QJsonObject danglingSharedFace = validMap();
  QJsonArray sharedFaces = danglingSharedFace.value("sharedFaceCandidates").toArray();
  QJsonObject sharedFace = sharedFaces.at(0).toObject();
  sharedFace.insert("regionIds", QJsonArray{1, 99});
  sharedFaces.replace(0, sharedFace);
  danglingSharedFace.insert("sharedFaceCandidates", sharedFaces);
  expect(read(danglingSharedFace).error
      == GeometryMapReadErrorCode::InvalidSharedFace,
    "shared Faces cannot reference an unknown region");

  QJsonObject inconsistentTransform = validMap();
  QJsonArray transformedRegions = inconsistentTransform.value("regions").toArray();
  QJsonObject transformedRegion = transformedRegions.at(0).toObject();
  QJsonObject location = transformedRegion.value("brepLocation").toObject();
  location.insert("transformsBaked", true);
  transformedRegion.insert("brepLocation", location);
  transformedRegions.replace(0, transformedRegion);
  inconsistentTransform.insert("regions", transformedRegions);
  expect(read(inconsistentTransform).error == GeometryMapReadErrorCode::InvalidRegion,
    "region and root transform semantics must agree");

  QJsonObject unsupportedSchema = validMap();
  QJsonObject schema = unsupportedSchema.value("schema").toObject();
  schema.insert("major", 1);
  unsupportedSchema.insert("schema", schema);
  expect(read(unsupportedSchema).error
      == GeometryMapReadErrorCode::UnsupportedSchema,
    "an unsupported geometry-map major is rejected");

  GeometryMapReadLimits tinyInput = limits();
  tinyInput.maximumInputBytes = 8;
  expect(read(validMap(), tinyInput).error
      == GeometryMapReadErrorCode::InputLimitExceeded,
    "the input byte budget is enforced before parsing");

  GeometryMapReadLimits oneRegion = limits();
  oneRegion.maximumRegions = 1;
  expect(read(validMap(), oneRegion).error
      == GeometryMapReadErrorCode::CountLimitExceeded,
    "the region count budget is enforced");

  QJsonObject withBrepFaces = validMap();
  withBrepFaces.insert("brepFaces", QJsonArray{
    QJsonObject{
      {"brepFaceIndex", 1},
      {"sourceFaceGeometryId", "face/shared"},
      {"sourceFaceGeometryIds", QJsonArray{"face/shared"}},
      {"regionIds", QJsonArray{1, 2}},
    },
    QJsonObject{
      {"brepFaceIndex", 2},
      {"sourceFaceGeometryId", "face/1"},
      {"sourceFaceGeometryIds", QJsonArray{"face/1"}},
      {"regionIds", QJsonArray{1}},
    },
    QJsonObject{
      {"brepFaceIndex", 3},
      {"sourceFaceGeometryId", "face/2"},
      {"sourceFaceGeometryIds", QJsonArray{"face/2"}},
      {"regionIds", QJsonArray{2}},
    },
  });
  const GeometryMapReadResult brepFacesValid = read(withBrepFaces);
  expect(brepFacesValid.succeeded() && brepFacesValid.map->brepFaces.size() == 3
      && brepFacesValid.map->brepFaces[0].regionIds.size() == 2,
    "contiguous brepFaces provenance entries are accepted and retained");

  QJsonObject nonContiguousFaces = withBrepFaces;
  QJsonArray badFaces = nonContiguousFaces.value("brepFaces").toArray();
  QJsonObject badFace = badFaces.at(2).toObject();
  badFace.insert("brepFaceIndex", 5);
  badFaces.replace(2, badFace);
  nonContiguousFaces.insert("brepFaces", badFaces);
  expect(read(nonContiguousFaces).error == GeometryMapReadErrorCode::InvalidSharedFace,
    "non-contiguous brepFaceIndex values are rejected");

  QJsonObject unmappedFace = withBrepFaces;
  QJsonArray unmappedFaces = unmappedFace.value("brepFaces").toArray();
  QJsonObject foreignFace = unmappedFaces.at(1).toObject();
  foreignFace.insert("sourceFaceGeometryId", "face/2");
  foreignFace.insert("sourceFaceGeometryIds", QJsonArray{"face/2"});
  unmappedFaces.replace(1, foreignFace);
  unmappedFace.insert("brepFaces", unmappedFaces);
  expect(read(unmappedFace).error == GeometryMapReadErrorCode::InvalidSharedFace,
    "brepFaces referencing a face outside the declared region are rejected");

  QJsonObject userExcludedMap = validMap();
  QJsonArray userExcludedList = userExcludedMap.value("excluded").toArray();
  userExcludedList.append(QJsonObject{
    {"geometryId", "solid/user-skipped"},
    {"reasonCode", "EXCLUDED_BY_USER"},
  });
  userExcludedMap.insert("excluded", userExcludedList);
  const GeometryMapReadResult userExcluded = read(userExcludedMap);
  expect(userExcluded.succeeded() && userExcluded.map->exclusions.size() == 2
      && userExcluded.map->exclusions[1].geometryId == "solid/user-skipped"
      && userExcluded.map->exclusions[1].reasonCode == "EXCLUDED_BY_USER",
    "EXCLUDED_BY_USER exclusion reason code is accepted and retained");

  QJsonObject badReasonMap = validMap();
  badReasonMap.insert("excluded", QJsonArray{
    QJsonObject{
      {"geometryId", "solid/bad-reason"},
      {"reasonCode", "UNKNOWN_REASON"},
    },
  });
  expect(read(badReasonMap).error == GeometryMapReadErrorCode::InvalidExclusion,
    "unknown exclusion reason codes are rejected");

  if (failures == 0)
  {
    std::cout << "Geometry map tests passed.\n";
  }
  return failures == 0 ? 0 : 1;
}
