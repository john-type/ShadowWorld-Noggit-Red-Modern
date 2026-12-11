// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/formats/adt/ForeverTerrainLayout.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

namespace
{
  namespace Terrain = Noggit::Formats::ADT::ForeverTerrain;
  using Edit = Noggit::Formats::ADT::ForeverChunkEdit;
  using Terrain::ByteView;
  using Terrain::Bytes;
  using Terrain::tag;

  void check(bool result, char const* message)
  {
    if (!result)
      throw std::runtime_error(message);
  }

  std::uint16_t mask(auto... fields)
  {
    return (std::uint16_t{} | ... | static_cast<std::uint16_t>(fields));
  }

  ByteView raw(auto const& item)
  {
    return {reinterpret_cast<std::uint8_t const*>(&item), sizeof(item)};
  }

  MapChunkHeader readHeader(ByteView bytes)
  {
    MapChunkHeader result{};
    std::memcpy(&result, bytes.data(), sizeof(result));
    return result;
  }

  Bytes withHeader(MapChunkHeader const& header)
  {
    auto const bytes = raw(header);
    return {bytes.begin(), bytes.end()};
  }

  ByteView rootPart(ByteView root, std::uint32_t kind)
  {
    auto const parts = Terrain::parse(root.subspan(sizeof(MapChunkHeader)));
    auto const* selected = Terrain::find(parts, kind);
    check(selected != nullptr, "Missing ROOT subchunk");
    return selected->body;
  }

  float heightAt(ByteView heights, unsigned index)
  {
    float value;
    std::memcpy(&value, heights.data() + index * sizeof(value), sizeof(value));
    return value;
  }

  void checkOffset(ByteView root, std::uint32_t offset, std::uint32_t kind)
  {
    check(offset >= sizeof(MapChunkHeader) + 8 && offset <= root.size(), "ROOT offset outside chunk");
    std::uint32_t magic = 0;
    std::memcpy(&magic, root.data() + offset - 8, 4);
    check(magic == kind, "ROOT offset does not point at the intended tag");
  }

  void rootChanges()
  {
    MapChunkHeader original{};
    original.flags.value = 0x18041;
    original.ofsHeight = 1u << 13;
    original.ofsNormal = 1u << 23;
    original.ypos = 12.f;
    original.areaid = 153;
    original.doodadMapping[1] = 0x5555;
    original.doodadStencil[2] = 0x55;
    original.ofsMCCV = 0xFFFFFFFF;
    original.ofsSndEmitters = 0xFFFFFFFF;
    auto native = withHeader(original);
    Bytes normals(448, 63);
    for (std::size_t i = 435; i < normals.size(); ++i)
      normals[i] = static_cast<std::uint8_t>(i - 400);
    Bytes colors(580, 3);
    for (std::size_t i = 3; i < colors.size(); i += 4)
      colors[i] = static_cast<std::uint8_t>(i / 4 + 42);
    Terrain::appendPart(native, tag("MCVT"), Bytes(580, 12));
    Terrain::appendPart(native, tag("MCCV"), colors);
    Terrain::appendPart(native, tag("MCNR"), normals);
    Terrain::appendPart(native, tag("MZZZ"), Bytes{4, 5, 6});
    Terrain::appendPart(native, tag("MCSH"), Bytes(512, 0));
    Terrain::appendPart(native, tag("MCSE"), {});

    auto updated = original;
    updated.flags.value = 0x2;
    updated.ypos = 19.f;
    updated.areaid = 85;
    updated.doodadMapping[1] = 0xAAAA;
    updated.doodadStencil[2] = 0xAA;
    auto canonical = withHeader(updated);
    Terrain::appendPart(canonical, tag("MCVT"), Bytes(580, 90));
    Terrain::appendPart(canonical, tag("MCCV"), Bytes(580, 42));
    Terrain::appendPart(canonical, tag("MCNR"), Bytes(435, 99));
    Terrain::append(canonical, Bytes(13, 0));
    Terrain::appendPart(canonical, tag("MCSE"), Bytes(28, 45));

    check(Terrain::rewriteRoot(native, canonical, 0, 0) == native, "No-edit ROOT is not byte-identical");
    std::array const targets{Noggit::Formats::ADT::ForeverHeightEdit{0, 12.f, 19.f}};
    auto const heights = Terrain::rewriteRoot(native, canonical, mask(Edit::Height), 0, targets);
    auto const updated_heights = rootPart(heights, tag("MCVT"));
    check(heightAt(updated_heights, 0) == 7.f && readHeader(heights).ypos == original.ypos
          && std::ranges::equal(updated_heights.subspan(4), rootPart(native, tag("MCVT")).subspan(4)),
          "Height edit did not retain the original base and untouched offsets");
    check(std::ranges::equal(rootPart(heights, tag("MCNR")), normals), "Unedited normals changed");
    check(std::ranges::equal(rootPart(heights, tag("MCCV")), colors), "Unedited MCCV changed");
    float const tiny = std::nextafter(12.f, 13.f);
    std::array const tiny_target{Noggit::Formats::ADT::ForeverHeightEdit{0, 12.f, tiny}};
    auto const tiny_edit = Terrain::rewriteRoot(native, canonical, mask(Edit::Height), 0, tiny_target);
    check(readHeader(tiny_edit).ypos + heightAt(rootPart(tiny_edit, tag("MCVT")), 0) == tiny,
          "An intentional one-ULP height change was not serialized exactly.");

    std::array const stale_target{Noggit::Formats::ADT::ForeverHeightEdit{0, 13.f, 19.f}};
    bool stale_refused = false;
    try { (void)Terrain::rewriteRoot(native, canonical, mask(Edit::Height), 0, stale_target); }
    catch (std::runtime_error const& error)
    {
      stale_refused = std::string_view(error.what()).find("stale Forever height edit") != std::string_view::npos;
    }
    check(stale_refused, "A stale edit baseline could overwrite current native data.");

    auto const output = Terrain::rewriteRoot(native, canonical,
      mask(Edit::Normals, Edit::Color, Edit::Shadow, Edit::Flags, Edit::GroundEffectMapping),
      std::uint64_t{1} << 11);
    auto const header = readHeader(output);
    check(header.flags.value == 0x18042 && header.areaid == original.areaid && header.ypos == original.ypos,
          "ROOT changed unrelated flags, area ID, or base height");
    check(header.ofsHeight == original.ofsHeight && header.ofsNormal == original.ofsNormal,
          "Offsets overwrote high-resolution holes");
    check(header.doodadMapping[1] == 0x5595 && header.doodadStencil[2] == 0x55,
          "Selective mapping changed another selector or stencil cell");
    auto const output_normals = rootPart(output, tag("MCNR"));
    check(output_normals.size() == 448 && output_normals[434] == 99
          && std::ranges::equal(output_normals.last(13), ByteView{normals}.last(13)),
          "Edited normal samples lost the native MCNR tail");
    auto const output_colors = rootPart(output, tag("MCCV"));
    for (std::size_t i = 0; i < colors.size(); ++i)
      check(output_colors[i] == (i % 4 == 3 ? colors[i] : 42), "Color edit did not merge exact BGRA");
    check(std::ranges::equal(rootPart(output, tag("MZZZ")), Bytes{4, 5, 6}), "Unknown ROOT data changed");
    check(rootPart(output, tag("MCSE")).empty(), "Unedited native sound data was replaced");
    checkOffset(output, header.ofsMCCV, tag("MCCV"));
    checkOffset(output, header.ofsSndEmitters, tag("MCSE"));
    check(header.ofsShadow == 0 && header.sizeShadow == 0, "Removed shadow has a stale location");

    auto const stencil = readHeader(Terrain::rewriteRoot(native, canonical, mask(Edit::GroundEffectStencil), 0));
    check(stencil.doodadMapping[1] == 0x5555 && stencil.doodadStencil[2] == 0xAA,
          "Ground-effect exclusion changed selectors");
  }

  void exactHeightRebase()
  {
    MapChunkHeader original{};
    original.ypos = 12.f;
    auto native = withHeader(original);
    std::array<float, 145> relative{};
    relative[1] = -12.f;
    relative[2] = -14.f;
    relative[3] = 5.25f;
    Terrain::appendPart(native, tag("MCVT"), raw(relative));
    Terrain::appendPart(native, tag("MCSE"), {});
    auto const canonical = withHeader(original);
    std::array const targets{Noggit::Formats::ADT::ForeverHeightEdit{0, 12.f, 1.e-8f}};
    auto const updated = Terrain::rewriteRoot(native, canonical, mask(Edit::Height), 0, targets);
    auto const base = readHeader(updated).ypos;
    auto const heights = rootPart(updated, tag("MCVT"));
    check(base == 0.f && base + heightAt(heights, 0) == targets[0].after,
          "An exact target that did not fit the original base was rounded or lost.");
    for (unsigned i = 1; i < relative.size(); ++i)
      check(std::bit_cast<std::uint32_t>(base + heightAt(heights, i))
         == std::bit_cast<std::uint32_t>(original.ypos + relative[i]),
            "Rebasing moved an untouched absolute height.");

    Terrain::appendPart(native, tag("MZZZ"), Bytes{1});
    bool refused = false;
    try { (void)Terrain::rewriteRoot(native, canonical, mask(Edit::Height), 0, targets); }
    catch (std::runtime_error const& error)
    {
      refused = std::string_view(error.what()).find("cannot be safely rebased") != std::string_view::npos;
    }
    check(refused, "An unverified native payload was accepted for a height base change.");
  }

  Bytes makeTextures(auto const& layers, ByteView alpha, bool unknown = false)
  {
    Bytes output;
    Terrain::appendPart(output, tag("MCLY"), raw(layers));
    if (unknown)
      Terrain::appendPart(output, tag("MTXX"), Bytes{4, 3, 2, 1});
    Terrain::appendPart(output, tag("MCAL"), alpha);
    return output;
  }

  void textureChanges()
  {
    std::array const original_layers{ENTRY_MCLY{6,0,0,1147}, ENTRY_MCLY{4,0x300,0,1148}};
    std::array edited_layers{ENTRY_MCLY{0,0,0,1147}, ENTRY_MCLY{1,0x100,0,1148}};
    std::array<std::uint32_t, 2> const slots{6, 2};
    std::array<std::uint32_t, 7> const ids{1, 2, 3, 4, 3, 5, 6};
    Bytes compressed;
    for (unsigned remaining = 4096; remaining;)
    {
      auto const count = std::min(remaining, 127u);
      compressed.insert(compressed.end(), {static_cast<std::uint8_t>(0x80 | count), 40});
      remaining -= count;
    }
    auto const native = makeTextures(original_layers, compressed, true);
    Bytes alpha(4096, 40);
    auto canonical = makeTextures(edited_layers, alpha);

    check(Terrain::rewriteTextures(native, canonical, 0, slots) == native, "Untouched TEX0 lost bytes");
    check(Terrain::rewriteTextures(native, canonical, mask(Edit::Texture), slots, ids) == native,
          "A semantic no-op reencoded alpha or dropped a duplicate MDID slot");
    check(Terrain::changedMappingCells(native, canonical, slots, ids) == 0, "Alpha encoding changed mapping cells");
    alpha[19 * 64 + 33] = 60;
    canonical = makeTextures(edited_layers, alpha);
    check(Terrain::changedMappingCells(native, canonical, slots, ids) == (std::uint64_t{1} << 20),
          "Alpha edit crossed its ground-effect selector cell");
    auto const output = Terrain::rewriteTextures(native, canonical, mask(Edit::Texture), slots, ids);
    auto const output_parts = Terrain::parse(output);
    auto const state = Terrain::readTextures(output_parts);
    check(state.layers[0].textureID == 6 && state.layers[1].textureID == 4,
          "Edited layer paths were not assigned to native MDID indices");
    check(std::ranges::equal(state.alpha, alpha), "Texture edit did not write alpha");
    check(std::ranges::equal(Terrain::find(output_parts, tag("MTXX"))->body, Bytes{4,3,2,1}),
          "Unowned TEX0 data did not survive rewriting");

    auto const appended_layers = std::array{edited_layers[0], edited_layers[1], ENTRY_MCLY{2,0x100,4096,0}};
    std::array<std::uint32_t, 3> const appended_slots{6, 2, 3};
    Bytes appended_alpha(8192, 0);
    std::fill_n(appended_alpha.begin(), 4096, 40);
    appended_alpha[4096 + 61 * 64 + 59] = 7;
    auto const appended = makeTextures(appended_layers, appended_alpha);
    check(Terrain::changedMappingCells(native, appended, appended_slots, ids) == (std::uint64_t{1} << 63),
          "Sparse addition to a stable layer stack recalculated untouched selectors");

    edited_layers[0].effectID = 1146;
    edited_layers[1].flags |= FLAG_GLOW;
    canonical = makeTextures(edited_layers, alpha);
    auto const effects = Terrain::rewriteTextures(native, canonical, mask(Edit::Effects), {});
    auto const effect_state = Terrain::readTextures(Terrain::parse(effects));
    check(effect_state.layers[0].effectID == 1146 && effect_state.layers[1].flags == 0x300
          && std::ranges::equal(effect_state.alpha, compressed), "Effects-only edit changed unrelated data");
    auto const flags = Terrain::rewriteTextures(native, canonical, mask(Edit::TextureFlags), {});
    auto const flag_state = Terrain::readTextures(Terrain::parse(flags));
    check(flag_state.layers[0].effectID == 1147 && flag_state.layers[1].flags == (0x300 | FLAG_GLOW)
          && std::ranges::equal(flag_state.alpha, compressed), "Flags-only edit changed unrelated data");
  }

  Bytes read(std::filesystem::path const& path)
  {
    std::ifstream file(path, std::ios::binary);
    check(static_cast<bool>(file), "Could not open exact local fixture");
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
  }

  void nativeFixture(std::filesystem::path const& directory)
  {
    auto const root = read(directory / "azeroth_31_28.adt");
    auto const textures = read(directory / "azeroth_31_28_tex0.adt");
    unsigned roots = 0;
    unsigned tex0s = 0;
    for (auto const& chunk : Terrain::parse(root))
    {
      if (chunk.kind != tag("MCNK"))
        continue;
      auto canonical = withHeader(readHeader(chunk.body));
      auto const normals = rootPart(chunk.body, tag("MCNR"));
      auto const colors = rootPart(chunk.body, tag("MCCV"));
      auto const stock_heights = rootPart(chunk.body, tag("MCVT"));
      Terrain::appendPart(canonical, tag("MCNR"), normals.first(435));
      Terrain::append(canonical, Bytes(13, 0));
      auto new_colors = Bytes(colors.begin(), colors.end());
      new_colors[0] ^= std::uint8_t{1};
      new_colors[3] = 0;
      Terrain::appendPart(canonical, tag("MCCV"), new_colors);
      auto const before = readHeader(chunk.body).ypos + heightAt(stock_heights, 2);
      std::array const targets{Noggit::Formats::ADT::ForeverHeightEdit{2, before, before + 0.5f}};
      auto const output = Terrain::rewriteRoot(chunk.body, canonical, mask(Edit::Height, Edit::Normals, Edit::Color), 0, targets);
      check(chunk.body.size() == output.size() && std::ranges::equal(rootPart(output, tag("MCNR")), normals),
            "Exact-reference MCNR tail or ROOT chunk size changed");
      checkOffset(output, readHeader(output).ofsSndEmitters, tag("MCSE"));
      check(rootPart(output, tag("MCCV"))[0] == new_colors[0] && rootPart(output, tag("MCCV"))[3] == colors[3],
            "Exact-reference MCCV edit lost native alpha");
      ++roots;
    }
    std::array<std::uint32_t, 7> const slots{0,1,2,3,4,5,6};
    for (auto const& chunk : Terrain::parse(textures))
    {
      if (chunk.kind != tag("MCNK"))
        continue;
      auto const native = Terrain::readTextures(Terrain::parse(chunk.body));
      for (std::size_t i = 1; i < native.layers.size(); ++i)
        static_cast<void>(Terrain::decodeAlpha(native, i));
      check(Terrain::changedMappingCells(chunk.body, chunk.body, slots) == 0,
            "Identical exact-reference textures yielded changed selectors");
      check(std::ranges::equal(Terrain::rewriteTextures(chunk.body, chunk.body, mask(Edit::Texture), slots), chunk.body),
            "Exact-reference texture no-op changed wire bytes");
      ++tex0s;
    }
    check(roots == 256 && tex0s == 256, "Wrong exact-reference MCNK count");
    std::cout << "Verified all 256 ROOT and TEX0 chunks against the exact reference.\n";
  }
}

int main(int argc, char** argv)
{
  rootChanges();
  exactHeightRebase();
  textureChanges();
  if (argc == 2)
    nativeFixture(argv[1]);
}
