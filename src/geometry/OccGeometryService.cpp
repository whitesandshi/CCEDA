#include "OccGeometryService.h"

#include "OccGeometryRepository.h"
#include "OccXcafHelpers.h"

#include <BinXCAFDrivers_DocumentRetrievalDriver.hxx>
#include <BinXCAFDrivers_DocumentStorageDriver.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <PCDM_ReadWriter.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPConstruct_UnitContext.hxx>
#include <Standard_Version.hxx>
#include <StepBasic_ConversionBasedUnitAndLengthUnit.hxx>
#include <StepBasic_SiUnitAndLengthUnit.hxx>
#include <StepData_StepModel.hxx>
#include <UnitsMethods.hxx>
#include <TDocStd_Application.hxx>
#include <XCAFDoc_DocumentTool.hxx>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
namespace domain = cceda::domain;

std::vector<domain::GeometryDocument::SourceLengthUnit> sourceUnits(STEPControl_Reader& reader)
{
  std::set<std::pair<std::string, double>> units;
  const auto model = reader.StepModel();
  StepData_Factors factors;
  factors.SetCascadeUnit(1.0);
  for (int index = 1; index <= model->NbEntities(); ++index)
  {
    const auto entity = model->Value(index);
    const auto si = occ::down_cast<StepBasic_SiUnitAndLengthUnit>(entity);
    const auto conversion = occ::down_cast<StepBasic_ConversionBasedUnitAndLengthUnit>(entity);
    if (si.IsNull() && conversion.IsNull())
    {
      continue;
    }
    STEPConstruct_UnitContext context;
    const auto named = occ::down_cast<StepBasic_NamedUnit>(entity);
    if (context.ComputeFactors(named, factors) != 0 || !context.LengthDone()
      || !std::isfinite(context.LengthFactor()) || context.LengthFactor() <= 0.0)
    {
      continue;
    }
    const char* name = UnitsMethods::DumpLengthUnit(context.LengthFactor());
    if (!conversion.IsNull() && !conversion->Name().IsNull() && !conversion->Name()->String().IsEmpty())
    {
      name = conversion->Name()->ToCString();
    }
    if (!name || !*name) { name = "SI metre (scaled)"; }
    units.emplace(name, context.LengthFactor());
  }
  std::vector<domain::GeometryDocument::SourceLengthUnit> result;
  for (const auto& [name, scale] : units)
  {
    result.push_back({name, scale});
  }
  return result;
}
}

namespace cceda::geometry
{
OccGeometryService::OccGeometryService(std::shared_ptr<OccGeometryRepository> repository)
    : repository_(std::move(repository))
{
}

domain::GeometryImportResult OccGeometryService::importStep(const std::filesystem::path& path,
  const std::string& sourceName)
{
  const auto totalStart = std::chrono::steady_clock::now();
  const auto elapsedMs = [](std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  };
  domain::GeometryImportResult result;
  const auto finish = [&](domain::GeometryImportResult&& res) {
    res.timings.totalMs = elapsedMs(totalStart);
    return std::move(res);
  };
  if (!std::filesystem::is_regular_file(path))
  {
    result.errorCode = "GEOMETRY_FILE_NOT_READABLE";
    result.message = "The selected STEP file is not readable.";
    return finish(std::move(result));
  }

  try
  {
    const occ::handle<TDocStd_Document> document = new TDocStd_Document("BinXCAF");
    document->Open(new TDocStd_Application());
    XCAFDoc_DocumentTool::Set(document->Main());
    XCAFDoc_DocumentTool::SetLengthUnit(document, 1.0, UnitsMethods_LengthUnit_Millimeter);

    STEPCAFControl_Reader reader;
    reader.SetColorMode(true);
    reader.SetNameMode(true);
    reader.SetLayerMode(true);
    reader.SetPropsMode(true);

    const std::string utf8Path = path.u8string();
    const auto readStart = std::chrono::steady_clock::now();
    const IFSelect_ReturnStatus readStatus = reader.ReadFile(utf8Path.c_str());
    result.timings.stepReadFileMs = elapsedMs(readStart);
    if (readStatus != IFSelect_RetDone)
    {
      result.errorCode = "GEOMETRY_STEP_READ_FAILED";
      result.message = "Open CASCADE could not read the STEP file.";
      return finish(std::move(result));
    }
    const auto transferStart = std::chrono::steady_clock::now();
    if (!reader.Transfer(document))
    {
      result.timings.xcafTransferMs = elapsedMs(transferStart);
      result.errorCode = "GEOMETRY_XCAF_TRANSFER_FAILED";
      result.message = "The STEP model could not be transferred into XCAF.";
      return finish(std::move(result));
    }

    auto units = sourceUnits(reader.ChangeReader());
    result.timings.xcafTransferMs = elapsedMs(transferStart);

    const auto conversionStart = std::chrono::steady_clock::now();
    auto prepared = describeOccXcafDocument(
      document,
      repository_->nextRevision(),
      sourceName.empty() ? path.filename().u8string() : sourceName,
      std::move(units),
      true,
      &result.timings);
    if (!prepared)
    {
      result.timings.domainConversionMs = elapsedMs(conversionStart);
      result.errorCode = "GEOMETRY_NO_DISPLAYABLE_SHAPES";
      result.message = "The STEP file contains no displayable geometry.";
      return finish(std::move(result));
    }
    result.document = prepared->document;
    const auto activateStart = std::chrono::steady_clock::now();
    activate(std::move(prepared));
    result.timings.repositoryActivateMs = elapsedMs(activateStart);
    result.timings.domainConversionMs = elapsedMs(conversionStart);
    result.success = true;
    return finish(std::move(result));
  }
  catch (const Standard_Failure& failure)
  {
    result.errorCode = "GEOMETRY_OCC_FAILURE";
    result.message = failure.what() != nullptr ? failure.what()
                                               : "Open CASCADE reported an error.";
    return finish(std::move(result));
  }
}

std::shared_ptr<OccGeometryRepository> OccGeometryService::repository() const
{
  return repository_;
}

domain::GeometryDocument OccGeometryService::currentDocument() const
{
  return repository_->domainDocument();
}

std::shared_ptr<const domain::GeometryDocument> OccGeometryService::currentDocumentShared() const
{
  return repository_->domainDocumentPtr();
}

std::string OccGeometryService::writerVersion() const
{
  return OCC_VERSION_STRING_EXT;
}

std::optional<domain::GeometryDocument> OccGeometryService::writeXcaf(domain::GeometryRevision revision,
  const std::filesystem::path& path) const
{
  try
  {
    auto snapshot = repository_->xcafDocument(revision);
    std::ofstream stream(path, std::ios::binary);
    if (snapshot.xcaf.IsNull() || !stream)
    {
      return {};
    }
    // Write the binary document without changing OCCT's saved flag or session.
    BinXCAFDrivers_DocumentStorageDriver writer;
    writer.SetFormat("BinXCAF");
    writer.SetIsError(false);
    writer.SetStoreStatus(PCDM_SS_OK);
    writer.Write(snapshot.xcaf, stream, Message_ProgressRange());
    stream.close();
    if (writer.GetStoreStatus() == PCDM_SS_OK && stream.good() && snapshot.document)
    {
      return *snapshot.document;
    }
  }
  catch (const Standard_Failure&)
  {
  }
  return {};
}

std::shared_ptr<PreparedProjectGeometry> OccGeometryService::prepareXcaf(
  const std::filesystem::path& path, domain::GeometryRevision revision,
  const std::string& sourceName) const
{
  try
  {
    std::ifstream stream(path, std::ios::binary);
    occ::handle<Storage_Data> storage;
    if (!stream || PCDM_ReadWriter::FileFormat(stream, storage) != "BinXCAF")
    {
      return {};
    }
    const occ::handle<TDocStd_Document> document = new TDocStd_Document("BinXCAF");
    const occ::handle<TDocStd_Application> application = new TDocStd_Application();
    document->Open(application);
    BinXCAFDrivers_DocumentRetrievalDriver reader;
    reader.Read(stream, storage, document, application);
    double lengthUnit = 0.0;
    if (reader.GetStatus() != PCDM_RS_OK || stream.bad()
      || !XCAFDoc_DocumentTool::GetLengthUnit(document, lengthUnit, UnitsMethods_LengthUnit_Millimeter)
      || lengthUnit != 1.0)
    {
      return {};
    }
    return describeOccXcafDocument(document, revision, sourceName);
  }
  catch (const Standard_Failure&)
  {
    return {};
  }
}

void OccGeometryService::activate(std::shared_ptr<PreparedProjectGeometry> prepared)
{
  if (!prepared)
  {
    repository_->replace({}, {}, {}, {});
    return;
  }
  auto geometry = std::dynamic_pointer_cast<OccPreparedGeometry>(prepared);
  if (geometry)
  {
    repository_->replace(geometry->xcaf, std::move(geometry->document),
      std::move(geometry->records), std::move(geometry->topologyShapes), true);
  }
}

std::shared_ptr<IGeometryService> createOccGeometryService()
{
  return std::make_shared<OccGeometryService>(std::make_shared<OccGeometryRepository>());
}
}
