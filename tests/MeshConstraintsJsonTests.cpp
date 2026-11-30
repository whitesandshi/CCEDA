#include "persistence/MeshConstraintsJson.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <iostream>
#include <limits>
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
  using namespace cceda;
  using namespace persistence;

  const std::vector<domain::MeshConstraint> input{
    {domain::MeshConstraintTargetKind::Face, "rev1/face:2", 0.05, 0.25, true},
    {domain::MeshConstraintTargetKind::Solid, "rev1/solid:1", 0.5, 0.0, false},
  };

  const auto written = writeMeshConstraintsJson(input);
  expect(written.succeeded(), "valid constraints serialize cleanly");

  const auto read = readMeshConstraintsJson(written.bytes);
  expect(read.succeeded() && read.constraints.has_value(), "serialized constraints deserialize");
  if (read.constraints)
  {
    const auto& restored = *read.constraints;
    expect(restored.size() == 2, "restored constraint count matches");
    expect(restored[0].targetKind == domain::MeshConstraintTargetKind::Solid
      && restored[0].targetGeometryId == "rev1/solid:1"
      && restored[0].targetSizeMm == 0.5
      && restored[0].transitionDistanceMm == 0.0
      && !restored[0].enabled,
      "canonical ordering places Solid before Face with exact fields");
    expect(restored[1].targetKind == domain::MeshConstraintTargetKind::Face
      && restored[1].targetGeometryId == "rev1/face:2"
      && restored[1].targetSizeMm == 0.05
      && restored[1].transitionDistanceMm == 0.25
      && restored[1].enabled,
      "Face constraint fields round-trip exactly");
    expect(writeMeshConstraintsJson(restored).bytes == written.bytes,
      "re-encoding is byte-for-byte deterministic");
    expect(computeMeshConstraintsDigest(input) == computeMeshConstraintsDigest(restored)
      && computeMeshConstraintsDigest(input).size() == 64,
      "digest is order-independent and 64 hex chars");
  }

  // Empty constraint list roundtrip
  {
    const auto emptyWritten = writeMeshConstraintsJson({});
    const auto emptyRead = readMeshConstraintsJson(emptyWritten.bytes);
    expect(emptyWritten.succeeded() && emptyRead.succeeded()
      && emptyRead.constraints->empty(),
      "empty constraint list round-trips cleanly");
  }

  // Reject malformed / hostile / invalid payloads
  {
    const auto root = QJsonDocument::fromJson(written.bytes).object();
    for (const auto& key : root.keys())
    {
      auto missing = root;
      missing.remove(key);
      expect(!readMeshConstraintsJson(QJsonDocument(missing).toJson()).succeeded(),
        "missing root key is rejected");
    }

    auto badUnit = root;
    badUnit.insert("canonicalUnit", "m");
    expect(readMeshConstraintsJson(QJsonDocument(badUnit).toJson()).error
      == MeshConstraintsJsonError::InvalidConstraints,
      "non-millimeter unit is rejected");

    auto badSchema = root;
    badSchema.insert("schema", QJsonObject{
      {"name", "cceda.mesh-constraints"}, {"major", 0}, {"minor", 2}});
    expect(readMeshConstraintsJson(QJsonDocument(badSchema).toJson()).error
      == MeshConstraintsJsonError::UnsupportedSchema,
      "unsupported schema minor is rejected");

    auto dupTarget = root;
    auto arr = dupTarget.value("constraints").toArray();
    arr.append(arr.first());
    dupTarget.insert("constraints", arr);
    expect(readMeshConstraintsJson(QJsonDocument(dupTarget).toJson()).error
      == MeshConstraintsJsonError::InvalidConstraints,
      "duplicate target entry is rejected");

    auto badKind = root;
    auto arr2 = badKind.value("constraints").toArray();
    auto item = arr2.first().toObject();
    item.insert("targetKind", "edge");
    arr2.replace(0, item);
    badKind.insert("constraints", arr2);
    expect(readMeshConstraintsJson(QJsonDocument(badKind).toJson()).error
      == MeshConstraintsJsonError::InvalidConstraints,
      "unsupported targetKind is rejected");

    auto extraField = root;
    auto arr3 = extraField.value("constraints").toArray();
    auto item3 = arr3.first().toObject();
    item3.insert("extra", 1);
    arr3.replace(0, item3);
    extraField.insert("constraints", arr3);
    expect(readMeshConstraintsJson(QJsonDocument(extraField).toJson()).error
      == MeshConstraintsJsonError::InvalidStructure,
      "extra constraint field is rejected");

    QByteArray duplicateKey = written.bytes;
    duplicateKey.insert(1, "\"canonicalUnit\":\"mm\",");
    expect(readMeshConstraintsJson(duplicateKey).error
      == MeshConstraintsJsonError::InvalidStructure,
      "duplicate JSON key is rejected");

    expect(readMeshConstraintsJson(QByteArray("\xEF\xBB\xBF") + written.bytes).error
      == MeshConstraintsJsonError::InvalidJson,
      "UTF-8 BOM is rejected");

    expect(readMeshConstraintsJson(QByteArray(MaximumMeshConstraintsJsonBytes + 1, ' ')).error
      == MeshConstraintsJsonError::InputTooLarge,
      "oversized input is rejected before parsing");

    const std::vector<domain::MeshConstraint> invalidInput{
      {domain::MeshConstraintTargetKind::Solid, "rev1/solid:1", 0.0, 0.0, true},
    };
    expect(writeMeshConstraintsJson(invalidInput).error
      == MeshConstraintsJsonError::InvalidConstraints,
      "writer rejects zero targetSizeMm");
  }

  return failures == 0 ? 0 : 1;
}
