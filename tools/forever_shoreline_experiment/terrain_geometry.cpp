// This file is part of Noggit3, licensed under GNU General Public License (version 3).
// The standalone test target reuses internal terrain primitives without adding
// an experimental entry point or weakening the liquid checks in Noggit.
#include <noggit/formats/adt/TerrainLodUpdater.cpp>
#include <noggit/formats/RetailWorldTables.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string_view>

namespace Noggit::Formats::ADT
{
  namespace
  {
    Bytes read_file(std::filesystem::path const& path)
    {
      std::ifstream input(path, std::ios::binary);
      if (!input) throw std::runtime_error("Cannot open terrain experiment input.");
      return Bytes(std::istreambuf_iterator<char>(input), {});
    }

    Bytes regenerate_shoreline_terrain(Bytes const& original_root, Bytes const& original_lod,
                                       Bytes const& candidate_root)
    {
      constexpr std::size_t chunk_index = 2 * 16 + 1;
      constexpr std::size_t root_sample = 117;
      constexpr std::size_t lod_sample = 129 * 129 + 22 * 128 + 14;
      constexpr float original_height = -2.704411983489990234375f;
      constexpr float candidate_height = 0.25f;
      auto const before = read_heights(original_root);
      auto const after = read_heights(candidate_root);
      auto expectation = before;
      expectation[chunk_index][root_sample] = candidate_height;
      if (before[chunk_index][root_sample] != original_height || expectation != after
          || validate_preserved_topology(original_root, candidate_root))
        throw std::runtime_error("ROOT does not match the controlled 31,26 experiment.");
      auto const stock = read_lod_samples(original_lod);
      auto const orientation = inspect_reference(original_root, before, stock);
      if (orientation.unique_layout != TerrainLodLayout::YOuterZeroCorner)
        throw std::runtime_error("The experiment requires the authenticated native LOD orientation.");
      auto const stock_holes = read_holes(original_root, 0);
      if (read_holes(candidate_root, 0) != stock_holes ||
          !TerrainLodUpdater::changedApronNeighbors(original_root, candidate_root).empty())
        throw std::runtime_error("The experiment reaches a hole mask or an external ROOT seam.");
      unchanged_liquid(original_root, chunks(original_root, 0, original_root.size()),
                       candidate_root, chunks(candidate_root, 0, candidate_root.size()), "MH2O");

      // The regular export path must still refuse this edit. This driver
      // prepares terrain only; its caller separately supplies experimental MASD.
      bool rejected_water_change = false;
      try
      {
        (void)TerrainLodUpdater::update(original_root, original_lod, candidate_root, nullptr, false, true);
      }
      catch (std::runtime_error const& problem)
      {
        rejected_water_change = std::string_view(problem.what()).find("Rebuilding native liquid depth or visibility")
          != std::string_view::npos;
        if (!rejected_water_change) throw;
      }
      if (!rejected_water_change) throw std::runtime_error("The production liquid guard did not reject the edit.");

      if (std::find(stock.skirts.begin(), stock.skirts.end(), lod_sample) != stock.skirts.end())
        throw std::runtime_error("The changed LOD sample has a native skirt dependency.");
      Bytes result = original_lod;
      put_float(result, stock.heights.offset + lod_sample * 4, candidate_height);
      std::vector<double> deltas(grid_count);
      deltas[lod_sample] = double(candidate_height) - stock.values[lod_sample];
      std::size_t refined = 0, cut = 0;
      auto const filled = rebuild_lod_mesh(result, stock_holes, false, true, &deltas, nullptr, refined, cut);
      if (filled || cut || refined == 0)
        throw std::runtime_error("The controlled edit failed to produce terrain-only refinement.");

      auto const generated = read_lod_samples(result);
      if (generated.skirts != stock.skirts || generated.values.size() != stock.values.size())
        throw std::runtime_error("The controlled edit unexpectedly changes the native skirt table.");
      auto const header = required(generated.chunks, "MLHD");
      auto const [low, high] = std::minmax_element(generated.values.begin(), generated.values.end());
      put_float(result, header.offset + 4, *low);
      put_float(result, header.offset + 8, *high);
      std::size_t validated_refinements = 0, validated_cuts = 0;
      auto const validated_fills = rebuild_lod_mesh(result, stock_holes, false, false, nullptr, nullptr,
                                                  validated_refinements, validated_cuts);
      if (validated_fills || validated_cuts || validated_refinements
          || !ForeverTerrainSeam::changed_directions(original_lod, result, orientation.candidate_layouts).empty())
        throw std::runtime_error("Terrain after refinement failed topology or seam verification.");
      std::cout << "Expected production liquid rejection confirmed; terrain refinement added " << refined
                << " triangles; all eight border directions unchanged.\n";
      return result;
    }

    void verify_horizon(Bytes const& original_root, Bytes const& edited_root, Bytes const& wdl, Bytes const& occ)
    {
      namespace Tables = Noggit::Formats::RetailWorldTables;
      constexpr unsigned tile = 26 * 64 + 31;
      auto const previous = Tables::foreverHorizonTerrain(Tables::Bytes(original_root.begin(), original_root.end()));
      auto const edited = Tables::foreverHorizonTerrain(Tables::Bytes(edited_root.begin(), edited_root.end()));
      auto const stock_wdl = Tables::Bytes(wdl.begin(), wdl.end());
      auto const stock_occ = Tables::Bytes(occ.begin(), occ.end());
      auto const wdl_offsets = Tables::foreverWdlOffsets(stock_wdl);
      auto const occ_offsets = Tables::occlusionOffsets(stock_occ);
      if (!wdl_offsets.contains(tile) || !occ_offsets.contains(tile))
        throw std::runtime_error("Missing experiment tile in WDL or occlusion table.");
      auto candidate_wdl = stock_wdl, candidate_occ = stock_occ;
      Tables::updateForeverWdlTile(candidate_wdl, wdl_offsets, tile, previous, edited, true, false);
      Tables::lowerForeverOcclusionTile(candidate_occ, occ_offsets, tile, previous, edited, true, false);
      if (candidate_wdl != stock_wdl || candidate_occ != stock_occ)
        throw std::runtime_error("The experiment expects byte-identical WDL and occlusion data.");
      std::cout << "Production horizon calculations preserve WDL and occlusion bytes.\n";
    }
  }
}

int main(int argc, char** argv)
{
  using namespace Noggit::Formats::ADT;
  try
  {
    if (argc != 7)
      throw std::runtime_error("Usage: forever_shoreline_terrain ORIGINAL_ROOT ORIGINAL_LOD EDITED_ROOT SCRATCH_LOD WDL OCC");
    auto const original_root = read_file(argv[1]);
    auto const edited_root = read_file(argv[3]);
    auto const result = regenerate_shoreline_terrain(original_root, read_file(argv[2]), edited_root);
    verify_horizon(original_root, edited_root, read_file(argv[5]), read_file(argv[6]));
    if (std::filesystem::exists(argv[4])) throw std::runtime_error("Terrain scratch output already exists.");
    std::ofstream output(argv[4], std::ios::binary);
    output.write(reinterpret_cast<char const*>(result.data()), static_cast<std::streamsize>(result.size()));
    output.close();
    if (!output) throw std::runtime_error("Cannot write terrain scratch output.");
    return 0;
  }
  catch (std::exception const& problem)
  {
    std::cerr << problem.what() << '\n';
    return 1;
  }
}
