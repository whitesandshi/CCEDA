#include "MainWindow.h"

#include "application/CompositeMeshExporter.h"
#include "geometry/OccGeometryHealingService.h"
#include "geometry/OccGeometryQueryService.h"
#include "geometry/OccGeometryRepository.h"
#include "geometry/OccGeometryService.h"
#include "geometry/OccGeometrySnapshotService.h"
#include "geometry/OccGeometryValidationService.h"
#include "meshing/AbaqusInpMeshExporter.h"
#include "meshing/GmshMsh41MeshExporter.h"
#include "meshing/VtkVtuMeshExporter.h"
#include "platform/WindowsStagedFilePublisher.h"
#include "visualization/OccViewportController.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QLocale>
#include <QStandardPaths>
#include <QStringList>
#include <QTimer>
#include <QTranslator>

#include <memory>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace
{
cceda::application::MeshingRuntimeConfiguration meshingRuntimeConfiguration()
{
  return {
      QDir(QCoreApplication::applicationDirPath()).filePath("cceda_gmsh_worker.exe"),
      QString::fromWCharArray(CCEDA_GMSH_EXECUTABLE_PATH),
      QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath("CCEDA/jobs"),
      "cceda-ui-" + QCoreApplication::applicationVersion(),
      512ULL * 1024ULL * 1024ULL,
      QDir(QCoreApplication::applicationDirPath()).filePath("cceda_native_worker.exe"),
  };
}

void configureOcctResources()
{
#ifdef _WIN32
  const std::wstring root = CCEDA_OCC_RESOURCE_DIR;
  const auto setPath = [&root](const wchar_t* name, const wchar_t* relative) {
    SetEnvironmentVariableW(name, (root + L"/" + relative).c_str());
  };
  SetEnvironmentVariableW(L"CSF_LANGUAGE", L"us");
  setPath(L"CSF_SHMessage", L"SHMessage");
  setPath(L"CSF_XSMessage", L"XSMessage");
  setPath(L"CSF_STEPDefaults", L"XSTEPResource");
  setPath(L"CSF_ShadersDirectory", L"Shaders");
  setPath(L"CSF_MDTVTexturesDirectory", L"Textures");
#endif
}

void installTranslations(QApplication& application,
                         QTranslator& qtTranslator,
                         QTranslator& appTranslator)
{
  const QLocale locale = QLocale::system();
  const QString appDir = QCoreApplication::applicationDirPath();
  const QString translationsSubdir = QDir(appDir).filePath(QStringLiteral("translations"));
  const QStringList appSearchDirs{appDir, translationsSubdir};
  const QStringList qtSearchDirs{
      appDir,
      translationsSubdir,
      QLibraryInfo::path(QLibraryInfo::TranslationsPath),
  };

  for (const QString& dir : qtSearchDirs)
  {
    if (qtTranslator.load(locale, QStringLiteral("qtbase"), QStringLiteral("_"), dir))
    {
      application.installTranslator(&qtTranslator);
      break;
    }
  }
  for (const QString& dir : appSearchDirs)
  {
    if (appTranslator.load(locale, QStringLiteral("cceda"), QStringLiteral("_"), dir))
    {
      application.installTranslator(&appTranslator);
      break;
    }
  }
}
}

int main(int argc, char* argv[])
{
  configureOcctResources();
  QApplication application(argc, argv);
  application.setApplicationName("CCEDA");
  application.setApplicationVersion("0.2.0");
  application.setOrganizationName("CCEDA");
  application.setStyle("Fusion");

  QTranslator qtTranslator;
  QTranslator appTranslator;
  installTranslations(application, qtTranslator, appTranslator);

  const auto repository = std::make_shared<cceda::geometry::OccGeometryRepository>();
  const auto geometryService = std::make_shared<cceda::geometry::OccGeometryService>(repository);
  const auto snapshotService =
      std::make_shared<cceda::geometry::OccGeometrySnapshotService>(repository);
  const auto validationService =
      std::make_shared<cceda::geometry::OccGeometryValidationService>(repository);
  const auto queryService =
      std::make_shared<cceda::geometry::OccGeometryQueryService>(repository);
  const auto healingService =
      std::make_shared<cceda::geometry::OccGeometryHealingService>(repository);
  const auto viewportController =
      std::make_shared<cceda::visualization::OccViewportController>(repository);
  const auto meshExporter =
      std::make_shared<cceda::application::CompositeMeshExporter>(
          std::vector<std::shared_ptr<cceda::application::IMeshExporter>>{
              std::make_shared<cceda::meshing::GmshMsh41MeshExporter>(),
              std::make_shared<cceda::meshing::VtkVtuMeshExporter>(),
              std::make_shared<cceda::meshing::AbaqusInpMeshExporter>(),
          });
  const auto filePublisher =
      std::make_shared<cceda::platform::WindowsStagedFilePublisher>();

  cceda::ui::MainWindow window(geometryService, geometryService, snapshotService, validationService,
                               queryService,
                               viewportController,
                               meshingRuntimeConfiguration(), meshExporter,
                               filePublisher, healingService);
  window.show();

  if (argc > 1)
  {
    const QString path = application.arguments().at(1);
    QTimer::singleShot(0, &window, [&window, path] {
      if (QFileInfo(path).suffix().compare("cceda", Qt::CaseInsensitive) == 0) { window.openProjectPath(path); }
      else { window.openStepPath(path); }
    });
  }
  return application.exec();
}
