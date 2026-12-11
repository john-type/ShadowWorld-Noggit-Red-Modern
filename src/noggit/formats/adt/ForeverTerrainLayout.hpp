// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/MapHeaders.h>
#include <noggit/formats/TerrainHoles.hpp>
#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>

namespace Noggit::Formats::ADT::ForeverTerrain
{
  using Bytes = std::vector<std::uint8_t>;
  using ByteView = std::span<std::uint8_t const>;

  constexpr std::uint32_t tag(char const (&name)[5])
  {
    return (static_cast<std::uint32_t>(name[0]) << 24)
         | (static_cast<std::uint32_t>(name[1]) << 16)
         | (static_cast<std::uint32_t>(name[2]) << 8)
         | static_cast<std::uint32_t>(name[3]);
  }

  constexpr bool edited(std::uint16_t mask, ForeverChunkEdit field)
  {
    return (mask & static_cast<std::uint16_t>(field)) != 0;
  }

  constexpr bool writesRoot(std::uint16_t mask)
  {
    return edited(mask, ForeverChunkEdit::Height) || edited(mask, ForeverChunkEdit::Normals)
        || edited(mask, ForeverChunkEdit::Color) || edited(mask, ForeverChunkEdit::Holes)
        || edited(mask, ForeverChunkEdit::Area) || edited(mask, ForeverChunkEdit::Flags)
        || edited(mask, ForeverChunkEdit::Shadow) || edited(mask, ForeverChunkEdit::GroundEffectMapping)
        || edited(mask, ForeverChunkEdit::GroundEffectStencil);
  }

  constexpr bool writesTextures(std::uint16_t mask)
  {
    return edited(mask, ForeverChunkEdit::Texture) || edited(mask, ForeverChunkEdit::Effects)
        || edited(mask, ForeverChunkEdit::TextureFlags);
  }

  struct Subchunk
  {
    std::uint32_t kind;
    ByteView body;
    ByteView wire;
  };

  inline std::vector<Subchunk> parse(ByteView bytes, bool canonical_legacy = false)
  {
    std::vector<Subchunk> parts;
    while (!bytes.empty())
    {
      if (bytes.size() < 8)
        throw std::runtime_error("Forever MCNK has a truncated subchunk header.");
      std::uint32_t kind = 0;
      std::uint32_t size = 0;
      std::memcpy(&kind, bytes.data(), 4);
      std::memcpy(&size, bytes.data() + 4, 4);
      if (size > bytes.size() - 8)
        throw std::runtime_error("Forever MCNK subchunk exceeds its parent.");
      auto const wire_size = std::size_t{8} + size;
      parts.push_back({kind, bytes.subspan(8, size), bytes.first(wire_size)});
      auto const legacy_padding = canonical_legacy && kind == tag("MCNR") ? 13u : 0u;
      if (legacy_padding > bytes.size() - wire_size)
        throw std::runtime_error("Canonical MCNR is missing its trailing padding.");
      bytes = bytes.subspan(wire_size + legacy_padding);
    }
    return parts;
  }

  inline Subchunk const* find(std::vector<Subchunk> const& parts, std::uint32_t kind)
  {
    auto const first = std::find_if(parts.begin(), parts.end(),
      [kind](Subchunk const& part) { return part.kind == kind; });
    if (first == parts.end())
      return nullptr;
    if (std::any_of(first + 1, parts.end(), [kind](Subchunk const& part) { return part.kind == kind; }))
      throw std::runtime_error("Forever MCNK has duplicate known subchunks.");
    return &*first;
  }

  inline void append(Bytes& output, ByteView bytes)
  {
    output.insert(output.end(), bytes.begin(), bytes.end());
  }

  inline void appendPart(Bytes& output, std::uint32_t kind, ByteView body)
  {
    if (body.size() > std::numeric_limits<std::uint32_t>::max())
      throw std::runtime_error("Forever MCNK subchunk is too large.");
    auto const size = static_cast<std::uint32_t>(body.size());
    auto const start = output.size();
    output.resize(start + 8);
    std::memcpy(output.data() + start, &kind, 4);
    std::memcpy(output.data() + start + 4, &size, 4);
    append(output, body);
  }

  inline std::uint32_t rootOffset(Bytes const& output)
  {
    // Stock 71037 ROOT offsets are relative to the outer MCNK header, for
    // example stock MCSE points at its tag even for an empty sound table.
    if (output.size() > std::numeric_limits<std::uint32_t>::max() - 8u)
      throw std::runtime_error("Forever MCNK offset does not fit in its header.");
    return static_cast<std::uint32_t>(output.size() + 8u);
  }

  inline Bytes mergeNormalBytes(ByteView existing, ByteView changed)
  {
    constexpr std::size_t normal_size = 145 * 3;
    constexpr std::size_t tail_size = 13;
    if ((!existing.empty() && existing.size() != normal_size && existing.size() != normal_size + tail_size)
        || changed.size() != normal_size)
      throw std::runtime_error("Forever MCNR has an unsupported size.");
    Bytes result(changed.begin(), changed.end());
    if (existing.size() == normal_size + tail_size)
      append(result, existing.last(tail_size));
    else
      result.resize(normal_size + tail_size, 0);
    return result;
  }

  inline Bytes mergeColorBytes(ByteView existing, ByteView changed)
  {
    constexpr std::size_t color_size = 145 * 4;
    if ((!existing.empty() && existing.size() != color_size) || changed.size() != color_size)
      throw std::runtime_error("Forever MCCV has an unsupported size.");
    Bytes result(changed.begin(), changed.end());
    for (std::size_t alpha = 3; alpha < color_size; alpha += 4)
      result[alpha] = existing.empty() ? std::uint8_t{255} : existing[alpha];
    return result;
  }

  inline void replaceMappingCells(MapChunkHeader& native, MapChunkHeader const& edited_header,
                                  std::uint64_t changed_cells)
  {
    for (unsigned y = 0; y < 8; ++y)
      for (unsigned x = 0; x < 8; ++x)
      {
        if ((changed_cells & (std::uint64_t{1} << (y * 8 + x))) == 0)
          continue;
        auto const selector = std::uint16_t{3} << (2 * x);
        native.doodadMapping[y] = static_cast<std::uint16_t>(
          (native.doodadMapping[y] & ~selector) | (edited_header.doodadMapping[y] & selector));
      }
  }

  inline Bytes mergeHeightBytes(MapChunkHeader& native, std::vector<Subchunk> const& parts,
                                std::span<ForeverHeightEdit const> edits)
  {
    constexpr unsigned vertex_count = 145;
    auto const* heights = find(parts, tag("MCVT"));
    if (!heights || heights->body.size() != vertex_count * sizeof(float) || !std::isfinite(native.ypos))
      throw std::runtime_error("The native Forever ROOT has an invalid heightmap or height base.");

    std::array<float, vertex_count> relative{}, desired{};
    std::memcpy(relative.data(), heights->body.data(), heights->body.size());
    for (unsigned i = 0; i < vertex_count; ++i)
    {
      desired[i] = native.ypos + relative[i];
      if (!std::isfinite(desired[i]))
        throw std::runtime_error("The native Forever ROOT heightmap contains a non-finite sample.");
    }

    auto same = [](float a, float b) { return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b); };
    auto const chunk = std::to_string(native.ix) + "," + std::to_string(native.iy);
    std::bitset<vertex_count> touched;
    bool needs_rebase = false;
    for (auto const& edit : edits)
    {
      if (edit.vertex >= vertex_count || touched.test(edit.vertex) || !std::isfinite(edit.after)
          || !same(desired[edit.vertex], edit.before) || edit.before == edit.after)
        throw std::runtime_error("Invalid or stale Forever height edit at chunk " + chunk
                                 + " sample " + std::to_string(edit.vertex) + ".");
      touched.set(edit.vertex);
      desired[edit.vertex] = edit.after;

      // A rounded offset can sit on either side of a float rounding interval.
      // Consider its neighbors, but accept only the exact authored absolute height.
      constexpr double limit = std::numeric_limits<float>::max();
      auto const offset = static_cast<float>(std::clamp(double(edit.after) - native.ypos, -limit, limit));
      auto const test_offset = [&](float candidate) {
        if (!std::isfinite(candidate) || !same(native.ypos + candidate, edit.after)) return false;
        relative[edit.vertex] = candidate;
        return true;
      };
      constexpr float infinity = std::numeric_limits<float>::infinity();
      if (!test_offset(offset) && !test_offset(std::nextafter(offset, -infinity))
                               && !test_offset(std::nextafter(offset, infinity)))
        needs_rebase = true;
    }

    if (needs_rebase)
    {
      // A base change is only verified for the standard Forever ROOT parts.
      // Preserve the original layout if the chunk has opaque or spatial data.
      auto const safe = [](Subchunk const& part) {
        return part.kind == tag("MCVT") || part.kind == tag("MCNR") || part.kind == tag("MCCV")
            || part.kind == tag("MCSH") || (part.kind == tag("MCSE") && part.body.empty());
      };
      if (native.nSndEmitters || native.sizeLiquid > 8 || !std::all_of(parts.begin(), parts.end(), safe))
        throw std::runtime_error("Forever terrain chunk " + chunk + " cannot represent an exact height change with its "
                                 "native base and has data that cannot be safely rebased.");
      // Negative zero round-trips both signs of zero as well as finite heights.
      native.ypos = -0.0f;
      relative = desired;
    }
    for (unsigned i = 0; i < vertex_count; ++i)
      if (!same(native.ypos + relative[i], desired[i]))
        throw std::runtime_error("Cannot preserve exact Forever ROOT heights at chunk " + chunk
                                 + " sample " + std::to_string(i) + ".");

    Bytes merged(heights->body.size());
    std::memcpy(merged.data(), relative.data(), merged.size());
    return merged;
  }

  inline Bytes rewriteRoot(ByteView native_bytes, ByteView canonical, std::uint16_t mask,
                           std::uint64_t affected_mapping_cells, std::span<ForeverHeightEdit const> height_edits = {})
  {
    if (edited(mask, ForeverChunkEdit::Height) == height_edits.empty())
      throw std::runtime_error("Forever ROOT requires exact saved and edited heights for each changed vertex.");
    if (!writesRoot(mask))
      return {native_bytes.begin(), native_bytes.end()};
    static_assert(sizeof(MapChunkHeader) == 128);
    if (native_bytes.size() < sizeof(MapChunkHeader) || canonical.size() < sizeof(MapChunkHeader))
      throw std::runtime_error("Forever ROOT has a truncated MCNK header.");

    MapChunkHeader native{};
    MapChunkHeader changed{};
    std::memcpy(&native, native_bytes.data(), sizeof(native));
    std::memcpy(&changed, canonical.data(), sizeof(changed));
    if (native.ix != changed.ix || native.iy != changed.iy)
      throw std::runtime_error("Forever ROOT and edited MCNK coordinates disagree.");
    auto const old_parts = parse(native_bytes.subspan(sizeof(native)));
    auto const edited_parts = parse(canonical.subspan(sizeof(changed)), true);

    if (edited(mask, ForeverChunkEdit::Area))
      native.areaid = changed.areaid;
    if (edited(mask, ForeverChunkEdit::Flags))
      native.flags.flags.impass = changed.flags.flags.impass;
    if (edited(mask, ForeverChunkEdit::Holes))
    {
      if (native.flags.flags.high_res_holes)
      {
        auto const fine = static_cast<std::uint64_t>(native.ofsHeight)
                        | (static_cast<std::uint64_t>(native.ofsNormal) << 32);
        auto const edited_fine = TerrainHoles::apply_coarse_edits(fine, static_cast<std::uint16_t>(changed.holes));
        native.ofsHeight = static_cast<std::uint32_t>(edited_fine);
        native.ofsNormal = static_cast<std::uint32_t>(edited_fine >> 32);
      }
      else
        native.holes = (native.holes & 0xFFFF0000u) | (changed.holes & 0xFFFFu);
    }
    if (edited(mask, ForeverChunkEdit::GroundEffectMapping))
      replaceMappingCells(native, changed, affected_mapping_cells);
    if (edited(mask, ForeverChunkEdit::GroundEffectStencil))
      std::copy(std::begin(changed.doodadStencil), std::end(changed.doodadStencil), native.doodadStencil);

    auto const height = height_edits.empty() ? Bytes{} : mergeHeightBytes(native, old_parts, height_edits);
    auto const normal = edited(mask, ForeverChunkEdit::Normals) ? find(edited_parts, tag("MCNR")) : nullptr;
    auto const color = edited(mask, ForeverChunkEdit::Color) ? find(edited_parts, tag("MCCV")) : nullptr;
    auto const shadow = edited(mask, ForeverChunkEdit::Shadow) ? find(edited_parts, tag("MCSH")) : nullptr;
    if (edited(mask, ForeverChunkEdit::Normals) && !normal)
      throw std::runtime_error("Edited Forever ROOT has no normals.");

    Bytes output(sizeof(native));
    auto set_offset = [&](std::uint32_t kind, ByteView contents)
    {
      auto const offset = rootOffset(output);
      if (kind == tag("MCVT") && !native.flags.flags.high_res_holes) native.ofsHeight = offset;
      if (kind == tag("MCNR") && !native.flags.flags.high_res_holes) native.ofsNormal = offset;
      if (kind == tag("MCCV")) native.ofsMCCV = offset;
      if (kind == tag("MCSE")) native.ofsSndEmitters = offset;
      if (kind == tag("MCSH"))
      {
        native.ofsShadow = offset;
        if (shadow) native.sizeShadow = static_cast<std::uint32_t>(contents.size());
      }
      if (kind == tag("MCLV") && native.unused1) native.unused1 = offset;
      if (kind == tag("MCLQ") && native.ofsLiquid) native.ofsLiquid = offset;
      if (kind == tag("MCLY") && native.ofsLayer) native.ofsLayer = offset;
      if (kind == tag("MCAL") && native.ofsAlpha) native.ofsAlpha = offset;
      if (kind == tag("MCRF") && native.ofsRefs) native.ofsRefs = offset;
    };

    auto const append_subchunk = [&](std::uint32_t kind, Subchunk const* source, ByteView replacement)
    {
      set_offset(kind, replacement);
      if (source)
        append(output, source->wire);
      else
        appendPart(output, kind, replacement);
    };

    for (auto const& part : old_parts)
    {
      if (part.kind == tag("MCVT") && !height.empty())
        append_subchunk(part.kind, nullptr, height);
      else if (part.kind == tag("MCNR") && normal)
        append_subchunk(part.kind, nullptr, mergeNormalBytes(part.body, normal->body));
      else if (part.kind == tag("MCCV") && color)
        append_subchunk(part.kind, nullptr, mergeColorBytes(part.body, color->body));
      else if (part.kind == tag("MCSH") && shadow)
        append_subchunk(part.kind, nullptr, shadow->body);
      else if ((part.kind != tag("MCCV") || !edited(mask, ForeverChunkEdit::Color))
            && (part.kind != tag("MCSH") || !edited(mask, ForeverChunkEdit::Shadow)))
        append_subchunk(part.kind, &part, part.body);
    }
    if (normal && !find(old_parts, tag("MCNR")))
      append_subchunk(tag("MCNR"), nullptr, mergeNormalBytes({}, normal->body));
    if (edited(mask, ForeverChunkEdit::Color))
    {
      native.flags.flags.has_mccv = color != nullptr;
      if (color && !find(old_parts, tag("MCCV")))
        append_subchunk(tag("MCCV"), nullptr, mergeColorBytes({}, color->body));
      if (!color) native.ofsMCCV = 0;
    }
    if (edited(mask, ForeverChunkEdit::Shadow))
    {
      native.flags.flags.has_mcsh = shadow != nullptr;
      if (shadow && !find(old_parts, tag("MCSH")))
        append_subchunk(tag("MCSH"), nullptr, shadow->body);
      if (!shadow) native.ofsShadow = native.sizeShadow = 0;
    }
    std::memcpy(output.data(), &native, sizeof(native));
    return output;
  }

  struct TextureChunk
  {
    std::vector<ENTRY_MCLY> layers;
    ByteView alpha;
  };

  inline TextureChunk readTextures(std::vector<Subchunk> const& parts)
  {
    TextureChunk result;
    if (auto const* layers = find(parts, tag("MCLY")))
    {
      static_assert(sizeof(ENTRY_MCLY) == 16);
      if (layers->body.size() % sizeof(ENTRY_MCLY))
        throw std::runtime_error("Forever MCLY has an incomplete layer record.");
      result.layers.resize(layers->body.size() / sizeof(ENTRY_MCLY));
      if (!result.layers.empty())
        std::memcpy(result.layers.data(), layers->body.data(), layers->body.size());
    }
    if (auto const* alpha = find(parts, tag("MCAL")))
      result.alpha = alpha->body;
    return result;
  }

  inline void remapTextures(TextureChunk& edited_textures, TextureChunk const& native,
                            std::span<std::uint32_t const> texture_index_remap, std::span<std::uint32_t const> ids)
  {
    for (std::size_t i = 0; i < edited_textures.layers.size(); ++i)
    {
      auto& layer = edited_textures.layers[i];
      if (layer.textureID >= texture_index_remap.size())
        throw std::runtime_error("Edited Forever MCLY references a texture outside the path table.");
      layer.textureID = texture_index_remap[layer.textureID];
      if (!ids.empty() && i < native.layers.size())
      {
        auto const native_slot = native.layers[i].textureID;
        if (native_slot >= ids.size() || layer.textureID >= ids.size())
          throw std::runtime_error("Forever MCLY references a texture outside MDID.");
        if (ids[native_slot] == ids[layer.textureID])
          layer.textureID = native_slot;
      }
    }
  }

  using Alpha = std::array<std::uint8_t, 64 * 64>;

  inline Alpha decodeAlpha(TextureChunk const& textures, std::size_t index)
  {
    Alpha samples{};
    auto const& layer = textures.layers.at(index);
    if (!(layer.flags & FLAG_USE_ALPHA))
      return samples;

    auto end = textures.alpha.size();
    for (std::size_t next = index + 1; next < textures.layers.size(); ++next)
    {
      if (textures.layers[next].flags & FLAG_USE_ALPHA)
      {
        end = textures.layers[next].ofsAlpha;
        break;
      }
    }
    if (end > textures.alpha.size() || layer.ofsAlpha >= end)
      throw std::runtime_error("Forever alpha offsets overlap or exceed MCAL.");
    auto const wire = textures.alpha.subspan(layer.ofsAlpha, end - layer.ofsAlpha);

    if (layer.flags & FLAG_ALPHA_COMPRESSED)
    {
      std::size_t input = 0;
      std::size_t output = 0;
      while (input < wire.size() && output < samples.size())
      {
        auto const control = wire[input++];
        auto const count = static_cast<std::size_t>(control & 0x7F);
        if (!count)
          continue;
        if (count > samples.size() - output)
          throw std::runtime_error("Forever compressed alpha exceeds 4096 samples.");
        if (control & 0x80)
        {
          if (input == wire.size())
            throw std::runtime_error("Forever compressed alpha has a truncated repeated value.");
          std::fill_n(samples.begin() + output, count, wire[input++]);
        }
        else
        {
          if (count > wire.size() - input)
            throw std::runtime_error("Forever compressed alpha has truncated literal values.");
          std::copy_n(wire.begin() + input, count, samples.begin() + output);
          input += count;
        }
        output += count;
      }
      if (output != samples.size())
        throw std::runtime_error("Forever compressed alpha does not contain 4096 samples.");
    }
    else if (wire.size() == samples.size())
      std::copy(wire.begin(), wire.end(), samples.begin());
    else if (wire.size() == samples.size() / 2)
    {
      for (std::size_t i = 0; i < wire.size(); ++i)
      {
        samples[2 * i] = static_cast<std::uint8_t>((wire[i] & 0xF) * 17);
        samples[2 * i + 1] = static_cast<std::uint8_t>((wire[i] >> 4) * 17);
      }
    }
    else
      throw std::runtime_error("Forever uncompressed alpha is neither 4096 nor 2048 bytes.");
    return samples;
  }

  constexpr auto all_mapping_cells = std::numeric_limits<std::uint64_t>::max();

  inline std::uint64_t changedMappingCells(ByteView native, ByteView canonical,
                                           std::span<std::uint32_t const> texture_index_remap,
                                           std::span<std::uint32_t const> ids = {})
  {
    auto const old = readTextures(parse(native));
    auto updated = readTextures(parse(canonical, true));
    remapTextures(updated, old, texture_index_remap, ids);
    // Two-bit selectors can address the first four layers. Reordered or
    // removed slots can invalidate old selectors throughout the chunk. Adding
    // a layer at the end preserves all prior slot meanings, so only cells
    // with painted alpha need to be recomputed in that common case.
    auto const layer_count = std::min<std::size_t>(old.layers.size(), 4);
    auto const updated_count = std::min<std::size_t>(updated.layers.size(), 4);
    if (updated_count < layer_count)
      return all_mapping_cells;
    for (std::size_t layer = 0; layer < layer_count; ++layer)
      if (old.layers[layer].textureID != updated.layers[layer].textureID)
        return all_mapping_cells;

    std::uint64_t result = 0;
    for (std::size_t layer = 1; layer < updated_count; ++layer)
    {
      auto const before = layer < layer_count ? decodeAlpha(old, layer) : Alpha{};
      auto const after = decodeAlpha(updated, layer);
      for (std::size_t pixel = 0; pixel < before.size(); ++pixel)
      {
        if (before[pixel] == after[pixel])
          continue;
        auto const cell_x = (pixel % 64) / 8;
        auto const cell_y = (pixel / 64) / 8;
        result |= std::uint64_t{1} << (cell_y * 8 + cell_x);
      }
    }
    return result;
  }

  inline bool sameTextures(TextureChunk const& old, TextureChunk const& updated)
  {
    if (old.layers.size() != updated.layers.size())
      return false;
    for (std::size_t i = 0; i < old.layers.size(); ++i)
    {
      auto const& a = old.layers[i];
      auto const& b = updated.layers[i];
      if (a.textureID != b.textureID || a.effectID != b.effectID
          || ((a.flags ^ b.flags) & ~FLAG_ALPHA_COMPRESSED))
        return false;
      if (i && decodeAlpha(old, i) != decodeAlpha(updated, i))
        return false;
    }
    return true;
  }

  inline Bytes rewriteTextures(ByteView native, ByteView canonical, std::uint16_t mask,
                               std::span<std::uint32_t const> texture_index_remap, std::span<std::uint32_t const> ids = {})
  {
    if (!writesTextures(mask))
      return {native.begin(), native.end()};
    auto const old_parts = parse(native);
    auto const edited_parts = parse(canonical, true);
    auto const old = readTextures(old_parts);
    auto updated = readTextures(edited_parts);
    bool const update_layout = edited(mask, ForeverChunkEdit::Texture);
    if (!find(edited_parts, tag("MCLY")))
      throw std::runtime_error("Edited Forever TEX0 has no canonical layer table.");
    if (update_layout)
    {
      remapTextures(updated, old, texture_index_remap, ids);
      if (find(old_parts, tag("MCLY")) && sameTextures(old, updated))
        return {native.begin(), native.end()};
    }
    else
    {
      if (updated.layers.size() != old.layers.size())
        throw std::runtime_error("Forever texture metadata edit unexpectedly changed layer topology.");
      auto metadata = old.layers;
      for (std::size_t i = 0; i < metadata.size(); ++i)
      {
        if (edited(mask, ForeverChunkEdit::Effects))
          metadata[i].effectID = updated.layers[i].effectID;
        if (edited(mask, ForeverChunkEdit::TextureFlags))
        {
          constexpr auto encoding = FLAG_USE_ALPHA | FLAG_ALPHA_COMPRESSED;
          metadata[i].flags = (metadata[i].flags & encoding) | (updated.layers[i].flags & ~encoding);
        }
      }
      updated.layers = std::move(metadata);
    }

    ByteView layer_bytes{reinterpret_cast<std::uint8_t const*>(updated.layers.data()),
                         updated.layers.size() * sizeof(ENTRY_MCLY)};
    Bytes output;
    for (auto const& part : old_parts)
    {
      if (part.kind == tag("MCLY"))
        appendPart(output, part.kind, layer_bytes);
      else if (part.kind == tag("MCAL") && update_layout)
        appendPart(output, part.kind, updated.alpha);
      else
        append(output, part.wire);
    }
    if (!find(old_parts, tag("MCLY")))
      appendPart(output, tag("MCLY"), layer_bytes);
    if (update_layout && !find(old_parts, tag("MCAL")))
      if (auto const* alpha = find(edited_parts, tag("MCAL")))
        append(output, alpha->wire);
    return output;
  }
}
