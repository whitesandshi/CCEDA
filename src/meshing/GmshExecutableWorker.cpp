#include "meshing/GmshWorkerInternal.h"

#include <gmsh.h>

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <exception>
#include <memory>

int main(int argc, char* argv[])
{
  namespace worker = cceda::meshing::worker;

  QCoreApplication application(argc, argv);
  QCoreApplication::setApplicationName("cceda_gmsh_worker");
  QCoreApplication::setApplicationVersion("0.2-sdk");

  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addVersionOption();
  const QCommandLineOption workspaceOption("workspace", "Absolute job workspace.", "path");
  const QCommandLineOption gmshOption(
    "gmsh", "Optional legacy Gmsh executable path (unused by SDK worker).", "path");
  parser.addOption(workspaceOption);
  parser.addOption(gmshOption);
  parser.process(application);

  const QString workspace = QDir::cleanPath(parser.value(workspaceOption));
  if (!QDir::isAbsolutePath(workspace) || !QFileInfo(workspace).isDir())
  {
    return worker::fail({}, "MESH_INPUT_INVALID", "initializing",
      "--workspace must name an existing absolute directory");
  }

  std::unique_ptr<worker::GmshSdkSession> gmshSession;
  try
  {
    gmshSession = std::make_unique<worker::GmshSdkSession>();
  }
  catch (const std::exception& ex)
  {
    return worker::fail({}, "MESH_WORKER_LOST", "initializing",
      QString("Cannot initialize Gmsh SDK: %1")
        .arg(QString::fromUtf8(ex.what() ? ex.what() : "unknown error")));
  }
  catch (...)
  {
    return worker::fail({}, "MESH_WORKER_LOST", "initializing",
      "Cannot initialize Gmsh SDK");
  }

  const QString backendVersion = QStringLiteral(GMSH_API_VERSION);
  worker::sendMessage("hello", {}, QJsonObject{
    {"workerVersion", QCoreApplication::applicationVersion()},
    {"buildId", "gmsh-sdk-adapter"},
    {"backendId", "gmsh"},
    {"backendVersion", backendVersion},
    {"capabilities", QJsonObject{
      {"dimensions", QJsonArray{3}},
      {"elementTypes", QJsonArray{"Triangle3", "Tetrahedron4"}},
      {"modes", QJsonArray{"independent-solids", "conformal-multi-region"}},
      {"optimization", true},
      {"quality", true},
    }},
  });

  worker::ControlChannel controlChannel;
  const worker::ControlReadResult helloAckRead = controlChannel.readBlocking();
  if (helloAckRead.status != worker::ControlReadStatus::Message)
  {
    return worker::fail({}, "MESH_PROTOCOL_INCOMPATIBLE", "initializing",
      helloAckRead.error.isEmpty() ? "Missing helloAck" : helloAckRead.error);
  }
  const QJsonObject helloAck = helloAckRead.message;
  const QString jobId = helloAck.value("jobId").toString();
  const QJsonObject ackProtocol = helloAck.value("protocol").toObject();
  const QString acknowledgedWorkspace =
    QDir::cleanPath(helloAck.value("payload").toObject().value("workspace").toString());
  if (helloAck.value("type").toString() != "helloAck"
    || ackProtocol.value("major").toInt(-1) != worker::ProtocolMajor
    || jobId.isEmpty()
    || acknowledgedWorkspace.compare(workspace, Qt::CaseInsensitive) != 0)
  {
    return worker::fail(jobId, "MESH_PROTOCOL_INCOMPATIBLE", "initializing",
      "helloAck does not match Worker protocol or workspace");
  }

  worker::JobTelemetry telemetry;
  worker::sendProgress(jobId, "initializing", 5, telemetry);
  QString error;
  const auto request = worker::readJsonFile(QDir(workspace).filePath("request.json"), error);
  if (!request)
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "initializing", error);
  }
  const QJsonObject requestObject = *request;
  const QString jobKind = requestObject.value("jobKind").toString("generate");
  if (jobKind == "optimize")
  {
    return worker::runOptimizationJob(
      jobId, workspace, requestObject, backendVersion, controlChannel, telemetry);
  }
  return worker::runGenerationJob(
    jobId, workspace, requestObject, backendVersion, controlChannel, telemetry);
}
