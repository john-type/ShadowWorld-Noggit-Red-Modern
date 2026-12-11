// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <array>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

namespace Noggit::Tests
{
  struct WetTileFixture
  {
    std::string_view tile;
    std::size_t root_size;
    std::size_t lod_size;
    unsigned mh2o_size;
    unsigned mlld_size;
    unsigned malp_size;
    std::array<unsigned, 2> dry_cell;
    std::array<unsigned, 2> water_cell;
    unsigned water_type;
    unsigned water_object;
    float water_edit;

    [[nodiscard]] std::string rootName() const { return "azeroth_" + std::string(tile) + ".adt"; }
    [[nodiscard]] std::string lodName() const { return "azeroth_" + std::string(tile) + "_lod.adt"; }
    [[nodiscard]] std::string displayName() const
    {
      auto name = std::string(tile);
      name[2] = ',';
      return name;
    }
  };

  inline WetTileFixture const& wetTileFixture(std::string_view tile)
  {
    // Original Forever 1.60.1.71037 CASC ROOT and LOD FDIDs:
    // 31,26: 777717 / 1286884. 31,27: 777722 / 1286929. 31,30: 777737 / 1287047.
    // 32,26: 777917 / 1286885. 33,49: 778232 / 1287920.
    static constexpr std::array fixtures{
      WetTileFixture{"31_26", 502075, 413620, 47327, 7120, 32, {28, 85}, {117, 23}, 1250, 42, 1.f},
      WetTileFixture{"31_27", 471354, 389272, 16582, 2524, 32, {28, 67}, {109, 26}, 1240, 6017, 2.f},
      WetTileFixture{"31_30", 551076, 438766, 96208, 14356, 512, {94, 60}, {104, 87}, 1325, 5990, 1.f},
      WetTileFixture{"32_26", 492730, 429336, 37982, 5176, 64, {28, 85}, {17, 13}, 1250, 42, 1.f},
      WetTileFixture{"33_49", 475868, 390550, 21120, 2720, 64, {20, 70}, {119, 67}, 1288, 20347, 1.f}
    };
    for (auto const& fixture : fixtures)
      if (fixture.tile == tile || (fixture.tile.starts_with("31_") && fixture.tile.substr(3) == tile))
        return fixture;
    throw std::runtime_error("Choose exact Forever wet tile 31_26, 31_27, 31_30, 32_26, or 33_49.");
  }
}
