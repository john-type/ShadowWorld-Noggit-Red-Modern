// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>
#include <noggit/formats/adt/ForeverTerrainDiagnostic.hpp>
#include <noggit/formats/adt/ForeverTerrainLayout.hpp>
#include <noggit/formats/adt/TextureMetadata.hpp>
#include <noggit/formats/adt/RetailObjectTables.hpp>
#include <noggit/formats/adt/RetailObjectTransfer.hpp>
#include <noggit/formats/adt/RetailRootLayout.hpp>
#include <noggit/formats/adt/TerrainLodAnchorPlan.hpp>
#include <noggit/formats/adt/TerrainLodUpdater.hpp>
#include <noggit/formats/adt/RetailLiquidLod.hpp>
#include <noggit/formats/RetailWorldTables.hpp>

// Include the standard sync stream before Qt defines the emit keyword macro.
#include <noggit/Log.h>
#include <noggit/MapHeaders.h>
#include <noggit/application/NoggitApplication.hpp>

#include <ClientFile.hpp>
#include <ClientData.hpp>
#include <Listfile.hpp>

#include <QSaveFile>
#include <QFile>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <noggit/formats/adt/ForeverTerrainDiagnosticFiles.hpp>
#include <memory>
#include <optional>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace Noggit::Formats::ADT
{
  namespace
  {
    struct ChunkView
    {
      std::uint32_t magic = 0;
      std::size_t offset = 0;
      std::size_t payload = 0;
      std::uint32_t size = 0;
    };

    constexpr std::uint32_t fourcc(char a, char b, char c, char d) noexcept
    {
      return (static_cast<std::uint32_t>(a) << 24)
           | (static_cast<std::uint32_t>(b) << 16)
           | (static_cast<std::uint32_t>(c) << 8)
           | static_cast<std::uint32_t>(d);
    }

    constexpr std::size_t part_index(ShadowlandsADTPart part) noexcept
    {
      return static_cast<std::size_t>(part);
    }

    std::string split_path(std::string const& root_path, char const* suffix)
    {
      auto const extension = root_path.rfind(".adt");
      if (extension == std::string::npos)
        return root_path + suffix;

      return root_path.substr(0, extension) + suffix + ".adt";
    }

    ShadowlandsADTRawPart read_part(std::string const& path, bool required)
    {
      try
      {
        BlizzardArchive::Listfile::FileKey key(path);
        BlizzardArchive::ClientFile file(
          key,
          Noggit::Application::NoggitApplication::instance()->clientData());

        ShadowlandsADTRawPart result;
        result.present = true;
        auto const size = file.getSize();
        auto const* buffer = reinterpret_cast<std::uint8_t const*>(file.getBuffer());
        result.bytes.assign(buffer, buffer + size);
        return result;
      }
      catch (...)
      {
        if (required)
          throw;
        return {};
      }
    }

    void capture_forever_terrain_failure(std::string const& root_path,
                                         std::vector<std::uint8_t> const& original_root,
                                         std::vector<std::uint8_t> const& original_lod,
                                         std::vector<std::uint8_t> const& updated_root, bool holes)
    {
      if (qgetenv("NOGGIT_FOREVER_TERRAIN_DIAGNOSTICS") != "1") return;
      try
      {
        if (holes) throw std::runtime_error("Height snapshots cannot replay hole changes.");
        auto const snapshot = ForeverTerrainDiagnostic::snapshot(original_root, original_lod, updated_root);
        auto const directory = ForeverTerrainDiagnostic::writeCapture({
          {QStringLiteral("noggit-forever-terrain-snapshot.txt"), snapshot}
        });
        Log << "[ADT Save] Captured the failed Forever terrain edit for " << root_path
            << " at " << QDir(directory).filePath(QStringLiteral("noggit-forever-terrain-snapshot.txt")).toStdString()
            << std::endl;
      }
      catch (std::exception const& error)
      {
        LogError << "[ADT Save] Could not capture the failed Forever terrain edit for " << root_path
                 << ": " << error.what() << std::endl;
      }
    }

    std::vector<ChunkView> parse_chunks(std::vector<std::uint8_t> const& bytes,
                                        std::size_t begin,
                                        std::size_t end,
                                        char const* label,
                                        bool legacy_mcnr_padding = false)
    {
      if (end > bytes.size() || begin > end)
        throw std::runtime_error(std::string(label) + " has an invalid chunk range.");

      std::vector<ChunkView> result;
      std::size_t pos = begin;
      while (pos + 8 <= end)
      {
        ChunkView chunk;
        chunk.offset = pos;
        chunk.payload = pos + 8;
        std::memcpy(&chunk.magic, bytes.data() + pos, 4);
        std::memcpy(&chunk.size, bytes.data() + pos + 4, 4);
        if (chunk.size > end - chunk.payload)
          throw std::runtime_error(std::string(label) + " contains a truncated chunk.");
        result.push_back(chunk);
        pos = chunk.payload + chunk.size;

        // Noggit's canonical WotLK serializer retains the 13 unknown bytes
        // following MCNR. They are padding, not another subchunk header.
        if (legacy_mcnr_padding && chunk.magic == fourcc('M','C','N','R'))
        {
          constexpr std::size_t mcnr_padding_size = 13;
          if (mcnr_padding_size > end - pos)
            throw std::runtime_error(std::string(label) + " has truncated MCNR padding.");
          pos += mcnr_padding_size;
        }
      }
      if (pos != end)
        throw std::runtime_error(std::string(label) + " does not end on a chunk boundary.");
      return result;
    }

    std::vector<ChunkView> parse_chunks(std::vector<std::uint8_t> const& bytes,
                                        char const* label)
    {
      return parse_chunks(bytes, 0, bytes.size(), label);
    }

    ChunkView const* find_chunk(std::vector<ChunkView> const& chunks, std::uint32_t magic)
    {
      auto const it = std::find_if(chunks.begin(), chunks.end(),
        [magic](ChunkView const& chunk) { return chunk.magic == magic; });
      return it == chunks.end() ? nullptr : &*it;
    }

    void append_range(std::vector<std::uint8_t>& output,
                      std::vector<std::uint8_t> const& input,
                      std::size_t begin,
                      std::size_t end)
    {
      output.insert(output.end(), input.begin() + begin, input.begin() + end);
    }

    std::vector<std::uint8_t> make_chunk(std::uint32_t magic,
                                         std::vector<std::uint8_t> const& payload)
    {
      if (payload.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::runtime_error("ADT chunk is too large to serialize.");
      std::vector<std::uint8_t> result(8 + payload.size());
      auto const size = static_cast<std::uint32_t>(payload.size());
      std::memcpy(result.data(), &magic, 4);
      std::memcpy(result.data() + 4, &size, 4);
      if (!payload.empty())
        std::memcpy(result.data() + 8, payload.data(), payload.size());
      return result;
    }

    std::vector<std::uint8_t> chunk_bytes(std::vector<std::uint8_t> const& bytes,
                                          ChunkView const& chunk)
    {
      return {bytes.begin() + chunk.offset, bytes.begin() + chunk.payload + chunk.size};
    }

    std::vector<std::uint8_t> rewrite_mcnk(
      std::vector<std::uint8_t> const& modern,
      ChunkView const& modern_chunk,
      std::vector<std::uint8_t> const& legacy,
      ChunkView const& legacy_chunk,
      bool root_part)
    {
      std::size_t const modern_header_size = root_part ? sizeof(MapChunkHeader) : 0;
      std::size_t const legacy_header_size = sizeof(MapChunkHeader);
      if (modern_chunk.size < modern_header_size || legacy_chunk.size < legacy_header_size)
        throw std::runtime_error("ADT MCNK header is truncated while saving.");

      auto const modern_sub_begin = modern_chunk.payload + modern_header_size;
      auto const legacy_sub_begin = legacy_chunk.payload + legacy_header_size;
      auto const modern_subs = parse_chunks(
        modern, modern_sub_begin, modern_chunk.payload + modern_chunk.size, "modern MCNK");
      auto const legacy_subs = parse_chunks(
        legacy, legacy_sub_begin, legacy_chunk.payload + legacy_chunk.size, "legacy MCNK", true);

      std::set<std::uint32_t> replaceable = root_part
        ? std::set<std::uint32_t>{fourcc('M','C','V','T'), fourcc('M','C','N','R'),
                                  fourcc('M','C','C','V'), fourcc('M','C','S','H'),
                                  fourcc('M','C','S','E')}
        : std::set<std::uint32_t>{fourcc('M','C','L','Y'), fourcc('M','C','A','L')};

      std::vector<std::uint8_t> payload;
      if (root_part)
      {
        append_range(payload, modern, modern_chunk.payload, modern_chunk.payload + modern_header_size);
        MapChunkHeader modern_header{};
        MapChunkHeader legacy_header{};
        std::memcpy(&modern_header, payload.data(), sizeof(modern_header));
        std::memcpy(&legacy_header, legacy.data() + legacy_chunk.payload, sizeof(legacy_header));
        modern_header.flags = legacy_header.flags;
        modern_header.ix = legacy_header.ix;
        modern_header.iy = legacy_header.iy;
        modern_header.areaid = legacy_header.areaid;
        if (modern_header.flags.flags.high_res_holes)
        {
          auto high_res = static_cast<std::uint64_t>(modern_header.ofsHeight)
                        | (static_cast<std::uint64_t>(modern_header.ofsNormal) << 32);
          auto const edited_low_res = legacy_header.holes & 0xFFFF;
          for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
            {
              auto const first = 2 * y * 8 + 2 * x;
              auto const block = (std::uint64_t{3} << first)
                               | (std::uint64_t{3} << (first + 8));
              auto const bit = 1u << (y * 4 + x);
              auto const was_hole = (high_res & block) != 0;
              auto const is_hole = (edited_low_res & bit) != 0;
              if (was_hole != is_hole)
                high_res = is_hole ? high_res | block : high_res & ~block;
            }
          modern_header.ofsHeight = static_cast<std::uint32_t>(high_res);
          modern_header.ofsNormal = static_cast<std::uint32_t>(high_res >> 32);
        }
        else
          modern_header.holes = (modern_header.holes & 0xFFFF0000u)
                              | (legacy_header.holes & 0xFFFFu);
        modern_header.ypos = legacy_header.ypos;
        std::copy(std::begin(legacy_header.doodadMapping), std::end(legacy_header.doodadMapping),
                  std::begin(modern_header.doodadMapping));
        std::copy(std::begin(legacy_header.doodadStencil), std::end(legacy_header.doodadStencil),
                  std::begin(modern_header.doodadStencil));
        std::memcpy(payload.data(), &modern_header, sizeof(modern_header));
      }

      std::set<std::uint32_t> emitted;
      for (auto const& current : modern_subs)
      {
        auto const* replacement = replaceable.count(current.magic)
          ? find_chunk(legacy_subs, current.magic) : nullptr;
        if (replacement)
        {
          append_range(payload, legacy, replacement->offset, replacement->payload + replacement->size);
          emitted.insert(current.magic);
        }
        else
        {
          append_range(payload, modern, current.offset, current.payload + current.size);
        }
      }

      for (auto const magic : replaceable)
      {
        if (emitted.count(magic))
          continue;
        if (auto const* replacement = find_chunk(legacy_subs, magic))
          append_range(payload, legacy, replacement->offset, replacement->payload + replacement->size);
      }
      if (root_part && Noggit::Application::NoggitApplication::instance()->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL)
        payload = finalizeRetailRootLayout(payload);
      return make_chunk(fourcc('M','C','N','K'), payload);
    }

    std::vector<std::uint8_t> rewrite_mcnks(
      std::vector<std::uint8_t> const& modern,
      std::vector<std::uint8_t> const& legacy,
      bool root_part,
      ForeverChunkEdits const* edits = nullptr,
      std::vector<std::uint32_t> const* legacy_to_native_texture_slots = nullptr,
      std::array<std::uint64_t, 256> const* mapping_cells = nullptr,
      std::vector<std::uint32_t> const* native_texture_ids = nullptr,
      ForeverHeightEdits const* heights = nullptr)
    {
      auto const modern_chunks = parse_chunks(modern, root_part ? "modern ROOT" : "modern TEX0");
      auto const legacy_chunks = parse_chunks(legacy, "legacy ADT");
      std::vector<ChunkView const*> legacy_mcnks;
      for (auto const& chunk : legacy_chunks)
        if (chunk.magic == fourcc('M','C','N','K'))
          legacy_mcnks.push_back(&chunk);
      if (legacy_mcnks.size() != 256)
        throw std::runtime_error("Legacy serializer did not produce exactly 256 MCNK chunks.");

      std::vector<std::uint8_t> output;
      std::size_t mcnk_index = 0;
      for (auto const& chunk : modern_chunks)
      {
        if (chunk.magic != fourcc('M','C','N','K'))
        {
          append_range(output, modern, chunk.offset, chunk.payload + chunk.size);
          continue;
        }
        if (mcnk_index >= legacy_mcnks.size())
          throw std::runtime_error("Modern split ADT contains too many MCNK chunks.");
        auto const index = mcnk_index++;
        auto const& source = *legacy_mcnks[index];
        if (edits && !(root_part ? ForeverTerrain::writesRoot((*edits)[index])
                                : ForeverTerrain::writesTextures((*edits)[index])))
        {
          append_range(output, modern, chunk.offset, chunk.payload + chunk.size);
          continue;
        }
        std::vector<std::uint8_t> rewritten;
        if (!edits)
          rewritten = rewrite_mcnk(modern, chunk, legacy, source, root_part);
        else
        {
          auto const native = ForeverTerrain::ByteView{modern}.subspan(chunk.payload, chunk.size);
          auto const canonical = ForeverTerrain::ByteView{legacy}.subspan(source.payload, source.size);
          auto const mask = (*edits)[index];
          if (root_part)
          {
            auto const affected = mapping_cells ? (*mapping_cells)[index] : ForeverTerrain::all_mapping_cells;
            auto const targets = heights ? std::span<ForeverHeightEdit const>{(*heights)[index]}
                                         : std::span<ForeverHeightEdit const>{};
            rewritten = make_chunk(chunk.magic, ForeverTerrain::rewriteRoot(native, canonical, mask, affected, targets));
          }
          else
          {
            if (canonical.size() < sizeof(MapChunkHeader))
              throw std::runtime_error("Canonical MCNK header is truncated when saving Forever textures.");
            auto const texture_index_remap = legacy_to_native_texture_slots
              ? std::span<std::uint32_t const>{*legacy_to_native_texture_slots} : std::span<std::uint32_t const>{};
            auto const ids = native_texture_ids
              ? std::span<std::uint32_t const>{*native_texture_ids} : std::span<std::uint32_t const>{};
            rewritten = make_chunk(chunk.magic,
              ForeverTerrain::rewriteTextures(native, canonical.subspan(sizeof(MapChunkHeader)), mask, texture_index_remap, ids));
          }
        }
        output.insert(output.end(), rewritten.begin(), rewritten.end());
      }
      if (mcnk_index != 256)
        throw std::runtime_error("Modern split ADT does not contain exactly 256 MCNK chunks.");
      return output;
    }

    std::array<std::uint64_t, 256> forever_mapping_cells(
      std::vector<std::uint8_t> const& native_tex0, std::vector<std::uint8_t> const& legacy,
      ForeverChunkEdits const& edits, std::vector<std::uint32_t> const& legacy_to_native_texture_slots,
      std::vector<std::uint32_t> const& native_texture_ids = {})
    {
      std::vector<ChunkView> native_chunks;
      std::vector<ChunkView> legacy_chunks;
      auto collect_mcnks = [](auto const& bytes, char const* label, auto& out)
      {
        for (auto const& chunk : parse_chunks(bytes, label))
          if (chunk.magic == fourcc('M','C','N','K'))
            out.push_back(chunk);
      };
      collect_mcnks(native_tex0, "Forever TEX0", native_chunks);
      collect_mcnks(legacy, "canonical ADT", legacy_chunks);
      if (native_chunks.size() != edits.size() || legacy_chunks.size() != edits.size())
        throw std::runtime_error("Forever ground-effect comparison requires complete MCNK tables.");

      std::array<std::uint64_t, 256> result{};
      for (std::size_t i = 0; i < edits.size(); ++i)
      {
        if (!ForeverTerrain::edited(edits[i], ForeverChunkEdit::GroundEffectMapping))
          continue;
        if (!ForeverTerrain::edited(edits[i], ForeverChunkEdit::Texture))
        {
          result[i] = ForeverTerrain::all_mapping_cells;
          continue;
        }
        auto const& native = native_chunks[i];
        auto const& canonical = legacy_chunks[i];
        if (canonical.size < sizeof(MapChunkHeader))
          throw std::runtime_error("Canonical MCNK header is truncated when comparing Forever selectors.");
        result[i] = ForeverTerrain::changedMappingCells(
          ForeverTerrain::ByteView{native_tex0}.subspan(native.payload, native.size),
          ForeverTerrain::ByteView{legacy}.subspan(canonical.payload + sizeof(MapChunkHeader),
                                                  canonical.size - sizeof(MapChunkHeader)),
          legacy_to_native_texture_slots, native_texture_ids);
      }
      return result;
    }

    std::vector<std::uint8_t> rewrite_obj0_refs(
      std::vector<std::uint8_t> const& obj0,
      std::vector<std::uint8_t> const& legacy,
      std::size_t m2_count,
      std::size_t wmo_count)
    {
      auto const modern_chunks = parse_chunks(obj0, "modern OBJ0");
      auto const legacy_chunks = parse_chunks(legacy, "legacy ADT");
      std::vector<ChunkView const*> legacy_mcnks;
      for (auto const& chunk : legacy_chunks)
        if (chunk.magic == fourcc('M','C','N','K'))
          legacy_mcnks.push_back(&chunk);
      if (legacy_mcnks.size() != 256)
        throw std::runtime_error("Legacy ADT does not contain exactly 256 MCNK chunks for OBJ0 references.");

      std::vector<std::uint8_t> output;
      std::size_t mcnk_index = 0;
      for (auto const& chunk : modern_chunks)
      {
        if (chunk.magic != fourcc('M','C','N','K'))
        {
          append_range(output, obj0, chunk.offset, chunk.payload + chunk.size);
          continue;
        }
        if (mcnk_index >= legacy_mcnks.size())
          throw std::runtime_error("Modern OBJ0 contains too many MCNK chunks.");

        auto const& source = *legacy_mcnks[mcnk_index++];
        if (source.size < sizeof(MapChunkHeader))
          throw std::runtime_error("Legacy MCNK header is truncated while rebuilding OBJ0 references.");
        MapChunkHeader header{};
        std::memcpy(&header, legacy.data() + source.payload, sizeof(header));
        auto const legacy_subs = parse_chunks(
          legacy, source.payload + sizeof(header), source.payload + source.size,
          "legacy MCNK", true);
        auto const* refs = find_chunk(legacy_subs, fourcc('M','C','R','F'));
        auto const doodad_bytes = static_cast<std::size_t>(header.nDoodadRefs) * 4;
        auto const wmo_bytes = static_cast<std::size_t>(header.nMapObjRefs) * 4;
        if (!refs || refs->size != doodad_bytes + wmo_bytes)
          throw std::runtime_error("Legacy MCNK MCRF size does not match object reference counts.");

        for (std::size_t i = 0; i < header.nDoodadRefs + header.nMapObjRefs; ++i)
        {
          std::uint32_t index = 0;
          std::memcpy(&index, legacy.data() + refs->payload + i * 4, 4);
          if (index >= (i < header.nDoodadRefs ? m2_count : wmo_count))
            throw std::runtime_error("Legacy MCNK references an invalid OBJ0 placement index.");
        }

        auto const doodad_refs = std::vector<std::uint8_t>(
          legacy.begin() + refs->payload, legacy.begin() + refs->payload + doodad_bytes);
        auto const wmo_refs = std::vector<std::uint8_t>(
          legacy.begin() + refs->payload + doodad_bytes,
          legacy.begin() + refs->payload + doodad_bytes + wmo_bytes);
        auto const modern_subs = parse_chunks(
          obj0, chunk.payload, chunk.payload + chunk.size, "modern OBJ0 MCNK");
        std::vector<std::uint8_t> payload;
        bool emitted_doodads = false;
        bool emitted_wmos = false;
        for (auto const& current : modern_subs)
        {
          if (current.magic == fourcc('M','C','R','D'))
          {
            if (emitted_doodads)
              throw std::runtime_error("Modern OBJ0 MCNK has duplicate MCRD chunks.");
            auto rewritten = make_chunk(current.magic, doodad_refs);
            payload.insert(payload.end(), rewritten.begin(), rewritten.end());
            emitted_doodads = true;
          }
          else if (current.magic == fourcc('M','C','R','W'))
          {
            if (emitted_wmos)
              throw std::runtime_error("Modern OBJ0 MCNK has duplicate MCRW chunks.");
            auto rewritten = make_chunk(current.magic, wmo_refs);
            payload.insert(payload.end(), rewritten.begin(), rewritten.end());
            emitted_wmos = true;
          }
          else
            append_range(payload, obj0, current.offset, current.payload + current.size);
        }
        if (!emitted_doodads && !doodad_refs.empty())
        {
          auto rewritten = make_chunk(fourcc('M','C','R','D'), doodad_refs);
          payload.insert(payload.end(), rewritten.begin(), rewritten.end());
        }
        if (!emitted_wmos && !wmo_refs.empty())
        {
          auto rewritten = make_chunk(fourcc('M','C','R','W'), wmo_refs);
          payload.insert(payload.end(), rewritten.begin(), rewritten.end());
        }
        auto rewritten = make_chunk(fourcc('M','C','N','K'), payload);
        output.insert(output.end(), rewritten.begin(), rewritten.end());
      }
      if (mcnk_index != 256)
        throw std::runtime_error("Modern OBJ0 does not contain exactly 256 MCNK chunks.");
      return output;
    }

    std::vector<std::string> legacy_string_table(std::vector<std::uint8_t> const& legacy,
                                                  std::uint32_t magic)
    {
      auto const chunks = parse_chunks(legacy, "legacy ADT");
      auto const* chunk = find_chunk(chunks, magic);
      if (!chunk)
        return {};
      std::vector<std::string> result;
      std::size_t pos = chunk->payload;
      auto const end = chunk->payload + chunk->size;
      while (pos < end)
      {
        auto const* value = reinterpret_cast<char const*>(legacy.data() + pos);
        auto const remaining = end - pos;
        auto const length = strnlen(value, remaining);
        if (length == remaining)
          throw std::runtime_error("Legacy ADT contains an unterminated string table entry.");
        result.emplace_back(value, length);
        pos += length + 1;
      }
      return result;
    }

    std::vector<std::uint32_t> resolve_file_ids(std::vector<std::string> const& paths)
    {
      auto* listfile = Noggit::Application::NoggitApplication::instance()->clientData()->listfile();
      std::vector<std::uint32_t> result;
      result.reserve(paths.size());
      for (auto const& path : paths)
      {
        auto const id = listfile->getFileDataID(path);
        if (!id)
          throw std::runtime_error("No FileDataID found for modern ADT asset: " + path);
        result.push_back(id);
      }
      return result;
    }

    std::vector<std::uint8_t> uint32_payload(std::vector<std::uint32_t> const& values)
    {
      std::vector<std::uint8_t> result(values.size() * sizeof(std::uint32_t));
      if (!result.empty())
        std::memcpy(result.data(), values.data(), result.size());
      return result;
    }

    std::vector<std::uint8_t> replace_top_level_chunk(
      std::vector<std::uint8_t> const& input,
      std::uint32_t magic,
      std::vector<std::uint8_t> const& replacement)
    {
      auto const chunks = parse_chunks(input, "split ADT");
      std::vector<std::uint8_t> output;
      bool replaced = false;
      for (auto const& chunk : chunks)
      {
        if (chunk.magic == magic)
        {
          if (!replaced)
            output.insert(output.end(), replacement.begin(), replacement.end());
          replaced = true;
        }
        else
          append_range(output, input, chunk.offset, chunk.payload + chunk.size);
      }
      if (!replaced)
        output.insert(output.end(), replacement.begin(), replacement.end());
      return output;
    }

    struct LodExtent
    {
      float min[3];
      float max[3];
      float radius;
    };
    static_assert(sizeof(LodExtent) == 28);

    struct LodMapObject
    {
      std::uint32_t nameID;
      std::uint32_t uniqueID;
      float pos[3];
      float rot[3];
      std::uint16_t flags;
      std::uint16_t doodadSet;
      std::uint16_t nameSet;
      std::uint16_t scale;
    };
    static_assert(sizeof(LodMapObject) == 40);

    template<typename Entry>
    std::vector<Entry> placement_records(std::vector<std::uint8_t> const& bytes,
                                         ChunkView const& chunk,
                                         char const* label)
    {
      if (chunk.size % sizeof(Entry))
        throw std::runtime_error(std::string(label) + " has an invalid record size.");
      std::vector<Entry> records(chunk.size / sizeof(Entry));
      if (chunk.size)
        std::memcpy(records.data(), bytes.data() + chunk.payload, chunk.size);
      return records;
    }

    template<typename Entry>
    std::vector<std::uint8_t> record_bytes(std::vector<Entry> const& records)
    {
      std::vector<std::uint8_t> bytes(records.size() * sizeof(Entry));
      if (!bytes.empty())
        std::memcpy(bytes.data(), records.data(), bytes.size());
      return bytes;
    }

    std::uint64_t placement_key(std::uint32_t name_id, std::uint32_t unique_id)
    {
      return (static_cast<std::uint64_t>(unique_id) << 32) | name_id;
    }

    std::array<float, 3> server_position(float const (&position)[3])
    {
      constexpr float map_midpoint = 17066.666f;
      return {map_midpoint - position[2], map_midpoint - position[0], position[1]};
    }

    LodExtent moved_extent(LodExtent const& old_extent,
                           float const (&old_position)[3],
                           float const (&new_position)[3],
                           float scale_ratio,
                           bool rotation_changed)
    {
      auto const before = server_position(old_position);
      auto const after = server_position(new_position);
      LodExtent result = old_extent;
      float radius = 0.0f;
      for (int axis = 0; axis < 3; ++axis)
      {
        radius = std::max(radius, std::abs(old_extent.min[axis] - before[axis]));
        radius = std::max(radius, std::abs(old_extent.max[axis] - before[axis]));
      }
      for (int axis = 0; axis < 3; ++axis)
      {
        if (rotation_changed)
        {
          result.min[axis] = after[axis] - radius * scale_ratio;
          result.max[axis] = after[axis] + radius * scale_ratio;
        }
        else
        {
          result.min[axis] = after[axis] + (old_extent.min[axis] - before[axis]) * scale_ratio;
          result.max[axis] = after[axis] + (old_extent.max[axis] - before[axis]) * scale_ratio;
        }
      }
      result.radius = old_extent.radius * scale_ratio;
      return result;
    }

    LodExtent new_doodad_extent(ENTRY_MDDF const& placement)
    {
      auto const center = server_position(placement.pos);
      auto const radius = 32.0f * static_cast<float>(placement.scale) / 1024.0f;
      LodExtent result{};
      for (int axis = 0; axis < 3; ++axis)
      {
        result.min[axis] = center[axis] - radius;
        result.max[axis] = center[axis] + radius;
      }
      result.radius = radius;
      return result;
    }

    LodExtent map_object_extent(ENTRY_MODF const& placement)
    {
      LodExtent result{};
      constexpr float map_midpoint = 17066.666f;
      auto const& low = placement.extents[0];
      auto const& high = placement.extents[1];
      result.min[0] = map_midpoint - high.z;
      result.max[0] = map_midpoint - low.z;
      result.min[1] = map_midpoint - high.x;
      result.max[1] = map_midpoint - low.x;
      result.min[2] = low.y;
      result.max[2] = high.y;
      result.radius = std::sqrt(
        std::pow(result.max[0] - result.min[0], 2.0f)
        + std::pow(result.max[1] - result.min[1], 2.0f)
        + std::pow(result.max[2] - result.min[2], 2.0f));
      return result;
    }

    std::vector<std::uint8_t> rewrite_obj1(
      std::vector<std::uint8_t> const& obj1,
      std::vector<std::uint8_t> const& mddf_bytes,
      std::vector<std::uint8_t> const& modf_bytes,
      std::map<std::uint32_t, std::array<float, 6>> const* repair_bounds = nullptr,
      std::set<std::uint64_t> const& primary_only_wmos = {},
      RetailObjectTransfer::WmoSources const* wmo_sources = nullptr)
    {
      bool const retail = Noggit::Application::NoggitApplication::instance()->clientData()->version()
        == BlizzardArchive::ClientVersion::RETAIL;
      if (retail) RetailObjectTables::validate(obj1, true);
      auto const chunks = parse_chunks(obj1, "modern OBJ1");
      auto const* mldd_chunk = find_chunk(chunks, fourcc('M','L','D','D'));
      auto const* mldx_chunk = find_chunk(chunks, fourcc('M','L','D','X'));
      auto const* mldl_chunk = find_chunk(chunks, fourcc('M','L','D','L'));
      auto const* mdli_chunk = find_chunk(chunks, fourcc('M','D','L','I'));
      auto const* mlmd_chunk = find_chunk(chunks, fourcc('M','L','M','D'));
      auto const* mlmx_chunk = find_chunk(chunks, fourcc('M','L','M','X'));
      auto const* mlfd_chunk = find_chunk(chunks, fourcc('M','L','F','D'));
      if (!mldd_chunk || !mldx_chunk || !mlmd_chunk || !mlmx_chunk
          || (mlfd_chunk && mlfd_chunk->size != 12 * sizeof(std::uint32_t)))
        throw std::runtime_error("OBJ1 has an unsupported LOD placement layout.");

      ChunkView const new_mddf{0, 0, 0, static_cast<std::uint32_t>(mddf_bytes.size())};
      ChunkView const new_modf{0, 0, 0, static_cast<std::uint32_t>(modf_bytes.size())};
      auto const doodads = placement_records<ENTRY_MDDF>(mddf_bytes, new_mddf, "OBJ0 MDDF");
      auto const map_objects = placement_records<ENTRY_MODF>(modf_bytes, new_modf, "OBJ0 MODF");
      auto const old_doodads = placement_records<ENTRY_MDDF>(obj1, *mldd_chunk, "OBJ1 MLDD");
      auto const old_doodad_extents = placement_records<LodExtent>(obj1, *mldx_chunk, "OBJ1 MLDX");
      // Shipped Shadowlands OBJ1 files can omit the optional per-doodad LOD chunk.
      auto const old_doodad_lod = mldl_chunk
        ? placement_records<std::uint32_t>(obj1, *mldl_chunk, "OBJ1 MLDL")
        : std::vector<std::uint32_t>(old_doodads.size(), 0);
      auto const old_doodad_indices = mdli_chunk
        ? placement_records<std::uint32_t>(obj1, *mdli_chunk, "OBJ1 MDLI")
        : std::vector<std::uint32_t>{};
      auto const old_map_objects = placement_records<LodMapObject>(obj1, *mlmd_chunk, "OBJ1 MLMD");
      auto const old_map_extents = placement_records<LodExtent>(obj1, *mlmx_chunk, "OBJ1 MLMX");
      if (retail)
      {
        // Existing OBJ1 instances keep their LOD level memberships and dictionary entries.
        auto metadata = RetailObjectTransfer::read(obj1, true);
        std::map<std::pair<bool, std::uint64_t>, std::size_t> sources;
        for (auto const& [offset, data] : metadata)
          if (!sources.emplace(std::make_pair(data.wmo, placement_key(
              RetailObjectTables::word(data.record, 0), RetailObjectTables::word(data.record, 4))), offset).second)
            throw std::runtime_error("Ambiguous Retail LOD placement identity.");
        auto source = [&](bool wmo, auto const& entry)
        { return sources.find({wmo, placement_key(entry.nameID, entry.uniqueID)}); };
        bool existing = (wmo_sources || std::all_of(doodads.begin(), doodads.end(),
          [&](auto const& entry) { return source(false, entry) != sources.end(); }))
          && std::all_of(map_objects.begin(), map_objects.end(),
          [&](auto const& entry) { return source(true, entry) != sources.end()
            || primary_only_wmos.count(placement_key(entry.nameID, entry.uniqueID)) || wmo_sources; });
        if (existing)
        {
          std::vector<RetailObjectTransfer::Row> rows;
          for (auto const& placement : doodads)
          {
            auto const found = source(false, placement);
            // Newly placed and primary-only M2s have no OBJ1 membership. Keep
            // them in OBJ0 rather than inventing LOD groups or rejecting save.
            if (found == sources.end()) continue;
            auto at = found->second;
            auto data = metadata.at(at);
            auto index = (at - mldd_chunk->payload) / sizeof(ENTRY_MDDF);
            auto const& old = old_doodads[index];
            auto entry = placement;
            entry.flags = old.flags;
            auto extent = old_doodad_extents[index];
            if (!std::equal(std::begin(old.pos), std::end(old.pos), std::begin(placement.pos))
                || !std::equal(std::begin(old.rot), std::end(old.rot), std::begin(placement.rot))
                || old.scale != placement.scale)
              extent = moved_extent(extent, old.pos, placement.pos,
                static_cast<float>(placement.scale) / std::max(1u, static_cast<unsigned>(old.scale)),
                !std::equal(std::begin(old.rot), std::end(old.rot), std::begin(placement.rot)));
            data.record = record_bytes(std::vector<ENTRY_MDDF>{entry});
            RetailObjectTransfer::Row row{std::move(data), {}};
            std::memcpy(row.extent.data(), &extent, sizeof(extent));
            if (repair_bounds) row.extent = RetailObjectTransfer::extent(repair_bounds->at(entry.uniqueID));
            rows.push_back(std::move(row));
          }
          for (auto const& placement : map_objects)
          {
            auto it = source(true, placement);
            auto const foreign = wmo_sources ? wmo_sources->find(placement.uniqueID) : RetailObjectTransfer::WmoSources::const_iterator{};
            bool const has_foreign = wmo_sources && foreign != wmo_sources->end();
            if (it == sources.end() && has_foreign && !foreign->second.lodKnown)
              throw std::runtime_error("Retail WMO source LOD is unknown; reload its source tile before transfer");
            // Primary-only placements stay primary-only. Moved or copied WMOs use
            // their source LOD metadata; new WMOs have none and stay primary-only.
            if (it == sources.end() && (primary_only_wmos.count(placement_key(placement.nameID, placement.uniqueID))
                || !has_foreign || !foreign->second.lod)) continue;
            auto data = it != sources.end() ? metadata.at(it->second) : *foreign->second.lod;
            if (data.record.size() != sizeof(LodMapObject) || RetailObjectTables::word(data.record, 0) != placement.nameID)
              throw std::runtime_error("Retail WMO LOD source metadata belongs to a different asset");
            LodMapObject old{};
            std::memcpy(&old, data.record.data(), sizeof(old));
            auto entry = old;
            std::memcpy(&entry, &placement, 32);
            entry.scale = placement.scale;
            if (wmo_sources)
            {
              entry.flags = (entry.flags & ~std::uint16_t(0x80)) | (placement.flags & 0x80);
              entry.nameSet = placement.nameSet;
              if (entry.flags & 0x80)
              {
                if (!has_foreign) throw std::runtime_error("Retail WMO multiset has no semantic selection for LOD save");
                data.sets = foreign->second.primary.sets;
              }
              else { entry.doodadSet = placement.doodadSet; data.sets.clear(); }
            }
            else if (!(old.flags & 0x80))
            { entry.doodadSet = placement.doodadSet; entry.nameSet = placement.nameSet; }
            auto extent = !repair_bounds && it != sources.end() && std::memcmp(&entry, &old, sizeof(entry)) == 0
              ? old_map_extents[(it->second - mlmd_chunk->payload) / sizeof(LodMapObject)] : map_object_extent(placement);
            data.record = record_bytes(std::vector<LodMapObject>{entry});
            RetailObjectTransfer::Row row{std::move(data), {}};
            std::memcpy(row.extent.data(), &extent, sizeof(extent));
            if (repair_bounds) row.extent = RetailObjectTransfer::extent(repair_bounds->at(entry.uniqueID));
            rows.push_back(std::move(row));
          }
          return RetailObjectTransfer::write(obj1, std::move(rows), true);
        }
      }
      // Older split layouts have no group table; all records form the base group.
      auto counts = mlfd_chunk
        ? placement_records<std::uint32_t>(obj1, *mlfd_chunk, "OBJ1 MLFD")
        : std::vector<std::uint32_t>(12, 0);
      if (!mlfd_chunk)
      {
        counts[3] = static_cast<std::uint32_t>(old_doodads.size());
        counts[8] = counts[9] = static_cast<std::uint32_t>(old_map_objects.size());
      }
      // Layout with only the third LOD level populated for both kinds; it is kept as is.
      bool const converted_third_lod = (retail || repair_bounds) && mlfd_chunk
        && std::all_of(counts.begin(), counts.begin()+5, [](auto n){return n==0;})
        && std::all_of(counts.begin()+6, counts.begin()+11, [](auto n){return n==0;})
        && counts[5] == old_doodads.size() && counts[11] == old_map_objects.size();
      if (converted_third_lod) counts[4] = counts[5];
      if (old_doodads.size() != old_doodad_extents.size()
          || old_doodads.size() != old_doodad_lod.size()
          || old_map_objects.size() != old_map_extents.size()
          || static_cast<std::uint64_t>(counts[3]) + counts[4] + counts[5] != old_doodads.size()
          || counts[8] + counts[11] != old_map_objects.size()
          || counts[8] != counts[9])
        throw std::runtime_error("OBJ1 LOD placement counts do not match MLFD.");

      std::unordered_map<std::uint64_t, std::size_t> doodad_indices;
      std::unordered_map<std::uint64_t, std::size_t> map_indices;
      for (std::size_t i = 0; i < old_doodads.size(); ++i)
        doodad_indices.emplace(placement_key(old_doodads[i].nameID, old_doodads[i].uniqueID), i);
      for (std::size_t i = 0; i < old_map_objects.size(); ++i)
        map_indices.emplace(placement_key(old_map_objects[i].nameID, old_map_objects[i].uniqueID), i);

      std::vector<ENTRY_MDDF> updated_doodads;
      std::vector<LodExtent> updated_doodad_extents;
      std::vector<std::uint32_t> updated_doodad_lod;
      std::vector<std::size_t> updated_doodad_groups;
      // Retail also uses the third MLFD doodad range (including 2720_40_31).
      std::array<std::uint32_t, 3> doodad_groups{};
      for (auto const& placement : doodads)
      {
        auto entry = placement;
        LodExtent extent{};
        std::uint32_t lod = 0;
        std::size_t group = converted_third_lod ? 1 : 0;
        if (auto const it = doodad_indices.find(placement_key(placement.nameID, placement.uniqueID));
            it != doodad_indices.end())
        {
          auto const index = it->second;
          auto const& old = old_doodads[index];
          entry.flags = old.flags;
          auto const unchanged = std::equal(std::begin(old.pos), std::end(old.pos),
                                            std::begin(placement.pos))
            && std::equal(std::begin(old.rot), std::end(old.rot),
                          std::begin(placement.rot))
            && old.scale == placement.scale;
          if (unchanged)
            extent = old_doodad_extents[index];
          else
          {
            auto const changed_rotation = !std::equal(std::begin(old.rot), std::end(old.rot),
                                                      std::begin(placement.rot));
            extent = moved_extent(old_doodad_extents[index], old.pos, placement.pos,
                                  static_cast<float>(placement.scale) / std::max(1u, static_cast<unsigned>(old.scale)),
                                  changed_rotation);
          }
          lod = old_doodad_lod[index];
          group = index < counts[3] ? 0
            : index < static_cast<std::uint64_t>(counts[3]) + counts[4] ? 1 : 2;
        }
        else
        {
          entry.flags = 0x60;
          extent = new_doodad_extent(placement);
          auto const exemplar = std::find_if(old_doodads.begin(), old_doodads.end(),
            [&](ENTRY_MDDF const& old) { return old.nameID == placement.nameID; });
          if (exemplar != old_doodads.end())
          {
            auto const index = static_cast<std::size_t>(exemplar - old_doodads.begin());
            entry.flags = exemplar->flags;
            extent = moved_extent(old_doodad_extents[index], exemplar->pos, placement.pos,
                                  static_cast<float>(placement.scale) / std::max(1u, static_cast<unsigned>(exemplar->scale)),
                                  true);
            lod = old_doodad_lod[index];
          }
        }
        if (repair_bounds)
        {
          auto const& b = repair_bounds->at(entry.uniqueID);
          ENTRY_MODF bounded{};
          bounded.extents = {glm::vec3(b[0], b[1], b[2]), glm::vec3(b[3], b[4], b[5])};
          extent = map_object_extent(bounded);
        }
        updated_doodads.push_back(entry);
        updated_doodad_extents.push_back(extent);
        updated_doodad_lod.push_back(lod);
        updated_doodad_groups.push_back(group);
        ++doodad_groups[group];
      }

      std::vector<LodMapObject> updated_map_objects;
      std::vector<LodExtent> updated_map_extents;
      std::vector<std::size_t> updated_map_groups;
      std::array<std::uint32_t, 2> map_groups{};
      for (auto const& placement : map_objects)
      {
        LodMapObject entry{};
        std::memcpy(&entry, &placement, 32);
        std::memcpy(reinterpret_cast<std::uint8_t*>(&entry) + 32,
                    reinterpret_cast<std::uint8_t const*>(&placement) + 56, 8);
        auto extent = map_object_extent(placement);
        std::size_t group = converted_third_lod ? 1 : 0;
        if (auto const it = map_indices.find(placement_key(placement.nameID, placement.uniqueID));
            it != map_indices.end())
        {
          auto const index = it->second;
          group = index < counts[8] ? 0 : 1;
          // OBJ1 flags control LOD loading and differ from OBJ0 flags.
          if (retail)
          {
            auto const& old = old_map_objects[index];
            entry.flags = old.flags;
            // MWDS selectors index this OBJ1's own tables, not OBJ0's.
            if (old.flags & 0x80)
            {
              entry.doodadSet = old.doodadSet;
              entry.nameSet = old.nameSet;
            }
          }
          // Keep shipped bounds byte-for-byte when the placement has not moved.
          if (!repair_bounds && std::memcmp(&entry, &old_map_objects[index], sizeof(entry)) == 0)
            extent = old_map_extents[index];
        }
        updated_map_objects.push_back(entry);
        updated_map_extents.push_back(extent);
        updated_map_groups.push_back(group);
        ++map_groups[group];
      }
      counts[3] = doodad_groups[0];
      counts[4] = doodad_groups[1];
      counts[5] = doodad_groups[2];
      if (counts[1])
        counts[1] = doodad_groups[0];
      counts[8] = map_groups[0];
      counts[9] = map_groups[0];
      counts[11] = map_groups[1];

      auto group_doodads = [&](std::size_t group)
      {
        std::vector<ENTRY_MDDF> entries;
        std::vector<LodExtent> extents;
        std::vector<std::uint32_t> lod_values;
        std::vector<std::size_t> indices;
        for (std::size_t i = 0; i < updated_doodads.size(); ++i)
          if (updated_doodad_groups[i] == group)
            indices.push_back(i);
        std::stable_sort(indices.begin(), indices.end(), [&](std::size_t lhs, std::size_t rhs)
        {
          return updated_doodad_extents[lhs].radius > updated_doodad_extents[rhs].radius;
        });
        for (auto const index : indices)
        {
          entries.push_back(updated_doodads[index]);
          extents.push_back(updated_doodad_extents[index]);
          lod_values.push_back(updated_doodad_lod[index]);
        }
        return std::make_tuple(std::move(entries), std::move(extents), std::move(lod_values));
      };
      auto [base_doodads, base_extents, base_lod] = group_doodads(0);
      auto [other_doodads, other_extents, other_lod] = group_doodads(1);
      auto [far_doodads, far_extents, far_lod] = group_doodads(2);
      base_doodads.insert(base_doodads.end(), other_doodads.begin(), other_doodads.end());
      base_doodads.insert(base_doodads.end(), far_doodads.begin(), far_doodads.end());
      base_extents.insert(base_extents.end(), other_extents.begin(), other_extents.end());
      base_extents.insert(base_extents.end(), far_extents.begin(), far_extents.end());
      base_lod.insert(base_lod.end(), other_lod.begin(), other_lod.end());
      base_lod.insert(base_lod.end(), far_lod.begin(), far_lod.end());
      updated_doodads = std::move(base_doodads);
      updated_doodad_extents = std::move(base_extents);
      updated_doodad_lod = std::move(base_lod);

      std::vector<std::uint32_t> updated_doodad_indices;
      if (mdli_chunk)
      {
        updated_doodad_indices.reserve(updated_doodads.size());
        for (auto const& entry : updated_doodads)
        {
          auto const it = doodad_indices.find(placement_key(entry.nameID, entry.uniqueID));
          updated_doodad_indices.push_back(
            it != doodad_indices.end() && it->second < old_doodad_indices.size()
              ? old_doodad_indices[it->second]
              : 0xFFFFFFFFu);
        }
      }

      auto group_map_objects = [&](std::size_t group)
      {
        std::vector<LodMapObject> entries;
        std::vector<LodExtent> extents;
        std::vector<std::size_t> indices;
        for (std::size_t i = 0; i < updated_map_objects.size(); ++i)
          if (updated_map_groups[i] == group)
            indices.push_back(i);
        std::stable_sort(indices.begin(), indices.end(), [&](std::size_t lhs, std::size_t rhs)
        {
          return updated_map_extents[lhs].radius > updated_map_extents[rhs].radius;
        });
        for (auto const index : indices)
        {
          entries.push_back(updated_map_objects[index]);
          extents.push_back(updated_map_extents[index]);
        }
        return std::make_pair(std::move(entries), std::move(extents));
      };
      auto [base_map_objects, base_map_extents] = group_map_objects(0);
      auto [other_map_objects, other_map_extents] = group_map_objects(1);
      base_map_objects.insert(base_map_objects.end(), other_map_objects.begin(), other_map_objects.end());
      base_map_extents.insert(base_map_extents.end(), other_map_extents.begin(), other_map_extents.end());
      updated_map_objects = std::move(base_map_objects);
      updated_map_extents = std::move(base_map_extents);

      auto output = replace_top_level_chunk(obj1, fourcc('M','L','D','D'),
        make_chunk(fourcc('M','L','D','D'), record_bytes(updated_doodads)));
      output = replace_top_level_chunk(output, fourcc('M','L','D','X'),
        make_chunk(fourcc('M','L','D','X'), record_bytes(updated_doodad_extents)));
      if (mldl_chunk)
        output = replace_top_level_chunk(output, fourcc('M','L','D','L'),
          make_chunk(fourcc('M','L','D','L'), record_bytes(updated_doodad_lod)));
      if (mdli_chunk)
        output = replace_top_level_chunk(output, fourcc('M','D','L','I'),
          make_chunk(fourcc('M','D','L','I'), record_bytes(updated_doodad_indices)));
      output = replace_top_level_chunk(output, fourcc('M','L','M','D'),
        make_chunk(fourcc('M','L','M','D'), record_bytes(updated_map_objects)));
      output = replace_top_level_chunk(output, fourcc('M','L','M','X'),
        make_chunk(fourcc('M','L','M','X'), record_bytes(updated_map_extents)));
      if (converted_third_lod)
      {
        counts.assign(12, 0);
        counts[5] = static_cast<std::uint32_t>(updated_doodads.size());
        counts[11] = static_cast<std::uint32_t>(updated_map_objects.size());
      }
      if (mlfd_chunk)
        output = replace_top_level_chunk(output, fourcc('M','L','F','D'),
          make_chunk(fourcc('M','L','F','D'), record_bytes(counts)));
      return retail ? RetailObjectTables::remap(obj1, output, true) : output;
    }

    bool same_placement_angle(float original, float edited)
    {
      auto normalize = [](float angle) {
        return angle - std::floor((angle + 180.f) / 360.f) * 360.f;
      };
      return original == edited || normalize(original) == edited || original == normalize(edited)
        || normalize(original) == normalize(edited);
    }

    template<typename Entry>
    bool same_placement(Entry lhs, Entry rhs)
    {
      for (std::size_t axis = 0; axis < 3; ++axis)
      {
        // Match the editor's one-step normalization even at the float boundary.
        if (!same_placement_angle(lhs.rot[axis], rhs.rot[axis])) return false;
        lhs.rot[axis] = rhs.rot[axis] = 0.f;
      }
      if constexpr (std::is_same_v<Entry, ENTRY_MODF>)
      {
        // Bounds are derived by the editor and do not by themselves mark an edit.
        lhs.extents = {};
        rhs.extents = {};
      }
      return std::memcmp(&lhs, &rhs, sizeof(Entry)) == 0;
    }

    template<typename Entry>
    bool same_placements(std::vector<std::uint8_t> const& original_obj0,
                         std::vector<std::uint8_t> const& updated, std::uint32_t magic)
    {
      auto const chunks = parse_chunks(original_obj0, "original OBJ0");
      auto const* source = find_chunk(chunks, magic);
      auto original = source ? placement_records<Entry>(original_obj0, *source, "original placements")
                             : std::vector<Entry>{};
      ChunkView const payload{0, 0, 0, static_cast<std::uint32_t>(updated.size())};
      auto edited = placement_records<Entry>(updated, payload, "updated placements");
      if (original.size() != edited.size()) return false;
      auto by_identity = [](Entry const& a, Entry const& b) {
        return std::tie(a.uniqueID, a.nameID) < std::tie(b.uniqueID, b.nameID);
      };
      std::sort(original.begin(), original.end(), by_identity);
      std::sort(edited.begin(), edited.end(), by_identity);
      return std::equal(original.begin(), original.end(), edited.begin(), same_placement<Entry>);
    }

    constexpr std::uint32_t no_placement_index = std::numeric_limits<std::uint32_t>::max();

    template<typename Entry>
    struct ForeverPlacementMerge
    {
      std::vector<Entry> records;
      std::vector<std::uint32_t> original_indices;
      std::vector<std::uint32_t> edited_indices;
    };

    template<typename Entry>
    ForeverPlacementMerge<Entry> merge_forever_placements(
      std::vector<Entry> const& original, std::vector<Entry> const& edited,
      std::set<std::uint32_t> const& dirty, std::set<std::uint32_t>& changed)
    {
      ForeverPlacementMerge<Entry> merged;
      merged.records.reserve(std::max(original.size(), edited.size()));
      merged.original_indices.resize(original.size(), no_placement_index);
      merged.edited_indices.resize(edited.size(), no_placement_index);
      std::unordered_map<std::uint32_t, std::size_t> edited_by_uid;
      for (std::size_t i = 0; i < edited.size(); ++i)
        if (!edited_by_uid.emplace(edited[i].uniqueID, i).second)
          throw std::runtime_error("Forever placement edit contains duplicate UIDs.");

      std::set<std::uint32_t> original_uids;
      for (std::size_t i = 0; i < original.size(); ++i)
      {
        auto const& source = original[i];
        if (!original_uids.insert(source.uniqueID).second)
          throw std::runtime_error("Forever OBJ0 contains duplicate placement UIDs.");
        auto const destination = edited_by_uid.find(source.uniqueID);
        if (!dirty.count(source.uniqueID) || (destination != edited_by_uid.end()
            && same_placement(source, edited[destination->second])))
        {
          merged.original_indices[i] = static_cast<std::uint32_t>(merged.records.size());
          merged.records.push_back(source);
          continue;
        }

        changed.insert(source.uniqueID);
        if (destination == edited_by_uid.end()) continue;
        merged.edited_indices[destination->second] = static_cast<std::uint32_t>(merged.records.size());
        auto next = edited[destination->second];
        for (std::size_t axis = 0; axis < 3; ++axis)
          if (same_placement_angle(source.rot[axis], next.rot[axis])) next.rot[axis] = source.rot[axis];
        merged.records.push_back(next);
      }

      for (std::size_t i = 0; i < edited.size(); ++i)
      {
        auto const& entry = edited[i];
        if (!dirty.count(entry.uniqueID) || original_uids.count(entry.uniqueID)) continue;
        changed.insert(entry.uniqueID);
        merged.edited_indices[i] = static_cast<std::uint32_t>(merged.records.size());
        merged.records.push_back(entry);
      }
      return merged;
    }

    void append_merged_refs(std::vector<std::uint32_t>& output,
                            std::vector<std::uint32_t> const& refs,
                            std::vector<std::uint32_t> const& indices)
    {
      std::set<std::uint32_t> unique;
      for (auto const ref : refs)
      {
        if (ref >= indices.size() || !unique.insert(ref).second)
          throw std::runtime_error("Forever OBJ0 contains an invalid or duplicate chunk reference.");
        if (indices[ref] != no_placement_index) output.push_back(indices[ref]);
      }
    }

    struct ForeverObjectMerge
    {
      std::vector<std::uint8_t> primary;
      std::vector<ENTRY_MDDF> doodads;
      std::vector<ENTRY_MODF> wmos;
      std::set<std::uint32_t> changed;
      std::vector<ENTRY_MDDF> original_doodads;
      std::vector<ENTRY_MODF> original_wmos;
    };

    ForeverObjectMerge merge_forever_obj0(
      std::vector<std::uint8_t> const& original, std::vector<std::uint8_t> const& root,
      std::vector<std::uint8_t> const& legacy, std::vector<std::uint8_t> const& mddf,
      std::vector<std::uint8_t> const& modf, std::set<std::uint32_t> const& dirty)
    {
      auto const m2_magic = fourcc('M','D','D','F');
      auto const wmo_magic = fourcc('M','O','D','F');
      auto const mcnk_magic = fourcc('M','C','N','K');
      auto const mcrd_magic = fourcc('M','C','R','D');
      auto const mcrw_magic = fourcc('M','C','R','W');
      auto const chunks = parse_chunks(original, "original Forever OBJ0");
      auto const* old_mddf = find_chunk(chunks, m2_magic);
      auto const* old_modf = find_chunk(chunks, wmo_magic);
      auto old_m2 = old_mddf ? placement_records<ENTRY_MDDF>(original, *old_mddf, "original Forever MDDF")
                            : std::vector<ENTRY_MDDF>{};
      auto old_wmo = old_modf ? placement_records<ENTRY_MODF>(original, *old_modf, "original Forever MODF")
                             : std::vector<ENTRY_MODF>{};
      auto const new_m2 = placement_records<ENTRY_MDDF>(mddf, {0, 0, 0, static_cast<std::uint32_t>(mddf.size())}, "edited Forever MDDF");
      auto const new_wmo = placement_records<ENTRY_MODF>(modf, {0, 0, 0, static_cast<std::uint32_t>(modf.size())}, "edited Forever MODF");
      std::set<std::uint32_t> changed;
      auto m2 = merge_forever_placements(old_m2, new_m2, dirty, changed);
      auto wmo = merge_forever_placements(old_wmo, new_wmo, dirty, changed);
      if (changed.empty()) return {original, {}, {}, {}, {}, {}};
      auto const wmo_changed = [&](auto const& entries) {
        return std::any_of(entries.begin(), entries.end(), [&](auto const& e) { return changed.count(e.uniqueID); });
      };
      if ((wmo_changed(old_wmo) || wmo_changed(wmo.records))
          && find_chunk(chunks, fourcc('M','L','M','B')))
        throw std::runtime_error("Forever OBJ0 WMO edits with an auxiliary MLMB table are unsupported.");

      // OBJ0 chunk order follows the original ROOT. The editor serializes by
      // grid coordinate, so index the edited MCNKs by their headers first.
      std::array<std::size_t, 256> original_order{};
      std::size_t root_count = 0;
      auto coordinate = [](std::vector<std::uint8_t> const& bytes, ChunkView const& chunk) {
        if (chunk.size < sizeof(MapChunkHeader))
          throw std::runtime_error("Forever ROOT has a truncated terrain chunk header.");
        MapChunkHeader header{};
        std::memcpy(&header, bytes.data() + chunk.payload, sizeof(header));
        if (header.ix >= 16 || header.iy >= 16)
          throw std::runtime_error("Forever ROOT has an invalid chunk coordinate.");
        return std::pair{static_cast<std::size_t>(header.iy) * 16 + header.ix, header};
      };
      std::array<bool, 256> original_seen{};
      for (auto const& chunk : parse_chunks(root, "original Forever ROOT"))
      {
        if (chunk.magic != mcnk_magic) continue;
        auto const grid = coordinate(root, chunk).first;
        if (root_count == 256 || original_seen[grid])
          throw std::runtime_error("Forever ROOT repeats a terrain chunk coordinate.");
        original_seen[grid] = true;
        original_order[root_count++] = grid;
      }
      struct ChunkReferences { std::vector<std::uint32_t> m2, wmo; };
      std::array<ChunkReferences, 256> edited_refs;
      std::array<bool, 256> edited_seen{};
      for (auto const& chunk : parse_chunks(legacy, "edited Forever ADT"))
      {
        if (chunk.magic != mcnk_magic) continue;
        auto const [grid, header] = coordinate(legacy, chunk);
        if (edited_seen[grid]) throw std::runtime_error("Edited Forever ADT repeats a chunk coordinate.");
        edited_seen[grid] = true;
        auto const sub = parse_chunks(legacy, chunk.payload + sizeof(MapChunkHeader),
                                      chunk.payload + chunk.size, "edited Forever MCNK", true);
        auto const* mcrf = find_chunk(sub, fourcc('M','C','R','F'));
        auto const total = static_cast<std::uint64_t>(header.nDoodadRefs) + header.nMapObjRefs;
        if (!mcrf || mcrf->size != total * sizeof(std::uint32_t))
          throw std::runtime_error("Edited Forever MCNK reference counts do not match MCRF.");
        auto const indices = placement_records<std::uint32_t>(legacy, *mcrf, "edited Forever MCRF");
        auto const split = indices.begin() + header.nDoodadRefs;
        append_merged_refs(edited_refs[grid].m2, {indices.begin(), split}, m2.edited_indices);
        append_merged_refs(edited_refs[grid].wmo, {split, indices.end()}, wmo.edited_indices);
      }
      if (root_count != 256 || std::find(edited_seen.begin(), edited_seen.end(), false) != edited_seen.end())
        throw std::runtime_error("Forever placement editing requires all 256 terrain chunks.");

      std::vector<std::uint8_t> bytes;
      std::size_t ordinal = 0;
      bool emitted_mddf = false, emitted_modf = false;
      auto append = [](std::vector<std::uint8_t>& output, std::uint32_t magic, auto const& values) {
        auto const chunk = make_chunk(magic, record_bytes(values));
        output.insert(output.end(), chunk.begin(), chunk.end());
      };
      std::set<std::uint32_t> covered;
      for (auto const& chunk : chunks)
      {
        if (chunk.magic == m2_magic || chunk.magic == wmo_magic)
        {
          auto& emitted = chunk.magic == m2_magic ? emitted_mddf : emitted_modf;
          if (emitted) throw std::runtime_error("Forever OBJ0 repeats a placement chunk.");
          emitted = true;
          if (chunk.magic == m2_magic) append(bytes, m2_magic, m2.records);
          else append(bytes, wmo_magic, wmo.records);
        }
        else if (chunk.magic == mcnk_magic)
        {
          if (ordinal == 256) throw std::runtime_error("Forever OBJ0 has too many terrain reference chunks.");
          auto const& fresh = edited_refs[original_order[ordinal++]];
          for (auto const ref : fresh.m2) covered.insert(m2.records[ref].uniqueID);
          for (auto const ref : fresh.wmo) covered.insert(wmo.records[ref].uniqueID);
          std::vector<std::uint8_t> payload;
          bool emitted_m2 = false, emitted_wmo = false;
          for (auto const& sub : parse_chunks(original, chunk.payload, chunk.payload + chunk.size, "Forever OBJ0 MCNK"))
          {
            if (sub.magic != mcrd_magic && sub.magic != mcrw_magic)
            {
              append_range(payload, original, sub.offset, sub.payload + sub.size);
              continue;
            }
            bool const is_m2 = sub.magic == mcrd_magic;
            auto& emitted = is_m2 ? emitted_m2 : emitted_wmo;
            if (emitted) throw std::runtime_error("Forever OBJ0 repeats a chunk reference table.");
            emitted = true;
            std::vector<std::uint32_t> refs;
            append_merged_refs(refs, placement_records<std::uint32_t>(original, sub, "Forever OBJ0 references"),
                               is_m2 ? m2.original_indices : wmo.original_indices);
            auto const& incoming = is_m2 ? fresh.m2 : fresh.wmo;
            refs.insert(refs.end(), incoming.begin(), incoming.end());
            if (!refs.empty() || sub.size == 0) append(payload, sub.magic, refs);
          }
          if (!emitted_m2 && !fresh.m2.empty()) append(payload, mcrd_magic, fresh.m2);
          if (!emitted_wmo && !fresh.wmo.empty()) append(payload, mcrw_magic, fresh.wmo);
          auto const rewritten = make_chunk(mcnk_magic, payload);
          bytes.insert(bytes.end(), rewritten.begin(), rewritten.end());
        }
        else append_range(bytes, original, chunk.offset, chunk.payload + chunk.size);
      }
      if (ordinal != 256) throw std::runtime_error("Forever OBJ0 needs exactly 256 reference chunks.");
      if (!emitted_mddf && !m2.records.empty())
        bytes = replace_top_level_chunk(bytes, m2_magic, make_chunk(m2_magic, record_bytes(m2.records)));
      if (!emitted_modf && !wmo.records.empty())
        bytes = replace_top_level_chunk(bytes, wmo_magic, make_chunk(wmo_magic, record_bytes(wmo.records)));
      auto checked = [&](auto const& records) {
        for (auto const& entry : records)
          if (changed.count(entry.uniqueID) && !covered.count(entry.uniqueID))
            throw std::runtime_error("Edited Forever placement has no chunk coverage: " + std::to_string(entry.uniqueID));
      };
      checked(m2.records);
      checked(wmo.records);
      return {std::move(bytes), std::move(m2.records), std::move(wmo.records), std::move(changed),
              std::move(old_m2), std::move(old_wmo)};
    }

    LodExtent forever_edited_extent(std::uint32_t uid, std::map<std::uint32_t, std::array<float, 6>> const& bounds)
    {
      auto const found = bounds.find(uid);
      if (found == bounds.end())
        throw std::runtime_error("No verified bounds for edited Forever placement " + std::to_string(uid));
      auto const& e = found->second;
      if (!std::all_of(e.begin(), e.end(), [](float x) { return std::isfinite(x); })
          || e[0] > e[3] || e[1] > e[4] || e[2] > e[5])
        throw std::runtime_error("Invalid bounds for edited Forever placement " + std::to_string(uid));
      ENTRY_MODF world{};
      world.extents = {glm::vec3(e[0], e[1], e[2]), glm::vec3(e[3], e[4], e[5])};
      auto extent = map_object_extent(world);
      // Native Forever MLDX/MLMX store the longest full axis as object size.
      extent.radius = std::max({extent.max[0] - extent.min[0], extent.max[1] - extent.min[1],
                                extent.max[2] - extent.min[2]});
      if (!std::isfinite(extent.radius))
        throw std::runtime_error("Invalid LOD size for edited Forever placement " + std::to_string(uid));
      return extent;
    }

    template<typename Entry>
    struct ForeverLodRow
    {
      Entry entry;
      LodExtent extent;
      std::uint32_t lod = 0;
      std::uint32_t index = 0xFFFFFFFFu;
    };

    template<typename Entry, typename Primary, std::size_t GroupCount, typename Update>
    std::array<std::vector<ForeverLodRow<Entry>>, GroupCount> merge_forever_lod_rows(
      std::vector<Entry> const& original, std::vector<LodExtent> const& extents,
      std::vector<std::uint32_t> const& lod, std::vector<std::uint32_t> const& indices,
      std::array<std::uint32_t, GroupCount> const& counts,
      std::vector<Primary> const& old_primary, std::vector<Primary> const& new_primary,
      std::set<std::uint32_t> const& changed, std::map<std::uint32_t, std::array<float, 6>> const& bounds,
      Update update)
    {
      std::size_t total = 0;
      for (auto count : counts) total += count;
      if (total != original.size() || extents.size() != total
          || (!lod.empty() && lod.size() != total) || (!indices.empty() && indices.size() != total))
        throw std::runtime_error("Forever OBJ1 placement counts or metadata are inconsistent.");
      std::map<std::uint32_t, Primary const*> previous, current;
      for (auto const& entry : old_primary) previous.emplace(entry.uniqueID, &entry);
      for (auto const& entry : new_primary) current.emplace(entry.uniqueID, &entry);
      std::set<std::uint32_t> original_uids;
      std::array<std::vector<ForeverLodRow<Entry>>, GroupCount> groups, edited;
      std::size_t index = 0;
      for (std::size_t group = 0; group < GroupCount; ++group)
      {
        for (std::size_t i = 0; i < counts[group]; ++i, ++index)
        {
          auto const& entry = original[index];
          if (!original_uids.insert(entry.uniqueID).second)
            throw std::runtime_error("Forever OBJ1 contains duplicate placement UIDs.");
          ForeverLodRow<Entry> row{entry, extents[index]};
          if (!lod.empty()) row.lod = lod[index];
          if (!indices.empty()) row.index = indices[index];
          if (!changed.count(entry.uniqueID))
          {
            groups[group].push_back(row);
            continue;
          }
          auto const next = current.find(entry.uniqueID);
          if (next == current.end()) continue;
          auto const prior = previous.find(entry.uniqueID);
          row.entry = update(*next->second, &entry, prior == previous.end() ? nullptr : prior->second);
          if (row.entry.nameID != entry.nameID)
          {
            row.lod = 0;
            row.index = 0xFFFFFFFFu;
          }
          row.extent = forever_edited_extent(entry.uniqueID, bounds);
          edited[group].push_back(row);
        }
      }
      for (auto const& entry : new_primary)
      {
        // A stock object shipped only in OBJ0 stays primary-only. New or
        // transferred objects have no previous membership on this tile.
        if (!changed.count(entry.uniqueID) || previous.count(entry.uniqueID) || original_uids.count(entry.uniqueID))
          continue;
        edited[0].push_back({update(entry, nullptr, nullptr), forever_edited_extent(entry.uniqueID, bounds)});
      }
      for (std::size_t group = 0; group < GroupCount; ++group)
        for (auto const& row : edited[group])
        {
          auto& destination = groups[group];
          auto insertion = std::find_if(destination.begin(), destination.end(), [&](auto const& other) {
            return row.extent.radius > other.extent.radius;
          });
          destination.insert(insertion, row);
        }
      return groups;
    }

    std::vector<std::uint8_t> merge_forever_obj1(std::vector<std::uint8_t> const& original,
      ForeverObjectMerge const& primary, std::map<std::uint32_t, std::array<float, 6>> const& bounds)
    {
      if (primary.changed.empty()) return original;
      auto const chunks = parse_chunks(original, "original Forever OBJ1");
      auto const mldd = fourcc('M','L','D','D'), mldx = fourcc('M','L','D','X');
      auto const mlmd = fourcc('M','L','M','D'), mlmx = fourcc('M','L','M','X');
      auto const mldl = fourcc('M','L','D','L'), mdli = fourcc('M','D','L','I');
      auto const mlfd = fourcc('M','L','F','D');
      auto table = [&](std::uint32_t magic, bool required) {
        ChunkView const* found = nullptr;
        for (auto const& chunk : chunks)
          if (chunk.magic == magic)
          {
            if (found) throw std::runtime_error("Forever OBJ1 repeats a placement table.");
            found = &chunk;
          }
        if (!found && required) throw std::runtime_error("Forever OBJ1 is missing a placement table.");
        return found;
      };
      auto const doodads = placement_records<ENTRY_MDDF>(original, *table(mldd, true), "Forever MLDD");
      auto const doodad_extents = placement_records<LodExtent>(original, *table(mldx, true), "Forever MLDX");
      auto const wmos = placement_records<LodMapObject>(original, *table(mlmd, true), "Forever MLMD");
      auto const wmo_extents = placement_records<LodExtent>(original, *table(mlmx, true), "Forever MLMX");
      auto const* lod = table(mldl, false);
      auto const* index = table(mdli, false);
      auto const* groups = table(mlfd, false);
      auto const doodad_lod = lod ? placement_records<std::uint32_t>(original, *lod, "Forever MLDL") : std::vector<std::uint32_t>{};
      auto const doodad_index = index ? placement_records<std::uint32_t>(original, *index, "Forever MDLI") : std::vector<std::uint32_t>{};
      auto counts = groups ? placement_records<std::uint32_t>(original, *groups, "Forever MLFD") : std::vector<std::uint32_t>(12);
      if (!groups)
      {
        counts[3] = static_cast<std::uint32_t>(doodads.size());
        counts[8] = counts[9] = static_cast<std::uint32_t>(wmos.size());
      }
      if (counts.size() != 12 || (lod && doodad_lod.size() != doodads.size())
          || (index && doodad_index.size() != doodads.size()))
        throw std::runtime_error("Forever OBJ1 uses an unsupported placement layout.");
      auto const third_m2 = static_cast<std::uint64_t>(counts[3]) + counts[4];
      if (counts[0] || counts[6] || counts[7] || counts[10]
          || ((counts[1] || counts[4]) && counts[1] != counts[3])
          || ((counts[2] || counts[5]) && counts[2] != third_m2)
          || ((counts[8] || counts[11]) && counts[8] != counts[9]))
        throw std::runtime_error("Forever OBJ1 uses noncontiguous or overlapping MLFD groups.");
      auto const affected = [&](auto const& entries) {
        return std::any_of(entries.begin(), entries.end(), [&](auto const& e) { return primary.changed.count(e.uniqueID); });
      };
      if (table(fourcc('M','L','D','B'), false) && (affected(doodads) || affected(primary.doodads)))
        throw std::runtime_error("Forever OBJ1 M2 edits with an auxiliary MLDB table are unsupported.");
      if (table(fourcc('M','L','M','B'), false) && (affected(wmos) || affected(primary.wmos)))
        throw std::runtime_error("Forever OBJ1 WMO edits with an auxiliary MLMB table are unsupported.");
      if (index)
      {
        auto const* definitions = table(fourcc('M','D','L','D'), false);
        if (definitions && definitions->size % 32)
          throw std::runtime_error("Forever OBJ1 MDLD has an invalid definition size.");
        auto const count = definitions ? definitions->size / 32 : 0;
        for (auto const value : doodad_index)
          if (value != no_placement_index && value >= count)
            throw std::runtime_error("Forever OBJ1 MDLI references an invalid definition.");
      }
      auto const updated_doodads = merge_forever_lod_rows(doodads, doodad_extents, doodad_lod, doodad_index,
        std::array{counts[3], counts[4], counts[5]}, primary.original_doodads, primary.doodads, primary.changed, bounds,
        [](ENTRY_MDDF entry, ENTRY_MDDF const* old, ENTRY_MDDF const*) {
          entry.flags = old && old->nameID == entry.nameID ? old->flags : 0x60;
          return entry;
        });
      auto const updated_wmos = merge_forever_lod_rows(wmos, wmo_extents, {}, {},
        std::array{counts[8], counts[11]}, primary.original_wmos, primary.wmos, primary.changed, bounds,
        [](ENTRY_MODF const& entry, LodMapObject const* old, ENTRY_MODF const* prior) {
          bool const same_asset = old && old->nameID == entry.nameID;
          if ((old && (old->flags & 0x80)) || (entry.flags & 0x80))
            throw std::runtime_error("Forever OBJ1 multiset placement edits are unsupported.");
          LodMapObject result{};
          result.nameID = entry.nameID;
          result.uniqueID = entry.uniqueID;
          std::copy(std::begin(entry.pos), std::end(entry.pos), std::begin(result.pos));
          std::copy(std::begin(entry.rot), std::end(entry.rot), std::begin(result.rot));
          result.flags = same_asset ? old->flags : entry.flags;
          result.doodadSet = same_asset && prior && prior->doodadSet == entry.doodadSet ? old->doodadSet : entry.doodadSet;
          result.nameSet = same_asset && prior && prior->nameSet == entry.nameSet ? old->nameSet : entry.nameSet;
          result.scale = same_asset && prior && prior->scale == entry.scale ? old->scale : entry.scale;
          return result;
        });

      std::vector<ENTRY_MDDF> m2;
      std::vector<LodMapObject> wmo;
      std::vector<LodExtent> m2_bounds, wmo_bounds;
      std::vector<std::uint32_t> m2_lod, m2_index;
      for (std::size_t group = 0; group < updated_doodads.size(); ++group)
      {
        counts[3 + group] = static_cast<std::uint32_t>(updated_doodads[group].size());
        for (auto const& row : updated_doodads[group])
        {
          m2.push_back(row.entry);
          m2_bounds.push_back(row.extent);
          if (lod) m2_lod.push_back(row.lod);
          if (index) m2_index.push_back(row.index);
        }
      }
      if (counts[1] || counts[4]) counts[1] = counts[3];
      if (counts[2] || counts[5]) counts[2] = counts[3] + counts[4];
      counts[9] = static_cast<std::uint32_t>(updated_wmos[0].size());
      if (counts[8] || !updated_wmos[1].empty()) counts[8] = counts[9];
      counts[11] = static_cast<std::uint32_t>(updated_wmos[1].size());
      for (auto const& group : updated_wmos)
        for (auto const& row : group)
        {
          wmo.push_back(row.entry);
          wmo_bounds.push_back(row.extent);
        }
      auto bytes = original;
      auto replace = [&](std::uint32_t magic, auto const& records) {
        bytes = replace_top_level_chunk(bytes, magic, make_chunk(magic, record_bytes(records)));
      };
      replace(mldd, m2);
      replace(mldx, m2_bounds);
      replace(mlmd, wmo);
      replace(mlmx, wmo_bounds);
      if (lod) replace(mldl, m2_lod);
      if (index) replace(mdli, m2_index);
      if (groups) replace(mlfd, counts);
      return bytes;
    }

    std::vector<std::uint8_t> primary_for_save(
      std::vector<std::uint8_t> const& original, std::vector<std::uint8_t> const& mddf,
      std::vector<std::uint8_t> const& modf, RetailObjectTransfer::WmoSources const& sources,
      bool has_lod)
    {
      auto updated = replace_top_level_chunk(original, fourcc('M','D','D','F'), make_chunk(fourcc('M','D','D','F'), mddf));
      updated = replace_top_level_chunk(updated, fourcc('M','O','D','F'), make_chunk(fourcc('M','O','D','F'), modf));
      updated = RetailObjectTransfer::writePrimary(original, updated, sources, has_lod);
      // The original OBJ0 is kept when placements and selected doodad set values
      // are unchanged. Dictionary indices are file-local and not compared.
      std::map<std::uint64_t, RetailObjectTransfer::Instance> old_wmos;
      for (auto const& [offset, data] : RetailObjectTransfer::read(original, false))
        if (data.wmo) old_wmos.emplace(placement_key(RetailObjectTables::word(data.record, 0),
          RetailObjectTables::word(data.record, 4)), data);
      std::vector<std::uint8_t> comparable_modf;
      bool same_sets = true;
      for (auto const& [offset, data] : RetailObjectTransfer::read(updated, false))
        if (data.wmo)
        {
          auto record = data.record;
          auto old = old_wmos.find(placement_key(RetailObjectTables::word(record, 0), RetailObjectTables::word(record, 4)));
          if (old == old_wmos.end() || old->second.sets != data.sets) same_sets = false;
          else if (RetailObjectTables::word(record, 56) & 0x80)
            std::copy_n(old->second.record.begin() + 58, 2, record.begin() + 58);
          comparable_modf.insert(comparable_modf.end(), record.begin(), record.end());
        }
      if (same_sets && same_placements<ENTRY_MDDF>(original, mddf, fourcc('M','D','D','F'))
          && same_placements<ENTRY_MODF>(original, comparable_modf, fourcc('M','O','D','F')))
        return original;
      return updated;
    }

    std::vector<std::uint8_t> obj1_for_save(
      std::vector<std::uint8_t> const& original_obj0, std::vector<std::uint8_t> const& obj1,
      std::vector<std::uint8_t> const& mddf, std::vector<std::uint8_t> const& modf,
      RetailObjectTransfer::WmoSources const* wmo_sources = nullptr, bool metadata_changed = false)
    {
      if (Noggit::Application::NoggitApplication::instance()->clientData()->version()
          == BlizzardArchive::ClientVersion::RETAIL)
        RetailObjectTables::validate(obj1, true);
      // Painting must not rebuild unrelated, potentially newer LOD placement layouts.
      if (!metadata_changed && same_placements<ENTRY_MDDF>(original_obj0, mddf, fourcc('M','D','D','F'))
          && same_placements<ENTRY_MODF>(original_obj0, modf, fourcc('M','O','D','F')))
        return obj1;
      std::set<std::uint64_t> primary_only_wmos;
      if (Noggit::Application::NoggitApplication::instance()->clientData()->version()
          == BlizzardArchive::ClientVersion::RETAIL)
      {
        auto primary_chunks = parse_chunks(original_obj0, "original OBJ0");
        auto lod_chunks = parse_chunks(obj1, "original OBJ1");
        auto const* primary = find_chunk(primary_chunks, fourcc('M','O','D','F'));
        auto const* lod = find_chunk(lod_chunks, fourcc('M','L','M','D'));
        if (primary)
          for (auto const& entry : placement_records<ENTRY_MODF>(original_obj0, *primary, "MODF"))
            primary_only_wmos.insert(placement_key(entry.nameID, entry.uniqueID));
        if (lod)
          for (auto const& entry : placement_records<LodMapObject>(obj1, *lod, "MLMD"))
            primary_only_wmos.erase(placement_key(entry.nameID, entry.uniqueID));
      }
      return rewrite_obj1(obj1, mddf, modf, nullptr, primary_only_wmos, wmo_sources);
    }

    void validate_tex0_alpha_layout(std::vector<std::uint8_t> const& tex0)
    {
      auto const chunks = parse_chunks(tex0, "saved TEX0");
      auto const* mdid = find_chunk(chunks, fourcc('M','D','I','D'));
      if (!mdid || mdid->size % sizeof(std::uint32_t) != 0)
        throw std::runtime_error("Saved TEX0 has an invalid MDID chunk.");
      auto const texture_count = mdid->size / sizeof(std::uint32_t);

      std::size_t mcnk_count = 0;
      for (auto const& chunk : chunks)
      {
        if (chunk.magic != fourcc('M','C','N','K'))
          continue;
        ++mcnk_count;

        auto const subchunks = parse_chunks(
          tex0, chunk.payload, chunk.payload + chunk.size, "saved TEX0 MCNK");
        auto const* mcly = find_chunk(subchunks, fourcc('M','C','L','Y'));
        auto const* mcal = find_chunk(subchunks, fourcc('M','C','A','L'));
        if (!mcly || mcly->size % sizeof(ENTRY_MCLY) != 0)
          throw std::runtime_error("Saved TEX0 MCNK has an invalid MCLY chunk.");

        auto const layer_count = mcly->size / sizeof(ENTRY_MCLY);
        std::vector<ENTRY_MCLY> layers(layer_count);
        if (mcly->size)
          std::memcpy(layers.data(), tex0.data() + mcly->payload, mcly->size);

        for (std::size_t layer_index = 0; layer_index < layers.size(); ++layer_index)
        {
          auto const& layer = layers[layer_index];
          if (layer.textureID >= texture_count)
            throw std::runtime_error("Saved TEX0 MCLY references a texture outside MDID.");
          if (layer_index == 0 || !(layer.flags & FLAG_USE_ALPHA))
            continue;
          if (!mcal || layer.ofsAlpha > mcal->size)
            throw std::runtime_error("Saved TEX0 MCLY references an invalid MCAL offset.");

          auto alpha_end = mcal->size;
          for (std::size_t next = layer_index + 1; next < layers.size(); ++next)
          {
            if ((layers[next].flags & FLAG_USE_ALPHA)
                && layers[next].ofsAlpha >= layer.ofsAlpha)
            {
              alpha_end = layers[next].ofsAlpha;
              break;
            }
          }
          if (alpha_end < layer.ofsAlpha)
            throw std::runtime_error("Saved TEX0 alpha maps overlap.");

          auto const alpha_size = alpha_end - layer.ofsAlpha;
          if (!(layer.flags & FLAG_ALPHA_COMPRESSED) && alpha_size != 4096)
          {
            std::ostringstream message;
            message << "Saved TEX0 has an uncompressed alpha map with "
                    << alpha_size << " bytes instead of 4096.";
            throw std::runtime_error(message.str());
          }
        }
      }
      if (mcnk_count != 256)
        throw std::runtime_error("Saved TEX0 does not contain exactly 256 MCNK chunks.");
    }

    std::string indexed_path(std::vector<std::uint8_t> const& legacy,
                             ChunkView const* offsets_chunk,
                             ChunkView const* strings_chunk,
                             std::uint32_t index)
    {
      if (!offsets_chunk || !strings_chunk || index >= offsets_chunk->size / 4)
        throw std::runtime_error("Legacy ADT placement references an invalid filename index.");
      std::uint32_t offset = 0;
      std::memcpy(&offset, legacy.data() + offsets_chunk->payload + index * 4, 4);
      if (offset >= strings_chunk->size)
        throw std::runtime_error("Legacy ADT placement references an invalid filename offset.");
      auto const* value = reinterpret_cast<char const*>(legacy.data() + strings_chunk->payload + offset);
      auto const remaining = strings_chunk->size - offset;
      auto const length = strnlen(value, remaining);
      if (length == remaining)
        throw std::runtime_error("Legacy ADT placement filename is unterminated.");
      return {value, length};
    }

    template<typename Entry>
    std::vector<std::uint8_t> modern_placements(std::vector<std::uint8_t> const& legacy,
                                                std::uint32_t placement_magic,
                                                std::uint32_t offsets_magic,
                                                std::uint32_t strings_magic,
                                                std::vector<std::uint8_t> const& original_obj0,
                                                std::set<std::uint32_t> const* only = nullptr,
                                                std::map<std::uint32_t, std::uint32_t> const* file_ids = nullptr)
    {
      auto const chunks = parse_chunks(legacy, "legacy ADT");
      auto const* placements = find_chunk(chunks, placement_magic);
      if (!placements)
        return {};
      if (placements->size % sizeof(Entry) != 0)
        throw std::runtime_error("Legacy ADT placement chunk has an invalid size.");
      auto const* offsets = find_chunk(chunks, offsets_magic);
      auto const* strings = find_chunk(chunks, strings_magic);
      auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
      auto* listfile = client_data->listfile();

      struct OriginalPlacementOptions { std::uint16_t flags; std::uint16_t scale; };
      std::unordered_map<std::uint64_t, OriginalPlacementOptions> original_options;
      if (only || std::is_same_v<Entry, ENTRY_MDDF>)
      {
        auto const original_chunks = parse_chunks(original_obj0, "original OBJ0");
        if (auto const* original = find_chunk(original_chunks, placement_magic))
        {
          if (original->size % sizeof(Entry) != 0)
            throw std::runtime_error("Original OBJ0 placement chunk has an invalid size.");
          for (std::size_t i = 0; i < original->size / sizeof(Entry); ++i)
          {
            Entry entry{};
            std::memcpy(&entry, original_obj0.data() + original->payload + i * sizeof(Entry), sizeof(Entry));
            auto const key = (static_cast<std::uint64_t>(entry.uniqueID) << 32) | entry.nameID;
            original_options.emplace(key, OriginalPlacementOptions{entry.flags, entry.scale});
          }
        }
      }

      std::vector<std::uint8_t> payload(placements->size);
      for (std::size_t i = 0; i < placements->size / sizeof(Entry); ++i)
      {
        Entry entry{};
        std::memcpy(&entry, legacy.data() + placements->payload + i * sizeof(Entry), sizeof(Entry));
        if (only && !only->count(entry.uniqueID))
        {
          // Preserve candidate row indices for MCRF. These records do not
          // participate in the native save or require filename resolution.
          std::memcpy(payload.data() + i * sizeof(Entry), &entry, sizeof(Entry));
          continue;
        }
        std::uint32_t native_id = 0;
        if (file_ids)
          if (auto const it = file_ids->find(entry.uniqueID); it != file_ids->end()) native_id = it->second;
        if (!native_id)
        {
          auto const path = indexed_path(legacy, offsets, strings, entry.nameID);
          native_id = listfile->getFileDataID(path);
          if (!native_id)
            throw std::runtime_error("No FileDataID found for modern ADT placement: " + path);
        }
        entry.nameID = native_id;
        if constexpr (std::is_same_v<Entry, ENTRY_MDDF>)
        {
          auto const key = (static_cast<std::uint64_t>(entry.uniqueID) << 32) | entry.nameID;
          if (auto const it = original_options.find(key); it != original_options.end())
            entry.flags = it->second.flags;
          // Existing Retail tiles also carry 0x40 (including 12.1 map 3075).
          // Only apply defaults to new placements; never normalize shipped flags.
          else if (client_data->version() == BlizzardArchive::ClientVersion::RETAIL)
            entry.flags &= ~static_cast<std::uint16_t>(0x40);
          else
            entry.flags |= 0x40;
        }
        else if constexpr (std::is_same_v<Entry, ENTRY_MODF>)
        {
          // Existing modern OBJ0 WMO placements use these bits with FileDataIDs.
          auto const key = placement_key(entry.nameID, entry.uniqueID);
          if (only)
          {
            if (auto const it = original_options.find(key); it != original_options.end())
            {
              entry.flags = it->second.flags;
              // The loader treats an absent WMO scale as 1.0.
              if (!it->second.scale && entry.scale == 1024) entry.scale = 0;
            }
            else entry.flags |= 0x000C;
          }
          else entry.flags |= 0x000C;
        }
        std::memcpy(payload.data() + i * sizeof(Entry), &entry, sizeof(Entry));
      }
      return payload;
    }

    std::pair<std::vector<std::uint8_t>, std::vector<std::uint8_t>> forever_objects_for_save(
      ShadowlandsADTBackingStore const& backing, std::vector<std::uint8_t> const& legacy,
      ForeverSaveOptions const& options)
    {
      auto const& original = backing.part(ShadowlandsADTPart::Obj0).bytes;
      auto const& original_lod = backing.part(ShadowlandsADTPart::Obj1).bytes;
      if (options.object_uids.empty()) return {original, original_lod};
      auto const mddf = modern_placements<ENTRY_MDDF>(legacy, fourcc('M','D','D','F'),
        fourcc('M','M','I','D'), fourcc('M','M','D','X'), original, &options.object_uids, &options.object_file_ids);
      auto const modf = modern_placements<ENTRY_MODF>(legacy, fourcc('M','O','D','F'),
        fourcc('M','W','I','D'), fourcc('M','W','M','O'), original, &options.object_uids, &options.object_file_ids);
      auto merged = merge_forever_obj0(original, backing.part(ShadowlandsADTPart::Root).bytes,
        legacy, mddf, modf, options.object_uids);
      if (!merged.changed.empty() && !backing.has(ShadowlandsADTPart::Obj1))
        throw std::runtime_error("Cannot change Forever placements without a supported original OBJ1.");
      auto lod = merge_forever_obj1(original_lod, merged, options.object_bounds);
      return {std::move(merged.primary), std::move(lod)};
    }

    void save_parts(std::vector<std::pair<std::string, std::vector<std::uint8_t>>> const& parts)
    {
      struct PendingPart
      {
        QString path;
        bool existed;
        QByteArray original;
        std::unique_ptr<QSaveFile> file;
      };
      auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
      std::vector<PendingPart> pending;
      pending.reserve(parts.size());
      for (auto const& [logical_path, bytes] : parts)
      {
        BlizzardArchive::Listfile::FileKey key(logical_path);
        if (client_data->version() == BlizzardArchive::ClientVersion::RETAIL && client_data->exists(key))
        {
          BlizzardArchive::ClientFile current(key, client_data);
          if (current.getSize() == bytes.size()
              && (bytes.empty() || std::memcmp(current.getBuffer(), bytes.data(), bytes.size()) == 0))
            continue; // Identical to the client file; no override is written.
        }
        auto const disk_path = client_data->getDiskPath(key);
        std::filesystem::create_directories(std::filesystem::path(disk_path).parent_path());
        PendingPart part{QString::fromStdString(disk_path), false, {}, nullptr};
        part.existed = QFile::exists(part.path);
        if (part.existed)
        {
          QFile original(part.path);
          if (!original.open(QIODevice::ReadOnly))
            throw std::runtime_error("Could not read previous modern ADT part: " + disk_path);
          part.original = original.readAll();
          if (original.error() != QFileDevice::NoError)
            throw std::runtime_error("Could not read previous modern ADT part: " + disk_path);
        }
        part.file = std::make_unique<QSaveFile>(part.path);
        part.file->setDirectWriteFallback(false);
        if (!part.file->open(QIODevice::WriteOnly)
            || part.file->write(reinterpret_cast<char const*>(bytes.data()),
                                 static_cast<qint64>(bytes.size())) != static_cast<qint64>(bytes.size()))
          throw std::runtime_error("Could not stage modern ADT part: " + disk_path);
        pending.push_back(std::move(part));
      }

      for (std::size_t committed = 0; committed < pending.size(); ++committed)
      {
        if (pending[committed].file->commit())
          continue;
        std::string message = "Could not commit modern ADT part: " + pending[committed].path.toStdString();
        // A tile spans several files. Restore already committed overrides on failure.
        for (std::size_t i = 0; i < committed; ++i)
        {
          auto const& part = pending[i];
          bool restored = false;
          if (part.existed)
          {
            QSaveFile restore(part.path);
            restored = restore.open(QIODevice::WriteOnly)
              && restore.write(part.original) == part.original.size() && restore.commit();
          }
          else
            restored = QFile::remove(part.path);
          if (!restored)
            message += "; rollback failed for " + part.path.toStdString();
        }
        throw std::runtime_error(message);
      }
    }

    using LodBytes = std::vector<std::uint8_t>;

    QString project_file(std::string const& path)
    {
      auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
      return QString::fromStdString(client->getDiskPath(BlizzardArchive::Listfile::FileKey(path)));
    }

    std::string reference_config_path(std::string const& root_path)
    {
      auto const map = QFileInfo(QString::fromStdString(root_path)).dir().dirName().toLower();
      if (map.isEmpty() || map == "." || map == "..")
        throw std::invalid_argument("LOD reference requires a map ROOT path.");
      return ".noggit/lod-reference/" + map.toStdString() + ".json";
    }

    std::optional<LodBytes> read_reference_file(QString const& path)
    {
      QFile file(path);
      if (!file.exists()) return std::nullopt;
      if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024 * 1024)
        throw std::runtime_error("Cannot read LOD reference: " + path.toStdString());
      auto bytes = file.readAll();
      if (file.error() != QFileDevice::NoError)
        throw std::runtime_error("Cannot read LOD reference: " + path.toStdString());
      return LodBytes(bytes.begin(), bytes.end());
    }

    QString reference_hash(LodBytes const& bytes)
    {
      return QString::fromLatin1(QCryptographicHash::hash(
        QByteArray::fromRawData(reinterpret_cast<char const*>(bytes.data()), static_cast<int>(bytes.size())),
        QCryptographicHash::Sha256).toHex());
    }

    LodBytes json_bytes(QJsonObject const& object)
    {
      auto bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
      return LodBytes(bytes.begin(), bytes.end());
    }

    struct LodReference
    {
      LodBytes root;
      TerrainLodReferenceInspection inspection;
      std::string origin;
      std::optional<LodBytes> calibrated_lod;
    };

    LodReference resolve_lod_reference(ShadowlandsADTBackingStore const& backing,
                                       LodBytes const& lod)
    {
      auto const base = ".noggit/lod-reference/" + backing.source.root_path;
      std::string failures;
      auto attempt = [&](std::string const& origin, auto&& load) -> std::optional<LodReference> {
        try
        {
          auto candidate = load();
          if (!candidate) return std::nullopt;
          std::optional<LodBytes> calibrated;
          if (candidate->second != lod)
            calibrated = TerrainLodUpdater::calibrateReference(candidate->first, candidate->second, lod);
          auto inspection = TerrainLodUpdater::inspectReference(candidate->first,
            calibrated ? *calibrated : lod);
          if (!inspection.usable) throw std::runtime_error(inspection.diagnostics);
          return LodReference{std::move(candidate->first), std::move(inspection), origin, std::move(calibrated)};
        }
        catch (std::exception const& error)
        {
          failures += origin + ": " + error.what() + "; ";
          return std::nullopt;
        }
      };
      using Pair = std::pair<LodBytes, LodBytes>;
      if (auto retained = attempt("retained", [&]() -> std::optional<Pair> {
            auto root = read_reference_file(project_file(base + ".root"));
            auto old_lod = read_reference_file(project_file(base + ".lod"));
            if (!root && !old_lod) return std::nullopt;
            if (!root || !old_lod) throw std::runtime_error("Incomplete retained ROOT/LOD pair");
            if (auto metadata = read_reference_file(project_file(base + ".json")))
            {
              auto document = QJsonDocument::fromJson(QByteArray(
                reinterpret_cast<char const*>(metadata->data()), static_cast<int>(metadata->size())));
              auto object = document.object();
              if (!document.isObject() || object.value("version").toInt() != 1
                  || object.value("rootPath").toString().compare(
                       QString::fromStdString(backing.source.root_path), Qt::CaseInsensitive) != 0
                  || object.value("rootSha256").toString() != reference_hash(*root)
                  || object.value("lodSha256").toString() != reference_hash(*old_lod))
                throw std::runtime_error("Retained reference metadata does not match its files");
            }
            return Pair{std::move(*root), std::move(*old_lod)};
          })) return std::move(*retained);

      if (auto configured = attempt("configured folder", [&]() -> std::optional<Pair> {
            auto directory = ShadowlandsADTCodec::lodReferenceDirectory(backing.source.root_path);
            if (directory.empty()) return std::nullopt;
            QDir source(QString::fromStdString(directory));
            auto root = read_reference_file(source.filePath(QFileInfo(
              QString::fromStdString(backing.source.root_path)).fileName()));
            auto old_lod = read_reference_file(source.filePath(QFileInfo(QString::fromStdString(
              backing.source.paths[part_index(ShadowlandsADTPart::Lod)])).fileName()));
            if (!root || !old_lod) throw std::runtime_error("Folder has no ROOT/LOD pair for this tile");
            return Pair{std::move(*root), std::move(*old_lod)};
          })) return std::move(*configured);

      if (auto archive = attempt("client archives", [&]() -> std::optional<Pair> {
            auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
            std::vector<char> root, old_lod;
            if (!client->readFile(BlizzardArchive::Listfile::FileKey(backing.source.root_path), root)
                || !client->readFile(BlizzardArchive::Listfile::FileKey(
                     backing.source.paths[part_index(ShadowlandsADTPart::Lod)]), old_lod))
              return std::nullopt;
            return Pair{LodBytes(root.begin(), root.end()), LodBytes(old_lod.begin(), old_lod.end())};
          })) return std::move(*archive);

      throw std::runtime_error("No coherent ROOT/LOD reference. " + failures
        + "Choose a LOD reference folder containing the original pair for this tile.");
    }

    void retain_lod_reference(std::string const& root_path, LodBytes const& root,
      LodBytes const& lod, std::string const& origin,
      std::vector<std::pair<std::string, LodBytes>>& parts,
      TerrainLodReferenceInspection const* verified = nullptr)
    {
      auto const inspection = verified ? *verified : TerrainLodUpdater::inspectReference(root, lod);
      if (!inspection.usable)
        throw std::runtime_error("Generated LOD cannot form a verified reference: " + inspection.diagnostics);
      QJsonObject metadata{{"version", 1}, {"rootPath", QString::fromStdString(root_path)},
        {"rootSha256", reference_hash(root)}, {"lodSha256", reference_hash(lod)},
        {"origin", QString::fromStdString(origin)},
        {"candidateLayouts", static_cast<int>(inspection.candidate_layouts)}};
      // A tied flat reference has equivalent outputs, but no unique orientation.
      if (inspection.unique_layout)
        metadata.insert("layout", static_cast<int>(*inspection.unique_layout));
      auto const base = ".noggit/lod-reference/" + root_path;
      parts.emplace_back(base + ".root", root);
      parts.emplace_back(base + ".lod", lod);
      parts.emplace_back(base + ".json", json_bytes(metadata));
    }

    bool terrain_lod_not_applicable(ShadowlandsADTBackingStore const& backing)
    {
      if (backing.has(ShadowlandsADTPart::Lod)) return false;
      auto const slash = backing.source.root_path.find_last_of('/');
      if (slash == std::string::npos) return false;
      auto const directory = backing.source.root_path.substr(0, slash);
      auto const name = directory.substr(directory.find_last_of('/') + 1);
      auto const path = directory + "/" + name + ".wdt";
      auto wdt = read_reference_file(project_file(path));
      if (!wdt)
      {
        std::vector<char> bytes;
        if (!Noggit::Application::NoggitApplication::instance()->clientData()->readFile(
              BlizzardArchive::Listfile::FileKey(path), bytes)) return false;
        wdt = LodBytes(bytes.begin(), bytes.end());
      }
      return RetailWorldTables::legacyMapWithoutTerrainLod(
        RetailWorldTables::Bytes(wdt->begin(), wdt->end()));
    }

    bool update_lod(ShadowlandsADTBackingStore const& backing,
      std::vector<std::uint8_t> const& root, std::vector<std::uint8_t>& obj1,
      std::vector<std::uint8_t>& lod,
      std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& lod_reference_parts,
      std::string* failure = nullptr, bool force_refinement = false)
    {
      bool lod_updated = false;
      auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
      bool const retail = client_data->version() == BlizzardArchive::ClientVersion::RETAIL;
      if (!retail)
      {
        if (backing.has(ShadowlandsADTPart::Lod))
          lod = backing.part(ShadowlandsADTPart::Lod).bytes;
      }
      else if (backing.has(ShadowlandsADTPart::Lod))
      {
        lod = backing.part(ShadowlandsADTPart::Lod).bytes;
        std::optional<LodReference> reference;
        try
        {
          reference = resolve_lod_reference(backing, lod);
          std::string diagnostics;
          auto updated_lod = TerrainLodUpdater::update(reference->root,
            reference->calibrated_lod ? *reference->calibrated_lod : lod, root,
            &diagnostics, force_refinement);
          auto updated_obj1 = RetailLiquid::update_object_water(root,obj1);
          updated_lod = RetailLiquid::update_object_bounds(updated_obj1,updated_lod);
          // Validate before changing any output, including the retained baseline.
          retain_lod_reference(backing.source.root_path, root, updated_lod,
            reference->origin, lod_reference_parts);
          lod = std::move(updated_lod);
          obj1 = std::move(updated_obj1);
          lod_updated = true;
          Log << "[Terrain LOD] " << backing.source.root_path << ": reference="
              << reference->origin << (reference->calibrated_lod ? " (terrain indexing verified; heights recalibrated)" : "")
              << "; " << diagnostics << std::endl;
        }
        catch (std::exception const& error)
        {
          if (failure) *failure = error.what();
          LogError << "[Terrain LOD] Preserving original LOD; result remains stale for "
                   << backing.source.root_path << ": " << error.what() << std::endl;
          // Retain only an inspected baseline. A failed guess must never become
          // the reference used by every subsequent retry.
          lod_reference_parts.clear();
          if (reference && !reference->calibrated_lod)
            retain_lod_reference(backing.source.root_path, reference->root, lod,
              reference->origin, lod_reference_parts, &reference->inspection);
        }
      }
      else
      {
        if (terrain_lod_not_applicable(backing))
        {
          Log << "[Terrain LOD] Legacy split map has no terrain LOD asset: "
              << backing.source.root_path << "; map textures and WDL can be updated." << std::endl;
          return true;
        }
        if (failure) *failure = "No LOD template exists for this tile.";
        LogError << "[Terrain LOD] No template; result remains stale for "
                 << backing.source.root_path << std::endl;
      }

      return lod_updated;
    }

    bool prepare_lod_for_save(ShadowlandsADTBackingStore const& backing,
      std::vector<std::uint8_t> const& root, std::vector<std::uint8_t>& obj1,
      std::vector<std::uint8_t>& lod,
      std::vector<std::pair<std::string, LodBytes>>& reference_parts,
      derived_save_policy policy)
    {
      auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
      if (client->version() != BlizzardArchive::ClientVersion::RETAIL
          || policy != derived_save_policy::defer)
        return update_lod(backing, root, obj1, lod, reference_parts);

      if (terrain_lod_not_applicable(backing)) return true;

      // A custom map may have no archive baseline. Keep its original coherent
      // pair before the first deferred ROOT replacement, without rebuilding it.
      // Existing (even invalid/incomplete) references remain available for diagnosis.
      auto const base = ".noggit/lod-reference/" + backing.source.root_path;
      if (backing.has(ShadowlandsADTPart::Lod)
          && !QFileInfo::exists(project_file(base + ".root"))
          && !QFileInfo::exists(project_file(base + ".lod"))
          && !QFileInfo::exists(project_file(base + ".json")))
      {
        try
        {
          retain_lod_reference(backing.source.root_path,
            backing.part(ShadowlandsADTPart::Root).bytes,
            backing.part(ShadowlandsADTPart::Lod).bytes,
            "before deferred save", reference_parts);
        }
        catch (std::exception const& error)
        {
          // Stale/unsupported LOD must not prevent saving source edits. A later
          // rebuild can still use the configured reference folder or archives.
          reference_parts.clear();
          LogError << "[Terrain LOD] Could not retain a coherent pre-save reference for "
                   << backing.source.root_path << ": " << error.what() << std::endl;
        }
      }
      return false;
    }
  }

  bool ShadowlandsADTBackingStore::has(ShadowlandsADTPart part) const noexcept
  {
    return parts[part_index(part)].present;
  }

  std::string ShadowlandsADTCodec::lodReferenceDirectory(std::string const& root_path)
  {
    auto const bytes = read_reference_file(project_file(reference_config_path(root_path)));
    if (!bytes) return {};
    auto const document = QJsonDocument::fromJson(QByteArray(
      reinterpret_cast<char const*>(bytes->data()), static_cast<int>(bytes->size())));
    auto const object = document.object();
    if (!document.isObject() || object.value("version").toInt() != 1
        || !object.value("directory").isString())
      throw std::runtime_error("Invalid LOD reference folder configuration (preserved without overwriting).");
    auto const directory = object.value("directory").toString();
    if (!QDir::isAbsolutePath(directory))
      throw std::runtime_error("LOD reference folder must be an absolute path.");
    return directory.toStdString();
  }

  void ShadowlandsADTCodec::setLodReferenceDirectory(std::string const& root_path,
                                                     std::string const& directory)
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (client->version() != BlizzardArchive::ClientVersion::RETAIL)
      throw std::runtime_error("LOD reference folders are available only for Retail.");
    auto const source = QFileInfo(QString::fromStdString(directory));
    if (directory.empty() || !source.isDir())
      throw std::runtime_error("Choose an existing folder containing the original ROOT and LOD ADTs.");
    auto const path = project_file(reference_config_path(root_path));
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
      throw std::runtime_error("Cannot create the project LOD reference directory.");
    auto const bytes = QJsonDocument(QJsonObject{{"version", 1},
      {"directory", source.canonicalFilePath()}}).toJson(QJsonDocument::Indented);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
      throw std::runtime_error("Cannot save the project LOD reference folder.");
  }

  void ShadowlandsADTCodec::rebuildDerived(std::string const& root_path)
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (client->version() != BlizzardArchive::ClientVersion::RETAIL)
      throw std::runtime_error("Derived terrain repair is available only for Retail.");
    auto const backing = loadBackingStore(root_path);
    auto obj1 = backing.part(ShadowlandsADTPart::Obj1).bytes;
    std::vector<std::uint8_t> lod;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> parts;
    std::string failure;
    if (!update_lod(backing, backing.part(ShadowlandsADTPart::Root).bytes, obj1, lod, parts, &failure, true))
      throw std::runtime_error("LOD could not be rebuilt: " + failure);
    parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Lod)], std::move(lod));
    if (backing.has(ShadowlandsADTPart::Obj1))
      parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Obj1)], std::move(obj1));
    save_parts(parts);
  }

  ShadowlandsADTRawPart const& ShadowlandsADTBackingStore::part(ShadowlandsADTPart part) const noexcept
  {
    return parts[part_index(part)];
  }

  ShadowlandsADTRawPart& ShadowlandsADTBackingStore::part(ShadowlandsADTPart part) noexcept
  {
    return parts[part_index(part)];
  }

  ShadowlandsADTSource ShadowlandsADTCodec::makeSource(std::string const& root_path)
  {
    ShadowlandsADTSource source;
    source.root_path = root_path;
    source.paths[part_index(ShadowlandsADTPart::Root)] = root_path;
    source.paths[part_index(ShadowlandsADTPart::Tex0)] = split_path(root_path, "_tex0");
    source.paths[part_index(ShadowlandsADTPart::Obj0)] = split_path(root_path, "_obj0");
    source.paths[part_index(ShadowlandsADTPart::Obj1)] = split_path(root_path, "_obj1");
    source.paths[part_index(ShadowlandsADTPart::Lod)] = split_path(root_path, "_lod");
    return source;
  }

  ShadowlandsADTBackingStore ShadowlandsADTCodec::loadBackingStore(std::string const& root_path)
  {
    ShadowlandsADTBackingStore backing;
    backing.source = makeSource(root_path);

    backing.parts[part_index(ShadowlandsADTPart::Root)] =
      read_part(backing.source.paths[part_index(ShadowlandsADTPart::Root)], true);
    backing.parts[part_index(ShadowlandsADTPart::Tex0)] =
      read_part(backing.source.paths[part_index(ShadowlandsADTPart::Tex0)], true);
    backing.parts[part_index(ShadowlandsADTPart::Obj0)] =
      read_part(backing.source.paths[part_index(ShadowlandsADTPart::Obj0)], true);

    // These are not required by every map/tile.  They are nevertheless loaded
    // when available so future native writers can preserve their contents.
    backing.parts[part_index(ShadowlandsADTPart::Obj1)] =
      read_part(backing.source.paths[part_index(ShadowlandsADTPart::Obj1)], false);
    backing.parts[part_index(ShadowlandsADTPart::Lod)] =
      read_part(backing.source.paths[part_index(ShadowlandsADTPart::Lod)], false);

    return backing;
  }

  std::string ShadowlandsADTCodec::snapshotForeverTerrain(std::string const& root_path, ForeverHeightEdits const& edits)
  {
    auto const original = read_part(root_path, true).bytes;
    auto const lod = read_part(split_path(root_path, "_lod"), true).bytes;
    auto edited = original;
    for (auto const& chunk : parse_chunks(original, "Forever ROOT for terrain capture"))
    {
      if (chunk.magic != fourcc('M','C','N','K')) continue;
      auto const native = ForeverTerrain::ByteView{original}.subspan(chunk.payload, chunk.size);
      if (native.size() < sizeof(MapChunkHeader)) throw std::runtime_error("Truncated native MCNK in terrain capture.");
      MapChunkHeader header{};
      std::memcpy(&header, native.data(), sizeof(header));
      if (header.ix >= 16 || header.iy >= 16) throw std::runtime_error("Invalid native MCNK coordinates in terrain capture.");
      auto const& heights = edits[header.iy * 16 + header.ix];
      if (heights.empty()) continue;
      // The native writer needs only the indexed canonical header for a
      // height edit. The snapshot preserves the original non-height bytes.
      auto const replacement = ForeverTerrain::rewriteRoot(native, native.first(sizeof(header)),
        static_cast<std::uint16_t>(ForeverChunkEdit::Height), 0, heights);
      if (replacement.size() != native.size()) throw std::runtime_error("A height-only capture changed native MCNK size.");
      std::copy(replacement.begin(), replacement.end(), edited.begin() + chunk.payload);
    }
    return ForeverTerrainDiagnostic::snapshot(original, lod, edited, true);
  }

  ShadowlandsADTBackingStore ShadowlandsADTCodec::createBackingStore(
    std::string const& root_path, std::vector<std::uint8_t> const& legacy_adt)
  {
    auto const chunks = parse_chunks(legacy_adt, "new legacy ADT");
    auto const* version = find_chunk(chunks, fourcc('M','V','E','R'));
    if (!version || version->size != sizeof(std::uint32_t))
      throw std::runtime_error("New ADT has no valid MVER chunk.");

    ShadowlandsADTBackingStore backing;
    backing.source = makeSource(root_path);
    for (auto part : {ShadowlandsADTPart::Root, ShadowlandsADTPart::Tex0, ShadowlandsADTPart::Obj0})
    {
      backing.part(part).present = true;
      backing.part(part).bytes = chunk_bytes(legacy_adt, *version);
    }
    auto& root = backing.part(ShadowlandsADTPart::Root).bytes;
    auto& tex0 = backing.part(ShadowlandsADTPart::Tex0).bytes;
    auto& obj0 = backing.part(ShadowlandsADTPart::Obj0).bytes;
    auto append = [](auto& destination, auto const& bytes)
    {
      destination.insert(destination.end(), bytes.begin(), bytes.end());
    };
    append(root, make_chunk(fourcc('M','H','D','R'), std::vector<std::uint8_t>(sizeof(MHDR), 0)));
    append(tex0, make_chunk(fourcc('M','D','I','D'), {}));
    append(obj0, make_chunk(fourcc('M','D','D','F'), {}));
    append(obj0, make_chunk(fourcc('M','O','D','F'), {}));

    std::size_t count = 0;
    for (auto const& chunk : chunks)
    {
      if (chunk.magic != fourcc('M','C','N','K'))
        continue;
      if (chunk.size < sizeof(MapChunkHeader))
        throw std::runtime_error("New ADT has a truncated MCNK header.");
      MapChunkHeader header{};
      std::memcpy(&header, legacy_adt.data() + chunk.payload, sizeof(header));
      header.nLayers = header.nDoodadRefs = header.nMapObjRefs = 0;
      header.ofsHeight = header.ofsNormal = header.ofsLayer = header.ofsRefs = 0;
      header.ofsAlpha = header.sizeAlpha = header.ofsShadow = header.sizeShadow = 0;
      header.ofsSndEmitters = header.nSndEmitters = header.ofsLiquid = header.sizeLiquid = 0;
      header.ofsMCCV = 0;
      std::vector<std::uint8_t> payload(sizeof(header));
      std::memcpy(payload.data(), &header, sizeof(header));
      append(root, make_chunk(fourcc('M','C','N','K'), payload));
      append(tex0, make_chunk(fourcc('M','C','N','K'), {}));
      append(obj0, make_chunk(fourcc('M','C','N','K'), {}));
      ++count;
    }
    if (count != 256)
      throw std::runtime_error("New ADT must contain exactly 256 MCNK chunks.");
    return backing;
  }

  namespace
  {
    using Bytes = std::vector<std::uint8_t>;

    std::pair<std::vector<std::uint32_t>, std::vector<std::uint32_t>> forever_texture_slots(
      Bytes& tex0, Bytes const& legacy, ForeverChunkEdits const& edits)
    {
      auto const paths = legacy_string_table(legacy, fourcc('M','T','E','X'));
      auto const tables = parse_chunks(tex0, "Forever TEX0");
      auto const* mdid = find_chunk(tables, fourcc('M','D','I','D'));
      if (!mdid || mdid->size % sizeof(std::uint32_t))
        throw std::runtime_error("Forever TEX0 has no complete MDID table.");
      auto ids = placement_records<std::uint32_t>(tex0, *mdid, "Forever MDID");
      auto const old_size = ids.size();
      auto const unassigned = std::numeric_limits<std::uint32_t>::max();
      std::vector<std::uint32_t> texture_index_remap(paths.size(), unassigned);
      auto const* listfile = Noggit::Application::NoggitApplication::instance()->clientData()->listfile();
      std::size_t index = 0;
      for (auto const& chunk : parse_chunks(legacy, "legacy ADT"))
      {
        if (chunk.magic != fourcc('M','C','N','K')) continue;
        if (!ForeverTerrain::writesTextures(edits.at(index++))) continue;
        if (chunk.size < sizeof(MapChunkHeader))
          throw std::runtime_error("Canonical texture chunk has a truncated header.");
        auto const contents = ForeverTerrain::ByteView{legacy}.subspan(
          chunk.payload + sizeof(MapChunkHeader), chunk.size - sizeof(MapChunkHeader));
        auto const textures = ForeverTerrain::readTextures(ForeverTerrain::parse(contents, true));
        for (auto const& layer : textures.layers)
        {
          auto& slot = texture_index_remap.at(layer.textureID);
          if (slot != unassigned) continue;
          auto const id = listfile->getFileDataID(paths.at(layer.textureID));
          if (!id)
            throw std::runtime_error("No FileDataID found for edited Forever texture: " + paths.at(layer.textureID));
          auto const found = std::find(ids.begin(), ids.end(), id);
          slot = static_cast<std::uint32_t>(found - ids.begin());
          if (found == ids.end()) ids.push_back(id);
        }
      }
      if (ids.size() == old_size) return {std::move(texture_index_remap), std::move(ids)};

      // Existing records keep their exact slots and optional height metadata.
      // Only the already-understood native tables may grow in parallel.
      std::vector<std::pair<std::uint32_t, Bytes>> expanded;
      for (auto const& chunk : tables)
      {
        auto const magic = chunk.magic;
        if (magic == fourcc('M','H','I','D') || magic == fourcc('M','T','X','P'))
        {
          auto const record_size = magic == fourcc('M','H','I','D') ? 4u : 16u;
          if (chunk.size != old_size * record_size)
            throw std::runtime_error("Forever TEX0 texture metadata does not match the original MDID table.");
          Bytes records(tex0.begin() + chunk.payload, tex0.begin() + chunk.payload + chunk.size);
          records.resize(ids.size() * record_size, 0);
          if (record_size == 16)
          {
            float const height_offset = 1.0f;
            for (auto slot = old_size; slot < ids.size(); ++slot)
              std::memcpy(records.data() + slot * record_size + 8, &height_offset, sizeof(float));
          }
          expanded.emplace_back(magic, make_chunk(magic, records));
        }
        else if (magic != fourcc('M','V','E','R') && magic != fourcc('M','A','M','P')
              && magic != fourcc('M','D','I','D') && magic != fourcc('M','C','N','K'))
          throw std::runtime_error("Cannot add a Forever texture with unknown TEX0 table metadata.");
      }
      for (auto const& [magic, bytes] : expanded)
        tex0 = replace_top_level_chunk(tex0, magic, bytes);
      tex0 = replace_top_level_chunk(tex0, mdid->magic, make_chunk(mdid->magic, uint32_payload(ids)));
      return {std::move(texture_index_remap), std::move(ids)};
    }

    void preserve_forever_root_offsets(Bytes const& old_root, Bytes& root)
    {
      auto const original = parse_chunks(old_root, "original Forever ROOT");
      auto const updated = parse_chunks(root, "updated Forever ROOT");
      auto const* before = find_chunk(original, fourcc('M','H','D','R'));
      auto const* after = find_chunk(updated, fourcc('M','H','D','R'));
      if (!before || !after || before->size != sizeof(MHDR) || after->size != sizeof(MHDR)
          || original.size() != updated.size())
        throw std::runtime_error("Cannot verify the Forever ROOT file header.");
      for (std::size_t i = 1; i < sizeof(MHDR) / sizeof(std::uint32_t); ++i)
      {
        std::uint32_t value;
        std::memcpy(&value, old_root.data() + before->payload + i * 4, sizeof(value));
        if (!value) continue;
        if (i == offsetof(MHDR, mfbo) / 4 || i == offsetof(MHDR, mh2o) / 4)
        {
          auto const magic = i == offsetof(MHDR, mfbo) / 4
            ? fourcc('M','F','B','O') : fourcc('M','H','2','O');
          auto const* old_target = find_chunk(original, magic);
          auto const* new_target = find_chunk(updated, magic);
          if (!old_target || !new_target || old_target->offset != before->payload + value
              || new_target->offset < after->payload
              || new_target->offset - after->payload > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("Cannot verify the relocated Forever ROOT liquid or flight-bounds offset.");
          value = static_cast<std::uint32_t>(new_target->offset - after->payload);
          std::memcpy(root.data() + after->payload + i * 4, &value, sizeof(value));
        }
        else if (!std::equal(original.begin(), original.end(), updated.begin(),
                   [](ChunkView const& a, ChunkView const& b) { return a.offset == b.offset && a.size == b.size; }))
          throw std::runtime_error("Cannot move Forever ROOT chunks with unrecognized MHDR fields.");
      }
    }

    std::pair<bool, bool> forever_geometry_changes(Bytes const& original, Bytes const& updated,
                                                   ForeverChunkEdits const& edits)
    {
      auto const before = parse_chunks(original, "original Forever ROOT");
      auto const after = parse_chunks(updated, "updated Forever ROOT");
      bool heights = false;
      bool holes = false;
      std::size_t index = 0;
      for (std::size_t i = 0; i < before.size(); ++i)
      {
        auto const& a = before[i];
        if (a.magic != fourcc('M','C','N','K')) continue;
        auto const& b = after.at(i);
        auto const mask = edits.at(index++);
        if (!ForeverTerrain::edited(mask, ForeverChunkEdit::Holes)
            && !ForeverTerrain::edited(mask, ForeverChunkEdit::Height))
          continue;
        MapChunkHeader first{}, second{};
        std::memcpy(&first, original.data() + a.payload, sizeof(first));
        std::memcpy(&second, updated.data() + b.payload, sizeof(second));
        if (ForeverTerrain::edited(mask, ForeverChunkEdit::Holes))
          holes = holes || (first.flags.flags.high_res_holes
            ? first.ofsHeight != second.ofsHeight || first.ofsNormal != second.ofsNormal
            : (first.holes & 0xFFFFu) != (second.holes & 0xFFFFu));
        if (!heights && ForeverTerrain::edited(mask, ForeverChunkEdit::Height))
        {
          auto const subs = [](Bytes const& bytes, ChunkView const& chunk) {
            return parse_chunks(bytes, chunk.payload + sizeof(MapChunkHeader),
                                chunk.payload + chunk.size, "Forever ROOT MCNK");
          };
          auto const old_parts = subs(original, a);
          auto const new_parts = subs(updated, b);
          auto const* old_heights = find_chunk(old_parts, fourcc('M','C','V','T'));
          auto const* new_heights = find_chunk(new_parts, fourcc('M','C','V','T'));
          if (!old_heights || !new_heights || old_heights->size != 145 * sizeof(float)
              || new_heights->size != old_heights->size)
            throw std::runtime_error("Cannot verify the Forever ROOT height edit.");
          for (std::size_t offset = 0; offset < old_heights->size; offset += sizeof(float))
          {
            float x, y;
            std::memcpy(&x, original.data() + old_heights->payload + offset, sizeof(float));
            std::memcpy(&y, updated.data() + new_heights->payload + offset, sizeof(float));
            heights = heights || x + first.ypos != y + second.ypos;
          }
        }
      }
      return {heights, holes};
    }

    std::size_t forever_object_envelope_offset(Bytes const& lod)
    {
      constexpr auto mver = fourcc('M','V','E','R'), mlhd = fourcc('M','L','H','D');
      auto const chunks = parse_chunks(lod, "Forever terrain LOD");
      auto const* version = find_chunk(chunks, mver);
      auto const* header = find_chunk(chunks, mlhd);
      if (!version || version->size != 4 || !header || header->size != 28
          || std::count_if(chunks.begin(), chunks.end(), [](auto const& chunk) { return chunk.magic == mver; }) != 1
          || std::count_if(chunks.begin(), chunks.end(), [](auto const& chunk) { return chunk.magic == mlhd; }) != 1)
        throw std::runtime_error("Cannot validate native Forever LOD object coverage without a unique MVER and MLHD.");
      std::uint32_t value;
      std::memcpy(&value, lod.data() + version->payload, sizeof(value));
      if (value != 18)
        throw std::runtime_error("Cannot validate native Forever LOD object coverage for this version.");
      return header->payload + 12;
    }

    std::optional<std::array<float,2>> forever_obj1_heights(Bytes const& obj1)
    {
      auto const chunks = parse_chunks(obj1, "Forever OBJ1 object coverage");
      std::optional<std::array<float,2>> range;
      for (auto const kind : {fourcc('M','L','D','X'), fourcc('M','L','M','X')})
      {
        auto const* part = find_chunk(chunks, kind);
        if (!part || std::count_if(chunks.begin(), chunks.end(), [kind](auto const& c) { return c.magic == kind; }) != 1)
          throw std::runtime_error("Cannot validate native Forever LOD coverage without both OBJ1 extent tables.");
        for (auto const& extent : placement_records<LodExtent>(obj1, *part, "Forever OBJ1 object coverage"))
        {
          auto const lo = extent.min[2], hi = extent.max[2];
          if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi)
            throw std::runtime_error("Invalid height bounds in a native Forever OBJ1 extent table.");
          if (!range) range = std::array{lo, hi};
          else
          {
            (*range)[0] = std::min((*range)[0], lo);
            (*range)[1] = std::max((*range)[1], hi);
          }
        }
      }
      return range;
    }

    std::optional<std::array<float,2>> forever_object_envelope(Bytes const& lod, Bytes const& old_obj1,
                                                              Bytes const& new_obj1)
    {
      auto const offset = forever_object_envelope_offset(lod);
      std::array<float,2> baseline;
      std::memcpy(baseline.data(), lod.data() + offset, 2 * sizeof(float));
      auto const [lo, hi] = baseline;
      auto const original = forever_obj1_heights(old_obj1);
      bool const empty = lo == 1.f && hi == -1.f;
      if (!std::isfinite(lo) || !std::isfinite(hi) || (lo > hi && !empty)
          || (original && (empty || (*original)[0] < lo || (*original)[1] > hi)))
        throw std::runtime_error("The original Forever MLHD object envelope does not cover its native OBJ1 heights.");
      auto const updated = forever_obj1_heights(new_obj1);
      if (!updated) return std::nullopt;
      auto const envelope = empty ? *updated : std::array{std::min(lo, (*updated)[0]), std::max(hi, (*updated)[1])};
      if (envelope == baseline) return std::nullopt;
      return envelope;
    }

    void patch_forever_object_envelope(Bytes& lod, std::array<float,2> const& envelope)
    {
      auto const offset = forever_object_envelope_offset(lod);
      std::memcpy(lod.data() + offset, envelope.data(), 2 * sizeof(float));
    }

    bool save_forever(ShadowlandsADTBackingStore const& backing, Bytes const& legacy,
                      ForeverSaveOptions const& options)
    {
      auto const& original_root = backing.part(ShadowlandsADTPart::Root).bytes;
      auto root = original_root;
      for (std::size_t i = 0; i < options.chunks.size(); ++i)
        if (ForeverTerrain::edited(options.chunks[i], ForeverChunkEdit::Height) == options.heights[i].empty())
          throw std::runtime_error("Forever height intent is missing or disagrees with the terrain chunk flags at "
            + std::to_string(i % 16) + "," + std::to_string(i / 16) + ".");
      auto const& original_tex0 = backing.part(ShadowlandsADTPart::Tex0).bytes;
      auto tex0 = original_tex0;
      std::array<std::uint64_t, 256> mapping{};
      if (std::any_of(options.chunks.begin(), options.chunks.end(), ForeverTerrain::writesTextures))
      {
        auto const [texture_index_remap, ids] = forever_texture_slots(tex0, legacy, options.chunks);
        mapping = forever_mapping_cells(original_tex0, legacy, options.chunks, texture_index_remap, ids);
        tex0 = rewrite_mcnks(tex0, legacy, false, &options.chunks, &texture_index_remap, nullptr, &ids);
        if (tex0 != original_tex0) validate_tex0_alpha_layout(tex0);
      }
      if (std::any_of(options.chunks.begin(), options.chunks.end(), ForeverTerrain::writesRoot))
      {
        root = rewrite_mcnks(root, legacy, true, &options.chunks, nullptr, &mapping, nullptr, &options.heights);
        if (root != original_root) preserve_forever_root_offsets(original_root, root);
      }

      auto [obj0, obj1] = forever_objects_for_save(backing, legacy, options);
      auto const& original_lod = backing.part(ShadowlandsADTPart::Lod).bytes;
      auto lod = original_lod;
      auto const& original_obj1 = backing.part(ShadowlandsADTPart::Obj1).bytes;
      auto const object_envelope = obj1 != original_obj1 ? forever_object_envelope(original_lod, original_obj1, obj1)
                                                        : std::nullopt;
      bool heights = false;
      bool holes = false;
      if (root != original_root)
        std::tie(heights, holes) = forever_geometry_changes(original_root, root, options.chunks);

      ForeverSaveOptions::HorizonFiles parts;
      std::vector<std::array<int, 2>> border_directions;
      TerrainLodAnchors retained_anchors;
      bool defer_shared_border = false;
      if (heights || holes)
      {
        if (original_lod.empty() || !options.prepare_horizon)
          throw std::runtime_error("Forever terrain geometry requires native LOD and WDL sources.");
        std::string lod_diagnostics;
        try
        {
          bool const validate_borders = heights && options.batch && options.validate_terrain_borders;
          if (validate_borders)
            border_directions = TerrainLodUpdater::changedApronNeighbors(original_root, root);
          defer_shared_border = !border_directions.empty();
          std::vector<std::array<int, 2>> lod_borders;
          lod = TerrainLodUpdater::update(original_root, original_lod, root, &lod_diagnostics, false, true,
                                          defer_shared_border, validate_borders ? &lod_borders : nullptr,
                                          nullptr, validate_borders ? &retained_anchors : nullptr);
          border_directions.insert(border_directions.end(), lod_borders.begin(), lod_borders.end());
          std::sort(border_directions.begin(), border_directions.end());
          border_directions.erase(std::unique(border_directions.begin(), border_directions.end()), border_directions.end());
        }
        catch (std::runtime_error const&)
        {
          if (!options.batch)
            capture_forever_terrain_failure(backing.source.paths[part_index(ShadowlandsADTPart::Root)],
                                            original_root, original_lod, root, holes);
          throw;
        }
        parts = options.prepare_horizon(original_root, root, heights, holes);
        Log << "[Terrain LOD] " << (border_directions.empty() ? "Validated " : "Locally validated ")
            << backing.source.paths[part_index(ShadowlandsADTPart::Root)]
            << ". " << lod_diagnostics << std::endl;
      }
      if (object_envelope) patch_forever_object_envelope(lod, *object_envelope);
      auto stage = [&](ShadowlandsADTPart part, Bytes& bytes)
      {
        if (backing.part(part).bytes != bytes)
          parts.emplace_back(backing.source.paths[part_index(part)], std::move(bytes));
      };
      stage(ShadowlandsADTPart::Root, root);
      stage(ShadowlandsADTPart::Tex0, tex0);
      stage(ShadowlandsADTPart::Obj0, obj0);
      stage(ShadowlandsADTPart::Obj1, obj1);
      bool const updated_lod = lod != original_lod;
      stage(ShadowlandsADTPart::Lod, lod);
      if (options.batch)
      {
        if (heights && options.validate_terrain_borders)
          options.batch->terrainRevisions.push_back({
            backing.source.paths[part_index(ShadowlandsADTPart::Root)],
            backing.source.paths[part_index(ShadowlandsADTPart::Lod)],
            original_root, original_lod, border_directions, std::move(retained_anchors),
            object_envelope, options.validate_terrain_borders, defer_shared_border
          });
        if (!border_directions.empty())
          options.batch->validateTerrainBorders.emplace_back(
            [validate = options.validate_terrain_borders, directions = std::move(border_directions)](auto const& files) {
              validate(files, directions);
            });
        for (auto& [path, bytes] : parts)
        {
          auto& files = options.batch->files;
          auto const previous = std::find_if(files.begin(), files.end(), [&](auto const& file) {
            return file.first == path;
          });
          if (previous == files.end()) files.emplace_back(std::move(path), std::move(bytes));
          else previous->second = std::move(bytes);
        }
      }
      else
        save_parts(parts);
      return updated_lod;
    }

    std::string forever_neighbor_root(std::string const& path, int dx, int dz)
    {
      auto const extension = path.rfind(".adt");
      auto const second = path.rfind('_', extension);
      auto const first = second == std::string::npos || second == 0
        ? std::string::npos : path.rfind('_', second - 1);
      if (extension == std::string::npos || extension + 4 != path.size()
          || first == std::string::npos || second >= extension)
        throw std::runtime_error("Cannot identify a staged Forever terrain tile: " + path);
      auto const coordinate = [&](std::size_t begin, std::size_t end) {
        int value = 0;
        auto const* last = path.data() + end;
        auto const result = std::from_chars(path.data() + begin, last, value);
        if (result.ec != std::errc{} || result.ptr != last || value < 0 || value >= 64)
          throw std::runtime_error("Invalid staged Forever terrain tile coordinates: " + path);
        return value;
      };
      auto const x = coordinate(first + 1, second) + dx;
      auto const z = coordinate(second + 1, extension) + dz;
      if (x < 0 || x >= 64 || z < 0 || z >= 64) return {};
      return path.substr(0, first + 1) + std::to_string(x) + "_" + std::to_string(z) + ".adt";
    }

    std::optional<ForeverExportFiles> coordinate_forever_lod_batch(ForeverSaveBatch const& batch)
    {
      if (batch.terrainRevisions.size() < 2) return std::nullopt;
      std::map<std::string, std::size_t> index;
      std::vector<TerrainLodAnchors> retained;
      retained.reserve(batch.terrainRevisions.size());
      for (auto const& revision : batch.terrainRevisions)
      {
        if (!index.emplace(revision.rootPath, retained.size()).second)
          throw std::runtime_error("Duplicate staged Forever terrain tile: " + revision.rootPath);
        retained.push_back(revision.retainedAnchors);
      }
      auto const neighbor = [&](std::size_t tile, int dx, int dz) -> std::optional<std::size_t> {
        auto const found = index.find(forever_neighbor_root(batch.terrainRevisions[tile].rootPath, dx, dz));
        return found == index.end() ? std::nullopt : std::optional{found->second};
      };

      std::optional<ForeverExportFiles> result;
      std::vector<std::vector<std::array<int, 2>>> extra_borders(batch.terrainRevisions.size());
      auto const rebuild = [&](std::size_t tile, TerrainLodAnchors const& forced) {
        if (!result) result = batch.files;
        auto& files = *result;
        auto const& revision = batch.terrainRevisions[tile];
        auto const root = std::find_if(files.begin(), files.end(), [&](auto const& file) {
          return file.first == revision.rootPath;
        });
        if (root == files.end())
          throw std::runtime_error("Missing staged ROOT for coordinated Forever terrain: " + revision.rootPath);
        TerrainLodAnchors anchors;
        std::vector<std::array<int, 2>> borders;
        Bytes replacement;
        std::string diagnostics;
        try
        {
          replacement = TerrainLodUpdater::update(revision.originalRoot, revision.originalLod, root->second,
            &diagnostics, false, true, revision.deferSharedBorder, &borders, &forced, &anchors);
          if (revision.objectEnvelope) patch_forever_object_envelope(replacement, *revision.objectEnvelope);
        }
        catch (std::runtime_error const& error)
        {
          throw std::runtime_error("Cannot coordinate the native terrain LOD of " + revision.rootPath
                                   + ": " + error.what());
        }
        auto& extra = extra_borders[tile];
        extra.clear();
        for (auto const& direction : borders)
          if (std::find(revision.borderDirections.begin(), revision.borderDirections.end(), direction)
              == revision.borderDirections.end())
            extra.push_back(direction);
        auto const lod = std::find_if(files.begin(), files.end(), [&](auto const& file) {
          return file.first == revision.lodPath;
        });
        if (replacement == revision.originalLod)
        {
          if (lod != files.end()) files.erase(lod);
        }
        else if (lod == files.end())
          files.emplace_back(revision.lodPath, std::move(replacement));
        else
          lod->second = std::move(replacement);
        Log << "[Terrain LOD] Coordinated " << revision.rootPath << ". " << diagnostics << std::endl;
        return anchors;
      };
      coordinateTerrainLodAnchors(retained, neighbor, rebuild);
      if (result)
        for (std::size_t i = 0; i < extra_borders.size(); ++i)
          if (!extra_borders[i].empty())
            batch.terrainRevisions[i].validateBorders(*result, extra_borders[i]);
      return result;
    }
  }

  void ShadowlandsADTCodec::commitForeverSaveBatch(ForeverSaveBatch const& batch)
  {
    auto const coordinated = coordinate_forever_lod_batch(batch);
    auto const& files = coordinated ? *coordinated : batch.files;
    for (auto const& validate : batch.validateTerrainBorders) validate(files);
    save_parts(files);
  }

  bool ShadowlandsADTCodec::saveFromLegacy(
    ShadowlandsADTBackingStore const& backing,
    std::vector<std::uint8_t> const& legacy_adt,
    RetailObjectTransfer::WmoSources const* wmo_sources,
    derived_save_policy derived,
    ForeverSaveOptions const* forever_options)
  {
    if (forever_options)
      return save_forever(backing, legacy_adt, *forever_options);
    auto root = rewrite_mcnks(backing.part(ShadowlandsADTPart::Root).bytes, legacy_adt, true);
    auto tex0 = rewrite_mcnks(backing.part(ShadowlandsADTPart::Tex0).bytes, legacy_adt, false);
    auto obj0 = backing.part(ShadowlandsADTPart::Obj0).bytes;

    auto const legacy_chunks = parse_chunks(legacy_adt, "legacy ADT");
    for (auto const magic : {fourcc('M','H','2','O'), fourcc('M','F','B','O')})
    {
      if (auto const* replacement = find_chunk(legacy_chunks, magic))
        root = replace_top_level_chunk(root, magic, chunk_bytes(legacy_adt, *replacement));
    }

    auto const texture_paths = legacy_string_table(legacy_adt, fourcc('M','T','E','X'));
    auto const texture_ids = resolve_file_ids(texture_paths);
    auto const& old_tex0 = backing.part(ShadowlandsADTPart::Tex0).bytes;
    auto const old_chunks = parse_chunks(old_tex0, "original TEX0");
    std::vector<std::uint32_t> old_texture_ids;
    if (auto const* mdid = find_chunk(old_chunks, fourcc('M','D','I','D')))
    {
      if (mdid->size % sizeof(std::uint32_t))
        throw std::runtime_error("Original TEX0 MDID is not uint32 aligned.");
      old_texture_ids.resize(mdid->size / sizeof(std::uint32_t));
      if (mdid->size)
        std::memcpy(old_texture_ids.data(), old_tex0.data() + mdid->payload, mdid->size);
    }
    for (auto const magic : {fourcc('M','H','I','D'), fourcc('M','T','X','P')})
    {
      if (auto const* table = find_chunk(old_chunks, magic))
      {
        std::vector<std::uint8_t> default_record(magic == fourcc('M','H','I','D') ? 4 : 16, 0);
        if (default_record.size() == 16)
        {
          float const height_offset = 1.0f;
          std::memcpy(default_record.data() + 8, &height_offset, sizeof(height_offset));
        }
        auto const records = remapTextureMetadata(old_texture_ids, texture_ids,
          std::span<std::uint8_t const>(old_tex0.data() + table->payload, table->size), default_record);
        tex0 = replace_top_level_chunk(tex0, magic, make_chunk(magic, records));
      }
    }
    tex0 = replace_top_level_chunk(
      tex0, fourcc('M','D','I','D'), make_chunk(fourcc('M','D','I','D'), uint32_payload(texture_ids)));

    bool const retail_objects = Noggit::Application::NoggitApplication::instance()->clientData()->version()
      == BlizzardArchive::ClientVersion::RETAIL;
    if (retail_objects) RetailObjectTables::validate(obj0, false);
    auto const original_obj0 = obj0;
    auto const mddf = modern_placements<ENTRY_MDDF>(
      legacy_adt, fourcc('M','D','D','F'), fourcc('M','M','I','D'), fourcc('M','M','D','X'), obj0);
    auto modf = modern_placements<ENTRY_MODF>(
      legacy_adt, fourcc('M','O','D','F'), fourcc('M','W','I','D'), fourcc('M','W','M','O'), obj0);
    if (retail_objects && wmo_sources)
    {
      obj0 = primary_for_save(original_obj0, mddf, modf, *wmo_sources, backing.has(ShadowlandsADTPart::Obj1));
      auto const table = RetailObjectTables::chunks(obj0);
      auto const entry = table.at("FDOM");
      modf.assign(obj0.begin() + entry.offset, obj0.begin() + entry.offset + entry.size);
    }
    bool const doodads_unchanged = same_placements<ENTRY_MDDF>(original_obj0, mddf, fourcc('M','D','D','F'));
    bool const wmos_unchanged = same_placements<ENTRY_MODF>(original_obj0, modf, fourcc('M','O','D','F'));
    bool const placements_unchanged = doodads_unchanged && wmos_unchanged
      && (!(retail_objects && wmo_sources) || obj0 == original_obj0);
    Log << "[ModernADT][Save] " << backing.source.root_path
        << ": M2 unchanged=" << doodads_unchanged << ", WMO unchanged=" << wmos_unchanged
        << ", preserving original objects=" << placements_unchanged << std::endl;
    std::vector<std::uint8_t> obj1;
    if (backing.has(ShadowlandsADTPart::Obj1))
      obj1 = obj1_for_save(original_obj0, backing.part(ShadowlandsADTPart::Obj1).bytes, mddf, modf,
        wmo_sources, retail_objects && obj0 != original_obj0);
    if (!placements_unchanged)
    {
      obj0 = replace_top_level_chunk(
        obj0, fourcc('M','D','D','F'), make_chunk(fourcc('M','D','D','F'), mddf));
      obj0 = replace_top_level_chunk(
        obj0, fourcc('M','O','D','F'), make_chunk(fourcc('M','O','D','F'), modf));
      obj0 = rewrite_obj0_refs(obj0, legacy_adt,
                               mddf.size() / sizeof(ENTRY_MDDF),
                               modf.size() / sizeof(ENTRY_MODF));
    }

    if (retail_objects && !placements_unchanged && !wmo_sources)
      obj0 = RetailObjectTables::remap(original_obj0, obj0, false);
    validate_tex0_alpha_layout(tex0);

    std::vector<std::uint8_t> lod;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> lod_reference_parts;
    bool const defer_lod = retail_objects && derived == derived_save_policy::defer;
    bool const lod_updated = prepare_lod_for_save(backing, root, obj1, lod, lod_reference_parts, derived);

    // Stage the complete tile before replacing any project override.
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> parts;
    parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Root)], std::move(root));
    parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Tex0)], std::move(tex0));
    parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Obj0)], std::move(obj0));
    if (backing.has(ShadowlandsADTPart::Obj1))
      parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Obj1)], std::move(obj1));
    if (!defer_lod && backing.has(ShadowlandsADTPart::Lod))
      parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Lod)],
                         std::move(lod));
    for (auto& reference_part : lod_reference_parts)
      parts.push_back(std::move(reference_part));
    save_parts(parts);

    Log << "[ModernADT][Save] Saved split tile to the project override: "
        << backing.source.root_path << (defer_lod ? "; derived results deferred" : "") << std::endl;
    return lod_updated;
  }

  std::vector<std::uint8_t> ShadowlandsADTCodec::repairObjectLod(
    std::vector<std::uint8_t> const& original, std::vector<std::uint8_t> const& mddf,
    std::vector<std::uint8_t> const& modf,
    std::map<std::uint32_t, std::array<float, 6>> const& worldBounds)
  {
    return rewrite_obj1(original, mddf, modf, &worldBounds);
  }
}
