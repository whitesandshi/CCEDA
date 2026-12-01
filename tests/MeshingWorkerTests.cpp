#include "geometry/OccGeometryRepository.h"
#include "geometry/OccGeometryService.h"
#include "geometry/OccGeometrySnapshotService.h"
#include "meshing/GmshExecutableJobWorkspace.h"
#include "meshing/MeshBinaryCodec.h"
#include "meshing/MeshQualityJson.h"

#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <STEPControl_Writer.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_FormatVersion.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <gp_Pnt.hxx>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace {

class TestWorkspace
{
public:
    TestWorkspace()
        : path_(QDir::current().filePath(
            QString("cceda-worker-test-%1").arg(QCoreApplication::applicationPid())))
        , valid_(QDir().mkpath(path_))
    {
    }

    ~TestWorkspace()
    {
        if (valid_) {
            QDir(path_).removeRecursively();
        }
    }

    [[nodiscard]] bool isValid() const { return valid_; }
    [[nodiscard]] const QString& path() const { return path_; }

private:
    QString path_;
    bool valid_ = false;
};

bool expect(bool condition, const QString& message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message.toStdString() << '\n';
    }
    return condition;
}

QString sha256(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return hash.addData(&file) ? QString::fromLatin1(hash.result().toHex()) : QString{};
}

QJsonObject parseMessage(const QByteArray& line)
{
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(line, &error);
    return error.error == QJsonParseError::NoError && document.isObject()
        ? document.object()
        : QJsonObject{};
}

bool writeTwoSolidStep(const QString& path, double secondBoxX)
{
    BRep_Builder builder;
    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    builder.Add(compound, BRepPrimAPI_MakeBox(
        gp_Pnt(0.0, 0.0, 0.0), 1.0, 1.0, 1.0).Solid());
    builder.Add(compound, BRepPrimAPI_MakeBox(
        gp_Pnt(secondBoxX, 0.0, 0.0), 1.0, 1.0, 1.0).Solid());
    STEPControl_Writer writer;
    const QByteArray nativePath = QFile::encodeName(path);
    return writer.Transfer(compound, STEPControl_AsIs) == IFSelect_RetDone
        && writer.Write(nativePath.constData()) == IFSelect_RetDone;
}

bool writeRequest(
    const QString& workspace,
    const QString& sourceStep,
    cceda::domain::MeshingResourceLimits resourceLimits = {
        120'000, 2ULL * 1024ULL * 1024ULL * 1024ULL},
    cceda::domain::MeshGenerationMode mode =
        cceda::domain::MeshGenerationMode::IndependentSolids)
{
    const auto repository =
        std::make_shared<cceda::geometry::OccGeometryRepository>();
    cceda::geometry::OccGeometryService geometryService(repository);
    cceda::geometry::OccGeometrySnapshotService snapshotService(repository);
    const auto imported = geometryService.importStep(
        std::filesystem::path(sourceStep.toStdWString()));
    if (!imported.success) {
        std::cerr << "Cannot import Worker STEP fixture\n";
        return false;
    }

    QTemporaryDir snapshotRoot(QDir::current().filePath(
        "cceda-worker-source-snapshot-XXXXXX"));
    if (!snapshotRoot.isValid()) {
        std::cerr << "Cannot create Worker source snapshot directory\n";
        return false;
    }
    const auto snapshot = snapshotService.createSnapshot({
        imported.document.revision,
        std::filesystem::path(snapshotRoot.path().toStdWString()) / "geometry",
        32ULL * 1024ULL * 1024ULL,
        mode,
    });
    if (!snapshot.succeeded()) {
        std::cerr << "Cannot create Worker geometry snapshot: "
                  << snapshot.detail << '\n';
        return false;
    }
    const auto& value = *snapshot.snapshot;
    const auto prepared = cceda::meshing::prepareGmshSnapshotJobWorkspace({
        workspace,
        QString::fromStdWString(value.geometryPath.wstring()),
        QString::fromStdWString(value.geometryMapPath.wstring()),
        QString::fromStdString(value.geometrySha256),
        QString::fromStdString(value.geometryMapSha256),
        "worker-test-job",
        value.sourceGeometryRevision,
        {0.0, 0.0, 24, true, 2,
          cceda::domain::MeshGenerationAlgorithm::Hxt},
        resourceLimits,
        32ULL * 1024ULL * 1024ULL,
        mode,
    });
    if (!prepared.succeeded()) {
        std::cerr << "Cannot seal Worker geometry snapshot: "
                  << prepared.detail.toStdString() << '\n';
    }
    return prepared.succeeded();
}

bool rejectsTinyWorkingSetLimit(
    const QString& workerPath,
    const QString& gmshPath,
    const QString& sourceStep)
{
    QTemporaryDir workspace(QDir::current().filePath(
        "cceda-worker-resource-limit-XXXXXX"));
    if (!workspace.isValid()
        || !writeRequest(workspace.path(), sourceStep, {0, 1})) {
        return false;
    }

    const QJsonObject ack{
        {"type", "helloAck"},
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"messageId", "resource-limit-main"},
        {"jobId", "worker-test-job"},
        {"timestampUtc", "2026-07-26T00:00:00.000Z"},
        {"payload", QJsonObject{
            {"workspace", QDir::cleanPath(workspace.path())},
            {"mainBuildId", "worker-test"},
        }},
    };
    const QDir root(workspace.path());
    const QString inputPath = root.filePath("resource-limit-input.ndjson");
    const QString outputPath = root.filePath("resource-limit-output.ndjson");
    QFile input(inputPath);
    const QByteArray ackLine =
        QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n';
    if (!input.open(QIODevice::WriteOnly)
        || input.write(ackLine) != ackLine.size()) {
        return false;
    }
    input.close();

    QProcess worker;
    worker.setStandardInputFile(inputPath);
    worker.setStandardOutputFile(outputPath);
    worker.start(workerPath,
        {"--workspace", workspace.path(), "--gmsh", gmshPath});
    if (!worker.waitForStarted(5000) || !worker.waitForFinished(10000)) {
        worker.kill();
        worker.waitForFinished(5000);
        return false;
    }

    QFile output(outputPath);
    if (!output.open(QIODevice::ReadOnly)) {
        return false;
    }
    bool resourceLimitReported = false;
    while (!output.atEnd()) {
        const QJsonObject message = parseMessage(output.readLine());
        resourceLimitReported = resourceLimitReported
            || (message.value("type").toString() == "error"
                && message.value("payload").toObject().value("code").toString()
                    == "MESH_RESOURCE_LIMIT");
    }
    const bool passed = worker.exitCode() != 0 && resourceLimitReported
        && !QFileInfo::exists(root.filePath("output/result.json"))
        && !QFileInfo::exists(root.filePath("output/result.meshbin"))
        && !QFileInfo::exists(root.filePath("output/gmsh-intermediate.msh"));
    if (!passed) {
        output.seek(0);
        std::cerr << "Resource-limit Worker exit=" << worker.exitCode()
                  << " reported=" << resourceLimitReported
                  << " result="
                  << QFileInfo::exists(root.filePath("output/result.json"))
                  << " meshbin="
                  << QFileInfo::exists(root.filePath("output/result.meshbin"))
                  << " msh="
                  << QFileInfo::exists(root.filePath("output/gmsh-intermediate.msh"))
                  << " messages=" << output.readAll().toStdString() << '\n';
    }
    return passed;
}

bool hasSharedInterface(const cceda::domain::MeshModel& mesh)
{
    using namespace cceda::domain;
    using Facet = std::array<MeshNodeId, 3>;
    std::set<MeshNodeId> interfaceNodes;
    for (const MeshNode& node : mesh.nodes) {
        if (std::abs(node.x - 1.0) < 1e-8) {
            interfaceNodes.insert(node.id);
        }
    }

    std::map<MeshRegionId, std::set<Facet>> volumeFacets;
    std::set<Facet> surfaceFacets;
    for (const MeshElement& element : mesh.elements) {
        const auto& nodes = element.nodeIds;
        for (std::size_t omitted = 0; omitted < nodes.size(); ++omitted) {
            if (element.type == MeshElementType::Triangle3 && omitted != 3) {
                continue;
            }
            Facet facet{nodes[(omitted + 1) % 4], nodes[(omitted + 2) % 4],
                nodes[(omitted + 3) % 4]};
            if (!std::all_of(facet.begin(), facet.end(),
                    [&](MeshNodeId id) { return interfaceNodes.count(id) != 0; })) {
                continue;
            }
            std::sort(facet.begin(), facet.end());
            auto& facets = element.type == MeshElementType::Triangle3
                ? surfaceFacets : volumeFacets[element.regionId];
            if (!facets.insert(facet).second) {
                return false;
            }
        }
    }
    return volumeFacets.size() == 2 && !surfaceFacets.empty()
        && std::all_of(volumeFacets.begin(), volumeFacets.end(),
            [&](const auto& region) { return region.second == surfaceFacets; });
}

bool multiRegionWorkerPublishesEverySolid(
    const QString& workerPath,
    const QString& gmshPath,
    cceda::domain::MeshGenerationMode mode =
        cceda::domain::MeshGenerationMode::IndependentSolids)
{
    QTemporaryDir source(QDir::current().filePath(
        "cceda-worker-multi-source-XXXXXX"));
    QTemporaryDir workspace(QDir::current().filePath(
        "cceda-worker-multi-job-XXXXXX"));
    const QString stepPath = QDir(source.path()).filePath("two-solids.step");
    const bool conformal =
        mode == cceda::domain::MeshGenerationMode::ConformalMultiRegion;
    if (!source.isValid() || !workspace.isValid()
        || !writeTwoSolidStep(stepPath, conformal ? 1.0 : 3.0)
        || !writeRequest(workspace.path(), stepPath, {}, mode)) {
        return false;
    }

    const QJsonObject ack{
        {"type", "helloAck"},
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"messageId", "multi-region-main"},
        {"jobId", "worker-test-job"},
        {"timestampUtc", "2026-07-29T00:00:00.000Z"},
        {"payload", QJsonObject{
            {"workspace", QDir::cleanPath(workspace.path())},
            {"mainBuildId", "worker-test"},
        }},
    };
    const QDir root(workspace.path());
    const QString inputPath = root.filePath("multi-region-input.ndjson");
    const QString outputPath = root.filePath("multi-region-output.ndjson");
    const QString errorPath = root.filePath("multi-region-error.log");
    QFile input(inputPath);
    const QByteArray ackLine =
        QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n';
    if (!input.open(QIODevice::WriteOnly)
        || input.write(ackLine) != ackLine.size()) {
        return false;
    }
    input.close();

    QProcess worker;
    worker.setStandardInputFile(inputPath);
    worker.setStandardOutputFile(outputPath);
    worker.setStandardErrorFile(errorPath);
    worker.start(workerPath,
        {"--workspace", workspace.path(), "--gmsh", gmshPath});
    if (!worker.waitForStarted(5000) || !worker.waitForFinished(30000)
        || worker.exitStatus() != QProcess::NormalExit
        || worker.exitCode() != 0) {
        worker.kill();
        worker.waitForFinished(5000);
        QFile output(outputPath);
        output.open(QIODevice::ReadOnly);
        std::cerr << "Multi-region Worker failed: "
                  << output.readAll().toStdString() << '\n';
        return false;
    }

    QFile mapResult(root.filePath("output/geometry-map-result.json"));
    if (!mapResult.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonObject mapResultObj =
        QJsonDocument::fromJson(mapResult.readAll()).object();
    const QJsonArray mappedRegions = mapResultObj.value("regions").toArray();
    const QJsonArray mappedFaces = mapResultObj.value("faces").toArray();
    QHash<quint64, QString> expectedSolids;
    for (const QJsonValue& value : mappedRegions) {
        const QJsonObject region = value.toObject();
        const auto regionId = static_cast<quint64>(
            region.value("regionId").toInteger());
        const QString solidId =
            region.value("sourceSolidGeometryId").toString();
        if (regionId == 0 || solidId.isEmpty()
            || region.value("gmshVolumeEntityTags").toArray().isEmpty()
            || expectedSolids.contains(regionId)) {
            return false;
        }
        expectedSolids.insert(regionId, solidId);
    }
    QHash<quint64, std::set<std::string>> expectedFacesByRegion;
    std::set<std::string> sharedInterfaceFaces;
    for (const QJsonValue& value : mappedFaces) {
        const QJsonObject face = value.toObject();
        const std::string faceId =
            face.value("sourceFaceGeometryId").toString().toStdString();
        const QJsonArray faceRegions = face.value("regionIds").toArray();
        if (faceId.empty() || faceRegions.isEmpty()) {
            return false;
        }
        if (faceRegions.size() >= 2) {
            sharedInterfaceFaces.insert(faceId);
        }
        for (const QJsonValue& rVal : faceRegions) {
            expectedFacesByRegion[static_cast<quint64>(rVal.toInteger())].insert(faceId);
        }
    }

    QFile meshBinary(root.filePath("output/result.meshbin"));
    if (mappedRegions.size() != 2 || mappedFaces.isEmpty()
        || !meshBinary.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray bytes = meshBinary.readAll();
    const auto* begin = reinterpret_cast<const std::uint8_t*>(bytes.constData());
    const auto decoded = cceda::meshing::readMeshBinary(
        std::vector<std::uint8_t>(begin, begin + bytes.size()),
        cceda::domain::MeshValidationMode::WorkerArtifact);
    if (!decoded.succeeded()) {
        return false;
    }
    std::set<std::string> observedTriangleFaces;
    std::set<std::string> observedInterfaceTriangleFaces;
    if (conformal) {
        std::set<cceda::domain::MeshNodeId> interfaceNodes;
        for (const auto& node : decoded.mesh->nodes) {
            if (std::abs(node.x - 1.0) < 1e-8) {
                interfaceNodes.insert(node.id);
            }
        }
        for (const auto& element : decoded.mesh->elements) {
            if (element.type == cceda::domain::MeshElementType::Triangle3
                && interfaceNodes.count(element.nodeIds[0]) != 0
                && interfaceNodes.count(element.nodeIds[1]) != 0
                && interfaceNodes.count(element.nodeIds[2]) != 0) {
                observedInterfaceTriangleFaces.emplace(
                    decoded.mesh->elementGeometryId(element));
            }
        }
    }
    for (const auto& element : decoded.mesh->elements) {
        if (element.type == cceda::domain::MeshElementType::Triangle3) {
            observedTriangleFaces.emplace(decoded.mesh->elementGeometryId(element));
        }
    }
    return decoded.mesh->regions.size() == 2
        && (conformal
            ? decoded.mesh->conformity == cceda::domain::MeshConformity::Conformal
                && expect(hasSharedInterface(*decoded.mesh),
                    "conformal regions must share a single interface triangulation")
                && expect(!sharedInterfaceFaces.empty()
                    && observedInterfaceTriangleFaces == sharedInterfaceFaces,
                    "conformal interface Triangle3 elements must carry the exact shared Face GeometryId")
            : decoded.mesh->conformity == cceda::domain::MeshConformity::NonConformal)
        && expect(observedTriangleFaces.size() >= (conformal ? 11u : 12u),
            "Triangle3 elements must retain distinct source CAD Face GeometryIds")
        && std::all_of(decoded.mesh->regions.begin(), decoded.mesh->regions.end(),
            [&](const cceda::domain::MeshRegion& region) {
                return region.sourceGeometryIds.size() == 1
                    && expectedSolids.value(region.id).toStdString()
                        == region.sourceGeometryIds.front();
            })
        && std::all_of(decoded.mesh->elements.begin(), decoded.mesh->elements.end(),
            [&](const cceda::domain::MeshElement& element) {
                const std::string geomId(decoded.mesh->elementGeometryId(element));
                if (element.type == cceda::domain::MeshElementType::Triangle3) {
                    return expectedFacesByRegion.value(element.regionId).count(geomId) != 0
                        && geomId != expectedSolids.value(element.regionId).toStdString();
                }
                return expectedSolids.value(element.regionId).toStdString() == geomId;
            });
}

bool writeIdenticalAabbTwoSolidStep(const QString& path)
{
    // Two distinct Solids with the exact same outer AABB [0,0,0]->[4,4,4]:
    // previously failed AABB bounds matching in resolveGeometryMapMapping.
    BRep_Builder builder;
    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    builder.Add(compound, BRepPrimAPI_MakeBox(
        gp_Pnt(0.0, 0.0, 0.0), 4.0, 4.0, 4.0).Solid());
    const TopoDS_Shape outerShell = BRepAlgoAPI_Cut(
        BRepPrimAPI_MakeBox(gp_Pnt(0.0, 0.0, 0.0), 4.0, 4.0, 4.0).Solid(),
        BRepPrimAPI_MakeBox(gp_Pnt(1.0, 1.0, 1.0), 2.0, 2.0, 2.0).Solid()).Shape();
    builder.Add(compound, outerShell);
    STEPControl_Writer writer;
    const QByteArray nativePath = QFile::encodeName(path);
    return writer.Transfer(compound, STEPControl_AsIs) == IFSelect_RetDone
        && writer.Write(nativePath.constData()) == IFSelect_RetDone;
}

bool identicalAabbSolidsMapExactlyByDimTag(const QString& workerPath)
{
    QTemporaryDir source(QDir::current().filePath(
        "cceda-worker-same-aabb-source-XXXXXX"));
    QTemporaryDir workspace(QDir::current().filePath(
        "cceda-worker-same-aabb-job-XXXXXX"));
    const QString stepPath = QDir(source.path()).filePath("same-aabb.step");
    if (!source.isValid() || !workspace.isValid()
        || !writeIdenticalAabbTwoSolidStep(stepPath)
        || !writeRequest(workspace.path(), stepPath, {},
            cceda::domain::MeshGenerationMode::IndependentSolids)) {
        return false;
    }

    const QJsonObject ack{
        {"type", "helloAck"},
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"messageId", "same-aabb-main"},
        {"jobId", "worker-test-job"},
        {"timestampUtc", "2026-11-28T00:00:00.000Z"},
        {"payload", QJsonObject{
            {"workspace", QDir::cleanPath(workspace.path())},
            {"mainBuildId", "worker-test"},
        }},
    };
    const QDir root(workspace.path());
    const QString inputPath = root.filePath("same-aabb-input.ndjson");
    const QString outputPath = root.filePath("same-aabb-output.ndjson");
    QFile input(inputPath);
    const QByteArray ackLine =
        QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n';
    if (!input.open(QIODevice::WriteOnly)
        || input.write(ackLine) != ackLine.size()) {
        return false;
    }
    input.close();

    QProcess worker;
    worker.setStandardInputFile(inputPath);
    worker.setStandardOutputFile(outputPath);
    worker.start(workerPath, {"--workspace", workspace.path()});
    if (!worker.waitForStarted(5000) || !worker.waitForFinished(30000)
        || worker.exitStatus() != QProcess::NormalExit
        || worker.exitCode() != 0) {
        worker.kill();
        worker.waitForFinished(5000);
        QFile output(outputPath);
        output.open(QIODevice::ReadOnly);
        std::cerr << "Identical-AABB Worker failed: "
                  << output.readAll().toStdString() << '\n';
        return false;
    }

    QFile mapResult(root.filePath("output/geometry-map-result.json"));
    if (!mapResult.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonArray mappedRegions =
        QJsonDocument::fromJson(mapResult.readAll()).object()
            .value("regions").toArray();
    QSet<int> volumeTags;
    for (const QJsonValue& value : mappedRegions) {
        const QJsonArray tags = value.toObject().value("gmshVolumeEntityTags").toArray();
        if (tags.size() != 1) {
            return false;
        }
        volumeTags.insert(tags.first().toInt());
    }
    return mappedRegions.size() == 2 && volumeTags.size() == 2;
}

bool independentModeIsolatesDefectiveSolid(const QString& workerPath)
{
    QTemporaryDir workspace(QDir::current().filePath(
        "cceda-worker-fault-isolation-XXXXXX"));
    if (!workspace.isValid()) {
        return false;
    }
    const QDir root(workspace.path());
    if (!QDir().mkpath(root.filePath("geometry"))
        || !QDir().mkpath(root.filePath("output"))
        || !QDir().mkpath(root.filePath("logs"))) {
        return false;
    }

    // Build a 2-Solid BREP: Solid 1 is an unclosed open-shell Solid (fails 3D
    // volume meshing), Solid 2 is a healthy 1x1x1 box.
    BRep_Builder builder;
    TopoDS_Shell brokenShell;
    builder.MakeShell(brokenShell);
    const TopoDS_Solid templateBox =
        BRepPrimAPI_MakeBox(gp_Pnt(0.0, 0.0, 0.0), 1.0, 1.0, 1.0).Solid();
    int addedFaces = 0;
    for (TopExp_Explorer exp(templateBox, TopAbs_FACE); exp.More(); exp.Next()) {
        if (addedFaces++ < 2) {
            builder.Add(brokenShell, TopoDS::Face(exp.Current()));
        }
    }
    TopoDS_Solid brokenSolid;
    builder.MakeSolid(brokenSolid);
    builder.Add(brokenSolid, brokenShell);

    const TopoDS_Solid healthySolid =
        BRepPrimAPI_MakeBox(gp_Pnt(5.0, 0.0, 0.0), 1.0, 1.0, 1.0).Solid();

    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    builder.Add(compound, brokenSolid);
    builder.Add(compound, healthySolid);

    const QString brepPath = root.filePath("geometry/input.brep");
    {
        std::ofstream brepOut(
            QFile::encodeName(brepPath).constData(),
            std::ios::binary | std::ios::trunc);
        if (!brepOut.is_open()) {
            return false;
        }
        BRepTools::Write(compound, brepOut, false, false, TopTools_FormatVersion_CURRENT);
        brepOut.flush();
        if (!brepOut) {
            return false;
        }
    }

    const QJsonArray identityMatrix{
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
    const QJsonObject geometryMap{
        {"schema", QJsonObject{{"name", "cceda.geometry-map"}, {"major", 0}, {"minor", 2}}},
        {"sourceGeometryRevision", 1},
        {"mode", "independent-solids"},
        {"canonicalUnit", "mm"},
        {"transformsBaked", false},
        {"regions", QJsonArray{
            QJsonObject{
                {"regionId", 1},
                {"brepSolidIndex", 1},
                {"sourceAssemblyGeometryIds", QJsonArray{}},
                {"sourcePartGeometryId", "part-1"},
                {"sourceSolidGeometryId", "solid-defective-1"},
                {"sourceFaceGeometryIds", QJsonArray{"face-def-1"}},
                {"brepBoundsMm", QJsonArray{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}},
                {"brepLocation", QJsonObject{
                    {"transformsBaked", false},
                    {"matrixRowMajor", identityMatrix},
                }},
            },
            QJsonObject{
                {"regionId", 2},
                {"brepSolidIndex", 2},
                {"sourceAssemblyGeometryIds", QJsonArray{}},
                {"sourcePartGeometryId", "part-2"},
                {"sourceSolidGeometryId", "solid-healthy-2"},
                {"sourceFaceGeometryIds", QJsonArray{"face-ok-1"}},
                {"brepBoundsMm", QJsonArray{5.0, 0.0, 0.0, 6.0, 1.0, 1.0}},
                {"brepLocation", QJsonObject{
                    {"transformsBaked", false},
                    {"matrixRowMajor", identityMatrix},
                }},
            },
        }},
        {"sharedFaceCandidates", QJsonArray{}},
        {"excluded", QJsonArray{}},
    };
    const QString mapPath = root.filePath("geometry/geometry-map.json");
    QFile mapFile(mapPath);
    const QByteArray mapBytes = QJsonDocument(geometryMap).toJson(QJsonDocument::Indented);
    if (!mapFile.open(QIODevice::WriteOnly) || mapFile.write(mapBytes) != mapBytes.size()) {
        return false;
    }
    mapFile.close();

    const QJsonObject request{
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"jobId", "fault-isolation-job"},
        {"sourceGeometryRevision", 1},
        {"geometry", QJsonObject{
            {"schema", QJsonObject{{"major", 0}, {"minor", 2}}},
            {"mode", "independent-solids"},
            {"canonicalUnit", "mm"},
            {"brep", QJsonObject{{"path", "geometry/input.brep"}, {"sha256", sha256(brepPath)}}},
            {"map", QJsonObject{{"path", "geometry/geometry-map.json"}, {"sha256", sha256(mapPath)}}},
        }},
        {"output", QJsonObject{
            {"meshBinaryPath", "output/result.meshbin"},
            {"geometryMapResultPath", "output/geometry-map-result.json"},
            {"qualityPath", "output/quality.json"},
            {"resultPath", "output/result.json"},
        }},
        {"settings", QJsonObject{
            {"minimumSizeMm", 0.0},
            {"maximumSizeMm", 0.0},
            {"curvatureElementsPerCircle", 0},
            {"optimizeTetrahedra", false},
            {"maximumThreads", 1},
            {"algorithm", "delaunay"},
        }},
        {"resourceLimits", QJsonObject{
            {"maximumElapsedMilliseconds", 60000},
            {"maximumWorkingSetBytes", 0},
        }},
    };
    QFile reqFile(root.filePath("request.json"));
    const QByteArray reqBytes = QJsonDocument(request).toJson(QJsonDocument::Indented);
    if (!reqFile.open(QIODevice::WriteOnly) || reqFile.write(reqBytes) != reqBytes.size()) {
        return false;
    }
    reqFile.close();

    const QJsonObject ack{
        {"type", "helloAck"},
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"messageId", "fault-main"},
        {"jobId", "fault-isolation-job"},
        {"timestampUtc", "2026-11-28T00:00:00.000Z"},
        {"payload", QJsonObject{
            {"workspace", QDir::cleanPath(workspace.path())},
            {"mainBuildId", "worker-test"},
        }},
    };
    const QString inputPath = root.filePath("fault-input.ndjson");
    const QString outputPath = root.filePath("fault-output.ndjson");
    QFile inFile(inputPath);
    const QByteArray ackLine = QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n';
    if (!inFile.open(QIODevice::WriteOnly) || inFile.write(ackLine) != ackLine.size()) {
        return false;
    }
    inFile.close();

    QProcess worker;
    worker.setStandardInputFile(inputPath);
    worker.setStandardOutputFile(outputPath);
    worker.start(workerPath, {"--workspace", workspace.path()});
    if (!worker.waitForStarted(5000) || !worker.waitForFinished(30000)) {
        worker.kill();
        worker.waitForFinished(5000);
        return false;
    }

    QFile outFile(outputPath);
    if (!outFile.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonObject errorPayload;
    while (!outFile.atEnd()) {
        const QJsonObject message = parseMessage(outFile.readLine());
        if (message.value("type").toString() == "error") {
            errorPayload = message.value("payload").toObject();
        }
    }
    QFile logFile(root.filePath("logs/gmsh.log"));
    QString logText;
    if (logFile.open(QIODevice::ReadOnly)) {
        logText = QString::fromUtf8(logFile.readAll());
    }

    const QJsonArray failedIds = errorPayload.value("sourceGeometryIds").toArray();
    const QJsonArray succeededIds = errorPayload.value("succeededGeometryIds").toArray();
    const bool ok = worker.exitCode() != 0
        && errorPayload.value("code").toString() == "MESH_VOLUME_GENERATION_FAILED"
        && failedIds.size() == 1
        && failedIds.first().toString() == "solid-defective-1"
        && succeededIds.size() == 1
        && succeededIds.first().toString() == "solid-healthy-2"
        && errorPayload.value("detail").toString().contains("solid-defective-1")
        && errorPayload.value("detail").toString().contains("solid-healthy-2")
        && logText.contains("[Solid solid-defective-1 (region 1)] FAILED:")
        && logText.contains("[Solid solid-healthy-2 (region 2)] SUCCEEDED:")
        && !QFileInfo::exists(root.filePath("output/result.meshbin"))
        && !QFileInfo::exists(root.filePath("output/result.json"));
    if (!ok) {
        std::cerr << "Fault isolation failed: exit=" << worker.exitCode()
                  << " errorPayload="
                  << QJsonDocument(errorPayload).toJson(QJsonDocument::Compact).toStdString()
                  << " log=" << logText.toStdString() << '\n';
    }
    std::cout << "Fault isolation check: " << failedIds.size() << " failed, "
              << succeededIds.size() << " succeeded\n";
    return ok;
}

bool independentModeRecoversFromGmsh3dErrorWithoutLockLeak(
    const QString& workerPath)
{
    QTemporaryDir workspace(QDir::current().filePath(
        "cceda-worker-lock-recovery-XXXXXX"));
    if (!workspace.isValid()) {
        return false;
    }
    const QDir root(workspace.path());
    if (!QDir().mkpath(root.filePath("geometry"))
        || !QDir().mkpath(root.filePath("output"))
        || !QDir().mkpath(root.filePath("logs"))) {
        return false;
    }

    // Solid 1: self-intersecting closed solid whose surface facets intersect in 3D,
    // forcing Gmsh's TetGen boundary recovery to emit Msg::Error("Invalid boundary mesh ...").
    BRep_Builder builder;
    BRepBuilderAPI_MakePolygon p1(
        gp_Pnt(0.0, 0.0, 0.0), gp_Pnt(10.0, 0.0, 0.0),
        gp_Pnt(10.0, 10.0, 0.0), gp_Pnt(0.0, 10.0, 0.0), true);
    BRepBuilderAPI_MakePolygon p2(
        gp_Pnt(5.0, -2.0, -2.0), gp_Pnt(5.0, 12.0, -2.0),
        gp_Pnt(5.0, 12.0, 2.0), gp_Pnt(5.0, -2.0, 2.0), true);
    TopoDS_Shell selfShell;
    builder.MakeShell(selfShell);
    builder.Add(selfShell, BRepBuilderAPI_MakeFace(p1.Wire()).Face());
    builder.Add(selfShell, BRepBuilderAPI_MakeFace(p2.Wire()).Face());
    TopoDS_Solid selfSolid;
    builder.MakeSolid(selfSolid);
    builder.Add(selfSolid, selfShell);

    const TopoDS_Solid healthySolid =
        BRepPrimAPI_MakeBox(gp_Pnt(50.0, 0.0, 0.0), 5.0, 5.0, 5.0).Solid();

    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    builder.Add(compound, selfSolid);
    builder.Add(compound, healthySolid);

    const QString brepPath = root.filePath("geometry/input.brep");
    {
        std::ofstream brepOut(
            QFile::encodeName(brepPath).constData(),
            std::ios::binary | std::ios::trunc);
        if (!brepOut.is_open()) {
            return false;
        }
        BRepTools::Write(compound, brepOut, false, false, TopTools_FormatVersion_CURRENT);
        brepOut.flush();
        if (!brepOut) {
            return false;
        }
    }

    const QJsonArray identityMatrix{
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
    const QJsonObject geometryMap{
        {"schema", QJsonObject{{"name", "cceda.geometry-map"}, {"major", 0}, {"minor", 2}}},
        {"sourceGeometryRevision", 1},
        {"mode", "independent-solids"},
        {"canonicalUnit", "mm"},
        {"transformsBaked", false},
        {"regions", QJsonArray{
            QJsonObject{
                {"regionId", 1},
                {"brepSolidIndex", 1},
                {"sourceAssemblyGeometryIds", QJsonArray{}},
                {"sourcePartGeometryId", "part-1"},
                {"sourceSolidGeometryId", "solid-self-intersect"},
                {"sourceFaceGeometryIds", QJsonArray{"face-si-1"}},
                {"brepBoundsMm", QJsonArray{0.0, -2.0, -2.0, 10.0, 12.0, 2.0}},
                {"brepLocation", QJsonObject{
                    {"transformsBaked", false},
                    {"matrixRowMajor", identityMatrix},
                }},
            },
            QJsonObject{
                {"regionId", 2},
                {"brepSolidIndex", 2},
                {"sourceAssemblyGeometryIds", QJsonArray{}},
                {"sourcePartGeometryId", "part-2"},
                {"sourceSolidGeometryId", "solid-healthy-after-error"},
                {"sourceFaceGeometryIds", QJsonArray{"face-ok-2"}},
                {"brepBoundsMm", QJsonArray{50.0, 0.0, 0.0, 55.0, 5.0, 5.0}},
                {"brepLocation", QJsonObject{
                    {"transformsBaked", false},
                    {"matrixRowMajor", identityMatrix},
                }},
            },
        }},
        {"sharedFaceCandidates", QJsonArray{}},
        {"excluded", QJsonArray{}},
    };
    const QString mapPath = root.filePath("geometry/geometry-map.json");
    QFile mapFile(mapPath);
    const QByteArray mapBytes = QJsonDocument(geometryMap).toJson(QJsonDocument::Indented);
    if (!mapFile.open(QIODevice::WriteOnly) || mapFile.write(mapBytes) != mapBytes.size()) {
        return false;
    }
    mapFile.close();

    const QJsonObject request{
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"jobId", "lock-recovery-job"},
        {"sourceGeometryRevision", 1},
        {"geometry", QJsonObject{
            {"schema", QJsonObject{{"major", 0}, {"minor", 2}}},
            {"mode", "independent-solids"},
            {"canonicalUnit", "mm"},
            {"brep", QJsonObject{{"path", "geometry/input.brep"}, {"sha256", sha256(brepPath)}}},
            {"map", QJsonObject{{"path", "geometry/geometry-map.json"}, {"sha256", sha256(mapPath)}}},
        }},
        {"output", QJsonObject{
            {"meshBinaryPath", "output/result.meshbin"},
            {"geometryMapResultPath", "output/geometry-map-result.json"},
            {"qualityPath", "output/quality.json"},
            {"resultPath", "output/result.json"},
        }},
        {"settings", QJsonObject{
            {"minimumSizeMm", 0.0},
            {"maximumSizeMm", 0.0},
            {"curvatureElementsPerCircle", 0},
            {"optimizeTetrahedra", false},
            {"maximumThreads", 1},
            {"algorithm", "delaunay"},
        }},
        {"resourceLimits", QJsonObject{
            {"maximumElapsedMilliseconds", 60000},
            {"maximumWorkingSetBytes", 0},
        }},
    };
    QFile reqFile(root.filePath("request.json"));
    const QByteArray reqBytes = QJsonDocument(request).toJson(QJsonDocument::Indented);
    if (!reqFile.open(QIODevice::WriteOnly) || reqFile.write(reqBytes) != reqBytes.size()) {
        return false;
    }
    reqFile.close();

    const QJsonObject ack{
        {"type", "helloAck"},
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"messageId", "lock-main"},
        {"jobId", "lock-recovery-job"},
        {"timestampUtc", "2026-12-01T00:00:00.000Z"},
        {"payload", QJsonObject{
            {"workspace", QDir::cleanPath(workspace.path())},
            {"mainBuildId", "worker-test"},
        }},
    };
    const QString inputPath = root.filePath("lock-input.ndjson");
    const QString outputPath = root.filePath("lock-output.ndjson");
    QFile inFile(inputPath);
    const QByteArray ackLine = QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n';
    if (!inFile.open(QIODevice::WriteOnly) || inFile.write(ackLine) != ackLine.size()) {
        return false;
    }
    inFile.close();

    QProcess worker;
    worker.setStandardInputFile(inputPath);
    worker.setStandardOutputFile(outputPath);
    worker.start(workerPath, {"--workspace", workspace.path()});
    if (!worker.waitForStarted(5000) || !worker.waitForFinished(30000)) {
        worker.kill();
        worker.waitForFinished(5000);
        return false;
    }

    QFile outFile(outputPath);
    if (!outFile.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonObject errorPayload;
    while (!outFile.atEnd()) {
        const QJsonObject message = parseMessage(outFile.readLine());
        if (message.value("type").toString() == "error") {
            errorPayload = message.value("payload").toObject();
        }
    }
    QFile logFile(root.filePath("logs/gmsh.log"));
    QString logText;
    if (logFile.open(QIODevice::ReadOnly)) {
        logText = QString::fromUtf8(logFile.readAll());
    }
    const QJsonArray failedIds = errorPayload.value("sourceGeometryIds").toArray();
    const QJsonArray succeededIds = errorPayload.value("succeededGeometryIds").toArray();
    return worker.exitCode() != 0
        && errorPayload.value("code").toString() == "MESH_VOLUME_GENERATION_FAILED"
        && failedIds.size() == 1
        && failedIds.first().toString() == "solid-self-intersect"
        && succeededIds.size() == 1
        && succeededIds.first().toString() == "solid-healthy-after-error"
        && !logText.contains("I'm busy! Ask me that later...");
}

bool independentModeAutoSizesMultiScaleSolids(const QString& workerPath)
{
    QTemporaryDir workspace(QDir::current().filePath(
        "cceda-worker-multiscale-XXXXXX"));
    if (!workspace.isValid()) {
        return false;
    }
    const QDir root(workspace.path());
    if (!QDir().mkpath(root.filePath("geometry"))
        || !QDir().mkpath(root.filePath("output"))
        || !QDir().mkpath(root.filePath("logs"))) {
        return false;
    }

    BRep_Builder builder;
    const TopoDS_Solid largeBox =
        BRepPrimAPI_MakeBox(gp_Pnt(0.0, 0.0, 0.0), 2000.0, 200.0, 200.0).Solid();
    const TopoDS_Solid smallCylinder =
        BRepPrimAPI_MakeCylinder(
            gp_Ax2(gp_Pnt(3000.0, 0.0, 0.0), gp_Dir(0.0, 0.0, 1.0)), 5.0, 10.0).Solid();

    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    builder.Add(compound, largeBox);
    builder.Add(compound, smallCylinder);

    const QString brepPath = root.filePath("geometry/input.brep");
    {
        std::ofstream brepOut(
            QFile::encodeName(brepPath).constData(),
            std::ios::binary | std::ios::trunc);
        if (!brepOut.is_open()) {
            return false;
        }
        BRepTools::Write(compound, brepOut, false, false, TopTools_FormatVersion_CURRENT);
        brepOut.flush();
        if (!brepOut) {
            return false;
        }
    }

    const QJsonArray identityMatrix{
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
    const QJsonObject geometryMap{
        {"schema", QJsonObject{{"name", "cceda.geometry-map"}, {"major", 0}, {"minor", 2}}},
        {"sourceGeometryRevision", 1},
        {"mode", "independent-solids"},
        {"canonicalUnit", "mm"},
        {"transformsBaked", false},
        {"regions", QJsonArray{
            QJsonObject{
                {"regionId", 1},
                {"brepSolidIndex", 1},
                {"sourceAssemblyGeometryIds", QJsonArray{}},
                {"sourcePartGeometryId", "part-large"},
                {"sourceSolidGeometryId", "solid-large-2000"},
                {"sourceFaceGeometryIds", QJsonArray{"face-large-1"}},
                {"brepBoundsMm", QJsonArray{0.0, 0.0, 0.0, 2000.0, 200.0, 200.0}},
                {"brepLocation", QJsonObject{
                    {"transformsBaked", false},
                    {"matrixRowMajor", identityMatrix},
                }},
            },
            QJsonObject{
                {"regionId", 2},
                {"brepSolidIndex", 2},
                {"sourceAssemblyGeometryIds", QJsonArray{}},
                {"sourcePartGeometryId", "part-small"},
                {"sourceSolidGeometryId", "solid-small-cyl"},
                {"sourceFaceGeometryIds", QJsonArray{"face-small-1"}},
                {"brepBoundsMm", QJsonArray{2995.0, -5.0, 0.0, 3005.0, 5.0, 10.0}},
                {"brepLocation", QJsonObject{
                    {"transformsBaked", false},
                    {"matrixRowMajor", identityMatrix},
                }},
            },
        }},
        {"sharedFaceCandidates", QJsonArray{}},
        {"excluded", QJsonArray{}},
    };
    const QString mapPath = root.filePath("geometry/geometry-map.json");
    QFile mapFile(mapPath);
    const QByteArray mapBytes = QJsonDocument(geometryMap).toJson(QJsonDocument::Indented);
    if (!mapFile.open(QIODevice::WriteOnly) || mapFile.write(mapBytes) != mapBytes.size()) {
        return false;
    }
    mapFile.close();

    const QJsonObject request{
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"jobId", "multiscale-auto-job"},
        {"sourceGeometryRevision", 1},
        {"geometry", QJsonObject{
            {"schema", QJsonObject{{"major", 0}, {"minor", 2}}},
            {"mode", "independent-solids"},
            {"canonicalUnit", "mm"},
            {"brep", QJsonObject{{"path", "geometry/input.brep"}, {"sha256", sha256(brepPath)}}},
            {"map", QJsonObject{{"path", "geometry/geometry-map.json"}, {"sha256", sha256(mapPath)}}},
        }},
        {"output", QJsonObject{
            {"meshBinaryPath", "output/result.meshbin"},
            {"geometryMapResultPath", "output/geometry-map-result.json"},
            {"qualityPath", "output/quality.json"},
            {"resultPath", "output/result.json"},
        }},
        {"settings", QJsonObject{
            {"minimumSizeMm", 0.0},
            {"maximumSizeMm", 0.0},
            {"curvatureElementsPerCircle", 0},
            {"optimizeTetrahedra", false},
            {"maximumThreads", 1},
            {"algorithm", "delaunay"},
        }},
        {"resourceLimits", QJsonObject{
            {"maximumElapsedMilliseconds", 60000},
            {"maximumWorkingSetBytes", 0},
        }},
    };
    QFile reqFile(root.filePath("request.json"));
    const QByteArray reqBytes = QJsonDocument(request).toJson(QJsonDocument::Indented);
    if (!reqFile.open(QIODevice::WriteOnly) || reqFile.write(reqBytes) != reqBytes.size()) {
        return false;
    }
    reqFile.close();

    const QJsonObject ack{
        {"type", "helloAck"},
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"messageId", "ms-main"},
        {"jobId", "multiscale-auto-job"},
        {"timestampUtc", "2026-12-01T00:00:00.000Z"},
        {"payload", QJsonObject{
            {"workspace", QDir::cleanPath(workspace.path())},
            {"mainBuildId", "worker-test"},
        }},
    };
    const QString inputPath = root.filePath("ms-input.ndjson");
    const QString outputPath = root.filePath("ms-output.ndjson");
    QFile inFile(inputPath);
    const QByteArray ackLine = QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n';
    if (!inFile.open(QIODevice::WriteOnly) || inFile.write(ackLine) != ackLine.size()) {
        return false;
    }
    inFile.close();

    QProcess worker;
    worker.setStandardInputFile(inputPath);
    worker.setStandardOutputFile(outputPath);
    worker.start(workerPath, {"--workspace", workspace.path()});
    if (!worker.waitForStarted(5000) || !worker.waitForFinished(30000)) {
        worker.kill();
        worker.waitForFinished(5000);
        return false;
    }
    return worker.exitCode() == 0 && QFileInfo::exists(root.filePath("output/result.meshbin"));
}

bool rejectsLegacyStepRequest(
    const QString& workerPath,
    const QString& gmshPath,
    const QString& sourceStep)
{
    QTemporaryDir legacyRoot(QDir::current().filePath(
        "cceda-legacy-worker-request-XXXXXX"));
    if (!legacyRoot.isValid()) {
        return false;
    }
    const QDir root(legacyRoot.path());
    if (!QDir().mkpath(root.filePath("geometry"))
        || !QDir().mkpath(root.filePath("output"))
        || !QDir().mkpath(root.filePath("logs"))) {
        return false;
    }
    const QString legacyInput = root.filePath("geometry/input.step");
    if (!QFile::copy(sourceStep, legacyInput)) {
        return false;
    }
    const QJsonObject request{
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"jobId", "legacy-worker-job"},
        {"sourceGeometryRevision", 1},
        {"geometry", QJsonObject{
            {"path", "geometry/input.step"},
            {"sha256", sha256(legacyInput)},
        }},
        {"output", QJsonObject{
            {"meshPath", "output/gmsh-intermediate.msh"},
            {"resultPath", "output/result.json"},
        }},
        {"settings", QJsonObject{
            {"minimumSizeMm", 0.0},
            {"maximumSizeMm", 0.0},
        }},
    };
    QFile requestFile(root.filePath("request.json"));
    if (!requestFile.open(QIODevice::WriteOnly)
        || requestFile.write(QJsonDocument(request).toJson(
            QJsonDocument::Indented)) <= 0) {
        return false;
    }
    requestFile.close();

    const QJsonObject ack{
        {"type", "helloAck"},
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"messageId", "legacy-main-1"},
        {"jobId", "legacy-worker-job"},
        {"timestampUtc", "2026-07-25T00:00:00.000Z"},
        {"payload", QJsonObject{
            {"workspace", QDir::cleanPath(legacyRoot.path())},
            {"mainBuildId", "worker-test"},
        }},
    };
    const QString controlInput = root.filePath("legacy-ack.ndjson");
    const QString controlOutput = root.filePath("legacy-output.ndjson");
    QFile ackFile(controlInput);
    const QByteArray ackLine =
        QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n';
    if (!ackFile.open(QIODevice::WriteOnly)
        || ackFile.write(ackLine) != ackLine.size()) {
        return false;
    }
    ackFile.close();

    QProcess worker;
    worker.setStandardInputFile(controlInput);
    worker.setStandardOutputFile(controlOutput);
    worker.start(workerPath,
        {"--workspace", legacyRoot.path(), "--gmsh", gmshPath});
    if (!worker.waitForStarted(5000) || !worker.waitForFinished(30000)
        || worker.exitCode() == 0) {
        worker.kill();
        return false;
    }
    QFile messages(controlOutput);
    if (!messages.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonObject hello = parseMessage(messages.readLine());
    bool inputRejected = false;
    while (messages.canReadLine()) {
        const QJsonObject message = parseMessage(messages.readLine());
        inputRejected = inputRejected
            || (message.value("type").toString() == "error"
                && message.value("payload").toObject().value("code").toString()
                    == "MESH_INPUT_INVALID");
    }
    return hello.value("type").toString() == "hello" && inputRejected;
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication application(argc, argv);
    if (!expect(argc == 4, "expected Worker, Gmsh, and STEP paths")) {
        return 1;
    }

    const QString workerPath = QDir::cleanPath(QString::fromLocal8Bit(argv[1]));
    const QString gmshPath = QDir::cleanPath(QString::fromLocal8Bit(argv[2]));
    const QString stepPath = QDir::cleanPath(QString::fromLocal8Bit(argv[3]));
    if (!expect(rejectsLegacyStepRequest(workerPath, gmshPath, stepPath),
                "Worker did not reject the removed STEP request shape")) {
        return 1;
    }
    if (!expect(rejectsTinyWorkingSetLimit(workerPath, gmshPath, stepPath),
                "Worker did not enforce the configured working-set limit")) {
        return 1;
    }
    if (!expect(multiRegionWorkerPublishesEverySolid(workerPath, gmshPath),
                "Worker did not publish every independent-Solid region")) {
        return 1;
    }
    if (!expect(multiRegionWorkerPublishesEverySolid(
                    workerPath, gmshPath,
                    cceda::domain::MeshGenerationMode::ConformalMultiRegion),
                "Worker did not publish a conformal multi-region result")) {
        return 1;
    }
    if (!expect(identicalAabbSolidsMapExactlyByDimTag(workerPath),
                "Worker did not resolve identical-AABB Solids via Gmsh SDK dimTag provenance")) {
        return 1;
    }
    if (!expect(independentModeIsolatesDefectiveSolid(workerPath),
                "IndependentSolids mode did not isolate a defective Solid while meshing healthy Solids")) {
        return 1;
    }
    if (!expect(independentModeRecoversFromGmsh3dErrorWithoutLockLeak(workerPath),
                "IndependentSolids mode leaked Gmsh CTX::lock after a 3D boundary mesh error")) {
        return 1;
    }
    if (!expect(independentModeAutoSizesMultiScaleSolids(workerPath),
                "IndependentSolids mode failed automatic per-Solid sizing on a multi-scale assembly")) {
        return 1;
    }
    TestWorkspace workspace;
    if (!expect(workspace.isValid(), "temporary workspace is unavailable")
        || !expect(writeRequest(workspace.path(), stepPath), "cannot create Worker request")) {
        return 1;
    }

    const QDir root(workspace.path());
    {
        const QJsonObject incompatibleAck{
            {"type", "helloAck"},
            {"protocol", QJsonObject{{"major", 99}, {"minor", 0}}},
            {"messageId", "main-incompatible"},
            {"jobId", "worker-test-job"},
            {"timestampUtc", "2026-07-23T00:00:00.000Z"},
            {"payload", QJsonObject{
                {"workspace", QDir::cleanPath(workspace.path())},
                {"mainBuildId", "worker-test"},
            }},
        };
        const QString inputPath = root.filePath("incompatible-ack.ndjson");
        const QString outputPath = root.filePath("incompatible-output.ndjson");
        const QString errorPath = root.filePath("incompatible-error.log");
        QFile input(inputPath);
        const QByteArray inputLine =
            QJsonDocument(incompatibleAck).toJson(QJsonDocument::Compact) + '\n';
        if (!expect(input.open(QIODevice::WriteOnly)
                && input.write(inputLine) == inputLine.size(),
                    "cannot write incompatible helloAck")) {
            return 1;
        }
        input.close();

        QProcess incompatibleWorker;
        incompatibleWorker.setStandardInputFile(inputPath);
        incompatibleWorker.setStandardOutputFile(outputPath);
        incompatibleWorker.setStandardErrorFile(errorPath);
        incompatibleWorker.start(
            workerPath, {"--workspace", workspace.path(), "--gmsh", gmshPath});
        if (!expect(incompatibleWorker.waitForStarted(5000),
                    "incompatible Worker did not start")
            || !expect(incompatibleWorker.waitForFinished(10000),
                       "incompatible Worker did not finish")
            || !expect(incompatibleWorker.exitCode() != 0,
                       "incompatible protocol was accepted")) {
            return 1;
        }

        QFile messages(outputPath);
        if (!expect(messages.open(QIODevice::ReadOnly),
                    "incompatible Worker control output is missing")) {
            return 1;
        }
        const QJsonObject hello = parseMessage(messages.readLine());
        const QJsonObject error = parseMessage(messages.readLine());
        if (!expect(hello.value("type").toString() == "hello",
                    "incompatible Worker must still send hello first")
            || !expect(error.value("type").toString() == "error"
                    && error.value("payload").toObject().value("code").toString()
                        == "MESH_PROTOCOL_INCOMPATIBLE",
                       "incompatible protocol must return the stable error code")) {
            return 1;
        }
    }

    const QJsonObject ack{
        {"type", "helloAck"},
        {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
        {"messageId", "main-1"},
        {"jobId", "worker-test-job"},
        {"timestampUtc", "2026-07-23T00:00:00.000Z"},
        {"payload", QJsonObject{{"workspace", QDir::cleanPath(workspace.path())}, {"mainBuildId", "worker-test"}}},
    };
    const QByteArray ackLine = QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n';
    const QString controlInputPath = root.filePath("hello-ack.ndjson");
    const QString controlOutputPath = root.filePath("control-output.ndjson");
    const QString controlErrorPath = root.filePath("control-error.log");
    QFile controlInput(controlInputPath);
    if (!expect(controlInput.open(QIODevice::WriteOnly)
            && controlInput.write(ackLine) == ackLine.size(),
                "cannot write helloAck control input")) {
        return 1;
    }
    controlInput.close();

    QProcess worker;
    worker.setStandardInputFile(controlInputPath);
    worker.setStandardOutputFile(controlOutputPath);
    worker.setStandardErrorFile(controlErrorPath);
    worker.start(workerPath, {"--workspace", workspace.path(), "--gmsh", gmshPath});
    if (!expect(worker.waitForStarted(5000),
                QString("Worker did not start: %1 (%2)")
                    .arg(worker.errorString(), workerPath))
        || !expect(worker.waitForFinished(30000), "Worker did not finish")) {
        worker.kill();
        return 1;
    }
    if (worker.exitStatus() != QProcess::NormalExit || worker.exitCode() != 0) {
        QFile errorFile(controlErrorPath);
        QFile outputFile(controlOutputPath);
        errorFile.open(QIODevice::ReadOnly);
        outputFile.open(QIODevice::ReadOnly);
        expect(false, QString("Worker failed: %1 %2")
            .arg(QString::fromLocal8Bit(errorFile.readAll()),
                 QString::fromUtf8(outputFile.readAll())));
        return 1;
    }

    QFile controlOutput(controlOutputPath);
    if (!expect(controlOutput.open(QIODevice::ReadOnly), "Worker control output is missing")) {
        return 1;
    }
    const QJsonObject hello = parseMessage(controlOutput.readLine());
    if (!expect(hello.value("type").toString() == "hello", "first message must be hello")
        || !expect(hello.value("payload").toObject().value("backendId").toString() == "gmsh",
                   "hello must identify Gmsh")
        || !expect(hello.value("payload").toObject().value("buildId").toString()
                       == "gmsh-sdk-adapter",
                   "hello must identify the Gmsh SDK adapter")
        || !expect(hello.value("payload").toObject().value("capabilities").toObject()
                       .value("optimization").toBool(),
                   "hello must advertise the implemented optimization capability")) {
        return 1;
    }

    bool completed = false;
    bool succeeded = false;
    bool progressTelemetryValid = true;
    qint64 lastElapsedMilliseconds = -1;
    qint64 maximumWorkingSetBytes = 0;
    QJsonObject successPayload;
    while (controlOutput.canReadLine()) {
        const QJsonObject message = parseMessage(controlOutput.readLine());
        const QJsonObject payload = message.value("payload").toObject();
        if (message.value("type").toString() == "progress") {
            const qint64 elapsed = payload.value("elapsedMilliseconds").toInteger(-1);
            const qint64 workingSet = payload.value("workingSetBytes").toInteger(-1);
            progressTelemetryValid = progressTelemetryValid
                && elapsed >= lastElapsedMilliseconds && workingSet > 0;
            lastElapsedMilliseconds = elapsed;
            maximumWorkingSetBytes = std::max(maximumWorkingSetBytes, workingSet);
        }
        completed = completed
            || (message.value("type").toString() == "progress"
                && payload.value("stage").toString() == "completed");
        if (message.value("type").toString() == "result") {
            succeeded = true;
            successPayload = payload;
        }
    }
    if (!expect(completed && succeeded, "Worker must report completed and result")
        || !expect(progressTelemetryValid && lastElapsedMilliseconds >= 0
                && maximumWorkingSetBytes > 0,
                   "Worker progress must expose monotonic elapsed and working-set telemetry")) {
        return 1;
    }

    QFile resultFile(QDir(workspace.path()).filePath("output/result.json"));
    if (!expect(resultFile.open(QIODevice::ReadOnly), "result.json is missing")) {
        return 1;
    }
    const QJsonObject result = QJsonDocument::fromJson(resultFile.readAll()).object();
    const QJsonObject counts = result.value("counts").toObject();
    const QJsonObject effectiveSettings =
        result.value("effectiveSettings").toObject();
    const QJsonObject effectiveResourceLimits =
        result.value("effectiveResourceLimits").toObject();
    const QJsonObject statistics = result.value("statistics").toObject();
    const QJsonObject controlStatistics =
        successPayload.value("statistics").toObject();
    const QString meshPath = root.filePath("output/gmsh-intermediate.msh");
    const QString meshBinaryPath = root.filePath("output/result.meshbin");
    if (!expect(result.value("experimental").toBool(), "intermediate result must be marked experimental")
        || !expect(result.value("format").toString() == "gmsh-sdk-neutral-meshbin",
                   "SDK neutral format is not explicit")
        || !expect(result.value("sourceGeometryRevision").toInteger() == 1,
                   "geometry revision must round-trip")
        || !expect(effectiveSettings.value("curvatureElementsPerCircle").toInt() == 24
                && effectiveSettings.value("optimizeTetrahedra").toBool()
                && effectiveSettings.value("maximumThreads").toInt() == 2
                && effectiveSettings.value("algorithm").toString() == "hxt",
                   "result must record the effective typed advanced settings")
        || !expect(effectiveResourceLimits.value("maximumElapsedMilliseconds")
                        .toInteger() == 120'000
                && effectiveResourceLimits.value("maximumWorkingSetBytes")
                        .toInteger() == 2LL * 1024LL * 1024LL * 1024LL
                && successPayload.value("effectiveResourceLimits").toObject()
                    == effectiveResourceLimits,
                   "result must record the effective resource limits")
        || !expect(statistics.value("elapsedMilliseconds").toInteger(-1) >= 0
                && statistics.value("peakWorkingSetBytes").toInteger(-1)
                    >= maximumWorkingSetBytes
                && controlStatistics == statistics,
                   "manifest and control result must agree on terminal resource telemetry")
        || !expect(!QFileInfo::exists(meshPath), "SDK worker must not emit an ASCII .msh intermediate file")
        || !expect(QFileInfo::exists(meshBinaryPath), "neutral mesh result is missing")
        || !expect(result.value("meshBinaryPath").toString() == "output/result.meshbin",
                   "neutral mesh path does not match the workspace contract")
        || !expect(result.value("meshBinarySha256").toString() == sha256(meshBinaryPath),
                   "neutral mesh hash does not match result")
        || !expect(successPayload.value("meshBinarySha256").toString()
                       == result.value("meshBinarySha256").toString(),
                   "control result and manifest neutral mesh hashes differ")
        || !expect(QFileInfo::exists(root.filePath("output/quality.json")),
                   "quality result is missing")
        || !expect(result.value("qualityPath").toString()
                       == "output/quality.json",
                   "quality path does not match the workspace contract")
        || !expect(result.value("qualitySha256").toString()
                       == sha256(root.filePath("output/quality.json")),
                   "quality hash does not match result")
        || !expect(successPayload.value("qualitySha256").toString()
                       == result.value("qualitySha256").toString(),
                   "control result and manifest quality hashes differ")
        || !expect(!QFileInfo::exists(root.filePath("output/gmsh-intermediate.tmp.msh")),
                   "temporary mesh was not atomically published")
        || !expect(counts.value("nodes").toInteger() > 0, "mesh has no nodes")
        || !expect(counts.value("triangles").toInteger() > 0, "mesh has no Triangle3")
        || !expect(counts.value("tetrahedra").toInteger() > 0, "mesh has no Tetrahedron4")) {
        return 1;
    }

    QFile qualityFile(root.filePath("output/quality.json"));
    if (!expect(qualityFile.open(QIODevice::ReadOnly),
                "quality result cannot be opened")) {
        return 1;
    }
    const auto quality = cceda::meshing::readMeshQualityJson(qualityFile);
    if (!expect(quality.succeeded(), "quality result is not valid protocol JSON")
        || !expect(quality.artifact->jobId == "worker-test-job",
                   "quality result job identity does not match")) {
        return 1;
    }

    const QString mapResultPath =
        root.filePath("output/geometry-map-result.json");
    QFile mapResultFile(mapResultPath);
    if (!expect(mapResultFile.open(QIODevice::ReadOnly),
                "geometry-map-result.json is missing")) {
        return 1;
    }
    const QJsonObject mapResult =
        QJsonDocument::fromJson(mapResultFile.readAll()).object();
    const QJsonArray mappedRegions = mapResult.value("regions").toArray();
    if (!expect(result.value("geometryMapResultSha256").toString()
                    == sha256(mapResultPath),
                "geometry-map result hash does not match result.json")
        || !expect(successPayload.value("geometryMapResultSha256").toString()
                        == result.value("geometryMapResultSha256").toString(),
                   "control result and manifest map hashes differ")
        || !expect(mappedRegions.size() == 1,
                   "single-region snapshot must return one mapped region")
        || !expect(!mappedRegions.first().toObject()
                        .value("sourceSolidGeometryId").toString().isEmpty(),
                   "mapped region must retain its source Solid identity")
        || !expect(!mappedRegions.first().toObject()
                        .value("gmshVolumeEntityTags").toArray().isEmpty(),
                   "mapped region must expose actual Gmsh volume entity tags")) {
        return 1;
    }

    const QJsonObject mappedRegion = mappedRegions.first().toObject();
    const auto mappedRegionId = static_cast<cceda::domain::MeshRegionId>(
        mappedRegion.value("regionId").toInteger());
    const std::string mappedSolidId =
        mappedRegion.value("sourceSolidGeometryId").toString().toStdString();
    const QJsonArray mappedFaces = mapResult.value("faces").toArray();
    std::set<std::string> mappedFaceIds;
    for (const QJsonValue& faceVal : mappedFaces) {
        mappedFaceIds.insert(
            faceVal.toObject().value("sourceFaceGeometryId").toString().toStdString());
    }
    if (!expect(!mappedFaceIds.empty(),
            "geometry-map-result.json must expose mapped source Face GeometryIds")) {
        return 1;
    }

    QFile meshBinaryFile(meshBinaryPath);
    if (!expect(meshBinaryFile.open(QIODevice::ReadOnly),
                "neutral mesh result cannot be opened")) {
        return 1;
    }
    const QByteArray meshBinaryBytes = meshBinaryFile.readAll();
    if (!expect(!meshBinaryBytes.isEmpty(), "neutral mesh result is empty")) {
        return 1;
    }
    const auto* meshBinaryBegin = reinterpret_cast<const std::uint8_t*>(
        meshBinaryBytes.constData());
    const cceda::meshing::MeshBinaryReadResult converted =
        cceda::meshing::readMeshBinary(
            std::vector<std::uint8_t>(
                meshBinaryBegin,
                meshBinaryBegin + meshBinaryBytes.size()),
            cceda::domain::MeshValidationMode::WorkerArtifact);
    if (!expect(converted.succeeded(),
            QString("neutral mesh result cannot be decoded: %1")
                .arg(QString::fromStdString(converted.detail)))
        || !expect(converted.mesh->meshRevision == 0,
            "Worker neutral mesh revision must be zero")
        || !expect(converted.mesh->sourceGeometryRevision == 1,
            "neutral mesh geometry revision must round-trip")
        || !expect(converted.mesh->nodes.size()
                == static_cast<std::size_t>(counts.value("nodes").toInteger()),
            "neutral node count differs from Worker result")
        || !expect(converted.mesh->elements.size()
                == static_cast<std::size_t>(
                    counts.value("triangles").toInteger()
                    + counts.value("tetrahedra").toInteger()),
            "neutral retained-element count differs from Worker result")
        || !expect(converted.mesh->regions.size() == 1
                && converted.mesh->regions.front().id == mappedRegionId
                && converted.mesh->regions.front().sourceGeometryIds
                    == std::vector<std::string>{mappedSolidId},
            "neutral region does not preserve its source Solid mapping")
        || !expect(std::all_of(
                converted.mesh->elements.begin(),
                converted.mesh->elements.end(),
                [&](const cceda::domain::MeshElement& element) {
                    const std::string geomId(converted.mesh->elementGeometryId(element));
                    if (element.regionId != mappedRegionId) {
                        return false;
                    }
                    if (element.type == cceda::domain::MeshElementType::Triangle3) {
                        return mappedFaceIds.count(geomId) != 0 && geomId != mappedSolidId;
                    }
                    return geomId == mappedSolidId;
                }),
            "neutral elements must associate Triangle3 with source Faces and Tetrahedron4 with source Solid")) {
        return 1;
    }

    std::cout << "Worker process test passed: "
              << counts.value("nodes").toInteger() << " nodes, "
              << counts.value("triangles").toInteger() << " triangles, "
              << counts.value("tetrahedra").toInteger() << " tetrahedra\n";
    return 0;
}
