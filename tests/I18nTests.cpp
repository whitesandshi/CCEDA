#include "ui/GeometryValidationPanel.h"
#include "ui/MeshingTaskPanel.h"
#include "ui/QualityInspectionPanel.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTranslator>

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
}

int main(int argc, char* argv[])
{
  QApplication application(argc, argv);
  if (argc < 2)
  {
    std::cerr << "Usage: cceda_i18n_tests <deploy_dir>\n";
    return EXIT_FAILURE;
  }

  const QString deployDir = QString::fromLocal8Bit(argv[1]);
  const QString deployedQm = QDir(deployDir).filePath(QStringLiteral("cceda_zh_CN.qm"));
  expect(QFileInfo::exists(deployedQm),
         "cceda_zh_CN.qm is deployed alongside the CCEDA executable");

  QTranslator missingTranslator;
  expect(!missingTranslator.load(QLocale(QLocale::English, QLocale::UnitedStates),
                                 QStringLiteral("cceda"), QStringLiteral("_"), deployDir),
         "English locale falls back cleanly when no English .qm is present");
  expect(!missingTranslator.load(QLocale(QLocale::Chinese, QLocale::China),
                                 QStringLiteral("cceda"), QStringLiteral("_"),
                                 QDir(deployDir).filePath(QStringLiteral("nonexistent"))),
         "missing translation directory falls back cleanly");

  {
    cceda::ui::MeshingTaskPanel englishPanel;
    auto* englishGenerate = englishPanel.findChild<QPushButton*>("generateMeshButton");
    expect(englishGenerate && englishGenerate->text() == QStringLiteral("Generate Mesh"),
           "without translator, UI falls back to English source text");
  }

  QTranslator zhTranslator;
  expect(zhTranslator.load(QLocale(QLocale::Chinese, QLocale::China),
                           QStringLiteral("cceda"), QStringLiteral("_"), deployDir),
         "QTranslator loads cceda_zh_CN.qm for zh_CN locale");
  application.installTranslator(&zhTranslator);

  cceda::ui::MeshingTaskPanel meshingPanel;
  auto* generate = meshingPanel.findChild<QPushButton*>("generateMeshButton");
  expect(generate && generate->text() == QStringLiteral("生成网格"),
         "MeshingTaskPanel button translates to Simplified Chinese");

  cceda::application::MeshingJobProgress progress;
  progress.stage = QStringLiteral("generating-volume");
  meshingPanel.showProgress(progress);
  auto* meshingStatus = meshingPanel.findChild<QLabel*>("meshingStatus");
  expect(meshingStatus && meshingStatus->text() == QStringLiteral("正在生成体网格"),
         "MeshingTaskPanelPresentation stage translates to Simplified Chinese");

  cceda::ui::QualityInspectionPanel qualityPanel;
  auto* qualityStatus = qualityPanel.findChild<QLabel*>("qualityInspectionStatus");
  expect(qualityStatus && qualityStatus->text() == QStringLiteral("尚无已提交的网格质量结果"),
         "QualityInspectionPanel status translates to Simplified Chinese");

  cceda::ui::GeometryValidationPanel validationPanel(nullptr);
  auto* validationStatus = validationPanel.findChild<QLabel*>("geometryValidationStatus");
  expect(validationStatus && validationStatus->text() == QStringLiteral("未加载几何"),
         "GeometryValidationPanel status translates to Simplified Chinese");

  expect(QCoreApplication::translate("cceda::ui::MainWindow", "File") == QStringLiteral("文件"),
         "MainWindow menu translates to Simplified Chinese");
  expect(QCoreApplication::translate("cceda::ui::MainWindow", "STEP ReadFile")
             == QStringLiteral("STEP 文件读取 (ReadFile)"),
         "MainWindow STEP import timing label translates to Simplified Chinese");
  expect(QCoreApplication::translate("cceda::ui::OccViewportWidget", "3D model view")
             == QStringLiteral("三维模型视图"),
         "OccViewportWidget accessible name translates to Simplified Chinese");
  expect(QObject::tr("Mesh export failed.") == QStringLiteral("网格导出失败。"),
         "QObject messages translate to Simplified Chinese");

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
