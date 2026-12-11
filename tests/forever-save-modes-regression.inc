// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "qt_keywords.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
  void check(bool condition, char const* message)
  {
    if (!condition) throw std::runtime_error(message);
  }

  std::vector<int> staged, published, completed, refreshed;
  unsigned batches = 0;
  bool failCommit = false;
}

namespace Noggit::Formats::ADT
{
  struct ForeverSaveBatch { std::vector<int> files; };
  struct ShadowlandsADTCodec
  {
    static void commitForeverSaveBatch(ForeverSaveBatch const& batch)
    {
      if (failCommit) throw std::runtime_error("Simulated batch commit failure");
      ++batches;
      published = batch.files;
    }
  };
}

enum class derived_save_policy { rebuild };
constexpr auto rebuild = derived_save_policy::rebuild;
struct World;
struct TileIndex
{
  int x, z;
  bool is_valid() const { return x >= 0 && x < 3 && z == 0; }
};

struct MapTile
{
  int id;
  std::atomic_bool changed{false};
  bool loaded = true;
  bool failStage = false;
  std::set<unsigned> edits;
  std::set<unsigned> const& foreverObjectEdits() const { return edits; }
  void completeForeverSave()
  {
    completed.push_back(id);
    edits.clear();
  }
  void initEmptyChunks() { throw std::logic_error("Forever must not rebuild a tile on save"); }
  struct FileKey { std::string filepath() const { return "test.adt"; } };
  FileKey file_key() const { return {}; }
  bool saveTile(World*, derived_save_policy, Noggit::Formats::ADT::ForeverSaveBatch* batch = nullptr)
  {
    staged.push_back(id);
    if (failStage) return false;
    if (changed.load())
    {
      if (batch)
        batch->files.push_back(id);
      else
      {
        published.push_back(id);
        completeForeverSave();
      }
    }
    return true;
  }
};

// The extracted definitions include the legacy branch, which must stay unused.
struct QFile
{
  explicit QFile(char const*) { throw std::logic_error("Legacy tile removal must not run"); }
  bool exists() const { return false; }
  bool remove() { return false; }
};
namespace Noggit::Project
{
  struct CurrentProject
  {
    std::filesystem::path ProjectPath;
    static CurrentProject* get() { static CurrentProject project; return &project; }
  };
}
namespace BlizzardArchive
{
  struct ClientData
  {
    static std::string normalizeFilenameInternal(std::string filename) { return filename; }
  };
}
std::ostringstream Log;

struct World
{
  struct Horizon
  {
    void update_horizon_tile(MapTile* tile) { refreshed.push_back(tile->id); }
  } horizon;
  unsigned drains = 0;
  void wait_for_all_tile_updates() { ++drains; }
};

namespace
{
  bool isForeverClient() { return true; }
  bool canSaveForeverCoverage(World*) { return true; }
}

struct MapIndex
{
  struct Entry
  {
    std::unique_ptr<MapTile> tile;
    unsigned flags = 1;
  };
  std::array<std::array<Entry, 64>, 64> mTiles;
  bool changed = false;
  unsigned wdtChecks = 0;

  MapIndex()
  {
    for (int x = 0; x < 3; ++x)
    {
      mTiles[0][x].tile = std::make_unique<MapTile>();
      mTiles[0][x].tile->id = x;
    }
  }
  std::vector<MapTile*> loaded_tiles()
  {
    std::vector<MapTile*> result;
    for (auto const& entry : mTiles[0])
      if (entry.tile && entry.tile->loaded) result.push_back(entry.tile.get());
    return result;
  }
  void ensureModernWdtInProject() { check(!changed, "Unexpected topology change"); ++wdtChecks; }
  void save() { throw std::logic_error("Unexpected WDT rebuild"); }
  void saveMaxUID() {}
  bool tileLoaded(TileIndex const& tile) const { return mTiles[tile.z][tile.x].tile->loaded; }
  bool saveall(World*, derived_save_policy);
  bool saveForeverLoadedTiles(World*, derived_save_policy, bool);
  bool saveTile(TileIndex const&, World*, bool, derived_save_policy);
  bool saveChanged(World*, bool, derived_save_policy);
};

// PRODUCTION MAPINDEX SAVE METHODS

int main()
{
  MapIndex map;
  World world;
  auto& current = *map.mTiles[0][0].tile;
  auto& neighbor = *map.mTiles[0][1].tile;
  auto& distant = *map.mTiles[0][2].tile;
  distant.loaded = false;

  check(map.saveChanged(&world, false, rebuild), "No-edit Save Changed failed");
  check(staged.empty() && published.empty() && completed.empty(), "No-edit Save Changed touched tile data");
  check(world.drains == 1 && map.wdtChecks == 1, "No-edit Save Changed skipped its preflight");

  neighbor.changed = true;
  check(map.saveChanged(&world, false, rebuild), "Save Changed failed");
  check(staged == std::vector{1} && published == staged && completed == staged && refreshed == staged,
        "Save Changed did not publish just the changed loaded tile");
  check(!neighbor.changed && batches == 1, "Save Changed did not complete");

  current.changed = true;
  distant.changed = true;
  staged.clear();
  check(map.saveall(&world, rebuild), "Save All failed");
  check(staged == std::vector{0, 1} && published == std::vector{0} && distant.changed,
        "Save All did not process exactly the loaded tiles");
  check(batches == 2 && !current.changed, "Save All did not complete");

  distant.loaded = true;
  current.changed = true;
  current.edits.insert(65746653);
  neighbor.changed = true;
  neighbor.edits = current.edits;
  staged.clear();
  auto const wdtBefore = map.wdtChecks;
  bool refused = false;
  try { map.saveTile({0, 0}, &world, false, rebuild); }
  catch (std::runtime_error const& error)
  {
    refused = std::string(error.what()).find("multiple Forever tiles") != std::string::npos;
  }
  check(refused && staged.empty() && map.wdtChecks == wdtBefore && current.changed && neighbor.changed,
        "Save Current did not refuse cross-tile UID edits before publication");

  neighbor.edits.clear();
  published.clear();
  check(map.saveTile({0, 0}, &world, false, rebuild), "Single-tile Save Current failed");
  check(staged == std::vector{0} && published == staged && !current.changed && neighbor.changed,
        "Save Current affected other tiles");

  current.changed = true;
  current.edits = {10};
  neighbor.edits = {20};
  neighbor.failStage = true;
  staged.clear();
  published.clear();
  completed.clear();
  refreshed.clear();
  check(!map.saveChanged(&world, false, rebuild), "A staging failure should fail Save Changed");
  check(staged == std::vector{0, 1} && published.empty() && completed.empty() && refreshed.empty(),
        "Staging failure published or completed an earlier tile");
  check(current.changed && neighbor.changed && current.edits == std::set<unsigned>{10}
        && neighbor.edits == std::set<unsigned>{20} && batches == 2,
        "Staging failure discarded pending edits");

  neighbor.failStage = false;
  failCommit = true;
  refused = false;
  try { map.saveall(&world, rebuild); }
  catch (std::runtime_error const&) { refused = true; }
  check(refused && published.empty() && completed.empty() && current.changed && neighbor.changed,
        "Batch commit failure discarded pending edits");

  failCommit = false;
  check(map.saveChanged(&world, false, rebuild), "Retry after staging or commit failure failed");
  check(published == std::vector{0, 1, 2} && completed == published && refreshed == published
        && !current.changed && !neighbor.changed && !distant.changed,
        "Retry did not publish and complete every affected tile together");
  std::cout << "Forever Save Changed, Save All and Save Current passed\n";
}
