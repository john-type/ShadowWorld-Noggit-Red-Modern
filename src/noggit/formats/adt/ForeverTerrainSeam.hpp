// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/adt/TerrainLodUpdater.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cmath>
#include <compare>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Noggit::Formats::ADT::ForeverTerrainSeam
{
  namespace detail
  {
    constexpr unsigned side = 128;
    constexpr unsigned outer_vertices = (side + 1) * (side + 1);
    constexpr unsigned terrain_vertices = outer_vertices + side * side;
    using View = std::span<std::uint8_t const>;

    inline void require(bool condition, char const* message)
    {
      if (!condition) throw std::runtime_error(message);
    }

    inline std::uint32_t word(View bytes, std::size_t offset, unsigned size = 4)
    {
      require(offset <= bytes.size() && size <= bytes.size() - offset,
              "Truncated native LOD geometry at a shared tile border.");
      std::uint32_t value = 0;
      for (unsigned i = 0; i < size; ++i) value |= std::uint32_t(bytes[offset + i]) << (8 * i);
      return value;
    }

    struct Mesh
    {
      View heights, indices, skirts, levels;

      explicit Mesh(View lod)
      {
        View version;
        for (std::size_t offset = 0; offset < lod.size();)
        {
          auto const name = word(lod, offset);
          auto const size = word(lod, offset + 4);
          require(size <= lod.size() - offset - 8, "Invalid native LOD chunk at a shared tile border.");
          auto const chunk = lod.subspan(offset + 8, size);
          View* destination = nullptr;
          switch (name)
          {
            case 0x4D564552u: destination = &version; break; // MVER
            case 0x4D4C5648u: destination = &heights; break; // MLVH
            case 0x4D4C5649u: destination = &indices; break; // MLVI
            case 0x4D4C5349u: destination = &skirts; break; // MLSI
            case 0x4D4C4C4Cu: destination = &levels; break; // MLLL
          }
          if (destination)
          {
            require(destination->data() == nullptr, "Duplicate native LOD geometry chunk at a shared tile border.");
            *destination = chunk;
          }
          offset += 8 + size;
        }
        require(version.size() == 4 && word(version, 0) == 18 && levels.size() == 4 * 20
                && heights.size() % 4 == 0 && heights.size() / 4 >= terrain_vertices
                && heights.size() / 4 <= 65536 && skirts.size() % 2 == 0
                && heights.size() / 4 - terrain_vertices <= skirts.size() / 2 && indices.size() % 2 == 0,
                "Invalid native LOD geometry at a shared tile border.");

        std::size_t cursor = 0;
        for (std::size_t header = 0; header < levels.size(); header += 20)
        {
          for (auto [offset, count] : {std::pair{word(levels, header+4), word(levels, header+8)},
                                       std::pair{word(levels, header+16), word(levels, header+12)}})
          {
            require(count % 3 == 0 && count <= indices.size() / 2 - cursor && (!count || offset == cursor),
                    "Invalid native LOD face range at a shared tile border.");
            cursor += count;
          }
        }
        require(cursor == indices.size() / 2, "Unreferenced native LOD faces at a shared tile border.");
      }

      [[nodiscard]] float height(unsigned id) const
      {
        auto const value = std::bit_cast<float>(word(heights, id * 4));
        require(std::isfinite(value), "Non-finite native LOD height at a shared tile border.");
        return value;
      }

      [[nodiscard]] unsigned base(unsigned id) const
      {
        require(id < heights.size() / 4, "Native LOD face refers to a missing vertex at a shared tile border.");
        auto const result = id < terrain_vertices ? id : word(skirts, (id - terrain_vertices) * 2, 2);
        require(result < terrain_vertices, "Invalid native LOD skirt vertex at a shared tile border.");
        return result;
      }
    };

    struct Point
    {
      unsigned x, y; // Half-cell units.
      auto operator<=>(Point const&) const = default;
    };

    inline Point root_point(unsigned id, unsigned layout)
    {
      Point p;
      if (id < outer_vertices)
        p = {2 * (id % (side + 1)), 2 * (id / (side + 1))};
      else
      {
        id -= outer_vertices;
        p = {2 * (id % side) + 1, 2 * (id / side) + 1};
      }
      if (layout & 1) { p.x = 2 * side - p.x; p.y = 2 * side - p.y; }
      if (layout & 2) std::swap(p.x, p.y);
      return p;
    }

    struct Segment
    {
      unsigned first = 0, last = 0;
      float first_height = 0, last_height = 0;
      bool operator==(Segment const&) const = default;
    };

    struct SkirtPoint
    {
      Point position;
      float height;
      bool lower;
      auto operator<=>(SkirtPoint const&) const = default;
    };

    using Skirt = std::array<SkirtPoint, 3>;

    struct Border
    {
      std::array<Segment, side> ground{};
      std::array<std::optional<float>, side + 1> ground_points{};
      std::vector<Skirt> skirt;
      bool corner_visible = false;
      float corner_height = 0;
    };

    struct Direction
    {
      int dx, dz;

      [[nodiscard]] bool diagonal() const { return dx && dz; }

      [[nodiscard]] bool contains(Point p) const
      {
        return (!dx || p.x == (dx < 0 ? 0 : 2 * side))
            && (!dz || p.y == (dz < 0 ? 0 : 2 * side));
      }

      [[nodiscard]] unsigned along(Point p) const { return (dx ? p.y : p.x) / 2; }
    };

    inline constexpr std::array<Direction, 4> sides{{{-1,0},{1,0},{0,-1},{0,1}}};

    template<class XY>
    bool contains_projection(std::array<XY, 3> const& points, XY p)
    {
      auto const& [a,b,c] = points;
      auto cross = [](XY u, XY v, XY q) {
        return (std::int64_t(v.x) - u.x) * (std::int64_t(q.y) - u.y)
             - (std::int64_t(v.y) - u.y) * (std::int64_t(q.x) - u.x);
      };
      if (auto const area = cross(a,b,c); area)
      {
        int const sign = area > 0 ? 1 : -1;
        return sign * cross(a,b,p) >= 0 && sign * cross(b,c,p) >= 0 && sign * cross(c,a,p) >= 0;
      }
      return p.x >= std::min({a.x,b.x,c.x}) && p.x <= std::max({a.x,b.x,c.x})
          && p.y >= std::min({a.y,b.y,c.y}) && p.y <= std::max({a.y,b.y,c.y})
          && !cross(a,b,p) && !cross(b,c,p) && !cross(c,a,p);
    }

    struct Curtain
    {
      Segment top, bottom;
      int winding;
    };

    // A native curtain is two consistently wound triangles with one
    // straight upper rail, and one lower rail reached through MLSI.
    inline std::optional<Curtain> read_curtain(std::span<Skirt const> faces, Direction direction,
                                               unsigned first, unsigned last)
    {
      if (faces.size() != 2 || first >= last || last > side) return std::nullopt;
      std::array<std::optional<float>, 4> corners;
      std::array<unsigned, 2> masks{};
      std::array<int, 2> windings{};
      for (unsigned i = 0; i < faces.size(); ++i)
      {
        std::array<int, 3> coordinates{};
        std::array<double, 3> heights{};
        for (unsigned j = 0; j < faces[i].size(); ++j)
        {
          auto const& p = faces[i][j];
          auto const along = direction.along(p.position);
          if (!std::isfinite(p.height) || !direction.contains(p.position) || ((p.position.x | p.position.y) & 1)
              || (along != first && along != last)) return std::nullopt;
          auto const corner = 2 * (along == last) + p.lower;
          if (corners[corner] && *corners[corner] != p.height) return std::nullopt;
          corners[corner] = p.height;
          masks[i] |= 1u << corner;
          coordinates[j] = static_cast<int>(along);
          heights[j] = p.height;
        }
        auto const area = (coordinates[1] - coordinates[0]) * (heights[2] - heights[0])
                        - (coordinates[2] - coordinates[0]) * (heights[1] - heights[0]);
        windings[i] = (area > 0) - (area < 0);
      }
      auto const diagonal = masks[0] & masks[1];
      if ((masks[0] | masks[1]) != 15 || (diagonal != 6 && diagonal != 9) || !windings[0]
          || windings[0] != windings[1] || *corners[0] <= *corners[1] || *corners[2] <= *corners[3])
        return std::nullopt;
      return Curtain{{first,last,*corners[0],*corners[2]}, {first,last,*corners[1],*corners[3]}, windings[0]};
    }

    inline Border read_border(Mesh const& mesh, unsigned layout, unsigned level, Direction direction)
    {
      Border result;
      auto const header = level * 20;
      auto scan = [&](bool skirt) {
        auto const start = word(mesh.levels, header + (skirt ? 16 : 4));
        auto const count = word(mesh.levels, header + (skirt ? 12 : 8));
        for (std::size_t i = start; i < std::size_t(start) + count; i += 3)
        {
          std::array<unsigned, 3> vertices{};
          std::array<Point, 3> points{};
          unsigned touches = 0;
          for (unsigned v = 0; v < vertices.size(); ++v)
          {
            vertices[v] = word(mesh.indices, (i + v) * 2, 2);
            auto const base = mesh.base(vertices[v]);
            require(skirt || base == vertices[v], "Skirt vertex in native LOD ground geometry at a shared tile border.");
            points[v] = root_point(base, layout);
            if (direction.contains(points[v])) ++touches;
          }
          if (!touches && !skirt) continue;
          if (skirt)
          {
            Skirt face{};
            for (unsigned v = 0; v < vertices.size(); ++v)
              face[v] = {points[v], mesh.height(vertices[v]), vertices[v] >= terrain_vertices};
            std::rotate(face.begin(), std::min_element(face.begin(), face.end()), face.end());
            result.skirt.push_back(face);
          }
          else if (direction.diagonal())
            result.corner_visible = true;
          else
          {
            require(touches < 3, "Native LOD terrain collapses on a shared tile border.");
            unsigned first = 0, last = 0;
            for (unsigned v = 0; v < points.size(); ++v)
              if (direction.contains(points[v]))
              {
                first = last;
                last = v;
                result.ground_points[direction.along(points[v])] = mesh.height(vertices[v]);
              }
            if (touches == 1) continue;
            if (direction.along(points[first]) > direction.along(points[last])) std::swap(first, last);
            Segment edge{direction.along(points[first]), direction.along(points[last]),
                         mesh.height(vertices[first]), mesh.height(vertices[last])};
            require(edge.last > edge.first, "Degenerate native LOD terrain edge at a shared tile border.");
            for (auto cell = edge.first; cell < edge.last; ++cell)
            {
              require(result.ground[cell].last == 0, "Overlapping native LOD terrain edges at a shared tile border.");
              result.ground[cell] = edge;
            }
          }
        }
      };
      scan(false);
      scan(true);
      std::sort(result.skirt.begin(), result.skirt.end());
      if (direction.diagonal())
      {
        // Native holes can leave a corner with no visible face. In that
        // case still verify edits to its fixed grid sample conservatively.
        for (unsigned id : {0u, side, side * (side + 1), outer_vertices - 1})
          if (direction.contains(root_point(id, layout))) result.corner_height = mesh.height(id);
      }
      return result;
    }

    // Binary32 heights are integer multiples of 2^-149. There are at most
    // four segment denominators (all <=128), and five 64-bit words cover
    // their weighted binary32 values and sums without rounding.
    struct ExactSum
    {
      using Integer = std::array<std::uint64_t, 5>;
      Integer positive{}, negative{};

      static void add_word(Integer& sum, unsigned index, std::uint64_t word)
      {
        for (; word; ++index)
        {
          auto const before = sum.at(index);
          sum[index] += word;
          word = sum[index] < before;
        }
      }

      void add(float height, std::uint32_t weight, bool subtract)
      {
        auto const bits = std::bit_cast<std::uint32_t>(height);
        auto const exponent = (bits >> 23) & 255;
        auto const parts = (bits & 0x7fffffu) | (exponent ? 0x800000u : 0u);
        auto const magnitude = std::uint64_t(parts) * weight;
        auto const shift = exponent ? exponent - 1 : 0;
        auto& target = (bool(bits >> 31) != subtract) ? negative : positive;
        add_word(target, shift / 64, magnitude << (shift % 64));
        if (shift % 64) add_word(target, shift / 64 + 1, magnitude >> (64 - shift % 64));
      }

      [[nodiscard]] bool zero() const { return positive == negative; }
    };

    struct Term { Segment const& edge; bool subtract = false; };

    inline bool exact_zero(unsigned position, std::initializer_list<Term> terms)
    {
      std::uint32_t denominator = 1;
      for (auto const& [edge, subtract] : terms) denominator *= edge.last - edge.first;
      ExactSum sum;
      for (auto const& [edge, subtract] : terms)
      {
        auto const scale = denominator / (edge.last - edge.first);
        sum.add(edge.first_height, (edge.last - position) * scale, subtract);
        sum.add(edge.last_height, (position - edge.first) * scale, subtract);
      }
      return sum.zero();
    }

    inline void mark_unverified_skirt_changes(Border const& before, Border const& after, Direction direction,
                                              std::bitset<side>& changed)
    {
      std::vector<Skirt> difference;
      std::set_symmetric_difference(before.skirt.begin(), before.skirt.end(), after.skirt.begin(), after.skirt.end(),
                                    std::back_inserter(difference));
      for (auto const& face : difference)
      {
        auto first = side, last = 0u;
        bool touches = false;
        for (auto const& p : face)
          if (direction.contains(p.position))
          {
            touches = true;
            first = std::min(first, direction.along(p.position));
            last = std::max(last, direction.along(p.position));
          }
        if (!touches) continue;
        if (direction.diagonal()) { changed.set(0); return; }
        for (auto cell = first ? first - 1 : first; cell <= std::min(last, side - 1); ++cell) changed.set(cell);
      }
    }

    // A projected terrain triangle can touch an open border at one point
    // without supplying an outer edge. Treat that point as visible too.
    inline Segment edge_at(Border const& border, unsigned position)
    {
      if (position && border.ground[position - 1].last) return border.ground[position - 1];
      if (position < side && border.ground[position].last) return border.ground[position];
      return {};
    }

    inline Segment point_at(Border const& border, unsigned position)
    {
      auto edge = edge_at(border, position);
      if (!edge.last && border.ground_points[position])
        edge = {position, position + 1, *border.ground_points[position], *border.ground_points[position]};
      return edge;
    }

    inline bool same_height(unsigned position, Segment const& a, Segment const& b)
    {
      return a == b || (a.last && b.last && exact_zero(position, {{a}, {b, true}}));
    }

    inline bool same_curtain(Curtain const* before, Curtain const* after, unsigned first, unsigned last)
    {
      if (!before || !after) return before == after;
      return before->winding == after->winding
          && same_height(first, before->top, after->top) && same_height(last, before->top, after->top)
          && same_height(first, before->bottom, after->bottom) && same_height(last, before->bottom, after->bottom);
    }

    struct CurtainCoverage
    {
      std::vector<Curtain> strips;
      std::array<std::array<unsigned, side>, 4> cover{};

      [[nodiscard]] Curtain const* at(unsigned edge, unsigned section) const
      {
        auto const index = cover[edge][section];
        return index ? &strips[index - 1] : nullptr;
      }
    };

    inline std::optional<CurtainCoverage> read_curtain_coverage(std::vector<Skirt> const& faces)
    {
      std::map<std::array<unsigned, 3>, std::vector<Skirt>> groups;
      for (auto const& face : faces)
      {
        auto const found = std::find_if(sides.begin(), sides.end(), [&](Direction direction) {
          return std::all_of(face.begin(), face.end(), [&](SkirtPoint const& p) { return direction.contains(p.position); });
        });
        if (found == sides.end()) return std::nullopt;
        auto const [first,last] = std::minmax({found->along(face[0].position), found->along(face[1].position),
                                               found->along(face[2].position)});
        if (first == last) return std::nullopt;
        groups[{static_cast<unsigned>(found - sides.begin()), first, last}].push_back(face);
      }

      CurtainCoverage result;
      for (auto const& [key, quad] : groups)
      {
        auto const [edge,first,last] = key;
        auto const strip = read_curtain(quad, sides[edge], first, last);
        if (!strip) return std::nullopt;
        result.strips.push_back(*strip);
        for (auto section = first; section < last; ++section)
        {
          auto& index = result.cover[edge][section];
          if (index) return std::nullopt;
          index = static_cast<unsigned>(result.strips.size());
        }
      }
      return result;
    }

    inline void mark_skirt_changes(Border const& before, Border const& after, Direction direction,
                                   std::bitset<side>& changed)
    {
      if (before.skirt == after.skirt) return;
      auto const old = read_curtain_coverage(before.skirt), current = read_curtain_coverage(after.skirt);
      if (!old || !current)
      {
        mark_unverified_skirt_changes(before, after, direction, changed);
        return;
      }
      auto endpoint_changed = [&](unsigned edge, unsigned end) {
        auto const section = std::min(end, side - 1);
        return !same_curtain(old->at(edge, section), current->at(edge, section), end, end);
      };
      auto const x_edge = direction.dx > 0 ? 1u : 0u;
      auto const z_edge = direction.dz > 0 ? 3u : 2u;
      auto const x_corner = direction.dx > 0 ? side : 0u;
      auto const z_corner = direction.dz > 0 ? side : 0u;
      if (direction.diagonal())
      {
        if (endpoint_changed(x_edge, z_corner) || endpoint_changed(z_edge, x_corner)) changed.set(0);
        return;
      }
      auto const edge = direction.dx ? x_edge : z_edge;
      for (unsigned cell = 0; cell < side; ++cell)
      {
        auto const first = same_curtain(old->at(edge, cell), current->at(edge, cell), cell, cell);
        auto const last = same_curtain(old->at(edge, cell), current->at(edge, cell), cell + 1, cell + 1);
        if (!first || !last) changed.set(cell);
        if (!first && cell) changed.set(cell - 1);
        if (!last && cell + 1 < side) changed.set(cell + 1);
      }
      if (direction.dx ? endpoint_changed(2, x_corner) : endpoint_changed(0, z_corner)) changed.set(0);
      if (direction.dx ? endpoint_changed(3, x_corner) : endpoint_changed(1, z_corner)) changed.set(side - 1);
    }

    inline bool changed_border(Border const& before, Border const& after, Direction direction)
    {
      std::bitset<side> skirts;
      mark_skirt_changes(before, after, direction, skirts);
      if (skirts.any()) return true;
      if (direction.diagonal())
        return before.corner_visible != after.corner_visible || before.corner_height != after.corner_height;
      for (unsigned cell = 0; cell < side; ++cell)
        if (!same_height(cell, before.ground[cell], after.ground[cell])
            || !same_height(cell + 1, before.ground[cell], after.ground[cell]))
          return true;
      for (unsigned position = 0; position <= side; ++position)
        if ((before.ground_points[position] || after.ground_points[position])
            && !same_height(position, point_at(before, position), point_at(after, position)))
          return true;
      return false;
    }

    inline void compare(Border const& old_a, Border const& new_a, Border const& old_b, Border const& new_b,
                        Direction direction, unsigned level, std::bitset<side>& changed)
    {
      if (direction.diagonal())
      {
        require(old_a.corner_visible == new_a.corner_visible && old_b.corner_visible == new_b.corner_visible,
                "Native LOD corner coverage changed across a shared tile border.");
        if (old_a.corner_height != new_a.corner_height || old_b.corner_height != new_b.corner_height)
        {
          ExactSum difference;
          difference.add(new_a.corner_height, 1, false);
          difference.add(new_b.corner_height, 1, true);
          if (!difference.zero())
          {
            difference.add(old_a.corner_height, 1, true);
            difference.add(old_b.corner_height, 1, false);
            require(difference.zero(), "Native LOD edit introduces a height mismatch at a shared tile corner.");
          }
          changed.set(0);
        }
      }
      else
      {
        for (unsigned cell = 0; cell < side; ++cell)
        {
          auto const& a = old_a.ground[cell];
          auto const& b = old_b.ground[cell];
          auto const& next_a = new_a.ground[cell];
          auto const& next_b = new_b.ground[cell];
          if (a == next_a && b == next_b) continue;
          require(bool(a.last) == bool(next_a.last) && bool(b.last) == bool(next_b.last),
                  "Native LOD coverage changed along a shared tile border.");
          auto const unchanged = [&](Segment const& before, Segment const& after) {
            return same_height(cell, before, after) && same_height(cell + 1, before, after);
          };
          if (unchanged(a, next_a) && unchanged(b, next_b)) continue;
          require(a.last && b.last, "Native LOD edit reaches an open edge along a shared tile border.");
          // All boundary samples are on the outer integer grid. Checking
          // both endpoints of every unit cell covers every affine breakpoint.
          auto const equal_after = [&](unsigned at) { return exact_zero(at, {{next_a}, {next_b, true}}); };
          auto const same_difference = [&](unsigned at) {
            return exact_zero(at, {{next_a}, {next_b, true}, {a, true}, {b}});
          };
          if (!(equal_after(cell) && equal_after(cell + 1)) && !(same_difference(cell) && same_difference(cell + 1)))
            throw std::runtime_error("Native LOD " + std::to_string(level)
              + " edit introduces a height mismatch along shared tile border cell " + std::to_string(cell) + ".");
          changed.set(cell);
        }
        for (unsigned position = 0; position <= side; ++position)
        {
          auto const isolated = [&](Border const& border) {
            return border.ground_points[position] && !edge_at(border, position).last;
          };
          if (!isolated(old_a) && !isolated(new_a) && !isolated(old_b) && !isolated(new_b)) continue;
          auto const a = point_at(old_a, position), next_a = point_at(new_a, position);
          auto const b = point_at(old_b, position), next_b = point_at(new_b, position);
          if (same_height(position, a, next_a) && same_height(position, b, next_b)) continue;
          require(a.last && b.last && next_a.last && next_b.last,
                  "Native LOD edit changes a point along an open tile border.");
          require(same_height(position, next_a, next_b) || exact_zero(position, {{next_a}, {next_b, true}, {a, true}, {b}}),
                  "Native LOD edit introduces a point height mismatch at a shared tile border.");
          if (position) changed.set(position - 1);
          if (position < side) changed.set(position);
        }
      }
      mark_skirt_changes(old_a, new_a, direction, changed);
      mark_skirt_changes(old_b, new_b, {-direction.dx, -direction.dz}, changed);
    }
  }

  inline std::vector<std::array<int, 2>> changed_directions(std::vector<std::uint8_t> const& original_lod,
                                                             std::vector<std::uint8_t> const& updated_lod,
                                                             unsigned layouts)
  {
    using namespace detail;
    require(layouts && layouts < 16, "Invalid native LOD orientation at a shared tile border.");
    if (original_lod == updated_lod) return {};
    Mesh const original(original_lod), updated(updated_lod);
    auto const equal = [](View a, View b) { return std::equal(a.begin(), a.end(), b.begin(), b.end()); };
    if (equal(original.heights, updated.heights) && equal(original.indices, updated.indices)
        && equal(original.skirts, updated.skirts) && equal(original.levels, updated.levels))
      return {};

    std::bitset<9> affected;
    for (int dx = -1; dx <= 1; ++dx)
      for (int dz = -1; dz <= 1; ++dz)
      {
        if (!dx && !dz) continue;
        Direction const native{dx, dz};
        bool changed = false;
        for (unsigned level = 0; level < 4 && !changed; ++level)
          changed = changed_border(read_border(original, 0, level, native), read_border(updated, 0, level, native), native);
        if (!changed) continue;
        for (unsigned layout = 0; layout < 4; ++layout)
        {
          if (!(layouts & (1u << layout))) continue;
          auto x = dx, z = dz;
          if (layout & 1) { x = -x; z = -z; }
          if (layout & 2) std::swap(x, z);
          affected.set(3 * (x + 1) + z + 1);
        }
      }

    std::vector<std::array<int, 2>> result;
    for (int dx = -1; dx <= 1; ++dx)
      for (int dz = -1; dz <= 1; ++dz)
        if (affected.test(3 * (dx + 1) + dz + 1)) result.push_back({dx, dz});
    return result;
  }

  template<class VerifyChangedCell>
  void verify(TerrainLodBorderTile const& tile, TerrainLodBorderTile const& neighbor, int dx, int dz,
              unsigned tile_layouts, unsigned neighbor_layouts, VerifyChangedCell verify_changed_cell)
  {
    using namespace detail;
    require(dx >= -1 && dx <= 1 && dz >= -1 && dz <= 1 && (dx || dz)
            && tile_layouts && tile_layouts < 16 && neighbor_layouts && neighbor_layouts < 16,
            "Invalid native LOD direction or orientation at a shared tile border.");
    if (tile.originalLod == tile.updatedLod && neighbor.originalLod == neighbor.updatedLod) return;
    Mesh const original(tile.originalLod), updated(tile.updatedLod);
    Mesh const original_neighbor(neighbor.originalLod), updated_neighbor(neighbor.updatedLod);
    std::bitset<side> changed;
    Direction const seam{dx, dz}, opposite{-dx, -dz};
    for (unsigned a = 0; a < 4; ++a)
    {
      if (!(tile_layouts & (1u << a))) continue;
      for (unsigned b = 0; b < 4; ++b)
      {
        if (!(neighbor_layouts & (1u << b))) continue;
        for (unsigned level = 0; level < 4; ++level)
          compare(read_border(original, a, level, seam), read_border(updated, a, level, seam),
                  read_border(original_neighbor, b, level, opposite), read_border(updated_neighbor, b, level, opposite),
                  seam, level, changed);
      }
    }
    for (unsigned cell = 0; cell < side; ++cell)
      if (changed.test(cell)) verify_changed_cell(static_cast<int>(cell));
  }
}
