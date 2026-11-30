#pragma once

#include "domain/MeshNamedGroup.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cceda::domain
{
inline constexpr std::size_t MaximumMeshExportFormatIdLength = 64;
inline constexpr std::size_t MaximumMeshExportPolicyIdLength = 64;

struct MeshExportFormatVersion
{
  std::uint16_t major = 0;
  std::uint16_t minor = 0;
};

enum class MeshExportEncoding : std::uint8_t
{
  Ascii,
  Binary,
};

struct MeshExportSettings
{
  std::string formatId;
  std::optional<MeshExportFormatVersion> formatVersion;
  std::optional<MeshExportEncoding> encoding;
  std::string regionPolicyId;
  std::vector<MeshNamedGroup> namedGroups = {};
};

[[nodiscard]] inline bool isValidMeshExportIdentifier(
  std::string_view identifier,
  std::size_t maximumLength) noexcept
{
  if (identifier.empty() || identifier.size() > maximumLength)
  {
    return false;
  }

  bool separatorPending = false;
  for (std::size_t index = 0; index < identifier.size(); ++index)
  {
    const char character = identifier[index];
    const bool lowerAscii = character >= 'a' && character <= 'z';
    const bool digit = character >= '0' && character <= '9';
    if ((index == 0 && !lowerAscii)
      || (!lowerAscii && !digit && character != '-' && character != '.'))
    {
      return false;
    }
    if (lowerAscii || digit)
    {
      separatorPending = false;
      continue;
    }
    if (separatorPending)
    {
      return false;
    }
    separatorPending = true;
  }
  return !separatorPending;
}

[[nodiscard]] inline bool isValidMeshExportFormatId(
  std::string_view formatId) noexcept
{
  return isValidMeshExportIdentifier(formatId, MaximumMeshExportFormatIdLength);
}

[[nodiscard]] inline bool isValidMeshExportPolicyId(
  std::string_view policyId) noexcept
{
  return isValidMeshExportIdentifier(policyId, MaximumMeshExportPolicyIdLength);
}

[[nodiscard]] inline bool isValidMeshExportSettings(
  const MeshExportSettings& settings)
{
  return isValidMeshExportFormatId(settings.formatId)
    && settings.formatVersion.has_value()
    && settings.formatVersion->major > 0
    && settings.encoding.has_value()
    && (*settings.encoding == MeshExportEncoding::Ascii
      || *settings.encoding == MeshExportEncoding::Binary)
    && isValidMeshExportPolicyId(settings.regionPolicyId)
    && isValidMeshNamedGroupList(settings.namedGroups);
}
}
