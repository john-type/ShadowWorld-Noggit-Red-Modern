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
    std::string_view row;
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

    [[nodiscard]] std::string rootName() const { return "azeroth_31_" + std::string(row) + ".adt"; }
    [[nodiscard]] std::string lodName() const { return "azeroth_31_" + std::string(row) + "_lod.adt"; }
  };

  inline WetTileFixture const& wetTileFixture(std::string_view row)
  {
    // Original Forever 1.60.1.71037 CASC ROOT and LOD FDIDs:
    // 31,26: 777717 / 1286884. 31,27: 777722 / 1286929. 31,30: 777737 / 1287047.
    static constexpr std::array fixtures{
      WetTileFixture{"26", 502075, 413620, 47327, 7120, 32, {28, 85}, {117, 23}, 1250, 42, 1.f},
      WetTileFixture{"27", 471354, 389272, 16582, 2524, 32, {28, 67}, {109, 26}, 1240, 6017, 2.f},
      WetTileFixture{"30", 551076, 438766, 96208, 14356, 512, {94, 60}, {104, 87}, 1325, 5990, 1.f}
    };
    for (auto const& fixture : fixtures)
      if (fixture.row == row) return fixture;
    throw std::runtime_error("Choose exact Forever wet tile row 26, 27 or 30.");
  }
}
