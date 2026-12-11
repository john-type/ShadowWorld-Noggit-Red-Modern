// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/world_tile_update_queue.hpp>

#include <noggit/application/NoggitApplication.hpp>
#include <noggit/formats/adt/ObjectCoverage.hpp>
#include <noggit/formats/adt/UidRepair.hpp>
#include <noggit/Log.h>
#include <noggit/MapTile.h>
#include <noggit/World.h>
#include <ClientData.hpp>
#include <ClientFile.hpp>
#include <algorithm>
#include <exception>
#include <set>
#include <stdexcept>


namespace Noggit
{
  namespace
  {
    bool forever_coverage()
    {
      auto const* client = Application::NoggitApplication::instance()->clientData();
      return client && client->version() == BlizzardArchive::ClientVersion::FOREVER;
    }

    bool verified_native_placement(MapTile& tile, std::uint32_t uid)
    {
      if (tile.has_model(uid) || tile.foreverObjectEdits().contains(uid))
        return true;

      // A completed terrain load may still have skipped an OBJ0 attachment.
      // Confirm the absence from the native file before treating it as empty.
      auto const& key = tile.file_key();
      if (!key.hasFilepath())
        return false;
      auto const& root = key.filepath();
      if (!root.ends_with(".adt"))
        return false;
      auto const path = root.substr(0, root.size() - 4) + "_obj0.adt";
      try
      {
        auto* client = Application::NoggitApplication::instance()->clientData();
        BlizzardArchive::ClientFile file(path, client);
        if (file.isEof())
          throw std::runtime_error("Cannot read native OBJ0");
        using Formats::ADT::UidRepair;
        UidRepair::Bytes const bytes(file.getBuffer(), file.getBuffer() + file.getSize());
        auto const records = UidRepair::inspect(bytes, true);
        return std::none_of(records.begin(), records.end(), [&](auto const& record)
        {
          return UidRepair::word(bytes, record.uidOffset) == uid;
        });
      }
      catch (std::exception const& error)
      {
        LogError << "Cannot verify native object source " << path << ": " << error.what() << std::endl;
        return false;
      }
    }
  }

  struct instance_update
  {
    instance_update() = delete;
    instance_update(instance_update const&) = delete;
    instance_update(instance_update&&) = default;
    instance_update& operator= (instance_update const&) = delete;
    instance_update& operator= (instance_update&&) = default;

    instance_update(SceneObject* obj, model_update type)
      : instance(obj)
      , update_type(type)
    {

    }

    bool apply(World* const world)
    {
      if (update_type == model_update::remove)
      {
        // The caller keeps the instance alive and waits for removal. Its tile
        // references already identify every affected loaded tile. Loading or
        // attaching tiles here can re-enter instance storage while deletion
        // holds its mutex, and is unnecessary even for an empty reference set.
        auto const& references = instance->getTiles();
        std::vector<MapTile*> tiles(references.begin(), references.end());
        for (auto* tile : tiles)
        {
          tile->remove_model(instance);
          tile->markForeverObjectEdited(instance->uid);
          tile->changed = true;
        }
        return true;
      }

      instance->instance_model()->wait_until_loaded();
      auto const extents = instance->getCoverageExtents();
      if (forever_coverage())
      {
        using Noggit::Formats::ADT::ObjectCoverage::gridRange;
        auto const xRange = gridRange(extents[0].x, extents[1].x, TILESIZE, 64);
        auto const zRange = gridRange(extents[0].z, extents[1].z, TILESIZE, 64);
        if (!xRange || !zRange || !instance->hasValidCoverage())
        {
          LogError << "Invalid native tile coverage for object UID " << instance->uid << std::endl;
          return false;
        }
        bool attached = false;
        for (std::size_t z = (*zRange)[0]; z <= (*zRange)[1]; ++z)
          for (std::size_t x = (*xRange)[0]; x <= (*xRange)[1]; ++x)
          {
            TileIndex const index(x, z);
            if (!world->mapIndex.hasTile(index))
              continue;
            auto* tile = world->mapIndex.loadTile(index);
            if (tile)
              tile->wait_until_loaded();
            if (!tile || tile->loading_failed() || !tile->finishedLoading())
              return false;
            world->mapIndex.update_model_tile(index, update_type, instance);
            attached = true;
          }
        return attached;
      }
      TileIndex start(extents[0]), end(extents[1]);

      for (size_t z = start.z; z <= end.z; ++z)
      {
        for (size_t x = start.x; x <= end.x; ++x)
        {
          world->mapIndex.update_model_tile(TileIndex(x, z), update_type, instance);
        }
      }
      return true;
    }

    SceneObject* instance;
    model_update update_type;
  };

  world_tile_update_queue::world_tile_update_queue(World* world)
    : _world(world)
  {
    _thread = std::make_unique<std::thread>(&world_tile_update_queue::process_queue, this);
  }

  world_tile_update_queue::~world_tile_update_queue()
  {
    {
      std::lock_guard<std::mutex> lock(_mutex);
      _stop = true;
    }
    _state_changed.notify_all();

    _thread->join();

    if (!_update_queue.empty())
    {
      LogError << "Update queue deleted with some update pending !" << std::endl;
    }
  }

  void world_tile_update_queue::wait_for_all_update()
  {
    std::unique_lock<std::mutex> lock (_mutex);

    _state_changed.wait
    ( lock
    , [&]
      {
        return _update_queue.empty();
      }
    );
  }

  bool world_tile_update_queue::load_original_coverage(std::uint32_t uid,
    std::span<std::array<glm::vec3, 2> const> bounds)
  {
    wait_for_all_update();
    using Formats::ADT::ObjectCoverage::gridRange;
    std::set<TileIndex> candidates;
    for (auto const& box : bounds)
    {
      auto const xRange = gridRange(box[0].x, box[1].x, TILESIZE, 64);
      auto const zRange = gridRange(box[0].z, box[1].z, TILESIZE, 64);
      if (!xRange || !zRange)
        return false;
      for (std::size_t z = (*zRange)[0]; z <= (*zRange)[1]; ++z)
        for (std::size_t x = (*xRange)[0]; x <= (*xRange)[1]; ++x)
          candidates.emplace(x, z);
    }
    std::vector<MapTile*> loaded;
    for (auto const& index : candidates)
    {
      if (!_world->mapIndex.hasTile(index))
        continue;
      auto* tile = _world->mapIndex.loadTile(index);
      if (tile)
        tile->wait_until_loaded();
      if (!tile || tile->loading_failed() || !tile->finishedLoading())
      {
        LogError << "Cannot verify original coverage for object UID " << uid
                 << " in tile " << index.x << ',' << index.z << std::endl;
        return false;
      }
      loaded.push_back(tile);
    }
    // Completing an attachment can queue old UID registrations. Verify the
    // native record against the resulting tile membership after those finish.
    wait_for_all_update();
    for (auto* tile : loaded)
    {
      if (!verified_native_placement(*tile, uid))
      {
        LogError << "Could not attach native placement UID " << uid
                 << " in tile " << tile->index.x << ',' << tile->index.z << std::endl;
        return false;
      }
    }
    return true;
  }

  std::string world_tile_update_queue::coverage_error()
  {
    std::lock_guard<std::mutex> const lock(_mutex);
    return _coverage_error;
  }

  void world_tile_update_queue::queue_update(SceneObject* instance, model_update type, bool verify_removal)
  {
    if (type == model_update::remove && verify_removal && forever_coverage())
    {
      wait_for_all_update();
      instance->instance_model()->wait_until_loaded();
      if (!instance->hasValidCoverage() || !load_original_coverage(instance->uid, instance->getOriginalCoverageExtents()))
      {
        std::lock_guard<std::mutex> const lock(_mutex);
        _coverage_error = "Could not verify the original tiles for object UID "
          + std::to_string(instance->uid) + ". Reopen the map before exporting.";
        LogError << _coverage_error << std::endl;
      }
    }
    {
      std::lock_guard<std::mutex> const lock(_mutex);

      _update_queue.emplace(new instance_update(instance, type));
      _state_changed.notify_one();
    }
    // make sure deletion are done here
    // otherwise the instance get deleted
    if (type == model_update::remove)
    {
      // wait for all update to make sure they are done in the right order
      wait_for_all_update();
    }
  }

  void world_tile_update_queue::process_queue()
  {
    instance_update* update;

    while(!_stop.load())
    {
      {
        std::unique_lock<std::mutex> lock(_mutex);

        _state_changed.wait
        ( lock
        , [&]
          {
            return _stop.load() || !_update_queue.empty();
          }
        );

        if (_stop.load())
        {
          return;
        }

        update = _update_queue.front().get();
      }

      bool applied = false;
      std::string failure;
      try
      {
        applied = update->apply(_world);
      }
      catch (std::exception const& error)
      {
        if (!forever_coverage())
          throw;
        failure = error.what();
      }

      {
        std::lock_guard<std::mutex> const lock (_mutex);
        if (!applied)
        {
          _coverage_error = "Could not attach every placement tile for object UID "
            + std::to_string(update->instance->uid);
          if (!failure.empty())
            _coverage_error += " (" + failure + ")";
          _coverage_error += ". Reopen the map before exporting.";
          LogError << _coverage_error << std::endl;
        }
        _update_queue.pop();
        _state_changed.notify_all();
      }
    }
  }
}
