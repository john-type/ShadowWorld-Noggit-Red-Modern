// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "qt_keywords.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <noggit/MapHeaders.h>
#include <noggit/Alphamap.hpp>

namespace
{
  void check(bool condition, char const* message)
  {
    if (!condition) throw std::runtime_error(message);
  }

  std::vector<int> staged, published, completed, refreshed;
  unsigned batches = 0;
  bool failCommit = false;

  void clearWrites()
  {
    staged.clear();
    published.clear();
    completed.clear();
    refreshed.clear();
    batches = 0;
  }
}

namespace Noggit::Formats::ADT
{
  using TerrainBytes = std::vector<std::uint8_t>;
  using ForeverExportFiles = std::vector<std::pair<std::string, TerrainBytes>>;
  struct ForeverSaveBatch
  {
    ForeverExportFiles files;
    std::vector<std::function<void(ForeverExportFiles const&)>> validateTerrainBorders;
  };
  struct ShadowlandsADTCodec
  {
    static void commitForeverSaveBatch(ForeverSaveBatch const& batch);
  };
  std::vector<int> stagedTileIds(ForeverExportFiles const& files)
  {
    std::vector<int> ids;
    for (auto const& file : files) ids.push_back(std::stoi(file.first));
    return ids;
  }
  void save_parts(ForeverExportFiles const& files)
  {
    if (failCommit) throw std::runtime_error("Simulated batch commit failure");
    ++batches;
    published = stagedTileIds(files);
  }
  struct TerrainLodBorderTile
  {
    TerrainBytes const& root_before, lod_before, root_after, lod_after;
  };
  struct TerrainLodUpdater
  {
    static inline std::vector<std::array<unsigned, 8>> verified_sources;
    static void verifySharedBorder(TerrainLodBorderTile const& current, TerrainLodBorderTile const& neighbor,
                                   int dx, int dz)
    {
      check(dx == 1 && dz == 0, "Unexpected mock companion direction");
      verified_sources.push_back({current.root_before.at(0), current.lod_before.at(0),
        current.root_after.at(0), current.lod_after.at(0), neighbor.root_before.at(0), neighbor.lod_before.at(0),
        neighbor.root_after.at(0), neighbor.lod_after.at(0)});
    }
  };
}

enum class derived_save_policy { rebuild };
constexpr auto rebuild = derived_save_policy::rebuild;
struct World;
struct MapTile;
static constexpr std::size_t mapbufsize = 145;
struct TileIndex
{
  int x, z;
  bool is_valid() const { return x >= 0 && x < 3 && z == 0; }
};

namespace Noggit { enum class NoggitRenderContext { MAP_VIEW }; }
namespace BlizzardArchive
{
  enum class ClientVersion { WOTLK, RETAIL, FOREVER };
  namespace Listfile
  {
    struct FileKey
    {
      std::string path;
      unsigned id = 0;
    };
  }
  struct ClientData
  {
    struct ListfileSource
    {
      std::string getPath(unsigned id) const { return id ? "terrain-" + std::to_string(id) : std::string{}; }
    } list;
    std::map<std::string, std::vector<std::uint8_t>> assets;
    ClientVersion version() const { return ClientVersion::FOREVER; }
    ListfileSource const* listfile() const { return &list; }
    bool exists(Listfile::FileKey const&) const { return true; }
    static std::string normalizeFilenameInternal(std::string filename)
    {
      for (auto& letter : filename)
        letter = letter == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
      return filename;
    }
  };
  struct ClientFile
  {
    std::vector<std::uint8_t> const* bytes = nullptr;
    ClientFile(Listfile::FileKey const& filename, ClientData* client)
    {
      auto const asset = client->assets.find(filename.path);
      if (asset != client->assets.end()) bytes = &asset->second;
    }
    bool isEof() const { return !bytes; }
    std::size_t getSize() const { return bytes ? bytes->size() : 0; }
    auto getBuffer() const { return bytes ? bytes->data() : nullptr; }
  };
}
namespace Noggit::Application
{
  struct NoggitApplication
  {
    BlizzardArchive::ClientData data;
    static NoggitApplication* instance() { static NoggitApplication app; return &app; }
    BlizzardArchive::ClientData* clientData() { return &data; }
  };
}

struct scoped_blp_texture_reference
{
  scoped_blp_texture_reference(BlizzardArchive::Listfile::FileKey const&, Noggit::NoggitRenderContext) {}
  scoped_blp_texture_reference* operator->() { return this; }
  void wait_until_loaded() {}
};
struct layer_info { unsigned flags = 0, effectID = 0xffffffff; };
struct texture_heightmapping_data { unsigned uvScale = 0; float heightScale = 0, heightOffset = 1; };
struct tmp_edit_alpha_values { std::array<std::array<float, 4096>, MAX_TEXTURE_LAYERS> map; };
struct MapChunk;

struct TextureSet
{
  enum class LayerSource { Editor, Loaded };
  MapChunk* _chunk;
  std::size_t nTextures = 0;
  std::vector<scoped_blp_texture_reference> textures;
  std::array<layer_info, MAX_TEXTURE_LAYERS> _layers_info;
  std::array<std::unique_ptr<Alphamap>, MAX_ALPHAMAPS> alphamaps;
  std::unique_ptr<tmp_edit_alpha_values> tmp_edit_values;
  bool _need_lod_texture_map_update = false;
  explicit TextureSet(MapChunk* owner) : _chunk(owner) {}
  int addTexture(scoped_blp_texture_reference texture, LayerSource source = LayerSource::Editor);
  std::size_t num() const { return nTextures; }
  layer_info* getMCLYEntries() { return _layers_info.data(); }
  auto* getAlphamaps() { return &alphamaps; }
  void resetHeightMapping(std::size_t) {}
  void setHeightMappingData(std::size_t, texture_heightmapping_data) {}
  void setHeightTextureOverride(std::size_t, std::unique_ptr<scoped_blp_texture_reference>) {}
};

struct MapChunk
{
  MapTile* mt;
  bool first;
  int px, py;
  std::unique_ptr<TextureSet> texture_set;
  glm::vec3 mVertices[mapbufsize]{};
  std::unique_ptr<std::array<float, mapbufsize>> _saved_heights;
  unsigned _chunk_update_flags = 0, _save_edit_flags = 0;
  std::uint32_t _detail_doodad_stamp = 1;
  bool _doodad_mapping_needs_update = false;
  bool _terrain_normals_pending = false;

  MapChunk(MapTile* tile, int x, int y) : mt(tile), first(x == 0 && y == 0), px(x), py(y), texture_set(std::make_unique<TextureSet>(this)) {}
  void requeueChunkUpdate(unsigned flags);
  void registerChunkUpdate(unsigned flags);
  void endChunkUpdates();
  unsigned getUpdateFlags() const;
  unsigned saveEditFlags() const;
  void clearSaveEditFlags();
  void captureSavedHeights();
  bool hasUnsavedHeightChange() const;
  bool hasUnsavedAdjacentHeightChange() const;
  bool recordedSaveEdits() const;
  void recordCalculatedNormals(bool explicit_edit);
  void commitSavedHoleMask();
  int addTexture(scoped_blp_texture_reference texture);
};

struct MapTile
{
  int id;
  TileIndex index{};
  World* _world = nullptr;
  std::atomic_bool changed{false};
  bool loaded = true;
  bool failStage = false;
  bool failObjectValidation = false;
  std::function<void(Noggit::Formats::ADT::ForeverExportFiles const&)> validateTerrainBorder;
  bool _new_split_tile = false;
  bool _forever_liquid_edited = false;
  unsigned _chunk_update_flags = 0;
  std::string _last_save_failure;
  std::set<unsigned> _forever_object_edits;
  std::array<std::array<std::unique_ptr<MapChunk>, 16>, 16> mChunks;
  explicit MapTile(int tile_id) : id(tile_id), index{tile_id % 64, tile_id / 64}
  {
    for (unsigned y = 0; y < 16; ++y)
      for (unsigned x = 0; x < 16; ++x)
        mChunks[y][x] = std::make_unique<MapChunk>(this, x, y);
  }
  std::set<unsigned> const& foreverObjectEdits() const { return _forever_object_edits; }
  std::string const& lastSaveFailure() const { return _last_save_failure; }
  World* getWorld() const { return _world; }
  void completeForeverSave();
  bool hasPendingForeverEdits() const;
  bool loading_failed() const { return false; }
  MapChunk* getChunk(int x, int y) const { return mChunks[y][x].get(); }
  void markForeverObjectEdited(std::uint32_t uid);
  void markForeverLiquidEdited();
  void registerChunkUpdate(unsigned flags);
  void endChunkUpdates();
  void initEmptyChunks() { throw std::logic_error("Forever must not rebuild a tile on save"); }
  struct FileKey { std::string filepath() const { return "test.adt"; } };
  FileKey file_key() const { return {}; }
  bool validateForeverObjectEdits(World const*)
  {
    if (!failObjectValidation) return true;
    _last_save_failure = "Azeroth tile (" + std::to_string(index.x) + "," + std::to_string(index.z)
      + "): unresolved native placement during final validation";
    return false;
  }
  bool saveTile(World*, derived_save_policy, Noggit::Formats::ADT::ForeverSaveBatch* batch = nullptr)
  {
    staged.push_back(id);
    _last_save_failure.clear();
    if (failStage)
    {
      _last_save_failure = "Azeroth tile (" + std::to_string(index.x) + "," + std::to_string(index.z)
        + "): simulated native save failure (dirty flags retained)";
      return false;
    }
    if (changed.load())
    {
      if (validateTerrainBorder)
      {
        check(batch != nullptr, "A native terrain border was staged without a validation batch");
        batch->validateTerrainBorders.push_back(validateTerrainBorder);
      }
      if (batch)
        batch->files.emplace_back(std::to_string(id), Noggit::Formats::ADT::TerrainBytes{});
      else
      {
        published.push_back(id);
        completeForeverSave();
      }
    }
    return true;
  }
};

void MapChunk::commitSavedHoleMask() { if (first) completed.push_back(mt->id); }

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
std::ostringstream Log, LogError, LogDebug;
struct MapIndex;
struct World
{
  MapIndex& mapIndex;
  std::string basename = "Azeroth";
  struct Horizon
  {
    void update_horizon_tile(MapTile* tile) { refreshed.push_back(tile->id); }
  } horizon;
  std::string coverageError;
  unsigned drains = 0;
  void wait_for_all_tile_updates() { ++drains; }
  std::string const& nativeObjectCoverageError() const { return coverageError; }
  void recalc_norms(MapChunk* chunk) { chunk->recordCalculatedNormals(false); }
  void updateVertexCenter() {}
};

namespace
{
  bool isForeverClient() { return true; }
}

struct MapIndex
{
  struct Entry
  {
    std::unique_ptr<MapTile> tile;
    unsigned flags = 1;
  };
  std::array<std::array<Entry, 64>, 64> mTiles;
  std::string basename = "Azeroth";
  bool changed = false;
  unsigned wdtChecks = 0;
  std::string _last_save_failure;

  MapIndex()
  {
    for (int x = 0; x < 3; ++x)
      mTiles[0][x].tile = std::make_unique<MapTile>(x);
  }
  std::vector<MapTile*> loaded_tiles()
  {
    std::vector<MapTile*> result;
    for (auto const& row : mTiles)
      for (auto const& entry : row)
        if (entry.tile && entry.tile->loaded) result.push_back(entry.tile.get());
    return result;
  }
  void ensureModernWdtInProject() { check(!changed, "Unexpected topology change"); ++wdtChecks; }
  void save() { throw std::logic_error("Unexpected WDT rebuild"); }
  void saveMaxUID() {}
  bool tileLoaded(TileIndex const& tile) const { return mTiles[tile.z][tile.x].tile->loaded; }
  bool hasTile(TileIndex const& tile) const { return getTile(tile) != nullptr; }
  bool has_unsaved_changes(TileIndex const& tile) const
  {
    auto const* target = getTile(tile);
    return target && target->loaded && target->hasPendingForeverEdits();
  }
  MapTile* getTile(TileIndex const& tile) const
  {
    return tile.is_valid() ? mTiles[tile.z][tile.x].tile.get() : nullptr;
  }
  bool canSaveForeverCoverage(World*);
  MapTile* loadTile(TileIndex const& tile) { return mTiles[tile.z][tile.x].tile.get(); }
  void setChanged(TileIndex const& tile);
  void setChanged(MapTile* tile);
  std::string const& lastSaveFailure() const { return _last_save_failure; }
  bool saveall(World*, derived_save_policy);
  bool saveForeverLoadedTiles(World*, derived_save_policy, MapTile* only_tile = nullptr);
  bool saveTile(TileIndex const&, World*, bool, derived_save_policy);
  bool saveChanged(World*, bool, derived_save_policy);
};

struct TerrainRenderFixture
{
  enum { GL_TEXTURE0, GL_TEXTURE_2D_ARRAY, GL_RGB, GL_UNSIGNED_BYTE };
  struct TextureUpload
  {
    unsigned allocations = 0;
    void activeTexture(int) {}
    void bindTexture(int, unsigned) {}
    void texImage3D(auto...) { ++allocations; }
  } gl;
  MapTile* _map_tile;
  bool _alphamap_extended = false;
  unsigned _alphamap_tex = 1;
  void ensureAlphaStorage();
};

namespace ActionFlags { constexpr unsigned eCHUNKS_TERRAIN = 1; }
struct TerrainActionFixture
{
  struct MapView { World* world; World* getWorld() const { return world; } };
  MapView* _map_view;
  unsigned _flags = ActionFlags::eCHUNKS_TERRAIN;
  std::vector<std::pair<MapChunk*, std::array<float, 145 * 3>>> _chunk_terrain_pre, _chunk_terrain_post;
  void apply(bool redo);
};

// PRODUCTION EDIT AND SAVE METHODS

void testLoadedLayersAndUndo()
{
  MapIndex map;
  World world{map};
  MapTile& current = *map.mTiles[0][0].tile;
  MapTile& neighbor = *map.mTiles[0][1].tile;
  auto const context = Noggit::NoggitRenderContext::MAP_VIEW;
  ModernTexChunk tex0;
  for (unsigned index = 0; index < 6; ++index)
  {
    ModernTextureLayer layer;
    layer.file_data_id = 800200 + index;
    layer.effect_id = 100 + index;
    if (index)
    {
      layer.flags = FLAG_USE_ALPHA;
      layer.alpha_offset = tex0.mcal.size();
      tex0.mcal.insert(tex0.mcal.end(), 4096, 50 + index);
    }
    tex0.layers.push_back(layer);
  }
  auto bindAndRender = [&](MapTile* tile) {
    tile->_world = &world;
    auto* chunk = tile->getChunk(0, 0);
    TerrainRenderFixture render{};
    render._map_tile = tile;
    render.ensureAlphaStorage();
    check(render.gl.allocations == 0, "No layers require extra storage before TEX0 binding");
    check(bind_modern_texture_layers(chunk, tex0, context, false, 0) == tex0.layers.size(),
          "Modern texture binding lost layers");
    check(chunk->texture_set->getMCLYEntries()[5].effectID == 105
            && chunk->texture_set->getAlphamaps()->at(4)->getAlpha(4095) == 55
            && chunk->texture_set->_need_lod_texture_map_update,
          "Modern texture binding lost effect IDs, alpha data or render invalidation");
    check(!chunk->saveEditFlags() && !chunk->_doodad_mapping_needs_update && !tile->changed,
          "Native texture binding must not mark a tile as authored");
    render.ensureAlphaStorage();
    render.ensureAlphaStorage();
    check(render._alphamap_extended && render.gl.allocations == 1,
          "Extended native texture layers were not allocated exactly once");
    for (auto& row : tile->mChunks)
      for (auto& entry : row)
      {
        check(entry->getUpdateFlags() & ChunkUpdateFlags::ALPHAMAP, "Extended layers need a full tile re-upload");
        check(!entry->saveEditFlags(), "Render upload leaked into authored texture flags");
        entry->endChunkUpdates();
        entry->captureSavedHeights();
      }
    tile->endChunkUpdates();
    check(!tile->hasPendingForeverEdits() && !tile->changed, "The loaded/rendered tile should remain clean");
  };
  auto loadRows = [&](int start, int end) {
    for (int z = start; z < end; ++z)
      for (int x = 0; x < 5; ++x)
      {
        auto& entry = map.mTiles[z][x];
        if (!entry.tile)
          entry.tile = std::make_unique<MapTile>(z * 64 + x);
        bindAndRender(entry.tile.get());
      }
  };
  loadRows(0, 5);
  Log.str("");
  check(map.saveChanged(&world, false, rebuild)
          && Log.str().find("25 loaded tile(s), 0 changed tile(s)") != std::string::npos,
        "The first viewport should report 25 loaded tiles and no edits");
  loadRows(5, 7);
  Log.str("");
  check(map.saveChanged(&world, false, rebuild) && map.saveall(&world, rebuild)
          && map.saveTile({0, 0}, &world, false, rebuild), "No-edit save mode failed");
  check(Log.str().find("35 loaded tile(s), 0 changed tile(s)") != std::string::npos,
        "Streaming in more neighbors should report 35 loaded tiles and no edits");
  check(staged.empty() && published.empty() && completed.empty() && batches == 0,
        "Load/render without an edit staged or wrote a tile");

  auto* edited = neighbor.getChunk(0, 0);
  auto const texture = BlizzardArchive::Listfile::FileKey{"", 800300};
  check(edited->addTexture(scoped_blp_texture_reference(texture, context)) == 6,
        "Adding an editor texture layer failed");
  edited->endChunkUpdates();
  check(neighbor.hasPendingForeverEdits() && (edited->saveEditFlags() & ChunkUpdateFlags::ALPHAMAP)
          && edited->_doodad_mapping_needs_update,
        "Editor texture change did not survive the render-queue reset");
  check(map.saveChanged(&world, false, rebuild), "Edited texture did not save");
  check(published == std::vector{1} && staged == published && !neighbor.hasPendingForeverEdits(),
        "Texture save wrote the wrong tile or retained stale flags");

  auto* sculpted = current.getChunk(15, 0);
  TerrainActionFixture::MapView view{&world};
  TerrainActionFixture action{&view};
  std::array<float, 145 * 3> original{};
  auto modified = original;
  modified[1] = 0.5f;
  action._chunk_terrain_pre.emplace_back(sculpted, original);
  action._chunk_terrain_post.emplace_back(sculpted, modified);
  clearWrites();
  action.apply(true);
  sculpted->endChunkUpdates();
  auto* seam = neighbor.getChunk(0, 0);
  seam->recordCalculatedNormals(false);
  check(sculpted->hasUnsavedHeightChange() && (seam->saveEditFlags() & ChunkUpdateFlags::NORMALS)
          && neighbor.hasPendingForeverEdits(), "A cross-tile seam did not keep derived normals for the edited height");
  action.apply(false);
  check(!current.hasPendingForeverEdits() && !neighbor.hasPendingForeverEdits(),
        "Undo back to saved heights left pending terrain or neighbor normals");
  check(map.saveChanged(&world, false, rebuild) && staged.empty() && batches == 0,
        "A restored edit staged or published a tile");

  action.apply(true);
  check(current.hasPendingForeverEdits(), "Redo did not become a persistent edit");
  Log.str("");
  check(map.saveChanged(&world, false, rebuild) && published == std::vector{0}
          && sculpted->mVertices[0].y == 0.5f && !current.hasPendingForeverEdits(),
        "Redo did not establish a new saved height snapshot");
  check(Log.str().find("35 loaded tile(s), 1 changed tile(s)") != std::string::npos,
        "The localized sculpt should save exactly one of the 35 loaded tiles");
  clearWrites();
  action.apply(false);
  check(current.hasPendingForeverEdits() && sculpted->mVertices[0].y == 0.0f,
        "Undo after a successful save failed to become a fresh edit");
  check(map.saveall(&world, rebuild) && published == std::vector{0} && batches == 1,
        "Undo after a successful save did not persist");
  staged.clear();
  check(map.saveChanged(&world, false, rebuild) && map.saveall(&world, rebuild)
          && staged.empty() && batches == 1, "Repeat save wrote a completed terrain edit");
}

void testSaveModeSelectionAndFailures()
{
  clearWrites();
  MapIndex map;
  World world{map};
  auto& current = *map.mTiles[0][0].tile;
  auto& neighbor = *map.mTiles[0][1].tile;
  auto& distant = *map.mTiles[0][2].tile;
  for (auto* tile : {&current, &neighbor, &distant}) tile->_world = &world;
  distant.loaded = false;

  world.coverageError = "Azeroth tile (1,0): unresolved placement 1234";
  check(!map.saveall(&world, rebuild) && staged.empty() && map.wdtChecks == 0
          && map.lastSaveFailure().find(world.coverageError) != std::string::npos,
        "Object coverage failure did not block staging with the source tile and reason");
  world.coverageError.clear();
  world.drains = 0;
  check(map.saveChanged(&world, false, rebuild), "No-edit Save Changed failed");
  check(staged.empty() && published.empty() && completed.empty(), "No-edit Save Changed touched tile data");
  check(world.drains == 1 && map.wdtChecks == 1, "No-edit Save Changed skipped its preflight");

  neighbor.getChunk(0, 0)->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
  check(map.saveChanged(&world, false, rebuild), "Save Changed failed");
  check(staged == std::vector{1} && published == staged && completed == staged && refreshed == staged,
        "Save Changed did not publish just the changed loaded tile");
  check(!neighbor.changed && batches == 1, "Save Changed did not complete");

  current.getChunk(0, 0)->registerChunkUpdate(ChunkUpdateFlags::FLAGS);
  distant.getChunk(0, 0)->registerChunkUpdate(ChunkUpdateFlags::FLAGS);
  staged.clear();
  check(map.saveall(&world, rebuild), "Save All failed");
  check(staged == std::vector{0} && published == staged && distant.changed,
        "Save All did not process exactly the pending loaded tiles");
  check(batches == 2 && !current.changed, "Save All did not complete");

  distant.loaded = true;
  current.markForeverObjectEdited(65746653);
  neighbor.markForeverObjectEdited(65746653);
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

  neighbor._forever_object_edits.clear();
  published.clear();
  current.failStage = true;
  check(!map.saveTile({0, 0}, &world, false, rebuild)
          && map.lastSaveFailure().find("Azeroth tile (0,0): simulated native save failure") != std::string::npos
          && current.hasPendingForeverEdits(),
        "Save Current did not propagate the current tile's failure reason and retain its edit");
  current.failStage = false;
  staged.clear();
  check(map.saveTile({0, 0}, &world, false, rebuild), "Single-tile Save Current failed");
  check(staged == std::vector{0} && published == staged && !current.changed && neighbor.changed
          && map.lastSaveFailure().empty(),
        "Save Current affected other tiles");

  current.markForeverObjectEdited(10);
  neighbor.markForeverObjectEdited(20);
  current.getChunk(0, 0)->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
  neighbor.getChunk(0, 0)->registerChunkUpdate(ChunkUpdateFlags::HOLES);
  neighbor.failStage = true;
  staged.clear();
  published.clear();
  completed.clear();
  refreshed.clear();
  auto const committed_batches = batches;
  check(!map.saveChanged(&world, false, rebuild), "A staging failure should fail Save Changed");
  check(staged == std::vector{0, 1} && published.empty() && completed.empty() && refreshed.empty(),
        "Staging failure published or completed an earlier tile");
  check(map.lastSaveFailure().find("Azeroth tile (1,0): simulated native save failure") != std::string::npos,
        "Save Changed lost the tile and validation reason from the failed staging operation");
  check(current.changed && neighbor.changed && current.foreverObjectEdits() == std::set<unsigned>{10}
        && neighbor.foreverObjectEdits() == std::set<unsigned>{20} && batches == committed_batches
        && (current.getChunk(0, 0)->saveEditFlags() & ChunkUpdateFlags::ALPHAMAP)
        && (neighbor.getChunk(0, 0)->saveEditFlags() & ChunkUpdateFlags::HOLES),
        "Staging failure discarded pending edits");

  neighbor.failStage = false;
  neighbor.failObjectValidation = true;
  staged.clear();
  check(!map.saveChanged(&world, false, rebuild) && staged == std::vector{0, 1, 2}
          && published.empty() && completed.empty() && current.hasPendingForeverEdits()
          && neighbor.hasPendingForeverEdits() && distant.hasPendingForeverEdits()
          && map.lastSaveFailure().find("Azeroth tile (1,0): unresolved native placement") != std::string::npos,
        "Final object validation committed an incomplete batch or discarded the failure reason");
  neighbor.failObjectValidation = false;
  failCommit = true;
  check(!map.saveall(&world, rebuild) && published.empty() && completed.empty() && current.changed && neighbor.changed
          && map.lastSaveFailure() == "Simulated batch commit failure",
        "Batch commit failure discarded pending edits");

  failCommit = false;
  check(map.saveChanged(&world, false, rebuild), "Retry after staging or commit failure failed");
  check(published == std::vector{0, 1, 2} && completed == published && refreshed == published
        && !current.changed && !neighbor.changed && !distant.changed && map.lastSaveFailure().empty(),
        "Retry did not publish and complete every affected tile together");
}

void testTerrainBorderBatches()
{
  using namespace Noggit::Formats::ADT;
  clearWrites();
  MapIndex map;
  World world{map};
  auto& west = *map.mTiles[0][0].tile;
  auto& east = *map.mTiles[0][1].tile;
  west._world = east._world = &world;
  auto* west_edge = west.getChunk(15, 7);
  auto* east_edge = east.getChunk(0, 7);
  west_edge->captureSavedHeights();
  east_edge->captureSavedHeights();
  west_edge->mVertices[8].y = east_edge->mVertices[0].y = 2.f;
  west_edge->registerChunkUpdate(ChunkUpdateFlags::VERTEX);
  east_edge->registerChunkUpdate(ChunkUpdateFlags::VERTEX);

  std::vector<int> checked_tiles;
  auto validate_shared_edge = [&](int tile, int neighbor, ForeverExportFiles const& files)
  {
    checked_tiles.push_back(tile);
    auto const tiles = stagedTileIds(files);
    if (std::ranges::find(tiles, neighbor) == tiles.end())
      throw std::runtime_error("The terrain edit needs the matching candidate of Forever tile "
                               + std::to_string(neighbor) + ",0. Use Save Changed or Save All.");
    if (west_edge->mVertices[8].y != east_edge->mVertices[0].y)
      throw std::runtime_error("The candidate edges disagree between Forever tiles 0,0 and 1,0.");
  };
  west.validateTerrainBorder = [&](auto const& files) { validate_shared_edge(0, 1, files); };
  east.validateTerrainBorder = [&](auto const& files) { validate_shared_edge(1, 0, files); };

  for (int tile : {0, 1})
  {
    clearWrites();
    checked_tiles.clear();
    auto const missing = "matching candidate of Forever tile " + std::to_string(1 - tile) + ",0";
    check(!map.saveTile({tile, 0}, &world, false, rebuild) && staged == std::vector{tile}
            && map.lastSaveFailure().find(missing) != std::string::npos
            && checked_tiles == staged && published.empty() && completed.empty() && batches == 0
            && west.hasPendingForeverEdits() && east.hasPendingForeverEdits(),
          "Save Current published a height edit with a pending counterpart on the neighboring tile");
  }

  clearWrites();
  checked_tiles.clear();
  east.failStage = true;
  check(!map.saveChanged(&world, false, rebuild) && staged == std::vector{0, 1}
          && checked_tiles.empty() && published.empty() && completed.empty()
          && west.hasPendingForeverEdits() && east.hasPendingForeverEdits(),
        "A neighbor's staging failure validated or published a partial terrain batch");

  clearWrites();
  east.failStage = false;
  east_edge->mVertices[0].y = 3.f;
  check(!map.saveall(&world, rebuild) && staged == std::vector{0, 1}
          && checked_tiles == std::vector{0} && published.empty() && completed.empty() && batches == 0
          && map.lastSaveFailure().find("candidate edges disagree") != std::string::npos
          && west.hasPendingForeverEdits() && east.hasPendingForeverEdits(),
        "Border validation failed to hold the full staged batch with mismatched edges");

  clearWrites();
  checked_tiles.clear();
  east_edge->mVertices[0].y = 2.f;
  failCommit = true;
  auto const commit_failed = !map.saveChanged(&world, false, rebuild);
  failCommit = false;
  check(commit_failed && staged == std::vector{0, 1} && checked_tiles == staged
          && published.empty() && completed.empty() && refreshed.empty() && batches == 0
          && west.hasPendingForeverEdits() && east.hasPendingForeverEdits(),
        "A commit failure discarded either tile after successful border validation");

  clearWrites();
  checked_tiles.clear();
  check(map.saveChanged(&world, false, rebuild) && staged == std::vector{0, 1}
          && checked_tiles == staged && published == staged && completed == staged && refreshed == staged
          && batches == 1 && !west.hasPendingForeverEdits() && !east.hasPendingForeverEdits()
          && map.lastSaveFailure().empty(),
        "Save Changed failed to validate, publish and complete the matching terrain tiles together");
}

void testUnloadedTerrainCompanion()
{
  using namespace Noggit::Formats::ADT;
  clearWrites();
  MapIndex map;
  World world{map};
  auto& current = *map.mTiles[0][0].tile;
  auto& companion = *map.mTiles[0][1].tile;
  current._world = companion._world = &world;
  companion.loaded = false;
  auto* edge = current.getChunk(15, 7);
  edge->captureSavedHeights();
  edge->mVertices[7].y = 2.f;
  edge->registerChunkUpdate(ChunkUpdateFlags::VERTEX);

  BlizzardArchive::ClientData client;
  std::string const current_root = "world/maps/azeroth/azeroth_0_0.adt";
  std::string const current_lod = "world/maps/azeroth/azeroth_0_0_lod.adt";
  std::string const adjacent_root = "world/maps/azeroth/azeroth_1_0.adt";
  std::string const adjacent_lod = "world/maps/azeroth/azeroth_1_0_lod.adt";
  client.assets = {{current_root, {1}}, {current_lod, {2}}, {adjacent_root, {3}}};
  ForeverExportFiles candidates{{current_root, {5}}, {current_lod, {6}}};
  auto& verified = TerrainLodUpdater::verified_sources;
  verified.clear();
  unsigned border_checks = 0;
  current.validateTerrainBorder = [&](auto const& files)
  {
    ++border_checks;
    check(stagedTileIds(files) == std::vector{0} && !companion.loaded,
          "Checking the apron pulled an unmodified, unloaded neighbor into the save set");
    validate_forever_terrain_borders(world, current.index, &client, candidates, {{1, 0}});
  };

  check(!map.saveChanged(&world, false, rebuild) && staged == std::vector{0}
          && border_checks == 1 && published.empty() && completed.empty() && current.hasPendingForeverEdits()
          && map.lastSaveFailure().find("border shared with tile 1,0") != std::string::npos
          && map.lastSaveFailure().find(adjacent_lod) != std::string::npos && verified.empty(),
        "Missing companion backing did not hold the edit for a retry");
  clearWrites();
  client.assets[adjacent_lod] = {4};
  check(map.saveTile({0, 0}, &world, false, rebuild) && staged == std::vector{0}
          && border_checks == 2 && published == staged && completed == staged && refreshed == staged
          && !companion.loaded && !companion.hasPendingForeverEdits() && !current.hasPendingForeverEdits()
          && verified == std::vector{std::array<unsigned, 8>{1, 2, 5, 6, 3, 4, 3, 4}}
          && batches == 1 && map.lastSaveFailure().empty(),
        "Save Current did not publish just the edited tile after verifying an unloaded companion");

  candidates.emplace_back("World\\Maps\\Azeroth\\Azeroth_1_0.adt", TerrainBytes{7});
  candidates.emplace_back("World\\Maps\\Azeroth\\Azeroth_1_0_lod.adt", TerrainBytes{8});
  validate_forever_terrain_borders(world, current.index, &client, candidates, {{1, 0}});
  check(verified.back() == std::array<unsigned, 8>{1, 2, 5, 6, 3, 4, 7, 8},
        "Border verification ignored the staged companion or altered its native reference");
}

int main()
{
  testLoadedLayersAndUndo();
  testSaveModeSelectionAndFailures();
  testTerrainBorderBatches();
  testUnloadedTerrainCompanion();
  std::cout << "Forever tile load, edit epochs, Save Changed, Save All and Save Current passed\n";
}
