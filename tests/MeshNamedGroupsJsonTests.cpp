#include "persistence/MeshNamedGroupsJson.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cassert>

using namespace cceda::domain;
using namespace cceda::persistence;

namespace
{
void testRoundtripAndCanonical()
{
  const std::vector<MeshNamedGroup> input{
    {"Heater_Top", MeshNamedGroupKind::Boundary, {"face-2", "face-1"}},
    {"Copper_Traces", MeshNamedGroupKind::Material, {"solid-3", "solid-1"}},
  };
  const auto written = writeMeshNamedGroupsJson(input);
  assert(written.succeeded());

  const auto read = readMeshNamedGroupsJson(written.bytes);
  assert(read.succeeded());
  assert(read.groups->size() == 2);
  assert((*read.groups)[0].kind == MeshNamedGroupKind::Material);
  assert((*read.groups)[0].name == "Copper_Traces");
  assert((*read.groups)[0].targetGeometryIds
    == (std::vector<std::string>{"solid-1", "solid-3"}));
  assert((*read.groups)[1].kind == MeshNamedGroupKind::Boundary);
  assert((*read.groups)[1].name == "Heater_Top");
  assert((*read.groups)[1].targetGeometryIds
    == (std::vector<std::string>{"face-1", "face-2"}));

  const auto emptyWritten = writeMeshNamedGroupsJson({});
  assert(emptyWritten.succeeded());
  const auto emptyRead = readMeshNamedGroupsJson(emptyWritten.bytes);
  assert(emptyRead.succeeded());
  assert(emptyRead.groups->empty());
}

void testRejectsMalformedAndInvalid()
{
  const QJsonObject badSchema{
    {"schema", QJsonObject{
      {"name", "cceda.mesh-named-groups"}, {"major", 0}, {"minor", 2}}},
    {"groups", QJsonArray{}},
  };
  assert(readMeshNamedGroupsJson(QJsonDocument(badSchema).toJson()).error
    == MeshNamedGroupsJsonError::UnsupportedSchema);

  const QJsonObject extraField{
    {"schema", QJsonObject{
      {"name", "cceda.mesh-named-groups"}, {"major", 0}, {"minor", 1}}},
    {"groups", QJsonArray{}},
    {"extra", 1},
  };
  assert(readMeshNamedGroupsJson(QJsonDocument(extraField).toJson()).error
    == MeshNamedGroupsJsonError::InvalidStructure);

  const QByteArray dupKey = R"({"schema":{"name":"cceda.mesh-named-groups","major":0,"minor":1},"groups":[],"groups":[]})";
  assert(readMeshNamedGroupsJson(dupKey).error
    == MeshNamedGroupsJsonError::InvalidStructure);

  const QJsonObject badKind{
    {"schema", QJsonObject{
      {"name", "cceda.mesh-named-groups"}, {"major", 0}, {"minor", 1}}},
    {"groups", QJsonArray{QJsonObject{
      {"name", "G1"}, {"kind", "edge"}, {"targetGeometryIds", QJsonArray{"e-1"}}}}},
  };
  assert(readMeshNamedGroupsJson(QJsonDocument(badKind).toJson()).error
    == MeshNamedGroupsJsonError::InvalidGroups);

  const QJsonObject emptyTargets{
    {"schema", QJsonObject{
      {"name", "cceda.mesh-named-groups"}, {"major", 0}, {"minor", 1}}},
    {"groups", QJsonArray{QJsonObject{
      {"name", "G1"}, {"kind", "material"}, {"targetGeometryIds", QJsonArray{}}}}},
  };
  assert(readMeshNamedGroupsJson(QJsonDocument(emptyTargets).toJson()).error
    == MeshNamedGroupsJsonError::InvalidGroups);

  assert(readMeshNamedGroupsJson(
    QByteArray(MaximumMeshNamedGroupsJsonBytes + 1, ' ')).error
    == MeshNamedGroupsJsonError::InputTooLarge);
}
}

int main()
{
  testRoundtripAndCanonical();
  testRejectsMalformedAndInvalid();
  return 0;
}
