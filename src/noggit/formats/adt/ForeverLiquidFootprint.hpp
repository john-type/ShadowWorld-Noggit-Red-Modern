// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/adt/RetailLiquidLod.hpp>

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Noggit::Formats::ADT::ForeverLiquid
{
  inline constexpr unsigned side = 128;
  using Footprint = std::bitset<side * side>;
  using Bytes = RetailLiquid::Bytes;
  using LiquidKey = std::pair<unsigned, unsigned>;

  struct CeilingGrid
  {
    Footprint cells;
    std::vector<float> heights;

    void include(unsigned cell, float height)
    {
      if (heights.empty()) heights.resize(side * side);
      heights[cell] = cells.test(cell) ? std::max(heights[cell], height) : height;
      cells.set(cell);
    }
  };

  struct TerrainProtection
  {
    Footprint protectedCells;
    Footprint dryOceanCells;
    CeilingGrid lodClearance;
    Footprint authoredShore;
  };

  namespace detail
  {
    constexpr LiquidKey nativeOcean{1250, 42};

    inline Bytes const* section(std::vector<RetailLiquid::Chunk> const& chunks, char const* name)
    {
      Bytes const* found = nullptr;
      for (auto const& chunk : chunks)
        if (chunk.name == name)
        {
          if (found) throw std::runtime_error(std::string("Duplicate Forever liquid section: ") + name);
          found = &chunk.data;
        }
      return found;
    }

    struct SurfaceRange
    {
      float minimum = std::numeric_limits<float>::infinity();
      float maximum = -std::numeric_limits<float>::infinity();

      void include(float height)
      {
        minimum = std::min(minimum, height);
        maximum = std::max(maximum, height);
      }
    };

    struct RootLayer
    {
      Footprint active;
      Footprint unknownSurface;
      std::vector<SurfaceRange> surface;
    };

    struct RootFootprint
    {
      std::map<LiquidKey, RootLayer> layers;
      Footprint active;
      Footprint attributes;
      bool flatSeaLevelOcean = true;
    };

    inline bool knownObjectLayout(LiquidKey const& key)
    {
      // These variants use LiquidMaterial 130 (LVF 0) in Forever 1.60.1.71037.
      // The ocean's secondary value 42 is present in both the native MH2O
      // and MALP despite having no LiquidObject DB2 record in this build.
      constexpr std::array<LiquidKey, 10> known{{
        {1240, 6017}, {1240, 20303}, {1240, 20335}, {1240, 20346},
        {1250, 42}, {1288, 20340}, {1288, 20347},
        {1325, 5988}, {1325, 5989}, {1325, 5990},
      }};
      return std::find(known.begin(), known.end(), key) != known.end();
    }

    inline RootFootprint readRoot(Bytes const& data)
    {
      using RetailLiquid::word;
      constexpr unsigned headerSize = 256 * 12;
      RetailLiquid::range(data, 0, headerSize);
      std::vector<std::pair<unsigned, unsigned>> ranges;
      auto checkRange = [&](unsigned offset, unsigned length) {
        if (offset < headerSize) throw std::runtime_error("Forever MH2O data overlaps its header");
        RetailLiquid::range(data, offset, length);
        ranges.emplace_back(offset, length);
      };
      RootFootprint result;
      for (unsigned chunk = 0; chunk < 256; ++chunk)
      {
        auto info = word(data, chunk * 12);
        auto count = word(data, chunk * 12 + 4);
        auto attributes = word(data, chunk * 12 + 8);
        if (count > 64 || (!count && (info || attributes)))
          throw std::runtime_error("Unsupported Forever MH2O layer table");
        if (!count) continue;
        checkRange(info, count * 24);
        auto baseX = chunk % 16 * 8;
        auto baseY = chunk / 16 * 8;
        if (attributes)
        {
          checkRange(attributes, 16);
          for (unsigned bit = 0; bit < 64; ++bit)
            if ((data[attributes + bit / 8] | data[attributes + 8 + bit / 8]) & (1u << (bit % 8)))
              result.attributes.set((baseY + bit / 8) * side + baseX + bit % 8);
        }
        for (unsigned layerIndex = 0; layerIndex < count; ++layerIndex)
        {
          auto position = info + layerIndex * 24;
          auto type = word(data, position, 2);
          auto objectOrFormat = word(data, position + 2, 2);
          auto minimum = RetailLiquid::real(data, position + 4);
          auto maximum = RetailLiquid::real(data, position + 8);
          unsigned x = data[position + 12], y = data[position + 13];
          unsigned width = data[position + 14], height = data[position + 15];
          if (!type || minimum > maximum || !width || !height || x + width > 8 || y + height > 8)
            throw std::runtime_error("Invalid Forever MH2O layer bounds");
          unsigned format = objectOrFormat;
          if (objectOrFormat >= 42)
          {
            // The Retail DB2 bridge is not enabled on Forever. Only
            // recognize verified object-based layouts here.
            if (!knownObjectLayout({type, objectOrFormat}) || x || y || width != 8 || height != 8)
              throw std::runtime_error("Unverified Forever MH2O LiquidObject layout for LiquidType "
                + std::to_string(type) + ", secondary value " + std::to_string(objectOrFormat));
            format = 0;
          }
          constexpr std::array<unsigned, 4> stride{5, 8, 1, 9};
          if (format >= stride.size())
            throw std::runtime_error("Unsupported Forever MH2O vertex format");
          auto mask = word(data, position + 16);
          auto vertices = word(data, position + 20);
          auto samples = (width + 1) * (height + 1);
          bool const ocean = LiquidKey{type, objectOrFormat} == nativeOcean;
          if (ocean && (minimum != 0.f || maximum != 0.f || !vertices))
            result.flatSeaLevelOcean = false;
          if (mask) checkRange(mask, (width * height + 7) / 8);
          std::array<float, 81> surface{};
          if (vertices)
          {
            checkRange(vertices, samples * stride[format]);
            if (format != 2)
              for (unsigned sample = 0; sample < samples; ++sample)
              {
                auto const height = surface[sample] = RetailLiquid::real(data, vertices + sample * 4);
                if (ocean && height != 0.f) result.flatSeaLevelOcean = false;
              }
          }
          auto& layer = result.layers[{type, objectOrFormat >= 42 ? objectOrFormat : 0}];
          bool const verifiedSurface = objectOrFormat >= 42 && format == 0 && vertices;
          if (verifiedSurface && layer.surface.empty()) layer.surface.resize(side * side);
          for (unsigned bit = 0; bit < width * height; ++bit)
          {
            if (mask && !(data[mask + bit / 8] & (1u << (bit % 8)))) continue;
            auto cell = (baseY + y + bit / width) * side + baseX + x + bit % width;
            layer.active.set(cell);
            result.active.set(cell);
            if (verifiedSurface)
            {
              auto const topLeft = (bit / width) * (width + 1) + bit % width;
              for (auto const sample : {topLeft, topLeft + 1, topLeft + width + 1, topLeft + width + 2})
                layer.surface[cell].include(surface[sample]);
            }
            else layer.unknownSurface.set(cell);
          }
        }
      }
      std::sort(ranges.begin(), ranges.end());
      std::size_t end = headerSize;
      for (auto const& [offset, length] : ranges)
      {
        if (offset != end) throw std::runtime_error("Overlapping or unrecognized Forever MH2O data");
        end += length;
      }
      if (end != data.size()) throw std::runtime_error("Unexpected trailing Forever MH2O data");
      return result;
    }

    inline Bytes expand(Bytes const& data, std::size_t offset, std::size_t length, std::size_t expected)
    {
      RetailLiquid::range(data, offset, length);
      auto end = offset + length;
      Bytes result;
      result.reserve(expected);
      while (offset < end)
      {
        if (end - offset < 2) throw std::runtime_error("Truncated Forever MLLD run");
        unsigned control = unsigned(data[offset]) * 256 + data[offset + 1];
        offset += 2;
        auto count = control & 0x7fffu;
        bool const fill = (control & 0x8000u) != 0;
        auto bytes = fill ? 1u : count;
        if (!count || bytes > end - offset || count > expected - result.size())
          throw std::runtime_error("Invalid Forever MLLD run");
        if (fill)
          result.insert(result.end(), count, data[offset]);
        else
          result.insert(result.end(), data.begin() + offset, data.begin() + offset + count);
        offset += bytes;
      }
      if (result.size() != expected) throw std::runtime_error("Incomplete Forever MLLD raster");
      return result;
    }

    struct LodFootprint
    {
      Footprint depth;
      Footprint visible;
    };

    inline LodFootprint readDepthVisibility(Bytes const& data)
    {
      using RetailLiquid::word;
      if (word(data, 0) != 7 || word(data, 8) != 0)
        throw std::runtime_error("Unsupported Forever MLLD format");
      auto depthLength = word(data, 4, 2);
      auto visibilityLength = word(data, 6, 2);
      auto end = 12 + depthLength + visibilityLength;
      if (data.size() != (end + 3u) / 4u * 4u
          || !std::all_of(data.begin() + end, data.end(), [](auto value) { return value == 0; }))
        throw std::runtime_error("Invalid Forever MLLD length or padding");
      auto depth = expand(data, 12, depthLength, side * side);
      auto visibility = expand(data, 12 + depthLength, visibilityLength, side * side / 8);
      LodFootprint result;
      for (unsigned cell = 0; cell < side * side; ++cell)
      {
        result.depth.set(cell, depth[cell] != 0);
        result.visible.set(cell, (visibility[cell / 8] & (1u << (cell % 8))) != 0);
      }
      return result;
    }

    struct PatchFootprint
    {
      Footprint ocean;
      Footprint other;
      Footprint unverified;
      CeilingGrid ceilings;
    };

    inline PatchFootprint readPatches(Bytes const& raster, Bytes const& patches, RootFootprint const& root)
    {
      constexpr unsigned patchSize = 32;
      if (raster.size() != 132 * 132 * 8 || patches.empty() || patches.size() % patchSize
          || patches.size() / patchSize > 256)
        throw std::runtime_error("Unverified Forever MALP/MASD layout");
      for (std::size_t offset = 0; offset < raster.size(); offset += 2)
        if ((RetailLiquid::word(raster, offset, 2) & 0x7c00u) == 0x7c00u)
          throw std::runtime_error("Non-finite Forever MASD half-float value");
      std::map<LiquidKey, Footprint> protectedLayers;
      PatchFootprint result;
      for (std::size_t offset = 0; offset < patches.size(); offset += patchSize)
      {
        unsigned x0 = patches[offset], y0 = patches[offset + 1];
        unsigned x1 = patches[offset + 2], y1 = patches[offset + 3];
        auto key = LiquidKey{RetailLiquid::word(patches, offset + 4, 2),
                             RetailLiquid::word(patches, offset + 6, 2)};
        auto minimum = RetailLiquid::real(patches, offset + 16);
        auto maximum = RetailLiquid::real(patches, offset + 20);
        if (x0 >= x1 || x1 > side || y0 >= y1 || y1 > side || minimum > maximum
            || !root.layers.contains(key))
          throw std::runtime_error("Unverified Forever MALP bounds or liquid");
        auto& layer = protectedLayers[key];
        auto const& source = root.layers.at(key);
        SurfaceRange observed;
        bool verified = !source.surface.empty();
        bool const ocean = key == nativeOcean && root.flatSeaLevelOcean && minimum == 0.f && maximum == 0.f;
        for (unsigned y = y0; y < y1; ++y)
          for (unsigned x = x0; x < x1; ++x)
          {
            auto const cell = y * side + x;
            layer.set(cell);
            (ocean ? result.ocean : result.other).set(cell);
            if (!source.active.test(cell)) continue;
            if (source.unknownSurface.test(cell)) verified = false;
            if (!source.surface.empty())
            {
              observed.include(source.surface[cell].minimum);
              observed.include(source.surface[cell].maximum);
            }
          }
        // An observed patch upper bound is only useful when its complete
        // native height range agrees with the active ROOT cell corners.
        verified = verified && observed.minimum == minimum && observed.maximum == maximum;
        if (verified)
          for (unsigned y = y0 ? y0 - 1 : 0; y < std::min(side, y1 + 1); ++y)
            for (unsigned x = x0 ? x0 - 1 : 0; x < std::min(side, x1 + 1); ++x)
              result.ceilings.include(y * side + x, maximum);
        else
          for (unsigned y = y0; y < y1; ++y)
            for (unsigned x = x0; x < x1; ++x)
              result.unverified.set(y * side + x);
      }
      for (auto const& [key, layer] : root.layers)
      {
        auto found = protectedLayers.find(key);
        if (layer.active.any() && (found == protectedLayers.end() || (layer.active & ~found->second).any()))
          throw std::runtime_error("Forever MALP does not cover its active MH2O liquid");
      }
      return result;
    }

    inline bool dryOceanSample(Bytes const& raster, int x, int y)
    {
      auto const p = ((y + 2) * 132 + x + 2) * 8;
      return RetailLiquid::word(raster, p, 2) > 0x8000u
          && RetailLiquid::word(raster, p + 4, 2) == 0
          && RetailLiquid::word(raster, p + 6, 2) == 0;
    }

    inline bool dryOceanNeighborhood(Bytes const& raster, unsigned x, unsigned y)
    {
      // Native raster sample (x+2,y+2) carries the depth for ROOT cell (x,y).
      // Require the surrounding samples to agree that it is dry. readPatches
      // verifies finiteness before we inspect the half-float sign and zero bits.
      for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
          if (!dryOceanSample(raster, int(x) + dx, int(y) + dy)) return false;
      return true;
    }

    inline float rasterSurface(unsigned half)
    {
      int const exponent = (half >> 10) & 31;
      auto const mantissa = half & 1023;
      auto const value = exponent ? std::ldexp(float(1024 + mantissa), exponent - 25)
                                  : std::ldexp(float(mantissa), -24);
      return (half & 0x8000u) ? -value : value;
    }

    inline std::optional<float> dryPatchCeiling(Bytes const& raster, unsigned x, unsigned y, float ceiling)
    {
      // Do not derive dry status from the patch rectangle. All neighboring
      // MASD samples must agree that this part of the rectangle is dry.
      for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
          auto const p = ((int(y) + dy + 2) * 132 + int(x) + dx + 2) * 8;
          if (RetailLiquid::word(raster, p, 2) <= 0x8000u || RetailLiquid::word(raster, p + 4, 2) != 0)
            return std::nullopt;
          ceiling = std::max(ceiling, rasterSurface(RetailLiquid::word(raster, p + 6, 2)));
        }
      return ceiling;
    }

    inline Footprint includePerimeter(Footprint const& covered)
    {
      Footprint result = covered;
      for (unsigned y = 0; y < side; ++y)
        for (unsigned x = 0; x < side; ++x)
          if (covered.test(y * side + x))
            for (unsigned neighborY = y ? y - 1 : y; neighborY <= std::min(y + 1, side - 1); ++neighborY)
              for (unsigned neighborX = x ? x - 1 : x; neighborX <= std::min(x + 1, side - 1); ++neighborX)
                result.set(neighborY * side + neighborX);
      return result;
    }
  }

  // Describes only verified terrain/liquid overlap. A caller must also
  // preserve the original liquid payloads, reject legacy MCLQ, and guard
  // uncertain tile-edge dependencies before accepting a terrain edit.
  inline TerrainProtection footprint(Bytes const& root, Bytes const& lod, bool includeApron = false)
  {
    auto const rootChunks = RetailLiquid::chunks(root);
    auto const lodChunks = RetailLiquid::chunks(lod);
    auto const* primary = detail::section(rootChunks, "MH2O");
    auto const* depth = detail::section(lodChunks, "MLLD");
    auto const* raster = detail::section(lodChunks, "MASD");
    auto const* patches = detail::section(lodChunks, "MALP");
    auto hasLegacyMesh = std::any_of(lodChunks.begin(), lodChunks.end(), [](auto const& chunk) {
      return chunk.name == "MLLN" || chunk.name == "MLLI" || chunk.name == "MLLV";
    });
    if (hasLegacyMesh || (raster == nullptr) != (patches == nullptr))
      throw std::runtime_error("Unverified Forever liquid LOD layout");
    if (!primary && !depth && !raster)
      return {};
    if (!primary || !depth)
      throw std::runtime_error("Cannot verify Forever MH2O and LOD liquid coverage together");

    auto liquid = detail::readRoot(*primary);
    auto lodLayers = detail::readDepthVisibility(*depth);
    if (liquid.active != lodLayers.visible)
      throw std::runtime_error("Forever MH2O and MLLD visibility differ");
    auto const used = liquid.active | liquid.attributes | lodLayers.depth;
    auto const shoreline = detail::includePerimeter(used);
    if (!raster) return {shoreline, {}, {}, shoreline};
    auto const bounds = detail::readPatches(*raster, *patches, liquid);
    // Retain the original protection around true water, other patch types
    // and any part of the ocean rectangle whose dry status is uncertain.
    auto const ocean_domain = detail::includePerimeter(bounds.ocean);
    auto const candidates = ocean_domain & ~detail::includePerimeter(bounds.other) & ~used;
    Footprint dryOcean;
    CeilingGrid lodClearance;
    auto const verified = bounds.ceilings.cells & ~detail::includePerimeter(bounds.unverified) & ~shoreline;
    auto const inset = includeApron ? 0u : 2u;
    for (unsigned y = inset; y < side - inset; ++y)
      for (unsigned x = inset; x < side - inset; ++x)
      {
        auto const cell = y * side + x;
        bool const apron = x < 2 || y < 2 || x >= side - 2 || y >= side - 2;
        if (candidates.test(cell))
        {
          if (!shoreline.test(cell) && detail::dryOceanNeighborhood(*raster, x, y))
          {
            if (!apron && bounds.ocean.test(cell)) dryOcean.set(cell);
            lodClearance.include(cell, 0.f);
          }
          else if (bounds.ocean.test(cell) && shoreline.test(cell) && detail::dryOceanSample(*raster, x, y))
            lodClearance.include(cell, 0.f);
        }
        if (verified.test(cell))
          if (auto const ceiling = detail::dryPatchCeiling(*raster, x, y, bounds.ceilings.heights[cell]))
            lodClearance.include(cell, *ceiling);
      }
    return {detail::includePerimeter(used | bounds.ocean | bounds.other) & ~dryOcean, dryOcean,
            std::move(lodClearance), shoreline};
  }

  // A strictly dry companion LOD has the empty water bounds and no liquid
  // chunks. An unverified companion must never be treated as dry.
  inline bool hasApronRisk(Bytes const& lod)
  {
    auto const parts = RetailLiquid::chunks(lod);
    auto const* version = detail::section(parts, "MVER");
    auto const* header = detail::section(parts, "MLHD");
    auto const* heights = detail::section(parts, "MLVH");
    if (!version || version->size() != 4 || RetailLiquid::word(*version, 0) != 18
        || !header || header->size() != 28 || !heights || heights->size() % 4
        || heights->size() < (129 * 129 + 128 * 128) * 4)
      throw std::runtime_error("Unverified Forever terrain LOD for a neighboring liquid apron");
    if (RetailLiquid::real(*header, 20) != 1.f || RetailLiquid::real(*header, 24) != -1.f)
      return true;
    return std::any_of(parts.begin(), parts.end(), [](auto const& chunk) {
      return chunk.name == "MLLD" || chunk.name == "MLLN" || chunk.name == "MLLI"
          || chunk.name == "MLLV" || chunk.name == "MASD" || chunk.name == "MALP";
    });
  }
}
