// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <istream>
#include <locale>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace Noggit::Formats::ADT::ForeverTerrainDiagnostic
{
  using Bytes = std::vector<std::uint8_t>;

  namespace detail
  {
    inline constexpr auto header = "Forever terrain edit snapshot v1";

    inline void require(bool condition, char const* message)
    {
      if (!condition) throw std::runtime_error(message);
    }

    inline std::uint32_t word(Bytes const& bytes, std::size_t offset)
    {
      return std::uint32_t(bytes.at(offset)) | (std::uint32_t(bytes.at(offset + 1)) << 8)
           | (std::uint32_t(bytes.at(offset + 2)) << 16) | (std::uint32_t(bytes.at(offset + 3)) << 24);
    }

    inline bool finite(std::uint32_t bits)
    {
      return (bits & 0x7f800000u) != 0x7f800000u;
    }

    template<class UInt>
    UInt hex(std::string_view word)
    {
      require(word.size() == 2 * sizeof(UInt), "Invalid Forever snapshot hexadecimal width.");
      UInt result = 0;
      auto const* end = word.data() + word.size();
      auto const parsed = std::from_chars(word.data(), end, result, 16);
      require(parsed.ptr == end && parsed.ec == std::errc{}, "Invalid Forever snapshot hexadecimal value.");
      return result;
    }

    inline std::uint64_t fingerprint(Bytes const& bytes)
    {
      // FNV-1a, used to detect mismatched input captures during local replay.
      std::uint64_t hash = 14695981039346656037ull;
      for (auto const byte : bytes) hash = (hash ^ byte) * 1099511628211ull;
      return hash;
    }

    struct HeightOffsets { std::size_t base = 0; std::size_t samples = 0; };

    inline std::array<HeightOffsets, 256> heightOffsets(Bytes const& root)
    {
      std::array<HeightOffsets, 256> offsets{};
      auto scan = [&](std::size_t start, std::size_t end, std::string_view tag, auto const& visit) {
        for (auto pos = start; pos < end;)
        {
          require(end - pos >= 8, "Truncated ROOT chunk header in terrain diagnostics.");
          auto const size = word(root, pos + 4);
          require(size <= end - pos - 8, "Invalid ROOT chunk size in terrain diagnostics.");
          if (std::equal(tag.begin(), tag.end(), root.begin() + pos)) visit(pos + 8, size);
          pos += 8 + size;
        }
      };
      scan(0, root.size(), "KNCM", [&](std::size_t start, std::size_t size) {
        require(size >= 128, "Invalid ROOT MCNK header in terrain diagnostics.");
        auto const x = word(root, start + 4), y = word(root, start + 8);
        require(x < 16 && y < 16, "Invalid ROOT MCNK coordinates in terrain diagnostics.");
        auto& entry = offsets[y * 16 + x];
        require(!entry.base, "Duplicate ROOT MCNK in terrain diagnostics.");
        entry.base = start + 112;
        scan(start + 128, start + size, "TVCM", [&](std::size_t height, std::size_t bytes) {
          require(!entry.samples && bytes == 145 * 4, "Invalid or duplicate MCVT in terrain diagnostics.");
          entry.samples = height;
        });
      });
      require(std::all_of(offsets.begin(), offsets.end(), [](auto const& entry) { return entry.samples != 0; }),
              "Terrain diagnostics require the full ROOT height grid.");
      return offsets;
    }
  }

  inline std::string snapshot(Bytes const& original, Bytes const& native_lod, Bytes const& edited,
                              bool allow_unchanged = false)
  {
    using namespace detail;
    auto const before = heightOffsets(original), after = heightOffsets(edited);
    std::ostringstream capture;
    capture.imbue(std::locale::classic());
    capture << header << "\nbaseline " << std::hex << std::setfill('0') << std::setw(16) << fingerprint(original)
            << ' ' << std::setw(16) << fingerprint(native_lod) << '\n';
    bool has_change = false;
    unsigned absolute_changes = 0, encoding_changes = 0, rebased_chunks = 0;
    for (unsigned chunk = 0; chunk < before.size(); ++chunk)
    {
      auto add = [&](bool base, unsigned sample, std::size_t old_offset, std::size_t new_offset) {
        auto const old_bits = word(original, old_offset), new_bits = word(edited, new_offset);
        if (old_bits == new_bits) return;
        require(finite(old_bits) && finite(new_bits), "Cannot capture non-finite ROOT heights.");
        capture << std::dec << (base ? "base " : "root ") << chunk % 16 << ' ' << chunk / 16 << ' ';
        if (!base) capture << sample << ' ';
        capture << std::hex << std::setw(8) << old_bits << ' ' << std::setw(8) << new_bits << '\n';
        has_change = true;
      };
      auto const old_base_bits = word(original, before[chunk].base), new_base_bits = word(edited, after[chunk].base);
      auto const old_base = std::bit_cast<float>(old_base_bits), new_base = std::bit_cast<float>(new_base_bits);
      rebased_chunks += old_base_bits != new_base_bits;
      add(true, 0, before[chunk].base, after[chunk].base);
      for (unsigned v = 0; v < 145; ++v)
      {
        auto const old_sample = before[chunk].samples + 4 * v, new_sample = after[chunk].samples + 4 * v;
        auto const old_bits = word(original, old_sample), new_bits = word(edited, new_sample);
        float const old_height = old_base + std::bit_cast<float>(old_bits);
        float const new_height = new_base + std::bit_cast<float>(new_bits);
        if (old_height != new_height) ++absolute_changes;
        else if (old_bits != new_bits) ++encoding_changes;
        add(false, v, old_sample, new_sample);
      }
    }
    require(has_change || allow_unchanged, "Forever terrain snapshot contains no changed heights.");
    capture << "end\n# Absolute height changes: " << std::dec << absolute_changes
            << "\n# Relative samples changed without changing height: " << encoding_changes
            << "\n# Changed chunk bases: " << rebased_chunks << '\n';
    return capture.str();
  }

  inline Bytes replay(Bytes const& original, Bytes const& native_lod, std::istream& snapshot,
                      bool allow_unchanged = false)
  {
    using namespace detail;
    auto nextLine = [&](std::string& line) {
      if (!std::getline(snapshot, line)) return false;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      return true;
    };
    std::string line, tag, root_hash, lod_hash, extra;
    require(nextLine(line) && line == header, "Unsupported Forever terrain snapshot header.");
    require(nextLine(line), "Missing Forever terrain snapshot baseline.");
    std::istringstream baseline(line);
    baseline.imbue(std::locale::classic());
    require(bool(baseline >> tag >> root_hash >> lod_hash) && tag == "baseline" && !(baseline >> extra),
            "Invalid Forever terrain snapshot baseline.");
    require(hex<std::uint64_t>(root_hash) == fingerprint(original) && hex<std::uint64_t>(lod_hash) == fingerprint(native_lod),
            "Snapshot baseline does not match the supplied ROOT and LOD files.");
    auto const offsets = heightOffsets(original);
    auto edited = original;
    std::array<std::bitset<146>, 256> seen{};
    bool has_change = false;
    while (nextLine(line))
    {
      if (line == "end")
      {
        require(has_change || allow_unchanged, "Forever terrain snapshot contains no changed samples.");
        return edited;
      }
      unsigned x = 0, y = 0, vertex = 0;
      std::string before, after;
      std::istringstream record(line);
      record.imbue(std::locale::classic());
      require(bool(record >> tag >> x >> y) && x < 16 && y < 16, "Invalid Forever terrain snapshot coordinates.");
      auto const base = tag == "base";
      require(base || (tag == "root" && bool(record >> vertex) && vertex < 145),
              "Invalid Forever terrain snapshot sample index.");
      require(bool(record >> before >> after) && !(record >> extra), "Invalid Forever terrain snapshot sample.");
      auto const chunk = y * 16 + x;
      auto const key = base ? 145 : vertex;
      auto const offset = base ? offsets[chunk].base : offsets[chunk].samples + 4 * vertex;
      auto const old_bits = hex<std::uint32_t>(before), new_bits = hex<std::uint32_t>(after);
      require(!seen[chunk].test(key) && old_bits == word(original, offset) && old_bits != new_bits
           && finite(old_bits) && finite(new_bits), "Snapshot sample is repeated, non-finite, unchanged, or has the wrong original value.");
      seen[chunk].set(key);
      for (unsigned i = 0; i < 4; ++i)
        edited[offset + i] = static_cast<std::uint8_t>(new_bits >> (8 * i));
      has_change = true;
    }
    throw std::runtime_error("Incomplete Forever terrain snapshot.");
  }

  struct BorderTile
  {
    std::string_view name;
    Bytes const& originalRoot;
    Bytes const& originalLod;
    Bytes const& stagedRoot;
    Bytes const& stagedLod;
  };

  inline std::string checksum(Bytes const& bytes)
  {
    std::ostringstream result;
    result.imbue(std::locale::classic());
    result << std::hex << std::setfill('0') << std::setw(16) << detail::fingerprint(bytes);
    return result.str();
  }

  inline std::string borderReport(std::array<BorderTile, 2> const& tiles, int dx, int dz,
                                 std::string_view failure, auto const& live_sample)
  {
    using namespace detail;
    std::ostringstream report;
    report.imbue(std::locale::classic());
    report << std::setprecision(std::numeric_limits<double>::max_digits10)
           << "Forever terrain border diagnostic v1\n" << failure << "\ndirection " << dx << ' ' << dz << '\n';

    struct Sample
    {
      unsigned tile, chunk, vertex;
      std::uint32_t old_base, new_base, old_relative, new_relative;
      float original, staged;
      std::optional<std::array<float, 2>> editor;

      bool edited() const
      {
        return original != staged || (editor && (*editor)[0] != (*editor)[1]);
      }
    };
    auto append_float = [&](float value) {
      report << value << '/' << std::hex << std::setfill('0') << std::setw(8) << std::bit_cast<std::uint32_t>(value)
             << std::dec;
    };
    auto append_sample = [&](Sample const& sample) {
      report << "tile " << sample.tile << " chunk " << sample.chunk % 16 << ',' << sample.chunk / 16 << " sample "
             << sample.vertex << " original=";
      append_float(sample.original);
      if (sample.editor)
      {
        report << " saved=";
        append_float((*sample.editor)[0]);
        report << " editor=";
        append_float((*sample.editor)[1]);
      }
      report << " staged=";
      append_float(sample.staged);
      report << " base=" << std::hex << std::setw(8) << sample.old_base << "->" << std::setw(8) << sample.new_base
             << " relative=" << std::setw(8) << sample.old_relative << "->" << std::setw(8) << sample.new_relative
             << std::dec << '\n';
    };

    std::array<std::vector<Sample>, 129> shared;
    for (unsigned i = 0; i < tiles.size(); ++i)
    {
      auto const& tile = tiles[i];
      auto const before = heightOffsets(tile.originalRoot), after = heightOffsets(tile.stagedRoot);
      report << "\ntile " << i << ' ' << tile.name << "\nbaseline " << checksum(tile.originalRoot) << ' '
             << checksum(tile.originalLod) << "\nstaged " << checksum(tile.stagedRoot) << ' '
             << checksum(tile.stagedLod) << '\n';
      for (unsigned chunk = 0; chunk < before.size(); ++chunk)
      {
        auto const old_base = word(tile.originalRoot, before[chunk].base);
        auto const new_base = word(tile.stagedRoot, after[chunk].base);
        for (unsigned vertex = 0; vertex < 145; ++vertex)
        {
          auto const old_relative = word(tile.originalRoot, before[chunk].samples + 4 * vertex);
          auto const new_relative = word(tile.stagedRoot, after[chunk].samples + 4 * vertex);
          Sample const sample{i, chunk, vertex, old_base, new_base, old_relative, new_relative,
            std::bit_cast<float>(old_base) + std::bit_cast<float>(old_relative),
            std::bit_cast<float>(new_base) + std::bit_cast<float>(new_relative), live_sample(i, chunk, vertex)};
          if (sample.edited()) append_sample(sample);
          auto const row = vertex / 17;
          auto const col = vertex % 17;
          if (col >= 9) continue;
          auto const x = chunk % 16 * 8 + col, z = chunk / 16 * 8 + row;
          auto const x_edge = dx * (i ? -1 : 1), z_edge = dz * (i ? -1 : 1);
          if ((x_edge && x != (x_edge < 0 ? 0u : 128u)) || (z_edge && z != (z_edge < 0 ? 0u : 128u))) continue;
          shared[dx && dz ? 0 : dx ? z : x].push_back(sample);
        }
      }
    }

    for (unsigned index = 0; index < shared.size(); ++index)
    {
      auto const& copies = shared[index];
      if (!std::any_of(copies.begin(), copies.end(), [](auto const& sample) { return sample.edited(); })) continue;
      auto const [least, greatest] = std::minmax_element(copies.begin(), copies.end(),
        [](auto const& lhs, auto const& rhs) { return lhs.staged < rhs.staged; });
      auto const coordinate = [index](int direction) { return direction < 0 ? 0u : direction > 0 ? 128u : index; };
      report << "\nshared ROOT " << coordinate(dx) << ',' << coordinate(dz) << " / " << coordinate(-dx) << ','
             << coordinate(-dz) << " staged span=" << double(greatest->staged) - least->staged << " yards\n";
      for (auto const& copy : copies) append_sample(copy);
    }
    return report.str();
  }
}
