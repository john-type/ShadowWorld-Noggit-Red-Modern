// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/formats/adt/TerrainLodUpdater.hpp>
#include <noggit/formats/adt/ForeverLiquidFootprint.hpp>
#include <noggit/formats/adt/ForeverTerrainSeam.hpp>
#include <noggit/formats/adt/RetailLiquidLod.hpp>

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>
#include <numeric>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>

namespace Noggit::Formats::ADT
{
  namespace
  {
    using Bytes = std::vector<std::uint8_t>;
    // A ROOT height grid is about 145 KiB. Several grids and return-value
    // temporaries coexist during inspection/rebuild on the GUI's 1 MiB stack.
    using Heights = std::vector<std::array<float, 145>>;
    constexpr std::size_t grid_count = 129 * 129 + 128 * 128;
    constexpr std::array<double, 4> terrain_lod_tolerances{8.0, 4.0, 2.0, 1.0};
    using LiquidFootprint = std::bitset<128 * 128>;
    using Triangle = std::array<std::uint16_t, 3>;

    struct GridPoint { int x, y; }; // Half-cell units, including MLVH center vertices.
    GridPoint grid_point(std::uint16_t vertex)
    {
      if (vertex >= grid_count) throw std::runtime_error("Skirt vertex in LOD terrain triangles.");
      if (vertex < 129 * 129) return {2 * (vertex % 129), 2 * (vertex / 129)};
      vertex -= 129 * 129;
      return {2 * (vertex % 128) + 1, 2 * (vertex / 128) + 1};
    }

    int cross(GridPoint a, GridPoint b, GridPoint p)
    {
      return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
    }

    struct Chunk { std::string name; std::size_t offset, size; };
    std::uint32_t u32(Bytes const& b, std::size_t p)
    {
      return std::uint32_t(b.at(p)) | (std::uint32_t(b.at(p + 1)) << 8)
        | (std::uint32_t(b.at(p + 2)) << 16) | (std::uint32_t(b.at(p + 3)) << 24);
    }
    float f32(Bytes const& b, std::size_t p)
    {
      auto bits = u32(b, p);
      float value;
      std::memcpy(&value, &bits, 4);
      if (!std::isfinite(value)) throw std::runtime_error("LOD/root contains a non-finite height.");
      return value;
    }
    void put_float(Bytes& b, std::size_t p, float value)
    {
      if (!std::isfinite(value)) throw std::runtime_error("Generated LOD height is not finite.");
      std::uint32_t bits;
      std::memcpy(&bits, &value, 4);
      for (int i = 0; i < 4; ++i) b.at(p + i) = static_cast<std::uint8_t>(bits >> (8 * i));
    }
    std::vector<Chunk> chunks(Bytes const& b, std::size_t begin, std::size_t end)
    {
      if (begin > end || end > b.size()) throw std::runtime_error("Invalid ADT chunk range.");
      std::vector<Chunk> result;
      while (begin < end)
      {
        if (end - begin < 8) throw std::runtime_error("Truncated ADT chunk header.");
        auto size = u32(b, begin + 4);
        if (size > end - begin - 8) throw std::runtime_error("ADT chunk extends beyond file.");
        std::string name;
        for (int i = 3; i >= 0; --i) name += static_cast<char>(b[begin + i]);
        result.push_back({name, begin + 8, size});
        begin += 8 + size;
      }
      return result;
    }
    Chunk required(std::vector<Chunk> const& list, char const* name)
    {
      auto it = std::find_if(list.begin(), list.end(), [=](Chunk const& c) { return c.name == name; });
      if (it == list.end() || std::count_if(list.begin(), list.end(),
          [=](Chunk const& c) { return c.name == name; }) != 1)
        throw std::runtime_error(std::string("Expected exactly one ") + name + " chunk.");
      return *it;
    }
    Heights read_heights(Bytes const& bytes)
    {
      auto all = chunks(bytes, 0, bytes.size());
      auto version = required(all, "MVER");
      if (version.size != 4 || u32(bytes, version.offset) != 18 || required(all, "MHDR").size != 64)
        throw std::runtime_error("LOD update requires a version 18 root ADT with a complete MHDR.");
      Heights result(256);
      std::size_t index = 0;
      for (auto const& c : all)
      {
        if (c.name != "MCNK") continue;
        if (index >= 256 || c.size < 128 || u32(bytes, c.offset + 4) != index % 16
            || u32(bytes, c.offset + 8) != index / 16)
          throw std::runtime_error("Invalid root MCNK grid or header.");
        auto const height = required(chunks(bytes, c.offset + 128, c.offset + c.size), "MCVT");
        if (height.size != 145 * 4) throw std::runtime_error("MCVT must contain 145 floats.");
        auto const base = f32(bytes, c.offset + 112);
        for (std::size_t v = 0; v < 145; ++v)
        {
          result[index][v] = f32(bytes, height.offset + v * 4) + base;
          if (!std::isfinite(result[index][v])) throw std::runtime_error("Root height overflow.");
        }
        ++index;
      }
      if (index != 256) throw std::runtime_error("Root ADT must contain exactly 256 MCNK chunks.");
      return result;
    }
    void unchanged_liquid(Bytes const& before, std::vector<Chunk> const& old_chunks,
                          Bytes const& after, std::vector<Chunk> const& new_chunks, char const* name)
    {
      std::vector<Chunk> a, b;
      for (auto const& c : old_chunks) if (c.name == name) a.push_back(c);
      for (auto const& c : new_chunks) if (c.name == name) b.push_back(c);
      if (a.size() > 1 || b.size() > 1)
        throw std::runtime_error(std::string("Duplicate liquid chunk: ") + name);
      if (a.size() != b.size() || (!a.empty() && (a[0].size != b[0].size
          || !std::equal(before.begin() + a[0].offset, before.begin() + a[0].offset + a[0].size,
                         after.begin() + b[0].offset))))
        throw std::runtime_error(std::string("LOD water rebuild is unsupported: ") + name + " changed.");
    }
    std::uint64_t hole_mask(Bytes const& bytes, Chunk const& c)
    {
      // MapChunkHeader: bit 16 selects the 8x8 mask stored in ofsHeight/ofsNormal.
      // The legacy low 16 bits of holes describe 4x4 blocks of 2x2 cells.
      if (u32(bytes, c.offset) & 0x10000u)
        return std::uint64_t(u32(bytes, c.offset + 20))
             | (std::uint64_t(u32(bytes, c.offset + 24)) << 32);
      auto const low = u32(bytes, c.offset + 60) & 0xffffu;
      std::uint64_t result = 0;
      for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
          if (low & (1u << (y * 4 + x)))
          {
            auto const first = y * 16 + x * 2;
            result |= (std::uint64_t{3} << first) | (std::uint64_t{3} << (first + 8));
          }
      return result;
    }
    bool validate_preserved_topology(Bytes const& before, Bytes const& after)
    {
      auto old_chunks = chunks(before, 0, before.size()), new_chunks = chunks(after, 0, after.size());
      std::vector<Chunk> a, b;
      for (auto const& c : old_chunks) if (c.name == "MCNK") a.push_back(c);
      for (auto const& c : new_chunks) if (c.name == "MCNK") b.push_back(c);
      bool has_legacy_liquid = false;
      // read_heights has already validated both grids and their headers.
      for (std::size_t i = 0; i < a.size(); ++i)
      {
        auto const old_subchunks = chunks(before, a[i].offset + 128, a[i].offset + a[i].size);
        auto const new_subchunks = chunks(after, b[i].offset + 128, b[i].offset + b[i].size);
        // With MH2O the legacy MCNK liquid flags do not describe its layers.
        unchanged_liquid(before, old_subchunks, after, new_subchunks, "MCLQ");
        has_legacy_liquid |= std::any_of(old_subchunks.begin(), old_subchunks.end(), [](Chunk const& c) {
          return c.name == "MCLQ" && c.size != 0;
        });
      }
      return has_legacy_liquid;
    }
    std::vector<float> build(Heights const& heights, std::vector<std::uint16_t> const& skirts,
                             std::size_t count, int layout)
    {
      std::vector<float> result;
      result.reserve(count);
      // The samples coincide exactly with ADT vertices. Integer grid indexing
      // avoids floating-point division at chunk boundaries.
      for (int centers = 0; centers < 2; ++centers)
      {
        auto const side = centers ? 128 : 129;
        for (int outer = 0; outer < side; ++outer)
          for (int inner = 0; inner < side; ++inner)
          {
            int x = layout & 2 ? outer : inner;
            int y = layout & 2 ? inner : outer;
            if (layout & 1) { x = side - 1 - x; y = side - 1 - y; }
            int cx = std::min(x / 8, 15), cy = std::min(y / 8, 15);
            int lx = x - cx * 8, ly = y - cy * 8;
            result.push_back(heights[cy * 16 + cx][17 * ly + (centers ? 9 : 0) + lx]);
          }
      }
      for (std::size_t i = 0; i < count - grid_count; ++i)
      {
        auto h = result[skirts[i]] - 32.0f;
        if (!std::isfinite(h)) throw std::runtime_error("LOD skirt height overflow.");
        result.push_back(h);
      }
      return result;
    }

    using Holes = std::array<bool, 128 * 128>;
    Holes read_holes(Bytes const& root, int layout)
    {
      Holes result{};
      for (auto const& c : chunks(root, 0, root.size()))
      {
        if (c.name != "MCNK") continue;
        auto mask = hole_mask(root, c);
        int cx = u32(root, c.offset + 4), cy = u32(root, c.offset + 8);
        for (int y = 0; y < 8; ++y)
          for (int x = 0; x < 8; ++x)
          {
            int gx = cx * 8 + x, gy = cy * 8 + y;
            if (layout & 1) { gx = 127 - gx; gy = 127 - gy; }
            if (layout & 2) std::swap(gx, gy);
            result[gy * 128 + gx] = (mask & (std::uint64_t{1} << (y * 8 + x))) != 0;
          }
      }
      return result;
    }

    struct LodSamples
    {
      std::vector<Chunk> chunks;
      Chunk heights;
      std::vector<std::uint16_t> skirts;
      std::vector<float> values;
    };

    LodSamples read_lod_samples(Bytes const& lod)
    {
      auto all = chunks(lod, 0, lod.size());
      auto h = required(all, "MLVH"), header = required(all, "MLHD"), skirt = required(all, "MLSI");
      if (h.size % 4 || h.size < grid_count * 4 || header.size < 28 || skirt.size % 2)
        throw std::runtime_error("Invalid MLVH, MLHD or MLSI size.");
      auto const count = h.size / 4;
      if (count > std::size_t{1} + std::numeric_limits<std::uint16_t>::max())
        throw std::runtime_error("MLVH exceeds the 16-bit LOD vertex index range.");
      if (count - grid_count > skirt.size / 2)
        throw std::runtime_error("MLSI does not cover the LOD skirts.");
      LodSamples result{std::move(all), h, std::vector<std::uint16_t>(count - grid_count),
                        std::vector<float>(count)};
      for (std::size_t i = 0; i < result.skirts.size(); ++i)
      {
        result.skirts[i] = lod[skirt.offset + i * 2] | (lod[skirt.offset + i * 2 + 1] << 8);
        if (result.skirts[i] >= grid_count)
          throw std::runtime_error("MLSI references a vertex outside the grid.");
      }
      for (std::size_t i = 0; i < count; ++i)
        result.values[i] = f32(lod, h.offset + i * 4);
      return result;
    }

    bool above_liquid(float height, float ceiling)
    {
      return double(height) - ceiling > 0.001f;
    }

    constexpr std::array cell_offsets{0, 1, 9, 17, 18};

    auto cell_heights(Heights const& heights, int x, int y)
    {
      std::array<float, cell_offsets.size()> result{};
      auto const chunk = (y / 8) * 16 + x / 8;
      auto const vertex = (y % 8) * 17 + x % 8;
      for (std::size_t i = 0; i < cell_offsets.size(); ++i)
        result[i] = heights[chunk][vertex + cell_offsets[i]];
      return result;
    }

    std::optional<Chunk> liquid_apron(Bytes const& lod)
    {
      auto const parts = chunks(lod, 0, lod.size());
      auto const part = std::find_if(parts.begin(), parts.end(), [](auto const& c) { return c.name == "MASD"; });
      if (part != parts.end()) return *part;
      if (ForeverLiquid::hasApronRisk(lod))
        throw std::runtime_error("A native liquid tile has no verified shared MASD apron.");
      return std::nullopt;
    }

    void verify_dry_apron_sample(Bytes const& lod, std::optional<Chunk> const& apron, int x, int y)
    {
      if (!apron) return;
      constexpr int width = 132;
      if (x < -2 || y < -2 || x >= 130 || y >= 130 || apron->size != width * width * 8)
        throw std::runtime_error("Cannot sample the verified native liquid apron.");
      auto const offset = apron->offset + ((y + 2) * width + x + 2) * 8;
      auto const distance = lod.at(offset) | (unsigned(lod.at(offset + 1)) << 8);
      if (distance <= 0x8000u || (distance & 0x7c00u) == 0x7c00u || lod.at(offset + 4) || lod.at(offset + 5))
        throw std::runtime_error("Terrain edit reaches a wet or unverified MASD apron sample at "
                                 + std::to_string(x) + "," + std::to_string(y) + ".");
    }

    void verify_dry_border_cell(ForeverLiquid::TerrainProtection const& protection, int x, int y,
                                std::array<float, 5> const& before, std::array<float, 5> const& after)
    {
      auto const cell = y * 128 + x;
      bool const verified_patch = protection.lodClearance.cells.test(cell);
      if (protection.authoredShore.test(cell) || (protection.protectedCells.test(cell) && !verified_patch))
        throw std::runtime_error("Terrain edit intersects native liquid coverage or its shoreline buffer at shared border cell "
                                 + std::to_string(x) + "," + std::to_string(y) + ".");
      if (verified_patch)
      {
        auto const ceiling = protection.lodClearance.heights[cell];
        if (!above_liquid(*std::min_element(before.begin(), before.end()), ceiling)
            || !above_liquid(*std::min_element(after.begin(), after.end()), ceiling))
          throw std::runtime_error("Terrain edit enters the verified water height of a shared border cell "
                                   + std::to_string(x) + "," + std::to_string(y) + ".");
      }
    }

    ForeverLiquid::TerrainProtection verify_liquid_clearance(ForeverLiquid::TerrainProtection const& protection,
                                                            Heights const& before, Heights const& after,
                                                            unsigned layout_candidates, Bytes const& original_lod,
                                                            bool defer_border)
    {
      ForeverLiquid::TerrainProtection lod;
      if (!defer_border && protection.protectedCells.none() && protection.dryOceanCells.none()) return lod;
      bool apron_checked = false;
      std::optional<Chunk> apron;

      for (int y = 0; y < 128; ++y)
        for (int x = 0; x < 128; ++x)
        {
          // The local MASD check covers this tile's side. A staged save also
          // verifies the companion's effective data before publishing.
          bool const border = x < 2 || y < 2 || x >= 126 || y >= 126;
          auto const cell = y * 128 + x;
          bool const covered = protection.protectedCells.test(cell);
          bool const dry_ocean = protection.dryOceanCells.test(cell);
          if (!border && !covered && !dry_ocean) continue;

          auto const old_cell = cell_heights(before, x, y);
          auto const new_cell = cell_heights(after, x, y);
          if (old_cell != new_cell)
          {
            if (border && defer_border)
            {
              verify_dry_border_cell(protection, x, y, old_cell, new_cell);
              if (!apron_checked)
              {
                apron = liquid_apron(original_lod);
                apron_checked = true;
              }
              verify_dry_apron_sample(original_lod, apron, x, y);
            }
            else if (covered)
              throw std::runtime_error("Terrain edit intersects native liquid coverage or its shoreline buffer "
                                       "at cell " + std::to_string(x) + "," + std::to_string(y)
                                       + ". Rebuilding native liquid depth or visibility is unsupported.");
            else if (border)
              throw std::runtime_error("Terrain edit reaches the shared border of a native liquid tile. "
                                       "Neighboring liquid data cannot be verified for this edit.");
            // ROOT's four triangles interpolate these five vertices. If
            // both complete surfaces stay above the flat ocean, the edit
            // cannot introduce a depth sample or move a water intersection.
            else if (!above_liquid(*std::min_element(old_cell.begin(), old_cell.end()), 0.f)
                     || !above_liquid(*std::min_element(new_cell.begin(), new_cell.end()), 0.f))
              throw std::runtime_error("Terrain edit in a dry native ocean patch reaches its liquid plane "
                                       "at cell " + std::to_string(x) + "," + std::to_string(y)
                                       + ". Rebuilding native liquid depth or visibility is unsupported.");
          }

          // The shared apron above guards ROOT samples taken from neighboring
          // tiles. Only the liquid footprint matters for this tile's far mesh.
          if (!covered && !dry_ocean) continue;
          for (unsigned layout = 0; layout < 4; ++layout)
          {
            if (!(layout_candidates & (1u << layout))) continue;
            int gx = x, gy = y;
            if (layout & 1) { gx = 127 - gx; gy = 127 - gy; }
            if (layout & 2) std::swap(gx, gy);
            auto const lod_cell = gy * 128 + gx;
            if (protection.lodClearance.cells.test(cell))
              lod.lodClearance.include(lod_cell, protection.lodClearance.heights[cell]);
            else if (covered)
              lod.protectedCells.set(lod_cell);
          }
        }
      return lod;
    }

    using ProjectedTriangle = std::array<GridPoint, 3>;

    template<class Visit>
    void visit_liquid_contacts(ProjectedTriangle const& triangle, LiquidFootprint const& footprint, Visit visit)
    {
      auto const& [a, b, c] = triangle;
      auto const area = cross(a, b, c);
      auto const min_y = std::max(0, (std::min({a.y, b.y, c.y}) - 1) / 2);
      auto const min_x = std::max(0, (std::min({a.x, b.x, c.x}) - 1) / 2);
      auto const max_y = std::min(127, std::max({a.y, b.y, c.y}) / 2);
      auto const max_x = std::min(127, std::max({a.x, b.x, c.x}) / 2);
      for (int y = min_y; y <= max_y; ++y)
        for (int x = min_x; x <= max_x; ++x)
        {
          if (!footprint.test(y * 128 + x)) continue;
          // On a shared boundary only the vertices on that boundary can
          // contribute to the terrain height.
          unsigned support = 7;
          auto restrict_support = [&](auto coordinate, int value) {
            for (unsigned i = 0; i < triangle.size(); ++i)
              if (coordinate(triangle[i]) != value) support &= ~(1u << i);
          };
          if (area)
          {
            auto restrict_axis = [&](auto coordinate, int lo, int hi) {
              auto const [first, last] = std::minmax({coordinate(a), coordinate(b), coordinate(c)});
              if (first == hi) restrict_support(coordinate, hi);
              if (last == lo) restrict_support(coordinate, lo);
            };
            restrict_axis([](GridPoint p) {return p.x;}, 2*x, 2*x+2);
            restrict_axis([](GridPoint p) {return p.y;}, 2*y, 2*y+2);
          }
          std::array<GridPoint, 4> const corners{{
            {2*x, 2*y}, {2*x+2, 2*y}, {2*x, 2*y+2}, {2*x+2, 2*y+2}}};
          for (unsigned i = 0; area && i < triangle.size() && support; ++i)
          {
            auto const next = (i + 1) % triangle.size();
            int innermost = std::numeric_limits<int>::min();
            for (auto corner : corners)
            {
              auto const side = cross(triangle[i], triangle[next], corner);
              innermost = std::max(innermost, area > 0 ? side : -side);
            }
            if (innermost < 0) support = 0;
            else if (innermost == 0) support &= (1u << i) | (1u << next);
          }
          if (support) visit(x, y, support);
        }
    }

    struct LevelFaces
    {
      std::set<Triangle> terrain;
      std::set<Triangle> skirts;
    };

    ProjectedTriangle project(Triangle const& triangle, LodSamples const& samples)
    {
      ProjectedTriangle result{};
      for (unsigned i = 0; i < triangle.size(); ++i)
      {
        auto const v = triangle[i];
        result[i] = grid_point(v < grid_count ? v : samples.skirts.at(v - grid_count));
      }
      return result;
    }

    using SkirtRail = ForeverTerrainSeam::detail::Segment;

    struct SkirtStrip
    {
      unsigned side;
      ForeverTerrainSeam::detail::Curtain curtain;
      std::array<std::uint16_t, 2> anchors;
      Triangle face;
    };

    std::vector<SkirtStrip> read_skirt_strips(std::set<Triangle> const& faces, LodSamples const& samples)
    {
      using Anchors = std::array<std::uint16_t, 2>;
      std::map<Anchors, std::vector<Triangle>> groups;
      auto const base = [&](std::uint16_t v) { return v < grid_count ? v : samples.skirts.at(v - grid_count); };
      for (auto const& face : faces)
      {
        std::array bases{base(face[0]), base(face[1]), base(face[2])};
        auto const [first, last] = std::minmax({bases[0], bases[1], bases[2]});
        if (first == last || !std::all_of(bases.begin(), bases.end(), [&](auto v) { return v == first || v == last; }))
          throw std::runtime_error("Unverified native LOD skirt projection near liquid.");
        groups[{first,last}].push_back(face);
      }
      std::vector<SkirtStrip> strips;
      for (auto const& [anchors, quad] : groups)
      {
        auto const first = grid_point(anchors[0]), last = grid_point(anchors[1]);
        bool const vertical = first.x == last.x && (first.x == 0 || first.x == 256);
        bool const horizontal = first.y == last.y && (first.y == 0 || first.y == 256);
        if (quad.size() != 2 || (!vertical && !horizontal) || ((first.x | first.y | last.x | last.y) & 1))
          throw std::runtime_error("Unverified native LOD skirt strip near liquid.");
        auto const along = [&](GridPoint p) { return vertical ? p.y / 2 : p.x / 2; };
        using namespace ForeverTerrainSeam::detail;
        unsigned const side = vertical ? (first.x ? 1 : 0) : (first.y ? 3 : 2);
        std::array<std::optional<std::uint16_t>, 2> bottom_ids;
        std::array<Skirt, 2> faces;
        for (unsigned i = 0; i < quad.size(); ++i)
          for (unsigned j = 0; j < quad[i].size(); ++j)
          {
            auto const vertex = quad[i][j];
            auto const endpoint = base(vertex) == anchors[0] ? 0u : 1u;
            bool const lower = vertex >= grid_count;
            if (lower)
            {
              if (bottom_ids[endpoint] && *bottom_ids[endpoint] != vertex)
                throw std::runtime_error("Conflicting native LOD skirt vertex mappings near liquid.");
              bottom_ids[endpoint] = vertex;
            }
            auto const pos = grid_point(anchors[endpoint]);
            faces[i][j] = {{static_cast<unsigned>(pos.x),static_cast<unsigned>(pos.y)}, samples.values[vertex], lower};
          }
        auto const curtain = read_curtain(faces, sides[side], along(first), along(last));
        if (!curtain) throw std::runtime_error("Invalid native LOD skirt coverage or winding near liquid.");
        strips.push_back({side, *curtain, anchors, quad.front()});
      }
      return strips;
    }

    bool skirt_rail_above(SkirtRail const& rail, unsigned at, float ceiling)
    {
      auto const negative = -std::numeric_limits<double>::infinity();
      auto const length = rail.last - rail.first;
      auto const first = double(rail.first_height) * (rail.last - at);
      auto const last = double(rail.last_height) * (at - rail.first);
      auto const difference = std::nextafter(std::nextafter(first + last, negative) - double(ceiling) * length, negative);
      return difference > double(0.001f) * length;
    }

    bool exact_plane_height(ProjectedTriangle const& source, Triangle const& vertices, LodSamples const& original,
                            GridPoint point, float height)
    {
      auto const& [a, b, c] = source;
      auto const area = cross(a, b, c);
      // A float times a grid area (at most 17 bits) is exact in double.
      // Require each addition to be exact too, so rounding cannot certify
      // a triangle whose surface really differs on the protected region.
      double total = 0;
      for (double term : {double(original.values[vertices[0]]) * cross(b, c, point),
                          double(original.values[vertices[1]]) * cross(c, a, point),
                          double(original.values[vertices[2]]) * cross(a, b, point), -double(height) * area})
      {
        auto const next = total + term;
        auto const rounded = next - total;
        if ((total - (next - rounded)) + (term - rounded) != 0.0) return false;
        total = next;
      }
      return total == 0.0;
    }

    bool above_liquid_contact(ProjectedTriangle const& points, std::array<float, 3> const& heights,
                              int x, int y, float ceiling)
    {
      if (std::all_of(heights.begin(), heights.end(), [&](float height) { return above_liquid(height, ceiling); }))
        return true;
      auto const& [a,b,c] = points;
      int const area = cross(a,b,c);
      if (!area) return false;
      // The minimum of the affine terrain in a clipped square is attained
      // at a triangle vertex, a square corner, or an edge intersection.
      // The integer weights need no coordinate rounding. Each binary32
      // height multiplied by a grid weight is exact in binary64. Round the
      // sum outwards so an uncertain comparison cannot authorize a save.
      auto above = [&](std::array<int, 3> const& weights, int denominator) {
        auto const negative = -std::numeric_limits<double>::infinity();
        double lower = 0;
        for (unsigned i = 0; i < heights.size(); ++i)
          lower = std::nextafter(lower + double(heights[i]) * weights[i], negative);
        lower = std::nextafter(lower - double(ceiling) * denominator, negative);
        return lower > double(0.001f) * denominator;
      };
      int const left = 2*x, top = 2*y;
      for (unsigned i = 0; i < points.size(); ++i)
        if (points[i].x >= left && points[i].x <= left + 2 && points[i].y >= top && points[i].y <= top + 2
            && !above_liquid(heights[i], ceiling)) return false;
      for (auto const corner : {GridPoint{left, top}, GridPoint{left, top + 2},
                                GridPoint{left + 2, top}, GridPoint{left + 2, top + 2}})
      {
        int const sign = area > 0 ? 1 : -1;
        std::array const weights{sign * cross(b,c,corner), sign * cross(c,a,corner), sign * cross(a,b,corner)};
        if (std::all_of(weights.begin(), weights.end(), [](int w) { return w >= 0; })
            && !above(weights, std::abs(area))) return false;
      }
      for (unsigned i = 0; i < points.size(); ++i)
      {
        auto const j = (i + 1) % points.size();
        auto check_axis = [&](int start, int end, int from, int to, int boundary, int other) {
          if (start == end) return true;
          int const denominator = std::abs(end - start);
          int const numerator = (boundary - start) * (end > start ? 1 : -1);
          if (numerator < 0 || numerator > denominator) return true;
          int const value = from * denominator + (to - from) * numerator;
          if (value < other * denominator || value > (other + 2) * denominator) return true;
          std::array<int, 3> weights{};
          weights[i] = denominator - numerator;
          weights[j] = numerator;
          return above(weights, denominator);
        };
        for (int edge : {0, 2})
          if (!check_axis(points[i].x, points[j].x, points[i].y, points[j].y, left + edge, top)
              || !check_axis(points[i].y, points[j].y, points[i].x, points[j].x, top + edge, left))
            return false;
      }
      return true;
    }

    void verify_liquid_lod_clearance(Bytes const& original, LodSamples const& before,
                                     Bytes const& updated, ForeverLiquid::TerrainProtection const& protection,
                                     std::vector<float> const& root_before, std::vector<float> const& root_after,
                                     unsigned layout, std::set<std::uint16_t>* constrained_anchors = nullptr)
    {
      bool const has_clearance = protection.lodClearance.cells.any();
      if (!has_clearance && protection.protectedCells.none()) return;
      auto const after = read_lod_samples(updated);
      auto read_triangles = [](Bytes const& lod, LodSamples const& samples, unsigned level) {
        auto const mlvi = required(samples.chunks, "MLVI");
        auto const mlll = required(samples.chunks, "MLLL");
        if (mlvi.size % 2 || mlll.size != 4 * 20)
          throw std::runtime_error("Cannot verify terrain LOD geometry next to native liquid.");
        LevelFaces faces;
        auto read_range = [&](std::size_t start, std::size_t count, std::set<Triangle>& triangles) {
          if (count % 3 || (count && (start > mlvi.size / 2 || count > mlvi.size / 2 - start)))
            throw std::runtime_error("Cannot verify terrain LOD triangle ranges next to native liquid.");
          for (std::size_t index = 0; index < count; index += 3)
          {
            Triangle triangle{};
            for (unsigned v = 0; v < triangle.size(); ++v)
            {
              auto const pos = mlvi.offset + (start + index + v) * 2;
              triangle[v] = lod[pos] | (lod[pos + 1] << 8);
              if (triangle[v] >= samples.values.size())
                throw std::runtime_error("Cannot verify terrain LOD vertex next to native liquid.");
            }
            std::rotate(triangle.begin(), std::min_element(triangle.begin(), triangle.end()), triangle.end());
            triangles.insert(triangle);
          }
        };
        auto const header = mlll.offset + level * 20;
        read_range(u32(lod, header + 4), u32(lod, header + 8), faces.terrain);
        read_range(u32(lod, header + 16), u32(lod, header + 12), faces.skirts);
        return faces;
      };
      auto report = [&](char const* reason, unsigned level, char const* mesh, Triangle const& triangle,
                        LodSamples const& samples, ProjectedTriangle const& points,
                        std::vector<GridPoint> const& contacts) {
        std::ostringstream message;
        message << reason << " LOD " << level << ' ' << mesh << " triangle" << std::setprecision(9);
        auto root_coordinate = [&](GridPoint p) {
          if (layout & 2) std::swap(p.x, p.y);
          if (layout & 1) { p.x = 256 - p.x; p.y = 256 - p.y; }
          return p;
        };
        for (unsigned i = 0; i < triangle.size(); ++i)
        {
          auto const id = triangle[i];
          auto const vertex = id < grid_count ? id : samples.skirts.at(id - grid_count);
          auto const location = root_coordinate(points[i]);
          message << " #" << id << '(' << location.x / 2.0 << ',' << location.y / 2.0 << ") z=";
          if (id < before.values.size()) message << before.values[id]; else message << "new";
          message << "->";
          if (id < after.values.size()) message << after.values[id]; else message << "removed";
          message << " ROOT=" << root_before[vertex] << "->" << root_after[vertex];
        }
        message << ". Intersected protected cells (LOD grid):";
        for (auto const& cell : contacts) message << " (" << cell.x << ',' << cell.y << ')';
        message << ". ROOT sample positions inside this projected triangle with changed heights:";
        unsigned shown = 0;
        for (std::size_t v = 0; v < grid_count && shown < 8; ++v)
        {
          if (root_before[v] == root_after[v]) continue;
          auto const p = grid_point(static_cast<std::uint16_t>(v));
          if (!ForeverTerrainSeam::detail::contains_projection(points, p)) continue;
          auto const location = root_coordinate(p);
          message << " (" << location.x / 2.0 << ',' << location.y / 2.0 << ")="
                  << root_before[v] << "->" << root_after[v];
          ++shown;
        }
        if (!shown) message << " none";
        return message.str();
      };
      auto mesh_vertex_changed = [&](std::uint16_t v) {
        return before.values[v] != after.values[v] ||
          (v >= grid_count && before.skirts[v - grid_count] != after.skirts[v - grid_count]);
      };
      for (unsigned level = 0; level < 4; ++level)
      {
        auto const old_mesh = read_triangles(original, before, level);
        auto const new_mesh = read_triangles(updated, after, level);
        // Index original faces in MCNK-sized bins. Every native ground
        // replacement is a planar partition of an original projected face:
        // native rebuild never cuts holes, adds cells, or moves XY vertices.
        std::array<std::vector<Triangle const*>, 16 * 16> faces_by_chunk;
        auto const bin = [](int half_cell) { return std::min(15, half_cell / 16); };
        for (auto const& face : old_mesh.terrain)
        {
          auto const [a,b,c] = project(face, before);
          for (int y = bin(std::min({a.y,b.y,c.y})); y <= bin(std::max({a.y,b.y,c.y})); ++y)
            for (int x = bin(std::min({a.x,b.x,c.x})); x <= bin(std::max({a.x,b.x,c.x})); ++x)
              faces_by_chunk[y * 16 + x].push_back(&face);
        }

        auto verify = [&](LodSamples const& samples, Triangle const& face, char const* description) {
          constexpr auto reaches_liquid = "Terrain LOD changes would reach native liquid coverage or its shoreline buffer.";
          auto const points = project(face, samples);
          Triangle const* original_face = nullptr;
          ProjectedTriangle source{};
          bool searched = false;
          auto find_original = [&] {
            if (searched) return;
            searched = true;
            auto const origin = points.front();
            for (auto const* parent : faces_by_chunk[bin(origin.y) * 16 + bin(origin.x)])
            {
              auto const projection = project(*parent, before);
              auto const& [a,b,c] = projection;
              if (cross(a,b,c) >= 0 || !std::all_of(points.begin(), points.end(), [&](auto p) {
                    return cross(a,b,p) <= 0 && cross(b,c,p) <= 0 && cross(c,a,p) <= 0;
                  })) continue;
              if (original_face)
              {
                original_face = nullptr;
                return;
              }
              original_face = parent;
              source = projection;
            }
          };
          auto same_surface = [&](unsigned contributions) {
            find_original();
            if (!original_face) return false;
            for (unsigned i = 0; i < face.size(); ++i)
              if ((contributions & (1u << i)) && !exact_plane_height(source, *original_face, before, points[i], samples.values[face[i]]))
                return false;
            return true;
          };
          std::vector<GridPoint> contacts;
          unsigned support = 0;
          auto contact = [&](int x, int y, unsigned contributions) {
            if (contacts.size() < 6) contacts.push_back({x,y});
            support |= contributions;
          };
          visit_liquid_contacts(points, protection.protectedCells, contact);
          if (support && !same_surface(support))
          {
            bool retryable = false;
            if (constrained_anchors && original_face)
            {
              for (unsigned i = 0; i < original_face->size(); ++i)
              {
                auto const anchor = (*original_face)[i];
                if (root_before[anchor] == root_after[anchor] || before.values[anchor] == after.values[anchor]
                    || std::abs(double(root_after[anchor]) - before.values[anchor]) > terrain_lod_tolerances.back())
                  continue;
                for (unsigned q = 0; q < points.size(); ++q)
                  if ((support & (1u << q)) && cross(source[(i + 1) % 3], source[(i + 2) % 3], points[q]))
                  {
                    constrained_anchors->insert(anchor);
                    retryable = true;
                    break;
                  }
              }
            }
            if (!retryable)
              throw std::runtime_error(report(reaches_liquid, level, description, face, samples, points, contacts));
          }
          contacts.clear();
          bool ocean = true;
          if (has_clearance)
          {
            std::array const heights{samples.values[face[0]], samples.values[face[1]], samples.values[face[2]]};
            visit_liquid_contacts(points, protection.lodClearance.cells, [&](int x, int y, unsigned contributions) {
              auto const ceiling = protection.lodClearance.heights[y * 128 + x];
              // A native face can already be below the ceiling on a dry
              // patch's fringe. Accept an exact unchanged contact there too.
              if (same_surface(contributions)) return;
              if (above_liquid_contact(points, heights, x, y, ceiling))
              {
                if (original_face)
                {
                  std::array const original_heights{before.values[(*original_face)[0]], before.values[(*original_face)[1]],
                                                    before.values[(*original_face)[2]]};
                  if (above_liquid_contact(source, original_heights, x, y, ceiling)) return;
                }
              }
              contact(x, y, contributions);
              ocean &= ceiling == 0.f;
            });
          }
          if (!contacts.empty())
            throw std::runtime_error(report(ocean ? "Terrain LOD changes in a dry native ocean patch reach its liquid plane."
                                                 : "Terrain LOD changes enter the verified water height of a dry native patch.",
                                            level, description, face, samples, points, contacts));
        };
        for (auto const& face : new_mesh.terrain)
          if (!old_mesh.terrain.contains(face) || std::any_of(face.begin(), face.end(), mesh_vertex_changed))
            verify(after, face, "proposed");

        if (old_mesh.skirts == new_mesh.skirts && std::none_of(old_mesh.skirts.begin(), old_mesh.skirts.end(),
            [&](Triangle const& face) { return std::any_of(face.begin(), face.end(), mesh_vertex_changed); })) continue;
        auto const old_strips = read_skirt_strips(old_mesh.skirts, before);
        auto const new_strips = read_skirt_strips(new_mesh.skirts, after);
        auto const index_strips = [](std::vector<SkirtStrip> const& strips) {
          std::array<std::array<SkirtStrip const*, 128>, 4> cover{};
          for (auto const& strip : strips)
            for (auto at = strip.curtain.top.first; at < strip.curtain.top.last; ++at)
            {
              auto*& entry = cover[strip.side][at];
              if (entry) throw std::runtime_error("Overlapping native LOD skirts near liquid.");
              entry = &strip;
            }
          return cover;
        };
        auto const old_cover = index_strips(old_strips), new_cover = index_strips(new_strips);
        for (unsigned side = 0; side < 4; ++side)
          for (unsigned at = 0; at < 128; ++at)
          {
            GridPoint const contact{side < 2 ? (side ? 127 : 0) : static_cast<int>(at),
                                    side < 2 ? static_cast<int>(at) : (side == 3 ? 127 : 0)};
            auto const cell = contact.y * 128 + contact.x;
            bool const protected_cell = protection.protectedCells.test(cell);
            if (!protected_cell && !protection.lodClearance.cells.test(cell)) continue;
            auto const check_interval = [&](unsigned section, unsigned first, unsigned last) {
              auto const* old_strip = old_cover[side][section];
              auto const* new_strip = new_cover[side][section];
              if (!old_strip && !new_strip) return;
              if (old_strip && new_strip && old_strip->curtain.winding == new_strip->curtain.winding)
              {
                if (ForeverTerrainSeam::detail::same_curtain(&old_strip->curtain, &new_strip->curtain, first, last)) return;
                if (!protected_cell)
                {
                  auto const ceiling = protection.lodClearance.heights[cell];
                  if (skirt_rail_above(old_strip->curtain.bottom, first, ceiling)
                      && skirt_rail_above(old_strip->curtain.bottom, last, ceiling)
                      && skirt_rail_above(new_strip->curtain.bottom, first, ceiling)
                      && skirt_rail_above(new_strip->curtain.bottom, last, ceiling)) return;
                }
                bool retryable = false;
                if (constrained_anchors)
                  for (unsigned i = 0; i < old_strip->anchors.size(); ++i)
                  {
                    // An isolated endpoint cannot depend on the opposite end.
                    if ((!i && first == old_strip->curtain.top.last) || (i && last == old_strip->curtain.top.first)) continue;
                    auto const anchor = old_strip->anchors[i];
                    if (root_before[anchor] == root_after[anchor] || before.values[anchor] == after.values[anchor]
                        || std::abs(double(root_after[anchor]) - before.values[anchor]) > terrain_lod_tolerances.back()) continue;
                    constrained_anchors->insert(anchor);
                    retryable = true;
                  }
                if (retryable) return;
              }
              auto const& strip = new_strip ? *new_strip : *old_strip;
              auto const& samples = new_strip ? after : before;
              throw std::runtime_error(report("Terrain LOD skirt would alter the native liquid shoreline or its buffer.",
                level, new_strip ? "proposed skirt" : "original skirt", strip.face, samples, project(strip.face, samples), {contact}));
            };
            // Clip to the actual closed cell interval, including a point
            // contact with the strip immediately before or after the cell.
            check_interval(at, at, at + 1);
            if (at) check_interval(at - 1, at, at);
            if (at + 1 < 128) check_interval(at + 1, at + 1, at + 1);
          }
      }
    }

    bool equivalent_heights(std::vector<float> const& a, std::vector<float> const& b)
    {
      // At most 0.001 world units, ten times stricter than the
      // existing layout matching tolerance. This handles flat coastal data
      // differing only by float rounding, without accepting terrain changes.
      return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](float x, float y) {
        return std::isfinite(x) && std::isfinite(y) && std::abs(x - y) <= 0.001f;
      });
    }

    int best_layout(TerrainLodReferenceInspection const& inspection)
    {
      return static_cast<int>(std::max_element(inspection.matches.begin(), inspection.matches.end())
                              - inspection.matches.begin());
    }

    TerrainLodReferenceInspection inspect_reference(Bytes const& root, Heights const& heights,
                                                   LodSamples const& lod)
    {
      TerrainLodReferenceInspection result;
      auto const count = lod.values.size();
      result.sample_count = count;
      std::array<std::vector<float>, 4> candidates;
      std::ostringstream description;
      for (int layout = 0; layout < 4; ++layout)
      {
        auto& candidate = candidates[layout];
        candidate = build(heights, lod.skirts, count, layout);
        auto& matches = result.matches[layout];
        for (std::size_t i = 0; i < count; ++i)
          if (std::abs(lod.values[i] - candidate[i]) <= 0.01f) ++matches;
        if (layout) description << ", ";
        description << (layout & 2 ? "XOuter" : "YOuter") << "/" << (layout & 1 ? "MaxCorner" : "ZeroCorner")
                    << "=" << matches << "/" << count << " (" << 100.0 * matches / count << "%)";
      }
      auto const best = best_layout(result);
      result.diagnostics = description.str();
      if (result.matches[best] < count * 0.5)
      {
        result.diagnostics = "LOD layout confidence below 50%: " + result.diagnostics;
        return result;
      }
      auto const holes = read_holes(root, best);
      unsigned candidate_count = 0;
      bool equivalent = true;
      for (int layout = 0; layout < 4; ++layout)
      {
        if (result.matches[best] - result.matches[layout] >= count * 0.05) continue;
        result.candidate_layouts |= static_cast<std::uint8_t>(1u << layout);
        ++candidate_count;
        equivalent &= equivalent_heights(candidates[best], candidates[layout])
                   && holes == read_holes(root, layout);
      }
      result.usable = candidate_count == 1 || equivalent;
      if (candidate_count == 1)
        result.unique_layout = static_cast<TerrainLodLayout>(best);
      else
      {
        result.equivalent_layouts = equivalent;
        if (!equivalent)
          result.diagnostics = "Ambiguous LOD reference has different heights or hole masks: " + result.diagnostics;
      }
      return result;
    }

    // MLVI contains clockwise triangle lists. MLND indexes the four levels of
    // the quadtree; MLLL indexes each level's terrain and separate skirt lists.
    // Cut patches at whole-cell boundaries before filling solid cells. Keeping
    // the fixed MLVH grid avoids fractional vertices at clipped triangle edges.
    std::size_t rebuild_lod_mesh(Bytes& lod, Holes const& holes, bool masks_changed,
                                bool refine_heights, std::vector<double> const* sample_deltas,
                                std::vector<double> const* intended_deltas,
                                std::size_t& refined_triangles,
                                std::size_t& cut_triangles)
    {
      if ((sample_deltas && sample_deltas->size() != grid_count)
          || (intended_deltas && (!sample_deltas || intended_deltas->size() != grid_count)))
        throw std::runtime_error("Invalid LOD height refinement samples.");
      auto all = chunks(lod, 0, lod.size());
      bool const has_mesh = std::any_of(all.begin(), all.end(), [](auto const& c) {
        return c.name == "MLND" || c.name == "MLVI" || c.name == "MLLL";
      });
      if (!has_mesh)
      {
        if (masks_changed || (refine_heights && sample_deltas))
          throw std::runtime_error("Cannot rebuild LOD geometry without MLND/MLVI/MLLL.");
        return 0;
      }
      auto nc = required(all, "MLND"), ic = required(all, "MLVI"), lc = required(all, "MLLL");
      auto hc = required(all, "MLVH");
      if (nc.size != 85 * 24 || lc.size != 4 * 20 || ic.size % 2)
        throw std::runtime_error("Invalid Retail LOD quadtree or triangle list size.");
      auto get16 = [&](std::size_t p) { return std::uint16_t(lod.at(p) | (lod.at(p + 1) << 8)); };
      using Edge = std::pair<std::uint16_t, std::uint16_t>;
      using Point = GridPoint;
      auto const point = grid_point;
      using Line = std::tuple<int, int, int>;
      using Splits = std::map<Line, std::set<std::uint16_t>>;
      auto line = [](Point a, Point b) -> Line {
        int dx = b.x-a.x, dy = b.y-a.y, divisor = std::gcd(std::abs(dx), std::abs(dy));
        if (!divisor) throw std::runtime_error("Degenerate LOD edge.");
        dx /= divisor; dy /= divisor;
        if (dx < 0 || (dx == 0 && dy < 0)) { dx = -dx; dy = -dy; }
        return {dx, dy, dx*a.y-dy*a.x};
      };
      auto edge_splits = [&](std::uint16_t av, std::uint16_t bv, Splits const& splits) {
        std::vector<std::uint16_t> result;
        auto a = point(av), b = point(bv);
        auto found = splits.find(line(a,b));
        if (found == splits.end()) return result;
        for (auto v : found->second)
        {
          auto p = point(v);
          if (v != av && v != bv && p.x >= std::min(a.x,b.x) && p.x <= std::max(a.x,b.x)
              && p.y >= std::min(a.y,b.y) && p.y <= std::max(a.y,b.y)) result.push_back(v);
        }
        auto distance = [&](auto v) { auto p = point(v); return (p.x-a.x)*(p.x-a.x)+(p.y-a.y)*(p.y-a.y); };
        std::sort(result.begin(),result.end(),[&](auto u, auto v) { return distance(u) < distance(v); });
        return result;
      };
      auto vertex = [](int x, int y) { return static_cast<std::uint16_t>(y * 129 + x); };
      auto cell_aligned = [](Point a, Point b) {
        return (a.x == b.x || a.y == b.y) && !((a.x|a.y|b.x|b.y)&1);
      };
      // Preserve collinear boundary vertices when splitting an existing triangle.
      auto triangulate = [&](std::vector<std::uint16_t> polygon, std::vector<std::uint16_t>& out) {
        while (polygon.size() > 3)
        {
          bool clipped = false;
          for (std::size_t i = 0; i < polygon.size(); ++i)
          {
            auto prev = (i+polygon.size()-1)%polygon.size(), next = (i+1)%polygon.size();
            auto a = point(polygon[prev]), b = point(polygon[i]), c = point(polygon[next]);
            if (cross(a,b,c) >= 0) continue;
            bool occupied = false;
            for (std::size_t j = 0; j < polygon.size(); ++j)
              if (j != prev && j != i && j != next)
              {
                auto q = point(polygon[j]);
                occupied |= cross(a,b,q) <= 0 && cross(b,c,q) <= 0 && cross(c,a,q) <= 0;
              }
            if (occupied) continue;
            out.insert(out.end(), {polygon[prev], polygon[i], polygon[next]});
            polygon.erase(polygon.begin()+i);
            clipped = true;
            break;
          }
          if (!clipped) throw std::runtime_error("Cannot triangulate repaired LOD boundary.");
        }
        out.insert(out.end(), polygon.begin(), polygon.end());
      };
      struct Node { int x = 0, y = 0, side = 128, level = 0; bool assigned = false; };
      std::array<Node, 85> nodes{};
      nodes[0].assigned = true;
      std::array<std::vector<std::uint16_t>, 85> repaired;
      std::array<std::size_t, 4> ends{};
      std::array<std::vector<std::uint16_t>, 4> skirts;
      std::array<std::set<Edge>, 4> new_border_edges;
      std::array<Splits,4> refined_edges;
      std::size_t cursor = 0;
      for (int level = 0; level < 4; ++level)
      {
        auto p = lc.offset + level * 20;
        auto start = u32(lod, p + 4), length = u32(lod, p + 8);
        auto skirt_count = u32(lod, p + 12), skirt_start = u32(lod, p + 16);
        if (start != cursor || length % 3 || skirt_count % 3
            || length > ic.size / 2 - cursor)
          throw std::runtime_error("Invalid MLLL terrain range.");
        cursor += length;
        ends[level] = cursor;
        if ((skirt_count && skirt_start != cursor) || skirt_count > ic.size / 2 - cursor)
          throw std::runtime_error("Invalid MLLL skirt range.");
        for (std::size_t i = 0; i < skirt_count; ++i)
        {
          auto v = get16(ic.offset + (cursor + i) * 2);
          if (v >= hc.size / 4) throw std::runtime_error("MLLL skirt index outside MLVH.");
          skirts[level].push_back(v);
        }
        cursor += skirt_count;
      }
      if (cursor != ic.size / 2) throw std::runtime_error("Unreferenced MLVI indices.");
      cursor = 0;
      std::size_t filled = 0;
      Holes added_anywhere{};
      for (std::size_t ni = 0; ni < nodes.size(); ++ni)
      {
        auto n = nodes[ni];
        if (!n.assigned) throw std::runtime_error("Unreachable MLND node.");
        auto p = nc.offset + ni * 24;
        auto start = u32(lod, p), length = u32(lod, p + 4);
        if (start != cursor || cursor > ends[n.level] || length > ends[n.level] - cursor
            || length % 3 || u32(lod, p + 8) || u32(lod, p + 12))
          throw std::runtime_error("Invalid or unsupported MLND terrain range.");
        for (int child = 0; child < 4; ++child)
        {
          auto id = get16(p + 16 + child * 2);
          if (n.level == 3)
          {
            if (id != 0xffff) throw std::runtime_error("Invalid MLND leaf.");
          }
          else
          {
            // Retail stores the complete tree breadth-first.
            if (id != ni * 4 + 1 + child || id >= nodes.size() || nodes[id].assigned)
              throw std::runtime_error("Invalid MLND child.");
            nodes[id] = {n.x + (child % 2) * n.side / 2, n.y + (child / 2) * n.side / 2,
                         n.side / 2, n.level + 1, true};
          }
        }
        std::vector<Triangle> triangles;
        std::map<Edge, unsigned> edge_counts;
        std::map<Edge, std::vector<std::size_t>> neighbours;
        Holes covered{}, added{};
        for (std::size_t i = 0; i < length; i += 3)
        {
          Triangle t{get16(ic.offset + (start+i)*2), get16(ic.offset + (start+i+1)*2),
                     get16(ic.offset + (start+i+2)*2)};
          auto a = point(t[0]), b = point(t[1]), c = point(t[2]);
          for (auto v : {a,b,c})
            if (v.x < n.x*2 || v.x > (n.x+n.side)*2 || v.y < n.y*2 || v.y > (n.y+n.side)*2)
              throw std::runtime_error("MLND triangle outside its quadtree region.");
          if (cross(a,b,c) >= 0) throw std::runtime_error("Invalid MLVI triangle winding or degenerate triangle.");
          triangles.push_back(t);
          for (int e = 0; e < 3; ++e)
          {
            Edge edge = std::minmax(t[e], t[(e+1)%3]);
            if (++edge_counts[edge] > 2) throw std::runtime_error("Non-manifold LOD terrain edge.");
            neighbours[edge].push_back(triangles.size()-1);
          }
        }
        std::vector<bool> cut(triangles.size());
        std::vector<std::size_t> pending;
        for (std::size_t i = 0; i < triangles.size(); ++i)
        {
          auto const& t = triangles[i];
          auto a = point(t[0]), b = point(t[1]), c = point(t[2]);
          for (int y = std::min({a.y,b.y,c.y})/2; !sample_deltas && y < (std::max({a.y,b.y,c.y})+1)/2 && !cut[i]; ++y)
            for (int x = std::min({a.x,b.x,c.x})/2; x < (std::max({a.x,b.x,c.x})+1)/2; ++x)
            {
              if (!holes[y*128+x]) continue;
              // Separating axes of the rectangle and clockwise triangle:
              // touching an edge has zero area and must not cut a neighbour.
              std::array<Point,4> corners{{{2*x,2*y},{2*x+2,2*y},{2*x+2,2*y+2},{2*x,2*y+2}}};
              bool overlaps = true;
              for (int e = 0; e < 3; ++e)
                overlaps &= std::any_of(corners.begin(),corners.end(),[&](Point q) {
                  return cross(point(t[e]),point(t[(e+1)%3]),q) < 0;
                });
              if (overlaps) { cut[i] = true; pending.push_back(i); break; }
            }
        }
        // Grow only across edges that cannot be joined to whole-cell patches.
        // Each triangle is visited at most once; the node bounds the expansion.
        for (std::size_t i = 0; i < pending.size(); ++i)
          for (int e = 0; e < 3; ++e)
          {
            auto const& t = triangles[pending[i]];
            auto av = t[e], bv = t[(e+1)%3];
            if (cell_aligned(point(av),point(bv))) continue;
            auto const& adjacent = neighbours.at(std::minmax(av,bv));
            if (adjacent.size() != 2)
              throw std::runtime_error("Cannot cut LOD holes across a non-cell-aligned open boundary.");
            for (auto next : adjacent)
              if (!cut[next]) { cut[next] = true; pending.push_back(next); }
          }
        cut_triangles += pending.size();
        edge_counts.clear();
        std::vector<Triangle> retained;
        for (std::size_t i = 0; i < triangles.size(); ++i)
        {
          auto const& t = triangles[i];
          auto a = point(t[0]), b = point(t[1]), c = point(t[2]);
          if (cut[i])
          {
            // Skirts meeting a cut patch must use the same border samples.
            for (int e = 0; e < 3; ++e)
            {
              auto u = point(t[e]), v = point(t[(e+1)%3]);
              bool border = (u.x == v.x && (u.x == 0 || u.x == 256))
                         || (u.y == v.y && (u.y == 0 || u.y == 256));
              if (!border || !cell_aligned(u,v)) continue;
              int steps = (std::abs(v.x-u.x)+std::abs(v.y-u.y))/2;
              for (int step = 1; step < steps; ++step)
                refined_edges[n.level][line(u,v)].insert(vertex((u.x+(v.x-u.x)*step/steps)/2,
                                                               (u.y+(v.y-u.y)*step/steps)/2));
            }
            continue;
          }
          retained.push_back(t);
          for (int e = 0; e < 3; ++e) ++edge_counts[std::minmax(t[e],t[(e+1)%3])];
          for (int y = std::min({a.y,b.y,c.y})/2; !sample_deltas && y < (std::max({a.y,b.y,c.y})+1)/2; ++y)
            for (int x = std::min({a.x,b.x,c.x})/2; x < (std::max({a.x,b.x,c.x})+1)/2; ++x)
            {
              Point q{x*2+1,y*2+1};
              if (cross(a,b,q) <= 0 && cross(b,c,q) <= 0 && cross(c,a,q) <= 0)
                covered[y*128+x] = true;
            }
        }
        triangles = std::move(retained);
        for (int y = n.y; !sample_deltas && y < n.y+n.side; ++y)
          for (int x = n.x; x < n.x+n.side; ++x)
            if (!covered[y*128+x] && !holes[y*128+x])
            {
              added[y*128+x] = added_anywhere[y*128+x] = true;
              ++filled;
            }
        bool const changed = std::any_of(added.begin(), added.end(), [](bool v) { return v; });
        std::map<Edge, std::vector<std::uint16_t>> splits;
        if (changed)
          for (auto const& [edge, uses] : edge_counts)
          {
            if (uses != 1) continue;
            auto a = point(edge.first), b = point(edge.second);
            bool perimeter = (a.x == b.x && (a.x == 2*n.x || a.x == 2*(n.x+n.side)))
                          || (a.y == b.y && (a.y == 2*n.y || a.y == 2*(n.y+n.side)));
            if (perimeter) continue;
            // Cells are only added along cell-aligned boundaries.
            if (!cell_aligned(a,b))
              throw std::runtime_error("Cannot close LOD holes with a non-cell-aligned boundary.");
            bool touches = false;
            for (int y = std::max(n.y, std::min(a.y,b.y)/2-1); y <= std::min(n.y+n.side-1, std::max(a.y,b.y)/2); ++y)
              for (int x = std::max(n.x, std::min(a.x,b.x)/2-1); x <= std::min(n.x+n.side-1, std::max(a.x,b.x)/2); ++x)
                touches |= added[y*128+x];
            if (!touches) continue;
            auto& vertices = splits[edge];
            int steps = (std::abs(b.x-a.x)+std::abs(b.y-a.y))/2;
            for (int step = 1; step < steps; ++step)
              vertices.push_back(vertex((a.x+(b.x-a.x)*step/steps)/2,
                                        (a.y+(b.y-a.y)*step/steps)/2));
          }
        auto& out = repaired[ni];
        for (auto const& t : triangles)
        {
          std::vector<std::uint16_t> polygon;
          for (int e = 0; e < 3; ++e)
          {
            auto a = t[e], b = t[(e+1)%3];
            polygon.push_back(a);
            auto it = splits.find(std::minmax(a,b));
            if (it == splits.end()) continue;
            if (a < b) polygon.insert(polygon.end(), it->second.begin(), it->second.end());
            else polygon.insert(polygon.end(), it->second.rbegin(), it->second.rend());
          }
          triangulate(std::move(polygon), out);
        }
        for (int y = n.y; y < n.y+n.side; ++y)
          for (int x = n.x; x < n.x+n.side; ++x)
            if (added[y*128+x])
            {
              auto c = static_cast<std::uint16_t>(129*129 + y*128+x);
              auto a = vertex(x,y), b = vertex(x+1,y), d = vertex(x,y+1), e = vertex(x+1,y+1);
              out.insert(out.end(), {c,b,a, c,e,b, c,d,e, c,a,d});
              if (x == 0) new_border_edges[n.level].emplace(a,d);
              if (x == 127) new_border_edges[n.level].emplace(e,b);
              if (y == 0) new_border_edges[n.level].emplace(b,a);
              if (y == 127) new_border_edges[n.level].emplace(d,e);
            }
        cursor += length;
        if (ni == 0 || ni == 4 || ni == 20 || ni == 84)
        {
          if (cursor != ends[n.level]) throw std::runtime_error("MLND does not cover its MLLL level.");
          cursor += skirts[n.level].size();
        }
      }
      if (!filled && !cut_triangles && !refine_heights) return 0;
      // Split node-boundary edges next to added cells in every node to avoid
      // T-junctions; all levels use the same samples.
      for (std::size_t ni = 0; ni < nodes.size(); ++ni)
      {
        auto n = nodes[ni];
        std::vector<std::uint16_t> joined;
        auto const& input = repaired[ni];
        for (std::size_t i = 0; i < input.size(); i += 3)
        {
          std::vector<std::uint16_t> polygon;
          for (int e = 0; e < 3; ++e)
          {
            auto av = input[i+e], bv = input[i+(e+1)%3];
            auto a = point(av), b = point(bv);
            polygon.push_back(av);
            bool const vertical = a.x == b.x && (a.x == 2*n.x || a.x == 2*(n.x+n.side));
            bool const horizontal = a.y == b.y && (a.y == 2*n.y || a.y == 2*(n.y+n.side));
            if ((!vertical && !horizontal) || ((a.x|a.y|b.x|b.y)&1)) continue;
            int const steps = (std::abs(b.x-a.x)+std::abs(b.y-a.y))/2;
            if (steps <= 1) continue;
            bool touches = false;
            for (int y = std::max(0, std::min(a.y,b.y)/2-1); y <= std::min(127, std::max(a.y,b.y)/2); ++y)
              for (int x = std::max(0, std::min(a.x,b.x)/2-1); x <= std::min(127, std::max(a.x,b.x)/2); ++x)
                touches |= added_anywhere[y*128+x];
            if (!touches) continue;
            for (int step = 1; step < steps; ++step)
              polygon.push_back(vertex((a.x+(b.x-a.x)*step/steps)/2,
                                       (a.y+(b.y-a.y)*step/steps)/2));
          }
          triangulate(std::move(polygon), joined);
        }
        repaired[ni] = std::move(joined);
      }
      if (refine_heights)
        for (int level = 0; level < 4; ++level)
        {
          // Native triangulation can intentionally approximate unchanged
          // samples. Only refine interpolation error introduced by this edit.
          auto height_at = [&](int v) {
            return sample_deltas ? (*sample_deltas)[v] : f32(lod, hc.offset + v * 4);
          };
          // Compare the emitted surface with the requested edit even if a
          // shoreline constraint keeps an original vertex height in the mesh.
          auto target_height = [&](int v) {
            return intended_deltas ? (*intended_deltas)[v] : height_at(v);
          };
          std::size_t original_triangles = 0;
          for (std::size_t ni = 0; ni < nodes.size(); ++ni)
            if (nodes[ni].level == level) original_triangles += repaired[ni].size()/3;
          auto const budget = std::min<std::size_t>(65536, std::max<std::size_t>(16384,original_triangles*4));
          for (unsigned pass = 0; ; ++pass)
          {
            Splits splits;
            std::array<std::vector<int>,85> selected;
            std::size_t bad = 0;
            for (std::size_t ni = 0; ni < nodes.size(); ++ni)
            {
              if (nodes[ni].level != level) continue;
              auto const& input = repaired[ni];
              for (std::size_t i = 0; i < input.size(); i += 3)
              {
                auto a = point(input[i]), b = point(input[i+1]), c = point(input[i+2]);
                auto const area = cross(a,b,c);
                if (area >= 0) throw std::runtime_error("Invalid LOD triangle during height refinement.");
                double const za = height_at(input[i]), zb = height_at(input[i+1]), zc = height_at(input[i+2]);
                double worst = terrain_lod_tolerances[level];
                int chosen = -1;
                for (int y = std::min({a.y,b.y,c.y}); y <= std::max({a.y,b.y,c.y}); ++y)
                  for (int x = std::min({a.x,b.x,c.x}); x <= std::max({a.x,b.x,c.x}); ++x)
                  {
                    if ((x&1) != (y&1)) continue;
                    Point p{x,y};
                    if (cross(a,b,p)>0 || cross(b,c,p)>0 || cross(c,a,p)>0) continue;
                    auto v = (x&1) ? 129*129+(y/2)*128+x/2 : (y/2)*129+x/2;
                    auto const wa = double(cross(b,c,p))/area, wb = double(cross(c,a,p))/area;
                    auto const error = std::abs(target_height(v)-(wa*za+wb*zb+(1-wa-wb)*zc));
                    if (error > worst) { worst = error; chosen = v; }
                  }
                selected[ni].push_back(chosen);
                if (chosen < 0) continue;
                ++bad;
                auto p = point(static_cast<std::uint16_t>(chosen));
                for (int edge = 0; edge < 3; ++edge)
                {
                  auto u = point(input[i+edge]), v = point(input[i+(edge+1)%3]);
                  if (!cross(u,v,p))
                    splits[line(u,v)].insert(static_cast<std::uint16_t>(chosen));
                }
              }
            }
            if (!bad) break;
            if (pass == 16)
              throw std::runtime_error("LOD height refinement pass limit reached at level " + std::to_string(level));
            for (auto const& [key, vertices] : splits)
              refined_edges[level][key].insert(vertices.begin(),vertices.end());
            std::size_t total = 0;
            for (std::size_t ni = 0; ni < nodes.size(); ++ni)
            {
              if (nodes[ni].level != level) continue;
              auto const& input = repaired[ni];
              std::vector<std::uint16_t> output;
              for (std::size_t i = 0; i < input.size(); i += 3)
              {
                std::vector<std::uint16_t> polygon;
                for (int edge = 0; edge < 3; ++edge)
                {
                  auto a = input[i+edge], b = input[i+(edge+1)%3];
                  polygon.push_back(a);
                  auto added = edge_splits(a,b,splits);
                  polygon.insert(polygon.end(),added.begin(),added.end());
                }
                auto const chosen = selected[ni][i/3];
                bool interior = chosen >= 0;
                if (interior)
                  for (int edge = 0; edge < 3; ++edge)
                    interior &= cross(point(input[i+edge]),point(input[i+(edge+1)%3]),point(chosen)) < 0;
                if (interior)
                  for (std::size_t j = 0; j < polygon.size(); ++j)
                    output.insert(output.end(), {static_cast<std::uint16_t>(chosen),polygon[j],polygon[(j+1)%polygon.size()]});
                else triangulate(std::move(polygon),output);
              }
              total += output.size()/3;
              if (total > budget)
                throw std::runtime_error("LOD height refinement triangle budget exceeded at level " + std::to_string(level));
              refined_triangles += output.size()/3-input.size()/3;
              repaired[ni] = std::move(output);
            }
          }
        }
      if (!filled && !cut_triangles && !refined_triangles) return 0;
      auto put32 = [](Bytes& b, std::size_t p, std::uint32_t value) {
        for (int i = 0; i < 4; ++i) b.at(p+i) = static_cast<std::uint8_t>(value >> (8*i));
      };
      auto sc = required(all, "MLSI");
      Bytes extra_heights, extra_skirts;
      std::map<std::uint16_t, std::uint16_t> skirt_vertices;
      std::map<std::uint16_t, std::uint16_t> skirt_bases;
      for (std::size_t i = 0; i < hc.size/4-grid_count; ++i)
      {
        auto const base = get16(sc.offset+i*2), vertex = static_cast<std::uint16_t>(grid_count+i);
        skirt_vertices.emplace(base,vertex);
        skirt_bases.emplace(vertex,base);
      }
      bool checked_native_skirt_depth = false;
      auto skirt_vertex = [&](std::uint16_t base) {
        auto it = skirt_vertices.find(base);
        if (it != skirt_vertices.end()) return it->second;
        auto index = hc.size/4+extra_heights.size()/4;
        if (index > 0xffff || sc.size/2 != hc.size/4-grid_count)
          throw std::runtime_error("Cannot extend LOD skirt vertex table.");
        if (sample_deltas && !checked_native_skirt_depth)
        {
          for (auto const& [skirt, grid] : skirt_bases)
            if (std::abs(f32(lod, hc.offset + grid * 4) - f32(lod, hc.offset + skirt * 4) - 32.0f) > 0.001f)
              throw std::runtime_error("Cannot extend a native LOD skirt with an unknown depth.");
          checked_native_skirt_depth = true;
        }
        auto id = static_cast<std::uint16_t>(index);
        extra_skirts.push_back(base&255); extra_skirts.push_back(base>>8);
        auto p = extra_heights.size();
        extra_heights.resize(p+4);
        put_float(extra_heights,p,f32(lod,hc.offset+base*4)-32.0f);
        skirt_vertices.emplace(base,id);
        skirt_bases.emplace(id,base);
        return id;
      };
      for (int level = 0; level < 4; ++level)
      {
        // The finest level has no skirts.
        if (skirts[level].empty()) continue;
        std::vector<Edge> covered;
        for (std::size_t i = 0; i < skirts[level].size(); i += 3)
        {
          std::vector<std::uint16_t> top;
          for (int j = 0; j < 3; ++j)
            if (skirts[level][i+j] < grid_count) top.push_back(skirts[level][i+j]);
          if (top.size() == 2) covered.emplace_back(top[0],top[1]);
        }
        for (auto const& [a,b] : new_border_edges[level])
        {
          auto pa = point(a), pb = point(b);
          bool present = std::any_of(covered.begin(),covered.end(),[&](Edge const& e) {
            auto u = point(e.first), v = point(e.second);
            return cross(u,v,pa) == 0 && cross(u,v,pb) == 0
              && pa.x >= std::min(u.x,v.x) && pa.x <= std::max(u.x,v.x)
              && pb.x >= std::min(u.x,v.x) && pb.x <= std::max(u.x,v.x)
              && pa.y >= std::min(u.y,v.y) && pa.y <= std::max(u.y,v.y)
              && pb.y >= std::min(u.y,v.y) && pb.y <= std::max(u.y,v.y);
          });
          if (present) continue;
          auto sa = skirt_vertex(a), sb = skirt_vertex(b);
          skirts[level].insert(skirts[level].end(), {a,sa,b, b,sa,sb});
        }
      }
      for (int level = 0; level < 4; ++level)
      {
        if ((refined_edges[level].empty() && !cut_triangles) || skirts[level].empty()) continue;
        std::map<Edge,std::vector<std::size_t>> quads;
        for (std::size_t i = 0; i < skirts[level].size(); i += 3)
        {
          std::set<std::uint16_t> bases;
          for (int j = 0; j < 3; ++j)
          {
            auto const v = skirts[level][i+j];
            bases.insert(v < grid_count ? v : skirt_bases.at(v));
          }
          if (bases.size() != 2)
            throw std::runtime_error("Unsupported skirt topology during LOD height refinement.");
          quads[{*bases.begin(),*bases.rbegin()}].push_back(i);
        }
        std::map<std::size_t,std::vector<std::uint16_t>> replacements;
        std::set<std::size_t> removed;
        for (auto const& [edge, positions] : quads)
        {
          auto u = point(edge.first), v = point(edge.second);
          bool const border = cell_aligned(u,v)
            && ((u.x == v.x && (u.x == 0 || u.x == 256))
             || (u.y == v.y && (u.y == 0 || u.y == 256)));
          auto hole_at_border = [&](Point a, Point b) {
            if (!border) return false;
            auto x = std::clamp((a.x+b.x)/4,0,127), y = std::clamp((a.y+b.y)/4,0,127);
            return holes[y*128+x];
          };
          bool touches_hole = false;
          if (border && !sample_deltas)
          {
            int steps = (std::abs(v.x-u.x)+std::abs(v.y-u.y))/2;
            for (int step = 0; step < steps; ++step)
              touches_hole |= hole_at_border({u.x+(v.x-u.x)*step/steps,u.y+(v.y-u.y)*step/steps},
                {u.x+(v.x-u.x)*(step+1)/steps,u.y+(v.y-u.y)*(step+1)/steps});
          }
          if (!touches_hole && edge_splits(edge.first,edge.second,refined_edges[level]).empty()) continue;
          if (positions.size() != 2)
            throw std::runtime_error("Incomplete skirt quad during LOD height refinement.");
          std::optional<Edge> oriented;
          for (auto i : positions)
            for (int j = 0; j < 3; ++j)
            {
              auto const a = skirts[level][i+j], b = skirts[level][i+(j+1)%3];
              if (a < grid_count && b < grid_count) oriented = Edge{b,a};
            }
          if (!oriented) throw std::runtime_error("Skirt quad has no terrain edge.");
          auto chain = edge_splits(oriented->first,oriented->second,refined_edges[level]);
          if (touches_hole)
          {
            // Keep only the solid border intervals; a long authored skirt must
            // not bridge the hole after its terrain triangles were removed.
            chain.clear();
            auto a = point(oriented->first), b = point(oriented->second);
            int steps = (std::abs(b.x-a.x)+std::abs(b.y-a.y))/2;
            for (int step = 1; step < steps; ++step)
              chain.push_back(vertex((a.x+(b.x-a.x)*step/steps)/2,(a.y+(b.y-a.y)*step/steps)/2));
          }
          chain.insert(chain.begin(),oriented->first);
          chain.push_back(oriented->second);
          auto& replacement = replacements[positions.front()];
          for (std::size_t i = 0; i+1 < chain.size(); ++i)
          {
            auto const a = chain[i], b = chain[i+1];
            if (touches_hole && hole_at_border(point(a),point(b))) continue;
            auto const sa = skirt_vertex(a), sb = skirt_vertex(b);
            replacement.insert(replacement.end(),{a,sa,b, b,sa,sb});
          }
          removed.insert(positions.back());
        }
        std::vector<std::uint16_t> joined;
        for (std::size_t i = 0; i < skirts[level].size(); i += 3)
        {
          auto found = replacements.find(i);
          if (found != replacements.end()) joined.insert(joined.end(),found->second.begin(),found->second.end());
          else if (!removed.count(i)) joined.insert(joined.end(),skirts[level].begin()+i,skirts[level].begin()+i+3);
        }
        skirts[level] = std::move(joined);
      }
      Bytes indices;
      auto append_indices = [&](std::vector<std::uint16_t> const& vertices) {
        for (auto v : vertices) { indices.push_back(v & 255); indices.push_back(v >> 8); }
      };
      std::size_t ni = 0;
      for (int level = 0; level < 4; ++level)
      {
        auto p = lc.offset + level*20;
        auto first = indices.size()/2;
        put32(lod,p+4,static_cast<std::uint32_t>(first));
        while (ni < nodes.size() && nodes[ni].level == level)
        {
          if (indices.size()/2 > std::numeric_limits<std::uint32_t>::max()
              || repaired[ni].size() > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("LOD triangle range exceeds its stored size.");
          put32(lod,nc.offset+ni*24,static_cast<std::uint32_t>(indices.size()/2));
          put32(lod,nc.offset+ni*24+4,static_cast<std::uint32_t>(repaired[ni].size()));
          append_indices(repaired[ni++]);
        }
        if ((indices.size()/2-first)/3 > 65536)
          throw std::runtime_error("LOD hole repair triangle budget exceeded at level " + std::to_string(level));
        put32(lod,p+8,static_cast<std::uint32_t>(indices.size()/2-first));
        put32(lod,p+12,static_cast<std::uint32_t>(skirts[level].size()));
        if (!skirts[level].empty()) put32(lod,p+16,static_cast<std::uint32_t>(indices.size()/2));
        append_indices(skirts[level]);
      }
      Bytes rebuilt;
      for (auto const& c : all)
      {
        rebuilt.insert(rebuilt.end(),lod.begin()+c.offset-8,lod.begin()+c.offset);
        auto size_pos = rebuilt.size()-4, begin = rebuilt.size();
        if (c.name == "MLVI") rebuilt.insert(rebuilt.end(),indices.begin(),indices.end());
        else
        {
          rebuilt.insert(rebuilt.end(),lod.begin()+c.offset,lod.begin()+c.offset+c.size);
          if (c.name == "MLVH") rebuilt.insert(rebuilt.end(),extra_heights.begin(),extra_heights.end());
          if (c.name == "MLSI") rebuilt.insert(rebuilt.end(),extra_skirts.begin(),extra_skirts.end());
        }
        put32(rebuilt,size_pos,static_cast<std::uint32_t>(rebuilt.size()-begin));
      }
      lod = std::move(rebuilt);
      return filled;
    }
  }

  TerrainLodReferenceInspection TerrainLodUpdater::inspectReference(
    Bytes const& reference_root, Bytes const& original_lod)
  {
    return inspect_reference(reference_root, read_heights(reference_root), read_lod_samples(original_lod));
  }

  std::vector<std::uint8_t> TerrainLodUpdater::calibrateReference(
    Bytes const& reference_root, Bytes const& reference_lod, Bytes const& current_lod)
  {
    auto const before = read_heights(reference_root);
    auto const reference = read_lod_samples(reference_lod), current = read_lod_samples(current_lod);
    auto const inspection = inspect_reference(reference_root, before, reference);
    if (!inspection.usable) throw std::runtime_error("Cannot calibrate LOD reference: " + inspection.diagnostics);
    if (reference.values.size() != current.values.size())
      throw std::runtime_error("Cannot calibrate different LOD vertex counts.");
    for (auto const* name : {"MLVI", "MLND", "MLLL", "MLSI"})
    {
      auto a = required(reference.chunks, name), b = required(current.chunks, name);
      if (a.size != b.size || !std::equal(reference_lod.begin()+a.offset,
            reference_lod.begin()+a.offset+a.size, current_lod.begin()+b.offset))
        throw std::runtime_error(std::string("Cannot calibrate different LOD indexing: ") + name);
    }
    // Compare format and opaque header bytes. Only the six derived vertical
    // bounds may differ; an optional MVER must match exactly.
    bool const has_version = std::any_of(reference.chunks.begin(),reference.chunks.end(),
      [](Chunk const& c) { return c.name == "MVER"; })
      || std::any_of(current.chunks.begin(),current.chunks.end(),[](Chunk const& c) { return c.name == "MVER"; });
    for (auto const* name : {"MLHD", "MVER"})
    {
      bool const header = std::strcmp(name,"MLHD") == 0;
      if (!header && !has_version) continue;
      auto a = required(reference.chunks,name), b = required(current.chunks,name);
      if (a.size != b.size) throw std::runtime_error("Cannot calibrate different LOD headers.");
      for (std::size_t i = 0; i < a.size; ++i)
      {
        if (header && i >= 4 && i < 28) continue;
        if (reference_lod[a.offset+i] != current_lod[b.offset+i])
          throw std::runtime_error("Cannot calibrate different LOD versions or opaque header fields.");
      }
    }
    auto calibrated = current_lod;
    auto const heights = build(before,current.skirts,current.values.size(),best_layout(inspection));
    for (std::size_t i = 0; i < heights.size(); ++i)
      put_float(calibrated,current.heights.offset+i*4,heights[i]);
    return calibrated;
  }

  std::vector<std::array<int, 2>> TerrainLodUpdater::changedApronNeighbors(
    Bytes const& reference_root, Bytes const& updated_root)
  {
    auto const before = read_heights(reference_root);
    auto const after = read_heights(updated_root);
    std::set<std::array<int, 2>> neighbors;
    auto edge = [](int half_cell) { return half_cell <= 4 ? -1 : half_cell >= 252 ? 1 : 0; };
    for (int cy = 0; cy < 16; ++cy)
      for (int cx = 0; cx < 16; ++cx)
      {
        if (cx > 0 && cx < 15 && cy > 0 && cy < 15) continue;
        auto const chunk = cy * 16 + cx;
        for (int row = 0, vertex = 0; row < 17; ++row)
          for (int col = 0; col < (row % 2 ? 8 : 9); ++col, ++vertex)
          {
            if (before[chunk][vertex] == after[chunk][vertex]) continue;
            int const dx = edge(cx * 16 + 2 * col + row % 2);
            int const dy = edge(cy * 16 + row);
            if (dx) neighbors.insert({dx, 0});
            if (dy) neighbors.insert({0, dy});
            if (dx && dy) neighbors.insert({dx, dy});
          }
      }
    return {neighbors.begin(), neighbors.end()};
  }

  void TerrainLodUpdater::verifySharedBorder(TerrainLodBorderTile const& tile, TerrainLodBorderTile const& neighbor,
                                           int dx, int dz)
  {
    if (dx < -1 || dx > 1 || dz < -1 || dz > 1 || (!dx && !dz))
      throw std::runtime_error("Invalid Forever terrain neighbor direction.");
    struct BorderState
    {
      Heights before, after;
      ForeverLiquid::TerrainProtection liquid;
      std::optional<Chunk> apron;
      unsigned layouts;
    };
    auto decode = [](TerrainLodBorderTile const& files) {
      auto before = read_heights(files.originalRoot);
      auto after = read_heights(files.updatedRoot);
      auto const lod = read_lod_samples(files.originalLod);
      auto const updated_lod = read_lod_samples(files.updatedLod);
      auto const inspection = inspect_reference(files.originalRoot, before, lod);
      if (!inspection.usable)
        throw std::runtime_error("Cannot verify the neighboring native LOD orientation. " + inspection.diagnostics);
      if (validate_preserved_topology(files.originalRoot, files.updatedRoot))
        throw std::runtime_error("Cannot verify a shared border with native MCLQ liquid data.");
      auto const old_root = chunks(files.originalRoot, 0, files.originalRoot.size());
      auto const new_root = chunks(files.updatedRoot, 0, files.updatedRoot.size());
      unchanged_liquid(files.originalRoot, old_root, files.updatedRoot, new_root, "MH2O");
      for (auto const name : {"MLLD", "MASD", "MALP", "MLLN", "MLLI", "MLLV"})
        unchanged_liquid(files.originalLod, lod.chunks, files.updatedLod, updated_lod.chunks, name);
      auto const old_header = required(lod.chunks, "MLHD"), new_header = required(updated_lod.chunks, "MLHD");
      if (!std::equal(files.originalLod.begin() + old_header.offset + 20,
                      files.originalLod.begin() + old_header.offset + 28,
                      files.updatedLod.begin() + new_header.offset + 20))
        throw std::runtime_error("Native liquid bounds changed at the shared terrain border.");
      return BorderState{std::move(before), std::move(after),
                        ForeverLiquid::footprint(files.originalRoot, files.originalLod, true),
                        liquid_apron(files.originalLod), inspection.candidate_layouts};
    };
    auto const own = decode(tile);
    auto const other = decode(neighbor);
    auto verify_cell = [](BorderState const& owner, BorderState const& peer,
                          Bytes const& owner_lod, Bytes const& peer_lod, int x, int y, int ox, int oy) {
      verify_dry_border_cell(owner.liquid, x, y, cell_heights(owner.before, x, y), cell_heights(owner.after, x, y));
      verify_dry_apron_sample(owner_lod, owner.apron, x, y);
      verify_dry_apron_sample(peer_lod, peer.apron, x - ox * 128, y - oy * 128);
    };
    auto verify_changed_cells = [&](BorderState const& owner, BorderState const& peer,
                                    Bytes const& owner_lod, Bytes const& peer_lod, int ox, int oy) {
      for (int y = oy > 0 ? 126 : 0; y < (oy < 0 ? 2 : 128); ++y)
        for (int x = ox > 0 ? 126 : 0; x < (ox < 0 ? 2 : 128); ++x)
          if (cell_heights(owner.before, x, y) != cell_heights(owner.after, x, y))
            verify_cell(owner, peer, owner_lod, peer_lod, x, y, ox, oy);
    };
    verify_changed_cells(own, other, tile.originalLod, neighbor.originalLod, dx, dz);
    verify_changed_cells(other, own, neighbor.originalLod, tile.originalLod, -dx, -dz);

    auto edge_coordinate = [](int direction, int along, bool vertex) {
      return direction > 0 ? (vertex ? 128 : 127) : direction < 0 ? 0 : along;
    };
    auto check_shared_vertex = [&](int along) {
      std::optional<float> height;
      bool changed = false, inconsistent = false;
      auto take_copies = [&](BorderState const& state, int x, int y) {
        for (int cy = std::max(0, (y - 1) / 8); cy <= std::min(15, y / 8); ++cy)
          for (int cx = std::max(0, (x - 1) / 8); cx <= std::min(15, x / 8); ++cx)
          {
            auto const chunk = cy * 16 + cx;
            auto const vertex = 17 * (y - cy * 8) + x - cx * 8;
            auto const value = state.after[chunk][vertex];
            changed |= state.before[chunk][vertex] != value;
            inconsistent |= height && *height != value;
            height = value;
          }
      };
      take_copies(own, edge_coordinate(dx, along, true), edge_coordinate(dz, along, true));
      take_copies(other, edge_coordinate(-dx, along, true), edge_coordinate(-dz, along, true));
      if (changed && inconsistent)
        throw std::runtime_error("The shared ROOT vertex at "
          + std::to_string(edge_coordinate(dx, along, true)) + "," + std::to_string(edge_coordinate(dz, along, true))
          + " has different staged heights on its two sides.");
    };
    for (int i = 0; i <= (dx && dz ? 0 : 128); ++i) check_shared_vertex(i);

    ForeverTerrainSeam::verify(tile, neighbor, dx, dz, own.layouts, other.layouts, [&](int along) {
      verify_cell(own, other, tile.originalLod, neighbor.originalLod,
                  edge_coordinate(dx, along, false), edge_coordinate(dz, along, false), dx, dz);
      verify_cell(other, own, neighbor.originalLod, tile.originalLod,
                  edge_coordinate(-dx, along, false), edge_coordinate(-dz, along, false), -dx, -dz);
    });
  }

  std::vector<std::uint8_t> TerrainLodUpdater::update(
    Bytes const& reference_root, Bytes const& original_lod, Bytes const& updated_root,
    std::string* diagnostics, bool force_refinement, bool preserve_native_samples, bool defer_shared_border_validation,
    std::vector<std::array<int, 2>>* changed_lod_borders, TerrainLodAnchors const* forced_anchors,
    TerrainLodAnchors* retained_anchors)
  {
    if (diagnostics) diagnostics->clear();
    if (changed_lod_borders) changed_lod_borders->clear();
    auto const requested_anchors = forced_anchors ? *forced_anchors : TerrainLodAnchors{};
    if (retained_anchors) retained_anchors->clear();
    if (!preserve_native_samples && !requested_anchors.empty())
      throw std::runtime_error("Native LOD anchors require Forever terrain preservation.");
    auto const samples = read_lod_samples(original_lod);
    auto const count = samples.values.size();
    auto before = read_heights(reference_root);
    auto after = read_heights(updated_root);
    bool const has_legacy_liquid = validate_preserved_topology(reference_root, updated_root);
    auto const inspection = inspect_reference(reference_root, before, samples);
    auto const& details = inspection.diagnostics;
    if (diagnostics) *diagnostics = details;
    if (!inspection.usable) throw std::runtime_error(details);
    auto const layout = best_layout(inspection);
    auto output = build(after, samples.skirts, count, layout);
    auto const holes = read_holes(updated_root, layout);
    auto const previous = build(before, samples.skirts, count, layout);
    bool const masks_changed = holes != read_holes(reference_root, layout);
    for (int candidate = 0; candidate < 4; ++candidate)
    {
      if (candidate == layout || !(inspection.candidate_layouts & (1u << candidate))) continue;
      auto alternative = build(after, samples.skirts, count, candidate);
      if (!equivalent_heights(output, alternative))
        throw std::runtime_error("Ambiguous LOD orientation produces different heights: " + details);
      if (preserve_native_samples)
      {
        auto const alternative_previous = build(before, samples.skirts, count, candidate);
        for (std::size_t i = 0; i < grid_count; ++i)
        {
          bool const changed = output[i] != previous[i];
          bool const alternative_changed = alternative[i] != alternative_previous[i];
          if (changed != alternative_changed || (changed && output[i] != alternative[i]))
            throw std::runtime_error("Ambiguous native LOD orientation produces different edits: " + details);
        }
      }
      if (holes != read_holes(updated_root, candidate))
        throw std::runtime_error("Ambiguous LOD orientation produces different hole masks: " + details);
    }
    auto result = original_lod;
    std::vector<double> sample_deltas;
    ForeverLiquid::TerrainProtection protected_liquid;
    std::set<std::uint16_t> constrained_anchors;
    auto const write_native_samples = [&] {
      for (std::size_t i = 0; i < grid_count; ++i)
        if (output[i] != previous[i] && !constrained_anchors.contains(static_cast<std::uint16_t>(i)))
          put_float(result, samples.heights.offset + i * 4, output[i]);
      for (std::size_t i = 0; i < samples.skirts.size(); ++i)
        if (double const delta = sample_deltas[samples.skirts[i]]; delta != 0.0)
          put_float(result, samples.heights.offset + (grid_count + i) * 4,
                    static_cast<float>(samples.values[grid_count + i] + delta));
    };
    bool shape_changed = false;
    if (preserve_native_samples)
    {
      if (masks_changed)
        throw std::runtime_error("Rebuilding edited holes in native LOD is unsupported.");
      auto const old_chunks = chunks(reference_root, 0, reference_root.size());
      auto const new_chunks = chunks(updated_root, 0, updated_root.size());
      unchanged_liquid(reference_root, old_chunks, updated_root, new_chunks, "MH2O");
      if (before == after) return result;
      if (has_legacy_liquid)
        throw std::runtime_error("Terrain edits on this tile require an unverified native MCLQ liquid update.");
      protected_liquid = verify_liquid_clearance(ForeverLiquid::footprint(reference_root, original_lod, defer_shared_border_validation),
                                                before, after, inspection.candidate_layouts, original_lod, defer_shared_border_validation);

      sample_deltas.resize(grid_count);
      std::size_t edited_samples = 0;
      for (std::size_t i = 0; i < grid_count; ++i)
      {
        if (output[i] == previous[i]) continue;
        ++edited_samples;
        sample_deltas[i] = double(output[i]) - samples.values[i];
      }
      if (!edited_samples) return result;

      shape_changed = std::any_of(sample_deltas.begin() + 1, sample_deltas.end(), [&](double delta) {
        return std::abs(delta - sample_deltas.front()) > 0.001;
      });
      if (diagnostics) *diagnostics += "; requested native terrain samples=" + std::to_string(edited_samples);
    }
    else
    {
      // Retain already equivalent samples for an unchanged flat/noisy reference.
      if (!(inspection.equivalent_layouts && before == after && equivalent_heights(samples.values, output)))
        for (std::size_t i = 0; i < count; ++i) put_float(result, samples.heights.offset + i * 4, output[i]);
      auto const translation = double(output[0])-previous[0];
      for (std::size_t i = 1; i < grid_count; ++i)
        shape_changed |= std::abs((double(output[i])-previous[i])-translation) > 0.001;
    }
    std::size_t filled = 0, refined = 0, cut = 0;
    if (preserve_native_samples)
    {
      auto const intended_deltas = sample_deltas;
      for (auto [x,z] : requested_anchors)
      {
        if (x < 0 || x > 256 || z < 0 || z > 256 || ((x ^ z) & 1))
          throw std::runtime_error("Invalid shared native LOD anchor coordinates.");
        if (layout & 1) { x = 256 - x; z = 256 - z; }
        if (layout & 2) std::swap(x, z);
        auto const vertex = (x & 1) ? 129*129 + (z/2)*128 + x/2 : (z/2)*129 + x/2;
        auto const deviation = std::abs(intended_deltas[vertex]);
        if (deviation > terrain_lod_tolerances.back())
          throw std::runtime_error("A shared native LOD anchor exceeds the existing height error budget.");
        if (deviation != 0) constrained_anchors.insert(static_cast<std::uint16_t>(vertex));
      }
      // A refinement can reveal another wet contact after the first hold.
      // Rebuild from the authored mesh with a bounded, monotone anchor set.
      for (unsigned pass = 0; ; ++pass)
      {
        result = original_lod;
        for (auto anchor : constrained_anchors) sample_deltas[anchor] = 0;
        if (!constrained_anchors.empty() && std::none_of(sample_deltas.begin(), sample_deltas.end(),
            [](double delta) { return delta != 0.0; }))
          throw std::runtime_error("Preserving native liquid would leave no authored height change in the terrain LOD.");
        write_native_samples();
        refined = cut = 0;
        filled = rebuild_lod_mesh(result, holes, masks_changed, shape_changed || force_refinement || !constrained_anchors.empty(),
          &sample_deltas, constrained_anchors.empty() ? nullptr : &intended_deltas, refined, cut);
        std::set<std::uint16_t> additional;
        verify_liquid_lod_clearance(original_lod, samples, result, protected_liquid, previous, output, layout,
                                    pass < 4 ? &additional : nullptr);
        if (additional.empty()) break;
        constrained_anchors.insert(additional.begin(), additional.end());
      }
      double deviation = 0;
      for (auto anchor : constrained_anchors)
      {
        deviation = std::max(deviation, std::abs(intended_deltas[anchor]));
        auto p = grid_point(anchor);
        if (layout & 2) std::swap(p.x, p.y);
        if (layout & 1) { p.x = 256 - p.x; p.y = 256 - p.y; }
        if (retained_anchors) retained_anchors->insert({p.x,p.y});
      }
      if (diagnostics && !constrained_anchors.empty())
      {
        std::ostringstream summary;
        summary << "; constrained native LOD anchors=" << constrained_anchors.size()
                << "; maximum anchor deviation=" << std::setprecision(9) << deviation << " yards";
        *diagnostics += summary.str();
      }
    }
    else
      filled = rebuild_lod_mesh(result, holes, masks_changed, shape_changed || force_refinement,
                                nullptr, nullptr, refined, cut);
    // MLHD terrain bounds include skirt vertices, including appended ones.
    auto const rebuilt_chunks = chunks(result, 0, result.size());
    auto const final_heights = required(rebuilt_chunks, "MLVH");
    auto const final_header = required(rebuilt_chunks, "MLHD");
    float minimum = f32(result, final_heights.offset), maximum = minimum;
    for (std::size_t i = 4; i < final_heights.size; i += 4)
    {
      auto const value = f32(result, final_heights.offset + i);
      minimum = std::min(minimum, value);
      maximum = std::max(maximum, value);
    }
    put_float(result, final_header.offset + 4, minimum);
    put_float(result, final_header.offset + 8, maximum);
    if (diagnostics) *diagnostics += "; closed LOD cells across four levels=" + std::to_string(filled);
    if (diagnostics && cut) *diagnostics += "; cut hole triangles=" + std::to_string(cut);
    if (diagnostics && (shape_changed || force_refinement))
      *diagnostics += "; height refinement added triangles=" + std::to_string(refined);
    if (preserve_native_samples)
    {
      if (changed_lod_borders)
        *changed_lod_borders = ForeverTerrainSeam::changed_directions(original_lod, result, inspection.candidate_layouts);
      return result;
    }
    auto const liquid = RetailLiquid::mh2o(updated_root);
    (void)RetailLiquid::read(liquid);
    // Liquid LOD is rebuilt from the current MH2O even if it is unchanged.
    if (!liquid.empty() || std::any_of(samples.chunks.begin(),samples.chunks.end(),[](Chunk const& c) {
          return c.name == "MLLD" || c.name == "MLLN" || c.name == "MLLI" || c.name == "MLLV";
        }))
    {
      result = RetailLiquid::rebuild(updated_root, result, &reference_root);
      if (diagnostics) *diagnostics += "; liquid mesh/depth/visibility rebuilt";
    }
    return result;
  }
}
