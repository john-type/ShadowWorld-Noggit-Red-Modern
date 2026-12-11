// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/common.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>

namespace Noggit::Formats::ADT::ObjectCoverage
{
  using Bounds = std::array<glm::vec3, 2>;

  inline bool valid(Bounds const& bounds)
  {
    for (int axis = 0; axis < 3; ++axis)
      if (!std::isfinite(bounds[0][axis]) || !std::isfinite(bounds[1][axis])
          || bounds[0][axis] > bounds[1][axis])
        return false;
    return true;
  }

  inline void include(Bounds& output, Bounds const& addition)
  {
    output[0] = glm::min(output[0], addition[0]);
    output[1] = glm::max(output[1], addition[1]);
  }

  inline Bounds transform(Bounds const& local, glm::mat4 const& matrix, bool nativeAxes)
  {
    Bounds output{glm::vec3(std::numeric_limits<float>::max()),
                  glm::vec3(std::numeric_limits<float>::lowest())};
    for (unsigned corner = 0; corner < 8; ++corner)
    {
      glm::vec3 point(local[corner & 1][0], local[(corner >> 1) & 1][1], local[corner >> 2][2]);
      if (nativeAxes)
        point = {point.x, point.z, -point.y};
      point = glm::vec3(matrix * glm::vec4(point, 1.f));
      include(output, {point, point});
    }
    return output;
  }

  inline std::optional<std::array<std::size_t, 2>> gridRange(
    float minimum, float maximum, float cellSize, std::size_t cellCount)
  {
    if (!std::isfinite(minimum) || !std::isfinite(maximum) || minimum > maximum
        || maximum < 0 || minimum > cellCount * cellSize)
      return std::nullopt;

    auto cellIndex = [cellSize, cellCount](float coordinate)
    {
      return static_cast<std::size_t>(std::clamp(coordinate / cellSize, 0.f,
                                                static_cast<float>(cellCount - 1)));
    };
    auto first = cellIndex(minimum);
    // Tile coverage uses the same closed intervals as the MCNK overlap check.
    if (first && minimum <= first * cellSize)
      --first;
    return std::array<std::size_t, 2>{first, cellIndex(maximum)};
  }

  inline std::optional<Bounds> m2CollisionBounds(std::span<std::byte const> payload,
      std::uint32_t indexOffset, std::uint32_t indexCount, std::uint32_t vertexOffset,
      std::uint32_t vertexCount)
  {
    constexpr std::size_t indexSize = sizeof(std::uint16_t);
    constexpr std::size_t vertexSize = 3 * sizeof(float);
    if (!indexCount || indexCount % 3 || indexOffset > payload.size() || vertexOffset > payload.size()
        || indexCount > (payload.size() - indexOffset) / indexSize
        || vertexCount > (payload.size() - vertexOffset) / vertexSize)
      return std::nullopt;

    Bounds bounds{glm::vec3(std::numeric_limits<float>::max()),
                  glm::vec3(std::numeric_limits<float>::lowest())};
    for (std::size_t i = 0; i < indexCount; ++i)
    {
      std::uint16_t index;
      std::memcpy(&index, payload.data() + indexOffset + i * indexSize, indexSize);
      if (index >= vertexCount)
        return std::nullopt;
      std::array<float, 3> coords;
      std::memcpy(coords.data(), payload.data() + vertexOffset + index * vertexSize, vertexSize);
      glm::vec3 const point(coords[0], coords[1], coords[2]);
      if (!valid({point, point}))
        return std::nullopt;
      include(bounds, {point, point});
    }
    return bounds;
  }
}
