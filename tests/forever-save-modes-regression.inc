// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "qt_keywords.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <forward_list>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>
#include <glm/geometric.hpp>
#include <noggit/MapHeaders.h>
#include <noggit/Alphamap.hpp>
#include <noggit/map_enums.hpp>
#include <noggit/tool_enums.hpp>
#include <math/trig.hpp>

#define ZoneScoped ((void)0)
#define NOGGIT_CUR_ACTION (_terrain_action)

namespace misc
{
  float getShortestDist(float x, float z, float squareX, float squareZ, float unitSize);
}

namespace
{
  void check(bool condition, char const* message)
  {
    if (!condition) throw std::runtime_error(message);
  }

  std::vector<int> staged, published, completed, refreshed;
  struct SaveFailureCapture
  {
    std::vector<int> tiles;
    std::string reason;
  };
  std::vector<SaveFailureCapture> captured_failures;
  unsigned batches = 0;
  bool failCommit = false;

  void clearWrites()
  {
    staged.clear();
    published.clear();
    completed.clear();
    refreshed.clear();
    captured_failures.clear();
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
  // The real native save fixture exercises terrain LOD negotiation. Here the
  // staged files are markers for the surrounding save and edit lifecycle.
  std::optional<ForeverExportFiles> coordinate_forever_lod_batch(ForeverSaveBatch const&)
  {
    return std::nullopt;
  }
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
    static inline bool reject_border = false;
    static void verifySharedBorder(TerrainLodBorderTile const& current, TerrainLodBorderTile const& neighbor,
                                   int dx, int dz)
    {
      check(dx == 1 && dz == 0, "Unexpected mock companion direction");
      verified_sources.push_back({current.root_before.at(0), current.lod_before.at(0),
        current.root_after.at(0), current.lod_after.at(0), neighbor.root_before.at(0), neighbor.lod_before.at(0),
        neighbor.root_after.at(0), neighbor.lod_after.at(0)});
      if (reject_border) throw std::runtime_error("Shared ROOT mismatch");
    }
  };
}

constexpr auto rebuild = derived_save_policy::rebuild;
struct World;
struct MapTile;
struct TerrainActionFixture;
static constexpr std::size_t mapbufsize = 145;
struct TileIndex
{
  int x = 0, z = 0;
  TileIndex() = default;
  TileIndex(int x_coord, int z_coord) : x(x_coord), z(z_coord) {}
  explicit TileIndex(glm::vec3 const& pos)
    : x(static_cast<int>(std::floor(pos.x / TILESIZE))), z(static_cast<int>(std::floor(pos.z / TILESIZE))) {}
  bool is_valid() const { return x >= 0 && x < 64 && z >= 0 && z < 64; }
};

struct SceneObject
{
  std::uint32_t uid = 0;
  glm::vec3 pos{};
  std::vector<TileIndex> coverage;
  std::array<float, 2> y_bounds{};
  void recalcExtents() { y_bounds = {pos.y - 2.f, pos.y + 8.f}; }
};
struct ModelInstance : SceneObject {};
struct WMOInstance : SceneObject {};
using selected_object_type = SceneObject*;
using selection_type = std::variant<selected_object_type, std::monostate>;
constexpr auto eEntry_MapChunk = 1u;

std::string captured_border_failure;
void capture_forever_terrain_border_failure(World const&, TileIndex const&, TileIndex const&,
  Noggit::Formats::ADT::TerrainLodBorderTile const&, Noggit::Formats::ADT::TerrainLodBorderTile const&,
  int, int, std::string_view failure)
{
  captured_border_failure = failure;
}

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
  float xbase = 0.f, zbase = 0.f;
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
  auto const* savedHeights() const { return _saved_heights.get(); }
  bool hasUnsavedHeightChange() const;
  bool hasUnsavedAdjacentHeightChange() const;
  bool recordedSaveEdits() const;
  void recordCalculatedNormals(bool explicit_edit);
  void commitSavedHoleMask();
  int addTexture(scoped_blp_texture_reference texture);
  bool GetVertex(float, float, glm::vec3*);
  bool changeTerrain(glm::vec3 const&, float, float, int, float);
  bool flattenTerrain(glm::vec3 const&, float, float, int, flatten_mode const&, glm::vec3 const&, math::degrees, math::degrees);
  bool blurTerrain(glm::vec3 const&, float, float, int, flatten_mode const&);
  static bool changeTerrainProcessVertex(glm::vec3 const&, glm::vec3 const&, float&, float, float, int);
  static std::optional<float> flattenHeightAt(glm::vec3 const&, glm::vec3 const&, float, float, int,
    flatten_mode const&, glm::vec3 const&, math::degrees, math::degrees);
  static std::optional<float> blurHeightAt(glm::vec3 const&, glm::vec3 const&, float, float, int,
    flatten_mode const&, World const&, bool require_finite = true);
};

struct MapTile
{
  int id;
  TileIndex index{};
  float xbase, zbase;
  World* _world = nullptr;
  std::atomic_bool changed{false};
  bool loaded = true;
  bool failLoad = false;
  unsigned load_waits = 0;
  bool failStage = false;
  bool failObjectValidation = false;
  std::function<void(Noggit::Formats::ADT::ForeverExportFiles const&)> validateTerrainBorder;
  bool _new_split_tile = false;
  bool _forever_liquid_edited = false;
  unsigned _chunk_update_flags = 0;
  std::string _last_save_failure;
  std::set<unsigned> _forever_object_edits;
  std::array<std::array<std::unique_ptr<MapChunk>, 16>, 16> mChunks;
  explicit MapTile(int tile_id) : id(tile_id), index{tile_id % 64, tile_id / 64},
    xbase(index.x * TILESIZE), zbase(index.z * TILESIZE)
  {
    for (unsigned y = 0; y < 16; ++y)
      for (unsigned x = 0; x < 16; ++x)
      {
        mChunks[y][x] = std::make_unique<MapChunk>(this, x, y);
        mChunks[y][x]->xbase = xbase + x * CHUNKSIZE;
        mChunks[y][x]->zbase = zbase + y * CHUNKSIZE;
      }
  }
  std::set<unsigned> const& foreverObjectEdits() const { return _forever_object_edits; }
  std::string const& lastSaveFailure() const { return _last_save_failure; }
  static void captureForeverSaveFailure(std::vector<MapTile*> const& tiles, std::string_view reason)
  {
    SaveFailureCapture capture{{}, std::string(reason)};
    for (auto const* tile : tiles) capture.tiles.push_back(tile->id);
    captured_failures.push_back(std::move(capture));
  }
  World* getWorld() const { return _world; }
  void completeForeverSave();
  bool hasPendingForeverEdits() const;
  bool loading_failed() const { return failLoad; }
  bool finishedLoading() const { return loaded; }
  void wait_until_loaded() { ++load_waits; loaded = true; }
  MapChunk* getChunk(int x, int y) const { return mChunks[y][x].get(); }
  bool GetVertex(float, float, glm::vec3*);
  std::vector<MapChunk*> chunks_in_range(glm::vec3 const&, float) const;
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
  TerrainActionFixture* _terrain_action = nullptr;
  struct ModelStorage
  {
    std::vector<ModelInstance> m2s;
    std::vector<WMOInstance> wmos;
    void for_each_m2_instance(auto read) { for (auto& model : m2s) read(model); }
    void for_each_wmo_instance(auto read) { for (auto& model : wmos) read(model); }
  } _model_instance_storage;
  struct ModelCoverageChange
  {
    std::uint32_t uid;
    model_update update;
    std::array<float, 2> y_bounds;
  };
  std::vector<ModelCoverageChange> model_coverage_changes;
  struct Horizon
  {
    void update_horizon_tile(MapTile* tile) { refreshed.push_back(tile->id); }
  } horizon;
  std::string coverageError;
  unsigned drains = 0;
  void wait_for_all_tile_updates() { ++drains; }
  std::string const& nativeObjectCoverageError() const { return coverageError; }
  void recalc_norms(MapChunk* chunk, bool explicit_edit = false) const { chunk->recordCalculatedNormals(explicit_edit); }
  void updateVertexCenter() {}
  template<typename Fun>
  bool for_all_chunks_in_range(glm::vec3 const&, float, Fun&&);
  template<typename Fun, typename Post>
  bool for_all_chunks_in_range(glm::vec3 const&, float, Fun&&, Post&&);
  MapChunk* loadedForeverTerrainChunk(int x, int z) const;
  void refreshForeverTerrainNormals(std::vector<MapChunk*> const&) const;
  bool applyForeverTerrainBrush(glm::vec3 const&, float, std::function<std::optional<float>(glm::vec3 const&)> const&);
  bool GetVertex(float, float, glm::vec3*) const;
  bool changeTerrain(glm::vec3 const&, float, float, int, float);
  void changeObjectsWithTerrain(glm::vec3 const&, float, float, int, float, bool, bool);
  std::vector<selected_object_type> getObjectsInRange(glm::vec3 const&, float, bool, bool, bool);
  void updateTilesEntry(selection_type, model_update);
  void move_model(selection_type, float, float, float);
  void flattenTerrain(glm::vec3 const&, float, float, int, flatten_mode const&, glm::vec3 const&, math::degrees, math::degrees);
  void blurTerrain(glm::vec3 const&, float, float, int, flatten_mode const&);

  // The image-mask and vertex-selection tools are outside this unmasked brush fixture.
  std::vector<std::pair<SceneObject*, float>> getObjectsGroundDistance(glm::vec3 const&, float, bool, bool)
  { throw std::logic_error("Unexpected masked stroke"); }
  glm::vec3 get_ground_height(glm::vec3) { throw std::logic_error("Unexpected masked stroke"); }
  void set_model_pos(SceneObject*, glm::vec3) { throw std::logic_error("Unexpected masked stroke"); }
  void stamp(glm::vec3 const&, float, int*, float, float, int, bool) { throw std::logic_error("Unexpected masked stroke"); }
  void selectVertices(glm::vec3 const&, float) { throw std::logic_error("Unexpected vertex selection"); }
  bool deselectVertices(glm::vec3 const&, float) { throw std::logic_error("Unexpected vertex selection"); }
  void clearVertexSelection() { throw std::logic_error("Unexpected vertex selection"); }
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
  std::vector<MapTile*> tiles_in_range(glm::vec3 const& pos, float radius)
  {
    std::vector<MapTile*> result;
    for (auto* tile : loaded_tiles())
      if (misc::getShortestDist(pos.x, pos.z, tile->xbase, tile->zbase, TILESIZE) <= radius)
        result.push_back(tile);
    return result;
  }
  void ensureModernWdtInProject() { check(!changed, "Unexpected topology change"); ++wdtChecks; }
  void save() { throw std::logic_error("Unexpected WDT rebuild"); }
  void saveMaxUID() {}
  bool tileLoaded(TileIndex const& tile) const
  {
    auto const* target = getTile(tile);
    return target && target->loaded;
  }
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
  std::map<SceneObject*, glm::vec3> transformed_objects;
  void registerObjectTransformed(SceneObject* object) { transformed_objects.try_emplace(object, object->pos); }
  void registerChunkTerrainChange(MapChunk* chunk);
  void finish();
  void apply(bool redo);
};

void World::updateTilesEntry(selection_type entry, model_update update)
{
  auto* object = std::get<SceneObject*>(entry);
  model_coverage_changes.push_back({object->uid, update, object->y_bounds});
  for (auto const& coordinates : object->coverage)
    mapIndex.getTile(coordinates)->markForeverObjectEdited(object->uid);
}

struct TerrainToolFixture
{
  struct Slider { float amount; float value() const { return amount; } };
  struct Toggle { bool active = false; bool isChecked() const { return active; } };
  struct Mask
  {
    bool isEnabled() const { return false; }
    bool getBrushMode() const { return false; }
  } mask;
  Slider radius{14 * UNITSIZE}, speed{1.f}, inner_radius{0.f};
  Toggle snap_wmo, snap_m2;
  Slider* _radius_slider = &radius;
  Slider* _speed_slider = &speed;
  Slider* _inner_radius_slider = &inner_radius;
  Toggle* _snap_wmo_objects_chkbox = &snap_wmo;
  Toggle* _snap_m2_objects_chkbox = &snap_m2;
  Mask* _image_mask_group = &mask;
  int _edit_type = eTerrainType_Linear;
  int _mask_image = 0;
  math::degrees _vertex_angle{0.f}, _vertex_orientation{0.f};
  void changeTerrain(World*, glm::vec3 const&, float);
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
  check(sculpted->hasUnsavedHeightChange() && (seam->saveEditFlags() & ChunkUpdateFlags::NORMALS)
          && neighbor.hasPendingForeverEdits(), "A cross-tile seam did not keep derived normals for the edited height");
  action.apply(false);
  check(!current.hasPendingForeverEdits() && !neighbor.hasPendingForeverEdits(),
        "Undo back to saved heights left pending terrain or neighbor normals");
  check(map.saveChanged(&world, false, rebuild) && staged.empty() && batches == 0,
        "A restored edit staged or published a tile");

  sculpted = current.getChunk(7, 7);
  action._chunk_terrain_pre.front().first = sculpted;
  action._chunk_terrain_post.front().first = sculpted;
  action.apply(true);
  check(current.hasPendingForeverEdits(), "A localized redo did not become a persistent edit");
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
  check(!captured_failures.empty() && captured_failures.back().tiles == std::vector{0, 1, 2}
          && captured_failures.back().reason == map.lastSaveFailure(),
        "Staging failure did not capture all pending tiles, including the unvisited tile");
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
  check(captured_failures.back().tiles == std::vector{0, 1, 2}
          && captured_failures.back().reason == map.lastSaveFailure(),
        "Post-staging refusal did not capture each pending tile");
  neighbor.failObjectValidation = false;
  failCommit = true;
  check(!map.saveall(&world, rebuild) && published.empty() && completed.empty() && current.changed && neighbor.changed
          && map.lastSaveFailure() == "Simulated batch commit failure",
        "Batch commit failure discarded pending edits");
  check(captured_failures.back().tiles == std::vector{0, 1, 2}
          && captured_failures.back().reason == map.lastSaveFailure(),
        "Commit failure did not capture the full set of pending tiles");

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
  TerrainLodUpdater::reject_border = true;
  bool refused = false;
  try { validate_forever_terrain_borders(world, current.index, &client, candidates, {{1, 0}}); }
  catch (std::runtime_error const& error) { refused = std::string_view{error.what()}.ends_with("Shared ROOT mismatch"); }
  TerrainLodUpdater::reject_border = false;
  check(refused && captured_border_failure == "Shared ROOT mismatch",
        "Batch border failure did not preserve its original error and capture the two attempted candidates");
}

struct BrushScene
{
  MapIndex map;
  World world{map};
  TerrainActionFixture::MapView view{&world};
  TerrainActionFixture action{&view};

  BrushScene() { world._terrain_action = &action; }

  MapTile& load(int x, int z)
  {
    auto& tile = map.mTiles[z][x].tile;
    tile = std::make_unique<MapTile>(z * 64 + x);
    tile->_world = &world;
    for (auto& chunks : tile->mChunks)
      for (auto& chunk : chunks)
        for (int row = 0, vertex = 0; row < 17; ++row)
          for (int col = 0; col < (row % 2 ? 8 : 9); ++col, ++vertex)
          {
            auto const dx = col * UNITSIZE + (row % 2 ? 0.5f * UNITSIZE : 0.f);
            auto const dz = row * 0.5f * UNITSIZE;
            chunk->mVertices[vertex] = {chunk->xbase + dx, 0.f, chunk->zbase + dz};
          }
    return *tile;
  }

  void capture() const
  {
    for (auto const& row : map.mTiles)
      for (auto const& entry : row)
        if (entry.tile && entry.tile->getWorld())
          for (auto const& chunks : entry.tile->mChunks)
            for (auto const& chunk : chunks)
              chunk->captureSavedHeights();
  }
};

struct SeamCopy
{
  MapChunk* chunk;
  unsigned vertex;
  glm::vec3& position() const { return chunk->mVertices[vertex]; }
};

std::array<SeamCopy, 4> roundedSeamCopies(BrushScene& scene)
{
  auto& west = scene.load(31, 26);
  auto& east = scene.load(32, 26);
  return {{{west.getChunk(15, 10), 144}, {east.getChunk(0, 10), 136},
           {west.getChunk(15, 11), 8}, {east.getChunk(0, 11), 0}}};
}

void expectSeamHeight(std::array<SeamCopy, 4> const& copies, float expected)
{
  for (auto const& copy : copies)
    check(copy.position().y == expected, "The authored brush height disagrees between seam copies");
}

void expectBrushAction(std::array<SeamCopy, 4> const& copies, TerrainActionFixture const& action)
{
  for (auto const& copy : copies)
  {
    check(std::ranges::count_if(action._chunk_terrain_pre, [&](auto const& saved) { return saved.first == copy.chunk; }) == 1,
          "The stroke did not register each seam owner exactly once for Undo");
    auto const flags = copy.chunk->saveEditFlags();
    check((flags & (ChunkUpdateFlags::VERTEX | ChunkUpdateFlags::NORMALS))
            == (ChunkUpdateFlags::VERTEX | ChunkUpdateFlags::NORMALS),
          "The stroke did not preserve both the seam height and derived normals for save");
  }
}

void testBrushAtRoundedSharedPosition()
{
  clearWrites();
  BrushScene scene;
  auto const copies = roundedSeamCopies(scene);
  constexpr float base = std::bit_cast<float>(0x41ecaa27u);
  for (auto const& copy : copies) copy.position().y = base;
  scene.capture();
  auto& east = *scene.map.mTiles[26][32].tile;
  east.loaded = false;

  auto const near = copies[0].position();
  auto const far = copies[3].position();
  check(std::bit_cast<std::uint32_t>(near.x) == 0x46855555u
        && std::bit_cast<std::uint32_t>(near.z) == 0x465e6554u
        && std::bit_cast<std::uint32_t>(far.z) == 0x465e6555u,
        "The geometry does not reproduce the captured one-ULP brush boundary");
  auto const radius = (far.z - near.z) * 0.5f;
  auto delta = 0.125f;
  check(copies[0].chunk->changeTerrainProcessVertex(near, near, delta, radius, 0.f, eTerrainType_Flat)
        && !copies[3].chunk->changeTerrainProcessVertex(near, far, delta, radius, 0.f, eTerrainType_Flat),
        "The one-ULP fixture did not distinguish direct brush intersections");
  scene.world.changeTerrain(near, 0.125f, radius, eTerrainType_Flat, 0.f);
  expectSeamHeight(copies, base);
  check(!east.loaded, "A stamp outside the canonical radius loaded a companion");
  scene.world.changeTerrain(far, 0.125f, radius, eTerrainType_Flat, 0.f);
  check(east.loaded && east.load_waits == 1, "An edited shared sample failed to load its companion exactly once");
  expectSeamHeight(copies, base + 0.125f);
  scene.world.changeTerrain(near, 0.25f, radius * 3.f, eTerrainType_Flat, 0.f);
  scene.world.changeTerrain(far, -0.0625f, radius, eTerrainType_Flat, 0.f);
  constexpr float edited = base + 0.3125f;
  expectSeamHeight(copies, edited);
  expectBrushAction(copies, scene.action);
  auto* normal_only = scene.map.mTiles[26][31].tile->getChunk(14, 10);
  check((normal_only->saveEditFlags() & (ChunkUpdateFlags::VERTEX | ChunkUpdateFlags::NORMALS))
          == ChunkUpdateFlags::NORMALS,
        "The brush did not refresh the loaded normal halo outside its height samples");

  scene.action.finish();
  scene.action.apply(false);
  expectSeamHeight(copies, base);
  check(scene.map.saveChanged(&scene.world, false, rebuild) && staged.empty() && published.empty(),
        "Undoing both ADTs to their saved heights staged a seam or normals");
  clearWrites();
  scene.action.apply(true);
  expectSeamHeight(copies, edited);
  expectBrushAction(copies, scene.action);
  check(scene.map.saveChanged(&scene.world, false, rebuild) && published == std::vector{26 * 64 + 31, 26 * 64 + 32}
          && completed == published && batches == 1,
        "Redo did not commit both edited ADTs together");

  BrushScene reopened;
  auto const reopened_copies = roundedSeamCopies(reopened);
  for (auto const& copy : reopened_copies) copy.position().y = edited;
  reopened.capture();
  clearWrites();
  check(reopened.map.saveall(&reopened.world, rebuild) && staged.empty(),
        "Reopening matching committed seam heights created extra edits");
  reopened.world.changeTerrain(far, 0.0625f, radius, eTerrainType_Flat, 0.f);
  expectSeamHeight(reopened_copies, edited + 0.0625f);
  check(reopened.map.saveChanged(&reopened.world, false, rebuild) && published == std::vector{26 * 64 + 31, 26 * 64 + 32}
          && completed == published && batches == 1,
        "A new brush after reopening did not commit the same connected tiles");
}

void testBrushAtInheritedFourTileCorner()
{
  clearWrites();
  BrushScene scene;
  auto& northwest = scene.load(0, 0);
  auto& northeast = scene.load(1, 0);
  auto& southwest = scene.load(0, 1);
  auto& southeast = scene.load(1, 1);
  std::array<SeamCopy, 4> const copies{{{northwest.getChunk(15, 15), 144},
    {northeast.getChunk(0, 15), 136}, {southwest.getChunk(15, 0), 8}, {southeast.getChunk(0, 0), 0}}};
  std::array original{2.f, 4.f, 6.f, 8.f};
  for (unsigned i = 0; i < copies.size(); ++i) copies[i].position().y = original[i];
  auto& untouched_west = northwest.getChunk(15, 15)->mVertices[110].y;
  auto& untouched_east = northeast.getChunk(0, 15)->mVertices[102].y;
  untouched_west = 16.f;
  untouched_east = 17.f;
  scene.capture();

  auto const offset = 0.2f * UNITSIZE;
  auto const radius = 0.6f * UNITSIZE;
  scene.world.changeTerrain({TILESIZE + offset, 0.f, TILESIZE + offset}, 1.f, radius, eTerrainType_Flat, 0.f);
  expectSeamHeight(copies, 3.f);
  scene.world.changeTerrain({TILESIZE - offset, 0.f, TILESIZE - offset}, -0.25f, radius, eTerrainType_Flat, 0.f);
  scene.world.changeTerrain({TILESIZE + offset, 0.f, TILESIZE - offset}, 0.5f, radius, eTerrainType_Flat, 0.f);
  expectSeamHeight(copies, 3.25f);
  expectBrushAction(copies, scene.action);
  unsigned corner_callbacks = 0;
  scene.world.applyForeverTerrainBrush({TILESIZE, 0.f, TILESIZE}, 0.25f * UNITSIZE,
    [&](glm::vec3 const& vertex) -> std::optional<float> {
      if (vertex.x == TILESIZE && vertex.z == TILESIZE) ++corner_callbacks;
      return std::nullopt;
    });
  check(corner_callbacks == 1, "The same logical corner vertex reached the brush calculator more than once");
  check(untouched_west == 16.f && untouched_east == 17.f,
        "A stroke repaired an unrelated inherited height difference");

  scene.action.finish();
  scene.action.apply(false);
  for (unsigned i = 0; i < copies.size(); ++i)
    check(copies[i].position().y == original[i], "Undo did not restore the inherited corner heights");
  check(scene.map.saveChanged(&scene.world, false, rebuild) && staged.empty() && published.empty(),
        "Undoing the corner staged an inherited height discrepancy");
  clearWrites();
  scene.action.apply(true);
  expectSeamHeight(copies, 3.25f);
  check(scene.map.saveall(&scene.world, rebuild) && published == std::vector{0, 1, 64, 65}
          && completed == published && batches == 1 && untouched_west == 16.f && untouched_east == 17.f,
        "Redo failed to commit the four edited tiles or left unrelated inherited samples changed");
}

void testBrushWithFailedCompanionLoad()
{
  clearWrites();
  BrushScene scene;
  auto const copies = roundedSeamCopies(scene);
  constexpr float base = std::bit_cast<float>(0x41ecaa27u);
  for (auto const& copy : copies) copy.position().y = base;
  scene.capture();
  auto& east = *scene.map.mTiles[26][32].tile;
  east.loaded = false;
  east.failLoad = true;
  auto const center = copies[0].position();
  check(!scene.world.changeTerrain(center, 0.125f, 0.25f * UNITSIZE, eTerrainType_Flat, 0.f),
        "The brush reported success despite a failed terrain load");
  check(east.load_waits == 1, "The brush did not attempt to load its missing companion");
  expectSeamHeight(copies, base);
  auto& model = scene.world._model_instance_storage.m2s.emplace_back();
  model.uid = 139983;
  model.pos = center + glm::vec3(0.f, 5.f, 0.f);
  model.coverage = {{31, 26}};
  model.recalcExtents();
  auto const original = model.pos;
  TerrainToolFixture tool;
  tool.radius.amount = 0.25f * UNITSIZE;
  tool.snap_m2.active = true;
  tool.changeTerrain(&scene.world, center, 0.125f);
  check(model.pos == original && scene.world.model_coverage_changes.empty(),
        "The terrain tool snapped an object after its terrain stamp failed");
  check(scene.map.saveChanged(&scene.world, false, rebuild) && staged.empty()
          && published.empty() && completed.empty(), "An unrepeatable brush changed a tile or left it dirty");
}

void testLargeDrySculptAndObjectSnapping()
{
  clearWrites();
  BrushScene scene;
  auto& northwest = scene.load(0, 0);
  auto& northeast = scene.load(1, 0);
  auto& southwest = scene.load(0, 1);
  auto& southeast = scene.load(1, 1);
  scene.capture();
  std::array<SeamCopy, 4> const peak{{{northwest.getChunk(15, 15), 144}, {northeast.getChunk(0, 15), 136},
    {southwest.getChunk(15, 0), 8}, {southeast.getChunk(0, 0), 0}}};

  glm::vec3 const mountain{TILESIZE, 0.f, TILESIZE};
  auto& storage = scene.world._model_instance_storage;
  storage.m2s.resize(2);
  auto& m2 = storage.m2s.front();
  m2.uid = 139983;
  m2.pos = mountain + glm::vec3(0.f, 12.f, 0.f);
  m2.coverage = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
  m2.recalcExtents();
  auto& outside = storage.m2s.back();
  outside.uid = 139984;
  outside.pos = mountain + glm::vec3(300.f, 200.f, 0.f);
  outside.recalcExtents();
  auto& wmo = storage.wmos.emplace_back();
  wmo.uid = 139985;
  wmo.pos = mountain + glm::vec3(2.f * UNITSIZE, 4.f, 0.f);
  wmo.coverage = {{1, 0}, {1, 1}};
  wmo.recalcExtents();

  TerrainToolFixture tool;
  tool.changeTerrain(&scene.world, mountain, 120.f);
  expectSeamHeight(peak, 120.f);
  check(m2.pos.y == 12.f && wmo.pos.y == 4.f && scene.world.model_coverage_changes.empty()
          && northwest.foreverObjectEdits().empty() && southeast.foreverObjectEdits().empty(),
        "A large sculpt moved objects with both snap options disabled");
  scene.action.finish();
  scene.action.apply(false);
  expectSeamHeight(peak, 0.f);
  scene.action.apply(true);
  expectSeamHeight(peak, 120.f);

  tool.snap_m2.active = true;
  tool.changeTerrain(&scene.world, mountain, 100.f);
  check(m2.pos.y == 112.f && wmo.pos.y == 4.f, "M2-only snapping moved the wrong object");
  tool.snap_m2.active = false;
  tool.snap_wmo.active = true;
  auto const wmo_falloff = 1.f - (wmo.pos.x - mountain.x) / tool.radius.amount;
  tool.changeTerrain(&scene.world, mountain, 140.f);
  check(m2.pos.y == 112.f && wmo.pos.y == 4.f + 140.f * wmo_falloff,
        "WMO-only snapping ignored the brush distance or moved an M2");
  tool.snap_m2.active = true;
  tool.changeTerrain(&scene.world, mountain, -40.f);
  expectSeamHeight(peak, 320.f);
  expectBrushAction(peak, scene.action);
  check(m2.pos.y == 72.f && wmo.pos.y == (4.f + 140.f * wmo_falloff) + -40.f * wmo_falloff
          && outside.pos.y == 200.f
          && m2.y_bounds == std::array{70.f, 80.f}
          && scene.action.transformed_objects.at(&m2).y == 12.f
          && scene.action.transformed_objects.at(&wmo).y == 4.f
          && scene.world.model_coverage_changes.size() == 8,
        "Repeated Raise and Lower did not retain the original object transforms and update both current bounds");

  glm::vec3 const valley{TILESIZE, 0.f, static_cast<float>(160 * double(UNITSIZE))};
  tool.changeTerrain(&scene.world, valley, -180.f);
  tool.changeTerrain(&scene.world, valley, -120.f);
  check(southwest.getChunk(15, 4)->mVertices[8].y == -300.f && southeast.getChunk(0, 4)->mVertices[0].y == -300.f
          && northwest.getChunk(4, 4)->mVertices[0].y == 0.f && m2.pos.y == 72.f
          && scene.world.model_coverage_changes.size() == 8,
        "A deep valley was clipped, split across the seam, or changed unrelated terrain or objects");
  expectSeamHeight(peak, 320.f);

  std::vector<int> const batch_tiles{0, 1, 64, 65};
  northeast.failStage = true;
  check(!scene.map.saveChanged(&scene.world, false, rebuild) && staged == std::vector{0, 1}
          && published.empty() && completed.empty() && batches == 0
          && northwest.foreverObjectEdits().contains(m2.uid) && southeast.foreverObjectEdits().contains(wmo.uid)
          && northeast.hasPendingForeverEdits() && southwest.hasPendingForeverEdits()
          && !captured_failures.empty() && captured_failures.back().tiles == batch_tiles,
        "A failed combined terrain and model save lost pending data from the four tiles");
  clearWrites();
  northeast.failStage = false;
  check(scene.map.saveChanged(&scene.world, false, rebuild) && published == batch_tiles
          && completed == published && batches == 1 && !northwest.hasPendingForeverEdits()
          && !northeast.hasPendingForeverEdits() && !southwest.hasPendingForeverEdits() && !southeast.hasPendingForeverEdits(),
        "Retry did not commit and clear all four terrain and object edits together");
  staged.clear();
  check(scene.map.saveall(&scene.world, rebuild) && staged.empty() && batches == 1
          && scene.world.model_coverage_changes.size() == 8,
        "Saving an unchanged project repeated the terrain or model operations");
}

void testReportedBrushFormula()
{
  BrushScene scene;
  auto const copies = roundedSeamCopies(scene);
  for (auto const& copy : copies) copy.position().y = 30.f;
  scene.capture();
  glm::vec3 const center{copies[0].position().x, 0.f, 14223.33203125f};
  float delta_a = 1.f, delta_b = 1.f;
  check(MapChunk::changeTerrainProcessVertex(center, copies[0].position(), delta_a, 20.f, 0.f, eTerrainType_Linear)
        && MapChunk::changeTerrainProcessVertex(center, copies[3].position(), delta_b, 20.f, 0.f, eTerrainType_Linear)
        && 30.f + delta_a == 30.5f && 30.f + delta_b == 30.499950408935547f,
        "The original linear brush no longer reproduces the reported one-ULP coordinate discrepancy");
  scene.world.changeTerrain(center, 1.f, 20.f, eTerrainType_Linear, 0.f);
  expectSeamHeight(copies, 30.f + delta_b);
}

void testBlurUsesPreStampHeights()
{
  auto const seed = [](BrushScene& scene)
  {
    auto* west = scene.load(0, 0).getChunk(15, 0);
    auto* east = scene.load(1, 0).getChunk(0, 0);
    std::array<SeamCopy, 4> const copies{{{west, 58}, {west, 59}, {east, 51}, {east, 52}}};
    std::array const heights{1.f, 40.f, 40.f, -5.f};
    for (unsigned i = 0; i < copies.size(); ++i) copies[i].position().y = heights[i];
    scene.capture();
    return copies;
  };
  BrushScene unedited;
  auto const original = seed(unedited);
  auto const sceneX = [](int cell) { return static_cast<float>(cell * double(UNITSIZE)); };
  glm::vec3 const center{sceneX(128), 0.f, sceneX(3)};
  auto const radius = 2.5f * UNITSIZE;
  flatten_mode const mode{true, true};
  auto const read_target = [&](unsigned i)
  {
    auto const column = i == 0 ? 127 : i == 3 ? 129 : 128;
    glm::vec3 const point{sceneX(column), original[i].position().y, center.z};
    return MapChunk::blurHeightAt(point, center, 1.f, radius, eFlattenType_Flat, mode, unedited.world);
  };
  std::array const expected{read_target(0), read_target(1), read_target(2), read_target(3)};
  check(std::ranges::all_of(expected, [](auto const& height) { return height.has_value(); })
          && *expected[0] != original[0].position().y && *expected[1] != original[1].position().y,
        "The selected Blur samples did not all yield meaningful source heights");
  original[0].position().y = *expected[0];
  check(read_target(1) != expected[1], "The Blur fixture cannot distinguish a partly updated source from a frozen one");

  BrushScene edited;
  auto const actual = seed(edited);
  edited.world.blurTerrain(center, 1.f, radius, eFlattenType_Flat, mode);
  for (unsigned i = 0; i < actual.size(); ++i)
    check(actual[i].position().y == *expected[i], "Blur read an earlier edit from its own stamp");

  glm::vec3 const flat_origin{center.x, 15.f, center.z};
  edited.world.flattenTerrain(center, 1.f, 0.25f * UNITSIZE, eFlattenType_Flat, mode, flat_origin,
                              math::degrees(0.f), math::degrees(0.f));
  check(actual[1].position().y == 15.f && actual[2].position().y == 15.f
          && actual[0].position().y == *expected[0] && actual[3].position().y == *expected[3],
        "Flatten did not apply one contained target to both copies of the seam");
}

int main()
{
  testLoadedLayersAndUndo();
  testSaveModeSelectionAndFailures();
  testTerrainBorderBatches();
  testUnloadedTerrainCompanion();
  testBrushAtRoundedSharedPosition();
  testBrushAtInheritedFourTileCorner();
  testBrushWithFailedCompanionLoad();
  testLargeDrySculptAndObjectSnapping();
  testReportedBrushFormula();
  testBlurUsesPreStampHeights();
  std::cout << "Forever tile load, edit epochs, Save Changed, Save All and Save Current passed\n";
}
