#include "ui/QualityInspectionPanel.h"

#include <QApplication>
#include <QAbstractItemModel>
#include <QCheckBox>
#include <QComboBox>
#include <QHeaderView>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QTableView>
#include <QTableWidget>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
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
}

int main(int argc, char* argv[])
{
  QApplication application(argc, argv);
  cceda::ui::QualityInspectionPanel panel;

  auto* status = panel.findChild<QLabel*>("qualityInspectionStatus");
  auto* summaries = panel.findChild<QTableView*>("qualitySummaryTable");
  auto* issues = panel.findChild<QTableView*>("qualityIssueTable");
  auto* details = panel.findChild<QTableWidget*>("qualityIssueDetailsTable");
  auto* issueOnly = panel.findChild<QCheckBox*>("qualityIssueOnlyDisplayCheckBox");
  auto* previousIssue = panel.findChild<QPushButton*>("previousQualityIssue");
  auto* nextIssue = panel.findChild<QPushButton*>("nextQualityIssue");
  expect(status && summaries && issues && details && issueOnly && previousIssue && nextIssue,
    "quality inspection exposes status, summary, issue, detail, and issue-only views");
  if (!status || !summaries || !issues || !details || !issueOnly || !previousIssue || !nextIssue)
  {
    return EXIT_FAILURE;
  }
  expect(summaries->model()->rowCount() == 0 && issues->model()->rowCount() == 0,
    "quality inspection starts empty");
  expect(!issueOnly->isEnabled() && !issueOnly->isChecked(),
    "issue-only display starts disabled and clear");
  expect(!previousIssue->isEnabled() && !nextIssue->isEnabled(),
    "issue navigation starts disabled");
  expect(issues->horizontalHeader()->sectionResizeMode(0) == QHeaderView::Interactive
      && issues->horizontalHeader()->sectionResizeMode(1) == QHeaderView::Interactive,
    "quality issue table uses Interactive resize mode to prevent UI freezes on large tables");

  auto quality = std::make_shared<cceda::application::AcceptedMeshQuality>();
  quality->meshRevision = 7;
  quality->sourceGeometryRevision = 3;
  quality->metricVersion = QStringLiteral("cceda.mesh-quality/0.1");
  quality->validForCommit = true;
  quality->triangleCount = 12;
  quality->tetrahedronCount = 4;
  quality->numericSummaries.push_back({
    cceda::mesh_quality::MeshQualityMetric::TriangleArea,
    12,
    0.25,
    4.0,
    1.5,
  });
  quality->booleanSummary = {
    cceda::mesh_quality::MeshQualityMetric::TriangleNormalConsistent,
    12,
    2,
  };
  quality->issues.push_back({
    cceda::mesh_quality::MeshQualityIssueCode::InconsistentTriangleOrientation,
    42,
  });
  quality->issues.push_back({
    cceda::mesh_quality::MeshQualityIssueCode::InvertedTetrahedron,
    84,
  });
  cceda::mesh_quality::MeshQualityElementDetail detail;
  detail.elementId = 42;
  detail.elementType = cceda::domain::MeshElementType::Triangle3;
  detail.nodeIds = {10, 20, 30, 0};
  detail.nodeCount = 3;
  detail.regionId = 5;
  detail.geometryId = "solid-1/face-2";
  detail.triangleQuality = cceda::mesh_quality::TriangleQuality{
    42, 0.75, 1.5, 30.0, 120.0, false};
  quality->issueElementDetails.emplace(42, std::move(detail));
  cceda::mesh_quality::MeshQualityElementDetail tetrahedronDetail;
  tetrahedronDetail.elementId = 84;
  tetrahedronDetail.elementType = cceda::domain::MeshElementType::Tetrahedron4;
  tetrahedronDetail.nodeIds = {10, 20, 30, 40};
  tetrahedronDetail.nodeCount = 4;
  tetrahedronDetail.regionId = 6;
  tetrahedronDetail.geometryId = "solid-2";
  tetrahedronDetail.tetrahedronQuality = cceda::mesh_quality::TetrahedronQuality{
    84, 0.125, 1.2, 65.0, 0.8};
  quality->issueElementDetails.emplace(84, std::move(tetrahedronDetail));

  panel.showQuality(quality);
  expect(status->text().contains("7") && status->text().contains("3")
      && status->text().contains("accepted", Qt::CaseInsensitive),
    "quality status identifies the committed mesh and geometry revisions");
  expect(summaries->model()->rowCount() == 2,
    "numeric and boolean quality summaries are both exposed");
  expect(summaries->model()->index(0, 0).data().toString()
      == "triangle.area.mm2",
    "summary rows expose stable metric identifiers");
  expect(summaries->model()->index(0, 1).data().toULongLong() == 12
      && summaries->model()->index(0, 2).data().toDouble() == 0.25
      && summaries->model()->index(0, 4).data().toDouble() == 4.0,
    "numeric summary cells preserve typed values");
  expect(summaries->model()->index(1, 5).data().toULongLong() == 2,
    "boolean summary exposes failed element count");
  expect(issues->model()->rowCount() == 2
      && issues->model()->index(0, 1).data().toULongLong() == 42
      && issues->model()->index(0, 2).data().toString()
        == "inconsistent-triangle-orientation",
    "issue rows preserve exact element IDs and stable issue codes");
  expect(!issues->isHidden(),
    "the issue table remains visible when accepted issues exist");
  expect(!issueOnly->isEnabled() && !issueOnly->isChecked(),
    "issue-only display waits for the matching mesh presentation");
  panel.setIssueOnlyDisplayAvailable(true);
  expect(issueOnly->isEnabled() && !issueOnly->isChecked(),
    "a matching mesh presentation enables the issue-only display control");

  std::optional<cceda::domain::MeshRevision> selectedMeshRevision;
  std::optional<cceda::domain::MeshElementId> selectedElementId;
  QObject::connect(&panel,
    &cceda::ui::QualityInspectionPanel::issueElementSelected,
    &panel,
    [&](cceda::domain::MeshRevision meshRevision,
        cceda::domain::MeshElementId elementId) {
      selectedMeshRevision = meshRevision;
      selectedElementId = elementId;
    });
  std::optional<cceda::domain::MeshRevision> issueOnlyMeshRevision;
  std::optional<bool> issueOnlyEnabled;
  QObject::connect(&panel,
    &cceda::ui::QualityInspectionPanel::issueOnlyDisplayChanged,
    &panel,
    [&](cceda::domain::MeshRevision meshRevision, bool enabled) {
      issueOnlyMeshRevision = meshRevision;
      issueOnlyEnabled = enabled;
    });
  issueOnly->setChecked(true);
  expect(issueOnlyMeshRevision == 7 && issueOnlyEnabled == true,
    "issue-only display changes publish the accepted mesh revision");
  expect(!previousIssue->isEnabled() && nextIssue->isEnabled(),
    "navigation starts at the first issue when no row is selected");
  nextIssue->click();
  expect(selectedMeshRevision == 7 && selectedElementId == 42,
    "selecting an issue publishes its accepted mesh revision and exact element ID");
  expect(!details->isHidden() && details->rowCount() == 10,
    "selecting an issue exposes metadata and every applicable triangle metric");
  expect(details->item(0, 1)->text() == "42"
      && details->item(1, 1)->text() == "Triangle3"
      && details->item(2, 1)->text() == "10, 20, 30"
      && details->item(4, 1)->text() == "solid-1/face-2",
    "selected issue details preserve identity, type, nodes, and geometry association");
  expect(details->item(9, 0)->text() == "triangle.normal-consistent"
      && details->item(9, 1)->text() == "No",
    "selected issue details expose stable metric IDs and typed values");
  issues->setCurrentIndex(issues->model()->index(1, 0));
  expect(previousIssue->isEnabled() && !nextIssue->isEnabled(),
    "direct selection synchronizes navigation at the last row");
  expect(details->rowCount() == 9
      && details->item(1, 1)->text() == "Tetrahedron4"
      && details->item(2, 1)->text() == "10, 20, 30, 40"
      && details->item(8, 0)->text() == "tetrahedron.scaled-jacobian"
      && details->item(8, 1)->text() == "0.8",
    "tetrahedron selection exposes its four nodes and all applicable metrics");
  previousIssue->click();
  expect(selectedMeshRevision == 7 && selectedElementId == 42
      && !previousIssue->isEnabled() && nextIssue->isEnabled(),
    "previous selects the exact issue and stops at the first row");
  nextIssue->click();
  expect(selectedElementId == 84 && !nextIssue->isEnabled(),
    "next selects the adjacent issue and stops at the last row");

  auto replacement = std::make_shared<cceda::application::AcceptedMeshQuality>(*quality);
  replacement->meshRevision = 8;
  panel.showQuality(replacement);
  expect(!previousIssue->isEnabled() && nextIssue->isEnabled(),
    "replacing an issue list resets navigation");
  nextIssue->click();
  expect(selectedMeshRevision == 8 && selectedElementId == 42,
    "navigation uses the replacement mesh revision");

  auto cleanQuality =
    std::make_shared<cceda::application::AcceptedMeshQuality>(*quality);
  cleanQuality->issues.clear();
  panel.showQuality(cleanQuality);
  expect(issues->isHidden(),
    "an empty issue table does not consume quality summary space");
  expect(!issueOnly->isEnabled() && !issueOnly->isChecked(),
    "replacing quality without issues disables and clears issue-only display");
  expect(!previousIssue->isEnabled() && !nextIssue->isEnabled(),
    "an empty replacement disables navigation");

  panel.clearQuality();
  auto* metric = panel.findChild<QComboBox*>("qualityColorMetric");
  auto* preset = panel.findChild<QComboBox*>("qualityColorPreset");
  auto* warning = panel.findChild<QLineEdit*>("qualityWarningBoundary");
  auto* critical = panel.findChild<QLineEdit*>("qualityCriticalBoundary");
  auto* apply = panel.findChild<QPushButton*>("applyQualityColors");
  auto* legend = panel.findChild<QLabel*>("qualityColorLegend");
  auto* thresholdSummary = panel.findChild<QLabel*>("qualityThresholdSummary");
  auto* optimizeButton = panel.findChild<QPushButton*>("qualityOptimizeMeshButton");
  expect(metric && preset && warning && critical && apply && legend
      && thresholdSummary && optimizeButton,
    "color controls and threshold summary exist");
  if (!metric || !preset || !warning || !critical || !apply || !legend
      || !thresholdSummary || !optimizeButton)
  {
    return EXIT_FAILURE;
  }
  expect(preset->findData("surface-balanced/1") >= 0
      && preset->findData("volume-balanced/1") >= 0
      && preset->findData("volume-strict/1") >= 0,
    "approved surface and volume presets are available in the quality panel");
  expect(!apply->isEnabled(), "empty quality cannot request colors");

  // Default preset activation & dual-layer violation counts on a volume mesh with 0 validity issues
  {
    auto qualityWithMetrics = std::make_shared<cceda::application::AcceptedMeshQuality>(*cleanQuality);
    auto cachedReport = std::make_shared<cceda::mesh_quality::MeshQualityReport>();
    cachedReport->meshRevision = 7;
    cachedReport->sourceGeometryRevision = 3;
    cachedReport->tetrahedra.push_back({1, 1.0, 1.5, 45.0, 0.8});
    cachedReport->tetrahedra.push_back({2, 1.0, 4.0, 12.0, 0.2});
    cachedReport->tetrahedra.push_back({3, 1.0, 10.0, 3.0, 0.05});
    qualityWithMetrics->elementMetrics = cachedReport;

    panel.showQuality(qualityWithMetrics);
    panel.setColoringAvailable(true);
    expect(preset->currentData().toString() == "volume-balanced/1"
        && metric->currentData().toInt()
          == static_cast<int>(cceda::mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian)
        && warning->text() == "0.3" && critical->text() == "0.1"
        && apply->isEnabled(),
      "volume mesh defaults to volume-balanced/1 and tetrahedron.scaled-jacobian");
    expect(!thresholdSummary->isHidden()
        && thresholdSummary->text().contains("1 warning")
        && thresholdSummary->text().contains("1 critical"),
      "threshold summary exposes warning and critical element counts even with 0 geometric validity issues");
    expect(!optimizeButton->isHidden() && optimizeButton->isEnabled(),
      "critical tetrahedra surface the Optimize Mesh shortcut in the Quality panel");

    int optimizeClicks = 0;
    QObject::connect(&panel, &cceda::ui::QualityInspectionPanel::optimizeMeshRequested,
      &panel, [&] { ++optimizeClicks; });
    optimizeButton->click();
    expect(optimizeClicks == 1, "Optimize Mesh shortcut emits optimizeMeshRequested");

    // Surface-only mesh defaults to surface-balanced/1 + triangle.aspect-ratio
    auto surfaceOnly = std::make_shared<cceda::application::AcceptedMeshQuality>(*cleanQuality);
    surfaceOnly->tetrahedronCount = 0;
    auto surfaceReport = std::make_shared<cceda::mesh_quality::MeshQualityReport>();
    surfaceReport->triangles.push_back({1, 1.0, 1.2, 55.0, 65.0, true});
    surfaceOnly->elementMetrics = surfaceReport;
    panel.showQuality(surfaceOnly);
    panel.setColoringAvailable(true);
    expect(preset->currentData().toString() == "surface-balanced/1"
        && metric->currentData().toInt()
          == static_cast<int>(cceda::mesh_quality::MeshQualityMetric::TriangleAspectRatio)
        && warning->text() == "2" && critical->text() == "4"
        && optimizeButton->isHidden(),
      "surface-only mesh defaults to surface-balanced/1 without Optimize Mesh shortcut");
  }

  panel.showQuality(cleanQuality);
  panel.setColoringAvailable(true);
  metric->setCurrentIndex(3);
  expect(!apply->isEnabled(), "numeric coloring requires explicit thresholds");
  warning->setText("20");
  critical->setText("10");
  expect(apply->isEnabled() && panel.coloringRequest().has_value(), "ordered thresholds enable coloring");
  preset->setCurrentIndex(preset->findData("surface-balanced/1"));
  metric->setCurrentIndex(3);
  expect(warning->text() == "30" && critical->text() == "20"
      && apply->isEnabled(),
    "selecting an approved preset fills the selected metric thresholds");
  cceda::domain::MeshRevision coloringRevision = 0;
  QObject::connect(&panel, &cceda::ui::QualityInspectionPanel::coloringRequested,
    &panel, [&](auto revision) { coloringRevision = revision; });
  apply->click();
  expect(coloringRevision == 7, "color request carries accepted revision");
  panel.showAppliedColoring(true);
  expect(legend->text().contains("20") && legend->text().contains("Green"), "applied legend includes boundaries and color meaning");
  panel.setColoringAvailable(false);
  expect(!apply->isEnabled() && !metric->isEnabled(), "busy preparation freezes controls");
  panel.setColoringAvailable(true);
  critical->setText("30");
  expect(!apply->isEnabled(), "reversed boundaries block requests");
  critical->setText("nan");
  expect(!apply->isEnabled(), "non-finite boundaries block requests");
  metric->setCurrentIndex(2);
  warning->setText("2");
  critical->setText("5");
  expect(apply->isEnabled(), "lower-is-better boundaries are accepted");
  metric->setCurrentIndex(5);
  expect(apply->isEnabled() && !warning->isEnabled(), "boolean coloring requires no numeric boundary");
  metric->setCurrentIndex(6);
  expect(apply->isEnabled() && !warning->isEnabled() && !preset->isEnabled()
      && panel.coloringRequest().has_value(),
    "signed-volume positive-required coloring needs no numeric boundary and disables surface presets");
  metric->setCurrentIndex(9);
  expect(!apply->isEnabled() && warning->isEnabled() && preset->isEnabled(),
    "scaled-jacobian volume coloring enables volume presets and requires thresholds when custom");
  preset->setCurrentIndex(preset->findData("volume-balanced/1"));
  expect(warning->text() == "0.3" && critical->text() == "0.1"
      && apply->isEnabled() && panel.coloringRequest().has_value(),
    "selecting volume-balanced/1 fills scaled-jacobian thresholds and enables coloring");
  warning->setText("0.4");
  critical->setText("0.15");
  expect(preset->currentIndex() == 0 && apply->isEnabled() && panel.coloringRequest().has_value(),
    "editing volume boundaries switches back to custom thresholds and enables coloring");
  {
    const auto captured = panel.coloringSelection();
    expect(captured.metric == cceda::mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian
        && captured.presetId.empty()
        && captured.customThresholds.has_value()
        && captured.customThresholds->warningBoundary == 0.4
        && captured.customThresholds->criticalBoundary == 0.15,
      "coloringSelection captures active custom metric and thresholds");
    cceda::mesh_quality::MeshQualityColoringSelection presetSelection;
    presetSelection.metric = cceda::mesh_quality::MeshQualityMetric::TriangleMinimumAngle;
    presetSelection.presetId = "surface-strict/1";
    panel.applyColoringSelection(presetSelection);
    expect(panel.coloringSelection() == presetSelection
        && warning->text() == "40" && critical->text() == "30",
      "applyColoringSelection restores approved preset selection and threshold fields");
    panel.applyColoringSelection(captured);
    expect(panel.coloringSelection() == captured,
      "applyColoringSelection restores custom numeric thresholds");
  }
  auto* mismatch = panel.findChild<QLabel*>("qualitySettingsMismatch");
  expect(mismatch && mismatch->isHidden(), "settings mismatch banner starts hidden");
  panel.setSettingsMismatch(true);
  expect(mismatch && !mismatch->isHidden(), "settings mismatch banner shows when flagged on a ready report");
  panel.setSettingsMismatch(false);
  expect(mismatch && mismatch->isHidden(), "settings mismatch banner hides when cleared");
  metric->setCurrentIndex(0);
  expect(apply->isEnabled() && !panel.coloringRequest(), "uniform display can be restored");
  panel.clearQuality();
  expect(!apply->isEnabled() && legend->text().isEmpty(), "clearing geometry clears coloring state");
  expect(summaries->model()->rowCount() == 0 && issues->model()->rowCount() == 0,
    "clearing quality removes stale inspection data");
  expect(details->isHidden() && details->rowCount() == 0,
    "clearing quality removes the selected issue detail view");
  expect(!issueOnly->isEnabled() && !issueOnly->isChecked(),
    "clearing quality leaves issue-only display disabled and clear");

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
