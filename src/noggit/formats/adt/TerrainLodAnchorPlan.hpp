// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/adt/TerrainLodUpdater.hpp>

#include <cstddef>
#include <set>
#include <stdexcept>
#include <vector>

namespace Noggit::Formats::ADT
{
  // A retained border anchor is a constraint on every staged tile sharing
  // that world vertex. Rebuilds may discover further constraints. Requests
  // only grow, so each boundary vertex can schedule a tile at most once.
  template<class NeighborIndex, class Rebuild>
  void coordinateTerrainLodAnchors(std::vector<TerrainLodAnchors> const& initiallyRetained,
                                  NeighborIndex const& neighborIndex, Rebuild const& rebuild)
  {
    constexpr int tileSide = 256;
    auto anchors = initiallyRetained;
    std::set<std::size_t> pending;
    auto const share = [&](std::size_t tile, TerrainLodAnchors const& retained) {
      for (auto const& [x, z] : retained)
      {
        if (x < 0 || x > tileSide || z < 0 || z > tileSide || ((x ^ z) & 1))
          throw std::runtime_error("Invalid retained native terrain LOD anchor.");
        auto const dx = x == 0 ? -1 : x == tileSide ? 1 : 0;
        auto const dz = z == 0 ? -1 : z == tileSide ? 1 : 0;
        auto const request = [&](int peerX, int peerZ) {
          if (auto const peer = neighborIndex(tile, peerX, peerZ);
              peer && anchors.at(*peer).insert({x - peerX * tileSide, z - peerZ * tileSide}).second)
            pending.insert(*peer);
        };
        if (dx) request(dx, 0);
        if (dz) request(0, dz);
        if (dx && dz) request(dx, dz);
      }
    };
    for (std::size_t tile = 0; tile < anchors.size(); ++tile)
      share(tile, initiallyRetained[tile]);
    while (!pending.empty())
    {
      auto const tile = *pending.begin();
      pending.erase(pending.begin());
      auto const retained = rebuild(tile, anchors[tile]);
      anchors[tile].insert(retained.begin(), retained.end());
      share(tile, retained);
    }
  }
}
