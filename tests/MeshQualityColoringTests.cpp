#include "mesh_quality/MeshQualityColoring.h"

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace
{
int failures = 0;

void expect(bool condition, std::string_view message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

cceda::mesh_quality::MeshQualityThresholdProfile profile()
{
  using namespace cceda::mesh_quality;
  return {
    "inspection-v1",
    {
      {MeshQualityMetric::TriangleMinimumAngle, {20.0, 10.0}},
      {MeshQualityMetric::TriangleAspectRatio, {2.0, 5.0}},
    },
  };
}

void validatesExplicitDirectionAwareThresholds()
{
  using namespace cceda::mesh_quality;
  expect(validateThresholdProfile(profile()),
    "a named profile with ordered finite thresholds should validate");
  expect(classifyMetric(MeshQualityMetric::TriangleMinimumAngle, 25.0, {},
      profile()) == MeshQualityBand::Good,
    "higher-is-better values above the warning boundary should be good");
  expect(classifyMetric(MeshQualityMetric::TriangleMinimumAngle, 15.0, {},
      profile()) == MeshQualityBand::Warning,
    "higher-is-better values between boundaries should warn");
  expect(classifyMetric(MeshQualityMetric::TriangleMinimumAngle, 5.0, {},
      profile()) == MeshQualityBand::Critical,
    "higher-is-better values below the critical boundary should be critical");
  expect(classifyMetric(MeshQualityMetric::TriangleAspectRatio, 1.5, {},
      profile()) == MeshQualityBand::Good,
    "lower-is-better values below the warning boundary should be good");
  expect(classifyMetric(MeshQualityMetric::TriangleAspectRatio, 3.0, {},
      profile()) == MeshQualityBand::Warning,
    "lower-is-better values between boundaries should warn");
  expect(classifyMetric(MeshQualityMetric::TriangleAspectRatio, 7.0, {},
      profile()) == MeshQualityBand::Critical,
    "lower-is-better values above the critical boundary should be critical");
}

void failsClosedForInvalidOrMissingPolicy()
{
  using namespace cceda::mesh_quality;
  MeshQualityThresholdProfile duplicate = profile();
  duplicate.entries.push_back(duplicate.entries.front());
  expect(!validateThresholdProfile(duplicate),
    "duplicate metric entries should invalidate a profile");

  MeshQualityThresholdProfile reversed = profile();
  reversed.entries.front().thresholds = {10.0, 20.0};
  expect(!validateThresholdProfile(reversed),
    "reversed higher-is-better boundaries should invalidate a profile");
  expect(classifyMetric(MeshQualityMetric::TriangleMaximumAngle, 60.0, {},
      profile()) == MeshQualityBand::Unavailable,
    "metrics without explicit thresholds should be unavailable");
  expect(classifyMetric(MeshQualityMetric::TriangleMinimumAngle,
      std::nullopt, {}, profile()) == MeshQualityBand::Unavailable,
    "missing numeric values should be unavailable");
  expect(classifyMetric(MeshQualityMetric::TriangleNormalConsistent,
      {}, false, profile()) == MeshQualityBand::Critical,
    "false required booleans should be critical");
  expect(classifyMetric(MeshQualityMetric::TriangleNormalConsistent,
      {}, true, profile()) == MeshQualityBand::Good,
    "true required booleans should be good");
  expect(classifyMetric(MeshQualityMetric::TetrahedronSignedVolume,
      0.1, {}, profile()) == MeshQualityBand::Good,
    "positive-required values should be good without a numeric policy");
  expect(classifyMetric(MeshQualityMetric::TetrahedronSignedVolume,
      -0.1, {}, profile()) == MeshQualityBand::Critical,
    "non-positive required values should be critical");
  expect(classifyMetric(static_cast<MeshQualityMetric>(99), 1.0, {}, profile())
      == MeshQualityBand::Unavailable,
    "unknown metric identifiers should fail closed");
}

void colorsAreStable()
{
  using namespace cceda::mesh_quality;
  expect(colorForBand(MeshQualityBand::Good).green
      > colorForBand(MeshQualityBand::Good).red,
    "good band should use a green-dominant color");
  expect(colorForBand(MeshQualityBand::Warning).red
      > colorForBand(MeshQualityBand::Warning).green,
    "warning band should use an amber color");
  expect(colorForBand(MeshQualityBand::Unavailable).red
      == colorForBand(MeshQualityBand::Unavailable).green
      && colorForBand(MeshQualityBand::Unavailable).green
        == colorForBand(MeshQualityBand::Unavailable).blue,
    "unavailable band should use a neutral color");
}

void approvedPresetsAreStableAndValidated()
{
  using namespace cceda::mesh_quality;
  const auto& presets = approvedThresholdProfiles();
  expect(presets.size() >= 2,
    "the approved catalog should contain multiple named profiles");
  for (const MeshQualityThresholdPreset& preset : presets)
  {
    expect(!preset.id.empty(), "approved profiles should have stable IDs");
    expect(!preset.displayName.empty(),
      "approved profiles should have display names");
    expect(validateThresholdProfile(preset.profile),
      "every approved profile should pass threshold validation");
    expect(preset.profile.id == preset.id,
      "profile IDs should match their catalog IDs");
  }

  const auto balanced = findApprovedThresholdProfile("surface-balanced/1");
  expect(balanced.has_value(), "the balanced approved profile should be findable");
  expect(balanced && thresholdFor(
      *balanced, MeshQualityMetric::TriangleMinimumAngle)->warningBoundary == 30.0,
    "the balanced profile should freeze its minimum-angle warning boundary");

  const auto volumeBalanced = findApprovedThresholdProfile("volume-balanced/1");
  expect(volumeBalanced.has_value(), "the volume-balanced approved profile should be findable");
  expect(volumeBalanced
      && thresholdFor(*volumeBalanced, MeshQualityMetric::TetrahedronAspectRatio)->warningBoundary == 3.0
      && thresholdFor(*volumeBalanced, MeshQualityMetric::TetrahedronMinimumDihedralAngle)->warningBoundary == 15.0
      && thresholdFor(*volumeBalanced, MeshQualityMetric::TetrahedronScaledJacobian)->warningBoundary == 0.3,
    "volume-balanced/1 freezes all dimensionless tetrahedron thresholds");

  const auto volumeStrict = findApprovedThresholdProfile("volume-strict/1");
  expect(volumeStrict.has_value(), "the volume-strict approved profile should be findable");
  expect(volumeStrict
      && thresholdFor(*volumeStrict, MeshQualityMetric::TetrahedronScaledJacobian)->warningBoundary == 0.5
      && thresholdFor(*volumeStrict, MeshQualityMetric::TetrahedronScaledJacobian)->criticalBoundary == 0.25,
    "volume-strict/1 freezes stricter tetrahedron thresholds");

  expect(!findApprovedThresholdProfile("unknown").has_value(),
    "unknown approved profile IDs should fail closed");
}

void summarizesBandCountsAndProfileViolations()
{
  using namespace cceda::mesh_quality;
  const auto volumeBalanced = findApprovedThresholdProfile("volume-balanced/1");
  expect(volumeBalanced.has_value(), "volume-balanced/1 must exist for violation summary");
  if (!volumeBalanced)
  {
    return;
  }

  MeshQualityReport report;
  // Good tetrahedron
  report.tetrahedra.push_back({1, 1.0, 1.5, 45.0, 0.8});
  // Warning tetrahedron (scaled Jacobian 0.2 in [0.1, 0.3), aspect ratio good)
  report.tetrahedra.push_back({2, 1.0, 2.0, 20.0, 0.2});
  // Critical tetrahedron (violates both aspect ratio critical and scaled Jacobian warning -> counted once as critical)
  report.tetrahedra.push_back({3, 1.0, 12.0, 10.0, 0.2});

  const auto bands = countMetricBands(
    report, MeshQualityMetric::TetrahedronScaledJacobian, *volumeBalanced);
  expect(bands.goodCount == 1 && bands.warningCount == 2
      && bands.criticalCount == 0 && bands.unavailableCount == 0,
    "countMetricBands counts good/warning/critical elements for scaled Jacobian");

  const auto violations = summarizeProfileViolations(report, *volumeBalanced);
  expect(violations.profileId == "volume-balanced/1"
      && violations.warningElementCount == 1
      && violations.criticalElementCount == 1
      && violations.criticalTetrahedronCount == 1,
    "summarizeProfileViolations counts each element once at its worst band");
}
}

int main()
{
  validatesExplicitDirectionAwareThresholds();
  failsClosedForInvalidOrMissingPolicy();
  colorsAreStable();
  approvedPresetsAreStableAndValidated();
  summarizesBandCountsAndProfileViolations();
  if (failures == 0)
  {
    std::cout << "All mesh quality coloring tests passed.\n";
  }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
