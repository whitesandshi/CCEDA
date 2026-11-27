#include "persistence/QualityColoringJson.h"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>

namespace
{
using namespace cceda::mesh_quality;
using namespace cceda::persistence;

int failures = 0;

void expect(bool condition, std::string_view message)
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
  // Uniform roundtrip
  {
    const MeshQualityColoringSelection uniform{};
    const auto written = writeQualityColoringJson(uniform);
    expect(written.succeeded(), "uniform coloring selection encodes");
    const auto decoded = readQualityColoringJson(written.bytes);
    expect(decoded.succeeded() && *decoded.selection == uniform,
      "uniform coloring selection roundtrips");
  }

  // Preset roundtrip (surface & volume)
  {
    MeshQualityColoringSelection surfacePreset;
    surfacePreset.metric = MeshQualityMetric::TriangleMinimumAngle;
    surfacePreset.presetId = "surface-balanced/1";
    const auto written = writeQualityColoringJson(surfacePreset);
    expect(written.succeeded(), "surface preset coloring encodes");
    const auto decoded = readQualityColoringJson(written.bytes);
    expect(decoded.succeeded() && *decoded.selection == surfacePreset,
      "surface preset coloring roundtrips");
    const auto reencoded = writeQualityColoringJson(*decoded.selection);
    expect(reencoded.succeeded() && reencoded.bytes == written.bytes,
      "surface preset coloring re-encodes deterministically");
  }

  {
    MeshQualityColoringSelection volumePreset;
    volumePreset.metric = MeshQualityMetric::TetrahedronScaledJacobian;
    volumePreset.presetId = "volume-strict/1";
    const auto written = writeQualityColoringJson(volumePreset);
    expect(written.succeeded(), "volume preset coloring encodes");
    const auto decoded = readQualityColoringJson(written.bytes);
    expect(decoded.succeeded() && *decoded.selection == volumePreset,
      "volume preset coloring roundtrips");
  }

  // Custom thresholds roundtrip
  {
    MeshQualityColoringSelection custom;
    custom.metric = MeshQualityMetric::TriangleAspectRatio;
    custom.customThresholds = MeshQualityThresholds{1.75, 3.5};
    const auto written = writeQualityColoringJson(custom);
    expect(written.succeeded(), "custom numeric thresholds encode");
    const auto decoded = readQualityColoringJson(written.bytes);
    expect(decoded.succeeded() && *decoded.selection == custom,
      "custom numeric thresholds roundtrip");
  }

  // Boolean / positive-required metrics roundtrip
  {
    MeshQualityColoringSelection normalMetric;
    normalMetric.metric = MeshQualityMetric::TriangleNormalConsistent;
    const auto written = writeQualityColoringJson(normalMetric);
    expect(written.succeeded(), "boolean metric coloring encodes");
    const auto decoded = readQualityColoringJson(written.bytes);
    expect(decoded.succeeded() && *decoded.selection == normalMetric,
      "boolean metric coloring roundtrips");

    MeshQualityColoringSelection volumeMetric;
    volumeMetric.metric = MeshQualityMetric::TetrahedronSignedVolume;
    const auto writtenVol = writeQualityColoringJson(volumeMetric);
    expect(writtenVol.succeeded(), "positive-required metric coloring encodes");
    const auto decodedVol = readQualityColoringJson(writtenVol.bytes);
    expect(decodedVol.succeeded() && *decodedVol.selection == volumeMetric,
      "positive-required metric coloring roundtrips");
  }

  // Reject invalid selections on write
  {
    MeshQualityColoringSelection reversed;
    reversed.metric = MeshQualityMetric::TriangleMinimumAngle;
    reversed.customThresholds = MeshQualityThresholds{20.0, 30.0};
    expect(!writeQualityColoringJson(reversed).succeeded(),
      "reversed higher-is-better thresholds are rejected");

    MeshQualityColoringSelection mismatchedPreset;
    mismatchedPreset.metric = MeshQualityMetric::TriangleMinimumAngle;
    mismatchedPreset.presetId = "volume-balanced/1";
    expect(!writeQualityColoringJson(mismatchedPreset).succeeded(),
      "volume preset paired with surface metric is rejected");

    MeshQualityColoringSelection bothPresetAndCustom;
    bothPresetAndCustom.metric = MeshQualityMetric::TriangleMinimumAngle;
    bothPresetAndCustom.presetId = "surface-balanced/1";
    bothPresetAndCustom.customThresholds = MeshQualityThresholds{30.0, 20.0};
    expect(!writeQualityColoringJson(bothPresetAndCustom).succeeded(),
      "simultaneous preset and custom thresholds are rejected");

    MeshQualityColoringSelection nanThreshold;
    nanThreshold.metric = MeshQualityMetric::TriangleArea;
    nanThreshold.customThresholds = MeshQualityThresholds{
      std::numeric_limits<double>::quiet_NaN(), 1.0};
    expect(!writeQualityColoringJson(nanThreshold).succeeded(),
      "non-finite thresholds are rejected");
  }

  // Reject malformed / oversized / BOM / duplicate / unknown-schema JSON on read
  {
    const QByteArray oversized(MaximumQualityColoringJsonBytes + 1, ' ');
    expect(readQualityColoringJson(oversized).error == QualityColoringJsonError::InputTooLarge,
      "oversized input is rejected before parsing");

    const auto validBytes = writeQualityColoringJson({}).bytes;
    expect(readQualityColoringJson(QByteArray("\xEF\xBB\xBF") + validBytes).error
        == QualityColoringJsonError::InvalidJson,
      "UTF-8 BOM is rejected");

    const QByteArray duplicateKey = R"({"schema":{"name":"cceda.mesh-quality-coloring","major":0,"minor":1},"metric":"uniform","metric":"uniform","presetId":"","hasCustomThresholds":false,"customThresholds":null})";
    expect(readQualityColoringJson(duplicateKey).error
        == QualityColoringJsonError::InvalidStructure,
      "duplicate JSON keys are rejected");

    const QByteArray extraField = R"({"schema":{"name":"cceda.mesh-quality-coloring","major":0,"minor":1},"metric":"uniform","presetId":"","hasCustomThresholds":false,"customThresholds":null,"extra":1})";
    expect(readQualityColoringJson(extraField).error
        == QualityColoringJsonError::InvalidStructure,
      "unknown root members are rejected");

    const QByteArray futureMinor = R"({"schema":{"name":"cceda.mesh-quality-coloring","major":0,"minor":2},"metric":"uniform","presetId":"","hasCustomThresholds":false,"customThresholds":null})";
    expect(readQualityColoringJson(futureMinor).error
        == QualityColoringJsonError::UnsupportedSchema,
      "unsupported schema minor version is rejected");

    const QByteArray unknownMetric = R"({"schema":{"name":"cceda.mesh-quality-coloring","major":0,"minor":1},"metric":"triangle.made-up","presetId":"","hasCustomThresholds":false,"customThresholds":null})";
    expect(readQualityColoringJson(unknownMetric).error
        == QualityColoringJsonError::InvalidSettings,
      "unknown metric identifier is rejected");
  }

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
