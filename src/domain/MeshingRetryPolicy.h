#pragma once

#include <cstdint>

namespace cceda::domain
{
inline constexpr std::uint32_t MaximumAutomaticMeshingAttempts = 2;

struct MeshingRetryPolicy
{
  bool automaticRetry = false;
  std::uint32_t maximumAttempts = MaximumAutomaticMeshingAttempts;
};

[[nodiscard]] constexpr bool operator==(
  const MeshingRetryPolicy& lhs,
  const MeshingRetryPolicy& rhs) noexcept
{
  return lhs.automaticRetry == rhs.automaticRetry
    && lhs.maximumAttempts == rhs.maximumAttempts;
}

[[nodiscard]] constexpr bool operator!=(
  const MeshingRetryPolicy& lhs,
  const MeshingRetryPolicy& rhs) noexcept
{
  return !(lhs == rhs);
}

[[nodiscard]] constexpr bool isValidMeshingRetryPolicy(
  const MeshingRetryPolicy& policy) noexcept
{
  return policy.maximumAttempts >= 1
    && policy.maximumAttempts <= MaximumAutomaticMeshingAttempts;
}
}
