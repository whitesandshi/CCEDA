#include "domain/MeshingValidationGate.h"

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace
{
using namespace cceda::domain;

int failures = 0;

void expect(bool condition, std::string_view message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

GeometryDocument makeDocument(int validSolids, int invalidSolids)
{
  GeometryDocument doc;
  doc.revision = 3;
  for (int i = 1; i <= validSolids; ++i)
  {
    GeometryEntity solid;
    solid.id = "solid-valid-" + std::to_string(i);
    solid.kind = GeometryKind::Solid;
    solid.valid = true;
    solid.meshable = true;
    doc.entities.push_back(std::move(solid));
  }
  for (int i = 1; i <= invalidSolids; ++i)
  {
    GeometryEntity solid;
    solid.id = "solid-bad-" + std::to_string(i);
    solid.kind = GeometryKind::Solid;
    solid.valid = false;
    solid.meshable = false;
    doc.entities.push_back(std::move(solid));
  }
  return doc;
}
}

int main()
{
  // Non-solid / zero valid solids blocked
  {
    const auto emptyDoc = makeDocument(0, 1);
    const auto decision = evaluateMeshingValidationGate(
      emptyDoc, std::nullopt, MeshGenerationMode::IndependentSolids);
    expect(decision.status == MeshingGateStatus::BlockedNoMeshableSolids,
      "document without meshable valid solids is blocked");
  }

  // Clean document with warnings only is allowed
  {
    const auto doc = makeDocument(2, 0);
    GeometryValidationReport report;
    report.revision = 3;
    report.status = GeometryValidationReportStatus::Completed;
    GeometryIssue warning;
    warning.code = "GEO_SMALL_EDGE";
    warning.severity = GeometryIssueSeverity::Warning;
    warning.targetId = "solid-valid-1/edge-1";
    report.issues.push_back(warning);

    const auto ind = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::IndependentSolids);
    const auto conf = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::ConformalMultiRegion);
    expect(ind.status == MeshingGateStatus::Allowed && ind.warningCount == 1,
      "warning-only report allows independent meshing and records warning count");
    expect(conf.status == MeshingGateStatus::Allowed && conf.warningCount == 1,
      "warning-only report allows conformal meshing");
  }

  // Fatal issue blocks both modes
  {
    const auto doc = makeDocument(2, 0);
    GeometryValidationReport report;
    report.revision = 3;
    report.status = GeometryValidationReportStatus::Completed;
    GeometryIssue fatal;
    fatal.code = "GEO_INVALID_BREP";
    fatal.severity = GeometryIssueSeverity::Fatal;
    fatal.targetId = "solid-valid-1";
    report.issues.push_back(fatal);

    expect(evaluateMeshingValidationGate(doc, report, MeshGenerationMode::IndependentSolids).status
        == MeshingGateStatus::BlockedFatalIssue,
      "fatal issue blocks independent meshing");
    expect(evaluateMeshingValidationGate(doc, report, MeshGenerationMode::ConformalMultiRegion).status
        == MeshingGateStatus::BlockedFatalIssue,
      "fatal issue blocks conformal meshing");
  }

  // One blocked invalid solid + one valid solid:
  // independent requires confirmation; conformal is blocked.
  {
    const auto doc = makeDocument(1, 1);
    GeometryValidationReport report;
    report.revision = 3;
    report.status = GeometryValidationReportStatus::Completed;
    report.solidChecks.push_back({3, "solid-valid-1", SolidBrepCheckStatus::Valid, std::nullopt});
    report.solidChecks.push_back({3, "solid-bad-1", SolidBrepCheckStatus::Invalid, std::nullopt});

    const auto ind = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::IndependentSolids);
    expect(ind.status == MeshingGateStatus::ConfirmSkipBlockedSolids
        && ind.blockedTargetIds.size() == 1
        && ind.blockedTargetIds.front() == "solid-bad-1",
      "independent mode requires explicit confirmation to skip a blocked solid");

    const auto conf = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::ConformalMultiRegion);
    expect(conf.status == MeshingGateStatus::BlockedConformalError
        && conf.blockedTargetIds.size() == 1,
      "conformal mode blocks when any participating solid has an error");
  }

  // Multi-target Error issue (e.g. GEO_SOLID_OVERLAP) blocks conformal mode,
  // but is downgraded to a non-blocking warning in independent-Solid mode.
  {
    const auto doc = makeDocument(2, 0);
    GeometryValidationReport report;
    report.revision = 3;
    report.status = GeometryValidationReportStatus::Completed;
    GeometryIssue overlap;
    overlap.code = "GEO_SOLID_OVERLAP";
    overlap.severity = GeometryIssueSeverity::Error;
    overlap.targetId = "solid-valid-1";
    overlap.targetIds = {"solid-valid-1", "solid-valid-2"};
    report.issues.push_back(overlap);

    const auto ind = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::IndependentSolids);
    expect(ind.status == MeshingGateStatus::Allowed
        && ind.blockedTargetIds.empty()
        && ind.warningCount == 1
        && ind.overlapWarningCount == 1
        && ind.overlapTargetIds.size() == 2,
      "solid overlap is allowed with warning in independent-Solid mode");

    const auto conf = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::ConformalMultiRegion);
    expect(conf.status == MeshingGateStatus::BlockedConformalError
        && conf.blockedTargetIds.size() == 2
        && conf.overlapWarningCount == 0
        && conf.overlapTargetIds.empty(),
      "solid overlap error blocks conformal mode and lists both solids");
  }

  // Mixed overlap + invalid solid in independent mode only blocks the invalid solid.
  {
    const auto doc = makeDocument(2, 1);
    GeometryValidationReport report;
    report.revision = 3;
    report.status = GeometryValidationReportStatus::Completed;
    report.solidChecks.push_back({3, "solid-valid-1", SolidBrepCheckStatus::Valid, std::nullopt});
    report.solidChecks.push_back({3, "solid-valid-2", SolidBrepCheckStatus::Valid, std::nullopt});
    report.solidChecks.push_back({3, "solid-bad-1", SolidBrepCheckStatus::Invalid, std::nullopt});
    GeometryIssue overlap;
    overlap.code = "GEO_SOLID_OVERLAP";
    overlap.severity = GeometryIssueSeverity::Error;
    overlap.targetId = "solid-valid-1";
    overlap.targetIds = {"solid-valid-1", "solid-valid-2"};
    report.issues.push_back(overlap);

    const auto ind = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::IndependentSolids);
    expect(ind.status == MeshingGateStatus::ConfirmSkipBlockedSolids
        && ind.blockedTargetIds.size() == 1
        && ind.blockedTargetIds.front() == "solid-bad-1"
        && ind.overlapWarningCount == 1
        && ind.overlapTargetIds.size() == 2,
      "mixed overlap and invalid solid in independent mode only prompts to skip the invalid solid");
  }

  // Stale report revision is ignored
  {
    const auto doc = makeDocument(1, 0);
    GeometryValidationReport staleReport;
    staleReport.revision = 2;
    staleReport.status = GeometryValidationReportStatus::Completed;
    GeometryIssue fatal;
    fatal.code = "GEO_INVALID_BREP";
    fatal.severity = GeometryIssueSeverity::Fatal;
    fatal.targetId = "solid-valid-1";
    staleReport.issues.push_back(fatal);

    expect(evaluateMeshingValidationGate(doc, staleReport, MeshGenerationMode::IndependentSolids).status
        == MeshingGateStatus::Allowed,
      "stale validation report from an older geometry revision does not block");
  }

  // Non-solid surface Part open-shell errors do not block valid Solids,
  // while open-shell errors inside a Solid still block that Solid.
  {
    auto doc = makeDocument(2, 0);
    GeometryEntity nonSolidPart;
    nonSolidPart.id = "non-solid-part";
    nonSolidPart.kind = GeometryKind::Part;
    doc.entities.push_back(nonSolidPart);

    GeometryEntity nonSolidShell;
    nonSolidShell.id = "non-solid-part/shell/1";
    nonSolidShell.parentId = "non-solid-part";
    nonSolidShell.kind = GeometryKind::Shell;
    doc.entities.push_back(nonSolidShell);

    GeometryValidationReport report;
    report.revision = 3;
    report.status = GeometryValidationReportStatus::Completed;
    GeometryIssue surfaceOpenShell;
    surfaceOpenShell.code = "GEO_OPEN_SHELL";
    surfaceOpenShell.severity = GeometryIssueSeverity::Error;
    surfaceOpenShell.targetId = "non-solid-part/shell/1";
    report.issues.push_back(surfaceOpenShell);

    const auto ind = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::IndependentSolids);
    const auto conf = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::ConformalMultiRegion);
    expect(ind.status == MeshingGateStatus::Allowed && ind.blockedTargetIds.empty(),
      "non-solid surface part errors must not block independent meshing");
    expect(conf.status == MeshingGateStatus::Allowed && conf.blockedTargetIds.empty(),
      "non-solid surface part errors must not block conformal meshing");

    GeometryEntity solidChildShell;
    solidChildShell.id = "solid-valid-1/shell/1";
    solidChildShell.parentId = "solid-valid-1";
    solidChildShell.kind = GeometryKind::Shell;
    doc.entities.push_back(solidChildShell);

    GeometryIssue solidOpenShell;
    solidOpenShell.code = "GEO_OPEN_SHELL";
    solidOpenShell.severity = GeometryIssueSeverity::Error;
    solidOpenShell.targetId = "solid-valid-1/shell/1";
    report.issues.push_back(solidOpenShell);

    const auto indWithSolidErr = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::IndependentSolids);
    const auto confWithSolidErr = evaluateMeshingValidationGate(
      doc, report, MeshGenerationMode::ConformalMultiRegion);
    expect(indWithSolidErr.status == MeshingGateStatus::ConfirmSkipBlockedSolids
        && indWithSolidErr.blockedTargetIds.size() == 1
        && indWithSolidErr.blockedTargetIds.front() == "solid-valid-1",
      "open-shell error inside a participating Solid must block that Solid in independent mode");
    expect(confWithSolidErr.status == MeshingGateStatus::BlockedConformalError
        && confWithSolidErr.blockedTargetIds.size() == 1
        && confWithSolidErr.blockedTargetIds.front() == "solid-valid-1",
      "open-shell error inside a participating Solid must block conformal mode");
  }

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
