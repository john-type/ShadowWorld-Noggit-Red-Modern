// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "ForeverWetFixtures.hpp"

namespace
{
  namespace Terrain = ForeverTerrain;
  using Terrain::ByteView;
  using Edit = ForeverChunkEdit;

  void check(bool condition, char const* message)
  {
    if (!condition)
      throw std::runtime_error(message);
  }

  bool saveNative(ShadowlandsADTBackingStore const& backing, Bytes const& canonical,
                  ForeverSaveOptions const& options)
  {
    return ShadowlandsADTCodec::saveFromLegacy(backing, canonical, nullptr, derived_save_policy::rebuild, &options);
  }

  std::uint16_t editMask(auto... edits)
  {
    return (std::uint16_t{} | ... | static_cast<std::uint16_t>(edits));
  }

  ByteView raw(auto const& object)
  {
    return {reinterpret_cast<std::uint8_t const*>(&object), sizeof(object)};
  }

  Bytes unpacked(std::filesystem::path const& path)
  {
    std::ifstream file(path, std::ios::binary);
    if (!file)
      throw std::runtime_error("Cannot open exact fixture: " + path.string());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  }

  ShadowlandsADTBackingStore nativeFixture(std::filesystem::path const& fixture,
                                           std::string const& root_name = "azeroth_31_28.adt")
  {
    ShadowlandsADTBackingStore backing;
    backing.source = ShadowlandsADTCodec::makeSource(root_name);
    if (!fixture.empty())
    {
      for (std::size_t i = 0; i < backing.parts.size(); ++i)
        backing.parts[i] = {true, unpacked(fixture / backing.source.paths[i])};
      return backing;
    }

    const std::uint32_t version = 18;
    const std::array<std::uint32_t, 2> textures{1001, 1002};
    const std::array<ENTRY_MCLY, 2> layers{ENTRY_MCLY{0, 0, 0, 11},
                                         ENTRY_MCLY{1, FLAG_USE_ALPHA, 0, 22}};
    Bytes& root = backing.part(ShadowlandsADTPart::Root).bytes;
    Bytes& tex0 = backing.part(ShadowlandsADTPart::Tex0).bytes;
    Terrain::appendPart(root, Terrain::tag("MVER"), raw(version));
    Terrain::appendPart(root, Terrain::tag("MHDR"), Bytes(64));
    Terrain::appendPart(tex0, Terrain::tag("MVER"), raw(version));
    Terrain::appendPart(tex0, Terrain::tag("MDID"), raw(textures));
    Bytes texture_cell;
    Terrain::appendPart(texture_cell, Terrain::tag("MCLY"), raw(layers));
    Terrain::appendPart(texture_cell, Terrain::tag("MCAL"), Bytes(4096, 8));
    for (unsigned i = 0; i < 256; ++i)
    {
      MapChunkHeader header{};
      header.flags.value = 0x10000;
      header.ix = i % 16;
      header.iy = i / 16;
      header.ofsSndEmitters = 724;
      Bytes root_cell;
      Terrain::append(root_cell, raw(header));
      Terrain::appendPart(root_cell, Terrain::tag("MCVT"), Bytes(580));
      Terrain::appendPart(root_cell, Terrain::tag("MCSE"), {});
      Terrain::appendPart(root, Terrain::tag("MCNK"), root_cell);
      Terrain::appendPart(tex0, Terrain::tag("MCNK"), texture_cell);
    }
    return backing;
  }

  std::vector<ByteView> mcnks(Bytes const& bytes)
  {
    std::vector<ByteView> result;
    for (auto const& part : Terrain::parse(bytes))
      if (part.kind == Terrain::tag("MCNK"))
        result.push_back(part.body);
    check(result.size() == 256, "Missing fixture MCNK rows");
    return result;
  }

  Bytes canonicalEdit(ShadowlandsADTBackingStore const& backing, std::size_t selected,
                      bool alpha_change, bool effect_change)
  {
    auto const& native_root = backing.part(ShadowlandsADTPart::Root).bytes;
    auto const& native_tex = backing.part(ShadowlandsADTPart::Tex0).bytes;
    auto const root = mcnks(native_root);
    auto const tex0 = mcnks(native_tex);
    auto const tables = Terrain::parse(native_tex);
    auto const* mdid = Terrain::find(tables, Terrain::tag("MDID"));
    check(mdid != nullptr, "No native texture IDs in fixture");
    Bytes paths;
    for (std::size_t offset = 0; offset < mdid->body.size(); offset += 4)
    {
      std::uint32_t id;
      std::memcpy(&id, mdid->body.data() + offset, sizeof(id));
      auto const path = std::to_string(id);
      paths.insert(paths.end(), path.begin(), path.end());
      paths.push_back(0);
    }

    Bytes canonical;
    Terrain::appendPart(canonical, Terrain::tag("MTEX"), paths);
    for (std::size_t i = 0; i < root.size(); ++i)
    {
      MapChunkHeader header{};
      std::memcpy(&header, root[i].data(), sizeof(header));
      if (i == selected && alpha_change)
        header.doodadMapping[0] ^= 0xf; // Only the first cell's alpha pixels change.

      Bytes cell;
      Terrain::append(cell, raw(header));
      if (i == selected && (alpha_change || effect_change))
      {
        auto native = Terrain::readTextures(Terrain::parse(tex0[i]));
        check(native.layers.size() > 1 && (native.layers[1].flags & FLAG_USE_ALPHA),
              "Fixture texture chunk has no editable alpha layer");
        Bytes alpha;
        for (std::size_t layer = 1; layer < native.layers.size(); ++layer)
        {
          if (!(native.layers[layer].flags & FLAG_USE_ALPHA))
            continue;
          auto samples = Terrain::decodeAlpha(native, layer);
          if (layer == 1 && alpha_change)
            samples[0] ^= 1;
          native.layers[layer].flags &= ~FLAG_ALPHA_COMPRESSED;
          native.layers[layer].ofsAlpha = static_cast<std::uint32_t>(alpha.size());
          Terrain::append(alpha, samples);
        }
        if (effect_change)
          native.layers.front().effectID ^= 1;
        auto const* entries = reinterpret_cast<std::uint8_t const*>(native.layers.data());
        Terrain::appendPart(cell, Terrain::tag("MCLY"), {entries, native.layers.size() * sizeof(ENTRY_MCLY)});
        Terrain::appendPart(cell, Terrain::tag("MCAL"), alpha);
      }
      Terrain::appendPart(canonical, Terrain::tag("MCNK"), cell);
    }
    return canonical;
  }

  struct HeightBrush
  {
    float x, y, radius; // Terrain cells, including the half-grid center samples.
    float delta;      // Yards at the center of the stroke.
  };

  struct HeightFixtureEdit
  {
    Bytes canonical;
    Bytes expected_root;
    ForeverChunkEdits chunks{};
    ForeverHeightEdits heights;
    unsigned changed_samples = 0;

    void applyTo(ForeverSaveOptions& options) const
    {
      options.chunks = chunks;
      options.heights = heights;
    }
  };

  HeightFixtureEdit canonicalHeightEdit(Bytes const& original_root, auto target_at)
  {
    HeightFixtureEdit edit;
    edit.expected_root = original_root;
    auto const cells = mcnks(original_root);
    for (unsigned ordinal = 0; ordinal < cells.size(); ++ordinal)
    {
      auto const& cell = cells[ordinal];
      MapChunkHeader header{};
      std::memcpy(&header, cell.data(), sizeof(header));
      auto const parts = Terrain::parse(cell.subspan(sizeof(header)));
      auto const* heights = Terrain::find(parts, Terrain::tag("MCVT"));
      std::array<float, 145> vertices;
      check(heights && heights->body.size() == sizeof(vertices), "Missing native fixture heights");
      auto const offset = heights->body.data() - original_root.data();
      auto* output = edit.expected_root.data() + offset;
      for (unsigned row = 0, index = 0; row < 17; ++row)
        for (unsigned column = 0; column < (row % 2 ? 8 : 9); ++column, ++index)
        {
          float relative;
          std::memcpy(&relative, heights->body.data() + index * sizeof(float), sizeof(relative));
          auto const before = header.ypos + relative;
          auto const x = header.ix * 8 + column + 0.5f * (row % 2);
          auto const y = header.iy * 8 + 0.5f * row;
          vertices[index] = target_at(ordinal, index, x, y, before);
          if (vertices[index] == before)
            continue;
          edit.heights[ordinal].push_back({index, before, vertices[index]});
          auto const native_offset = vertices[index] - header.ypos;
          std::memcpy(output + index * sizeof(float), &native_offset, sizeof(native_offset));
          edit.chunks[ordinal] = editMask(Edit::Height);
          ++edit.changed_samples;
        }
      // The actual legacy MapChunk serializer bases every relative sample on
      // current vertex zero. Its data can round trip to a different float.
      header.ypos = vertices.front();
      for (auto& z : vertices) z -= header.ypos;
      Bytes canonical_cell;
      Terrain::append(canonical_cell, raw(header));
      if (edit.chunks[ordinal])
        Terrain::appendPart(canonical_cell, Terrain::tag("MCVT"), raw(vertices));
      Terrain::appendPart(edit.canonical, Terrain::tag("MCNK"), canonical_cell);
    }
    return edit;
  }

  HeightFixtureEdit canonicalBrushEdit(Bytes const& original_root, HeightBrush brush)
  {
    auto edit = canonicalHeightEdit(original_root, [brush](unsigned, unsigned, float x, float y, float before) {
      auto const dx = x - brush.x;
      auto const dy = y - brush.y;
      auto const falloff = 1.f - std::sqrt(dx * dx + dy * dy) / brush.radius;
      return before + brush.delta * std::max(0.f, falloff);
    });
    check(edit.changed_samples > 1, "The terrain brush did not cover multiple native vertices");
    return edit;
  }

  HeightFixtureEdit canonicalSingleHeightEdit(Bytes const& original_root, unsigned chunk, unsigned sample,
                                              float delta)
  {
    auto edit = canonicalHeightEdit(original_root, [=](unsigned ordinal, unsigned index, float, float, float before) {
      return ordinal == chunk && index == sample ? before + delta : before;
    });
    check(edit.changed_samples == 1, "Expected one intentional height sample change");
    return edit;
  }

  struct HeightSamples
  {
    float base;
    ByteView bytes;

    float relative(unsigned sample) const
    {
      float value;
      std::memcpy(&value, bytes.data() + sample * sizeof(float), sizeof(value));
      return value;
    }
    float absolute(unsigned sample) const { return base + relative(sample); }
  };

  HeightSamples heightSamples(ByteView cell)
  {
    float base;
    std::memcpy(&base, cell.data() + offsetof(MapChunkHeader, ypos), sizeof(base));
    auto const parts = Terrain::parse(cell.subspan(sizeof(MapChunkHeader)));
    auto const* heights = Terrain::find(parts, Terrain::tag("MCVT"));
    check(heights && heights->body.size() == 145 * sizeof(float), "Missing persisted height samples");
    return {base, heights->body};
  }

  bool sameHeightBits(float a, float b)
  {
    return std::memcmp(&a, &b, sizeof(a)) == 0;
  }

  void checkSavedHeights(Bytes const& original, Bytes const& result, ForeverHeightEdits const& edits)
  {
    auto const old_cells = mcnks(original);
    auto const new_cells = mcnks(result);
    auto restored = result;
    for (unsigned chunk = 0; chunk < old_cells.size(); ++chunk)
    {
      if (edits[chunk].empty()) continue;
      auto const old = heightSamples(old_cells[chunk]);
      auto const saved = heightSamples(new_cells[chunk]);
      auto const same_base = sameHeightBits(old.base, saved.base);
      for (unsigned vertex = 0; vertex < 145; ++vertex)
      {
        auto const intent = std::ranges::find(edits[chunk], vertex, &ForeverHeightEdit::vertex);
        if (intent != edits[chunk].end())
          check(sameHeightBits(saved.absolute(vertex), intent->after), "The authored height was not saved exactly");
        else
          check(sameHeightBits(saved.absolute(vertex), old.absolute(vertex))
                  && (!same_base || sameHeightBits(saved.relative(vertex), old.relative(vertex))),
                "A terrain sample outside the edit changed");
      }
      auto const sample_offset = saved.bytes.data() - result.data();
      auto const base_offset = new_cells[chunk].data() - result.data() + offsetof(MapChunkHeader, ypos);
      std::copy(old.bytes.begin(), old.bytes.end(), restored.begin() + sample_offset);
      std::memcpy(restored.data() + base_offset, &old.base, sizeof(old.base));
    }
    check(restored == original, "A height edit changed other ROOT bytes, including possible native liquid");
  }

  void checkExactHeightEncoding(Bytes const& original_root, std::string_view tile)
  {
    auto const cells = mcnks(original_root);
    if (tile == "32_26")
    {
      constexpr unsigned chunk = 4 * 16 + 7;
      constexpr unsigned shore_vertex = 25; // Shared by protected cells (63,32) and (64,32).
      auto const original = heightSamples(cells[chunk]);
      auto const edit = canonicalSingleHeightEdit(original_root, chunk, 0, 0.33f);
      auto const canonical = mcnks(edit.canonical)[chunk];
      auto const rebased = heightSamples(canonical);
      check(!sameHeightBits(rebased.base, original.base)
            && !sameHeightBits(rebased.absolute(shore_vertex), original.absolute(shore_vertex)),
            "The stock fixture no longer exposes legacy rebase rounding at the shoreline");

      auto const native = Terrain::rewriteRoot(cells[chunk], canonical, editMask(Edit::Height),
                                                Terrain::all_mapping_cells, edit.heights[chunk]);
      check(std::ranges::equal(native, mcnks(edit.expected_root)[chunk]),
            "Persisting vertex zero did not preserve the base and exact untouched samples");

      constexpr unsigned ulp_vertex = 1;
      auto const before = original.absolute(ulp_vertex);
      auto const next = std::nextafter(before, std::numeric_limits<float>::infinity());
      auto const tiny = canonicalSingleHeightEdit(original_root, chunk, ulp_vertex, next - before);
      auto const updated = Terrain::rewriteRoot(cells[chunk], mcnks(tiny.canonical)[chunk], editMask(Edit::Height),
                                                Terrain::all_mapping_cells, tiny.heights[chunk]);
      check(std::ranges::equal(updated, mcnks(tiny.expected_root)[chunk])
            && sameHeightBits(heightSamples(updated).absolute(ulp_vertex), next),
            "A genuine one-ULP edit was lost or changed unrelated samples");
    }
    if (tile == "31_26")
    {
      constexpr unsigned chunk = 6 * 16 + 7;
      constexpr float target = 0.18188782036304474f;
      auto const original = heightSamples(cells[chunk]);
      auto const edit = canonicalHeightEdit(original_root, [](unsigned ordinal, unsigned index, float, float, float before) {
        return ordinal == chunk && index == 0 ? target : before;
      });
      check(edit.changed_samples == 1, "Expected one deliberately unrepresentable fixed-base target");
      auto const rounded = target - original.base;
      check(original.base + rounded != target
            && original.base + std::nextafter(rounded, -std::numeric_limits<float>::infinity()) != target
            && original.base + std::nextafter(rounded, std::numeric_limits<float>::infinity()) != target,
            "The stock fallback fixture now has a native-base representation");
      auto const updated = Terrain::rewriteRoot(cells[chunk], mcnks(edit.canonical)[chunk], editMask(Edit::Height),
                                                Terrain::all_mapping_cells, edit.heights[chunk]);
      auto const saved = heightSamples(updated);
      check(sameHeightBits(saved.absolute(0), target) && sameHeightBits(saved.base, -0.0f),
            "The verified base fallback did not encode the exact authored target");
      for (unsigned sample = 1; sample < 145; ++sample)
        check(sameHeightBits(saved.absolute(sample), original.absolute(sample)),
              "Changing the fallback base changed the decoded height of an untouched sample");
    }
  }

  void checkChangedOnly(Bytes const& before, Bytes const& after, std::size_t expected)
  {
    auto const old = mcnks(before);
    auto const next = mcnks(after);
    for (std::size_t i = 0; i < old.size(); ++i)
      check(std::equal(old[i].begin(), old[i].end(), next[i].begin(), next[i].end()) == (i != expected),
            "Native exporter changed the wrong chunk(s)");
  }

  bool hasM2(Bytes const& part, std::uint32_t table, std::uint32_t uid)
  {
    auto const chunks = parse_chunks(part, "fixture object part");
    auto const* entries = find_chunk(chunks, table);
    check(entries != nullptr, "Missing native M2 placement table");
    auto const models = placement_records<ENTRY_MDDF>(part, *entries, "fixture M2 placements");
    return std::any_of(models.begin(), models.end(), [uid](auto const& model) { return model.uniqueID == uid; });
  }

  void checkObjectOnlySave(ShadowlandsADTBackingStore const& backing)
  {
    constexpr auto uid = 65746653u;
    constexpr auto primary_tag = Terrain::tag("MDDF");
    constexpr auto lod_tag = Terrain::tag("MLDD");
    auto const& original_obj0 = backing.part(ShadowlandsADTPart::Obj0).bytes;
    auto const& original_obj1 = backing.part(ShadowlandsADTPart::Obj1).bytes;
    check(hasM2(original_obj0, primary_tag, uid) && hasM2(original_obj1, lod_tag, uid), "Missing stock collision-only M2");

    Bytes canonical;
    auto const& root = backing.part(ShadowlandsADTPart::Root).bytes;
    for (auto cell : mcnks(root))
    {
      MapChunkHeader header{};
      std::memcpy(&header, cell.data(), sizeof(header));
      header.nDoodadRefs = header.nMapObjRefs = 0;
      Bytes contents;
      Terrain::append(contents, raw(header));
      Terrain::appendPart(contents, Terrain::tag("MCRF"), {});
      Terrain::appendPart(canonical, Terrain::tag("MCNK"), contents);
    }
    ForeverSaveOptions options;
    options.object_uids.insert(uid);
    check(!saveNative(backing, canonical, options) && published.size() == 2
          && published[0].first == backing.source.paths[part_index(ShadowlandsADTPart::Obj0)]
          && published[1].first == backing.source.paths[part_index(ShadowlandsADTPart::Obj1)],
          "Object-only edit staged unrelated terrain/texture/horizon data");
    check(!hasM2(published[0].second, primary_tag, uid) && !hasM2(published[1].second, lod_tag, uid),
          "The deleted UID survives in a native placement table");
  }

  std::string expectFailure(ShadowlandsADTBackingStore const& backing, Bytes const& canonical,
                            ForeverSaveOptions const& options, std::string const& expected)
  {
    published.clear();
    try
    {
      saveNative(backing, canonical, options);
    }
    catch (std::runtime_error const& error)
    {
      check(std::string(error.what()).find(expected) != std::string::npos, error.what());
      check(published.empty(), "A failed validation published files");
      return error.what();
    }
    throw std::runtime_error("Expected the save to reject: " + expected);
  }

  void checkBatch(ShadowlandsADTBackingStore const& backing, Bytes const& texture_edit,
                  ForeverSaveOptions options)
  {
    auto const immediate_files = published;
    published.clear();
    ForeverSaveBatch batch;
    options.batch = &batch;
    for (unsigned repeat = 0; repeat < 2; ++repeat)
    {
      check(!saveNative(backing, texture_edit, options) && published.empty(),
            "Validation published part of a deferred save batch");
      check(batch.files == immediate_files, "Deferred save wrote duplicate or different parts");
    }

    auto const height_edit = canonicalSingleHeightEdit(backing.part(ShadowlandsADTPart::Root).bytes, 136, 0, 1.f);
    height_edit.applyTo(options);
    expectFailure(backing, height_edit.canonical, options, "requires native LOD and WDL sources");
    check(batch.files == immediate_files, "A failed tile modified other deferred files");
    ShadowlandsADTCodec::commitForeverSaveBatch(batch);
    check(published == immediate_files, "Batch commit changed the validated file set");
  }

  void checkNativeSave(ShadowlandsADTBackingStore backing, bool exact)
  {
    constexpr auto root_part = ShadowlandsADTPart::Root;
    constexpr auto tex_part = ShadowlandsADTPart::Tex0;
    auto const original_root = backing.part(root_part).bytes;
    auto const original_tex = backing.part(tex_part).bytes;
    ForeverSaveOptions options;
    check(!saveNative(backing, {}, options) && published.empty(),
          "No-edit save staged content");
    if (exact)
      checkObjectOnlySave(backing);

    options.chunks[0] = editMask(Edit::Texture, Edit::GroundEffectMapping);
    auto const texture_edit = canonicalEdit(backing, 0, true, false);
    check(!saveNative(backing, texture_edit, options) && published.size() == 2,
          "Texture and selector edit staged unrelated files");
    check(published[0].first == backing.source.paths[part_index(root_part)]
          && published[1].first == backing.source.paths[part_index(tex_part)],
          "Expected only ROOT and TEX0 staged for a texture/selector edit");
    checkChangedOnly(original_root, published[0].second, 0);
    checkChangedOnly(original_tex, published[1].second, 0);
    auto const saved_root = mcnks(published[0].second).front();
    auto const before_root = mcnks(original_root).front();
    MapChunkHeader first{}, changed{};
    std::memcpy(&first, before_root.data(), sizeof(first));
    std::memcpy(&changed, saved_root.data(), sizeof(changed));
    check((first.doodadMapping[0] ^ changed.doodadMapping[0]) == 3,
          "Texture edit changed an unaffected ground-effect cell");
    checkBatch(backing, texture_edit, options);

    backing.part(root_part).bytes = published[0].second;
    backing.part(tex_part).bytes = published[1].second;
    check(!saveNative(backing, texture_edit, options) && published.empty(),
          "Repeat save emitted already accepted content");
    options.chunks[0] = editMask(Edit::Effects);
    auto const effect_edit = canonicalEdit(backing, 0, false, true);
    check(!saveNative(backing, effect_edit, options) && published.size() == 1
          && published[0].first == backing.source.paths[part_index(tex_part)],
          "Ground-effect metadata edit staged unrelated files");
    checkChangedOnly(backing.part(tex_part).bytes, published.front().second, 0);

    constexpr std::size_t height_cell = 136;
    auto const height_edit = canonicalSingleHeightEdit(backing.part(root_part).bytes, height_cell, 0, 1.f);
    height_edit.applyTo(options);
    expectFailure(backing, height_edit.canonical, options, "requires native LOD and WDL sources");
    if (!exact) return;

    options.prepare_horizon = [](auto const&, auto const&, bool, bool) -> ForeverSaveOptions::HorizonFiles
    {
      throw std::runtime_error("Fixture horizon unavailable");
    };
    expectFailure(backing, height_edit.canonical, options, "Fixture horizon unavailable");
    options.prepare_horizon = [&](auto const& old, auto const& updated, bool heights, bool holes)
      -> ForeverSaveOptions::HorizonFiles
    {
      check(old == backing.part(root_part).bytes && old != updated && heights && !holes,
            "Incorrect inputs passed to the horizon writer");
      return {{"azeroth.wdl", {18}}};
    };
    check(saveNative(backing, height_edit.canonical, options) && published.size() == 3
          && published[0].first == "azeroth.wdl"
          && published[1].first == backing.source.paths[part_index(root_part)]
          && published[2].first == backing.source.paths[part_index(ShadowlandsADTPart::Lod)],
          "Height edit did not stage exactly the horizon, ROOT and terrain LOD");
    checkChangedOnly(backing.part(root_part).bytes, published[1].second, height_cell);
  }

  Bytes nonTerrainLod(Bytes const& bytes)
  {
    Bytes result;
    for (auto const& part : Terrain::parse(bytes))
    {
      if (part.kind == Terrain::tag("MLVH") || part.kind == Terrain::tag("MLSI")
          || part.kind == Terrain::tag("MLND") || part.kind == Terrain::tag("MLVI")
          || part.kind == Terrain::tag("MLLL"))
        continue;
      auto const first = result.size();
      Terrain::append(result, part.wire);
      if (part.kind == Terrain::tag("MLHD"))
      {
        check(part.body.size() == 28, "Wet fixture MLHD layout differs");
        std::fill_n(result.begin() + first + 12, 8, 0); // Ignore only the two terrain bounds.
      }
    }
    return result;
  }

  void checkSharedVertexSave(std::filesystem::path const& directory)
  {
    constexpr auto root = ShadowlandsADTPart::Root;
    constexpr auto lod = ShadowlandsADTPart::Lod;
    constexpr unsigned border_row = 88;
    constexpr float original_height = std::bit_cast<float>(0x41ecaa27u);
    constexpr float first_height = std::bit_cast<float>(0x41edaa28u);
    constexpr float second_height = std::bit_cast<float>(0x41ebaa26u);
    std::array tiles{nativeFixture(directory, "azeroth_31_26.adt"),
                     nativeFixture(directory, "azeroth_32_26.adt")};

    auto stagedPart = [](ForeverExportFiles const& files, ShadowlandsADTBackingStore const& tile,
                         ShadowlandsADTPart part) -> Bytes const& {
      auto const& path = tile.source.paths[part_index(part)];
      auto const found = std::ranges::find(files, path, &ForeverExportFiles::value_type::first);
      return found == files.end() ? tile.part(part).bytes : found->second;
    };
    auto optionsFor = [&](unsigned side, ForeverSaveBatch& batch, HeightFixtureEdit const& edit) {
      ForeverSaveOptions options;
      options.batch = &batch;
      edit.applyTo(options);
      options.prepare_horizon = [&](Bytes const&, Bytes const&, bool heights, bool holes) {
        check(heights && !holes, "A shared height update scheduled unrelated horizon changes");
        return ForeverExportFiles{{"azeroth.wdl", {18}}};
      };
      options.validate_terrain_borders = [&, side](ForeverExportFiles const& files, auto const& directions) {
        auto const neighbor = 1 - side;
        auto const dx = side == 0 ? 1 : -1;
        check(directions == std::vector<std::array<int, 2>>{{dx, 0}},
              "A changed boundary vertex did not schedule its adjacent tile");
        auto border = [&](unsigned tile) {
          auto const& backing = tiles[tile];
          return TerrainLodBorderTile{backing.part(root).bytes, backing.part(lod).bytes,
                                      stagedPart(files, backing, root), stagedPart(files, backing, lod)};
        };
        TerrainLodUpdater::verifySharedBorder(border(side), border(neighbor), dx, 0);
      };
      return options;
    };
    auto sharedEdit = [&](unsigned side, unsigned row, auto height) {
      return canonicalHeightEdit(tiles[side].part(root).bytes, [=](unsigned, unsigned, float x, float y, float before) {
        return x == (side == 0 ? 128.f : 0.f) && y == row ? height(before) : before;
      });
    };
    auto checkFailedCommit = [](ForeverSaveBatch const& batch) {
      published.clear();
      try
      {
        ShadowlandsADTCodec::commitForeverSaveBatch(batch);
      }
      catch (std::runtime_error const& error)
      {
        check(std::string_view{error.what()}.find("shared ROOT vertex") != std::string_view::npos, error.what());
        check(published.empty(), "A mismatched pair published part of the terrain batch");
        return;
      }
      throw std::runtime_error("An inconsistent authored shared vertex escaped batch validation");
    };

    // Independent edit at the same grid crossing on the authenticated stock tiles.
    // The four native corners use different height bases. The east chunk's
    // canonical save additionally rebases its samples onto edited vertex zero.
    for (unsigned side : {0u, 1u})
    {
      auto const& original = tiles[side].part(root).bytes;
      // At this much lower target the native bases cannot represent the shared
      // absolute value. Exercise ROOT encoding by itself to isolate that rebase.
      auto const fallback = sharedEdit(side, border_row, [](float) { return 0.18188782036304474f; });
      auto const encoded = rewrite_mcnks(original, fallback.canonical, true, &fallback.chunks,
                                         nullptr, nullptr, nullptr, &fallback.heights);
      auto const cells = mcnks(encoded);
      for (unsigned chunk = 0; chunk < fallback.heights.size(); ++chunk)
        if (!fallback.heights[chunk].empty())
          check(sameHeightBits(heightSamples(cells[chunk]).base, -0.0f),
                "The native seam fixture did not exercise exact height encoding with a new base");
      checkSavedHeights(original, encoded, fallback.heights);
      check(TerrainLodUpdater::inspectReference(original, tiles[side].part(lod).bytes).unique_layout
            == TerrainLodLayout::YOuterZeroCorner, "The stock seam fixture has an unexpected LOD orientation");
    }
    auto previous = original_height;
    for (auto target : {first_height, second_height})
    {
      ForeverSaveBatch batch;
      batch.files = {{"already-staged.adt", {7, 42}}};
      auto const earlier_tile = batch.files.front();
      published.clear();
      auto const setTarget = [target](float) { return target; };
      for (unsigned side : {0u, 1u})
      {
        auto const edit = sharedEdit(side, border_row, setTarget);
        check(edit.changed_samples == 2, "Expected two copies of the authored vertex in each tile");
        for (auto const& chunk : edit.heights)
          for (auto const& sample : chunk)
            check(sameHeightBits(sample.before, previous) && sameHeightBits(sample.after, target),
                  "A repeated edit did not use each copy's exact saved baseline");
        if (side == 1)
        {
          constexpr unsigned chunk = 11 * 16;
          auto const native = heightSamples(mcnks(tiles[side].part(root).bytes)[chunk]);
          auto const canonical = heightSamples(mcnks(edit.canonical)[chunk]);
          check(!sameHeightBits(native.base, canonical.base) && sameHeightBits(canonical.base, target),
                "The right-hand chunk did not exercise the canonical height rebase");
        }
        check(saveNative(tiles[side], edit.canonical, optionsFor(side, batch, edit)) && published.empty(),
              "A shared vertex must stage its terrain LOD before publication");
        if (target == first_height && side == 0)
        {
          checkFailedCommit(batch); // The neighbor has not been staged yet.
          auto mismatch = batch;
          auto const inconsistent = sharedEdit(1, border_row, [target](float) {
            return std::nextafter(target, std::numeric_limits<float>::infinity());
          });
          check(saveNative(tiles[1], inconsistent.canonical, optionsFor(1, mismatch, inconsistent)),
                "The one-ULP mismatch should be caught by the paired, not local, validation");
          checkFailedCommit(mismatch);
        }
        auto const& backing = tiles[side];
        auto const& stage_root = stagedPart(batch.files, backing, root);
        auto const& stage_lod = stagedPart(batch.files, backing, lod);
        checkSavedHeights(backing.part(root).bytes, stage_root, edit.heights);
        check(nonTerrainLod(stage_lod) == nonTerrainLod(backing.part(lod).bytes),
              "An authored shared vertex changed native liquid or other unrelated LOD data");
        auto const chunks = Terrain::parse(stage_lod);
        auto const* samples = Terrain::find(chunks, Terrain::tag("MLVH"));
        auto const offset = (border_row * 129 + (side == 0 ? 128 : 0)) * sizeof(float);
        float staged_height;
        check(samples && samples->body.size() >= offset + sizeof(staged_height), "Missing native LOD edge sample");
        std::memcpy(&staged_height, samples->body.data() + offset, sizeof(staged_height));
        check(sameHeightBits(staged_height, target), "The native LOD did not retain the exact authored edge height");
      }
      check(batch.files.size() == 6 && batch.files.front() == earlier_tile
            && batch.validateTerrainBorders.size() == 2, "The two shared-vertex edits staged unrelated paths");

      auto const valid_files = batch.files;
      auto const wet = sharedEdit(0, 26, [](float before) { return before + 0.125f; });
      expectFailure(tiles[0], wet.canonical, optionsFor(0, batch, wet),
                    "Terrain edit intersects native liquid coverage or its shoreline buffer");
      check(batch.files == valid_files && batch.validateTerrainBorders.size() == 2,
            "A rejected wet-edge edit changed the already staged pair");
      ShadowlandsADTCodec::commitForeverSaveBatch(batch);
      check(published == valid_files, "The validated pair did not publish the staged files exactly");

      ForeverSaveBatch reopened;
      published.clear();
      for (unsigned side : {0u, 1u})
      {
        auto& backing = tiles[side];
        backing.part(root).bytes = stagedPart(batch.files, backing, root);
        backing.part(lod).bytes = stagedPart(batch.files, backing, lod);
        auto const no_change = sharedEdit(side, border_row, setTarget);
        check(no_change.changed_samples == 0
              && !saveNative(backing, no_change.canonical, optionsFor(side, reopened, no_change)),
              "Reopening the synchronized native files drifted or rewrote an unchanged shared vertex");
      }
      check(reopened.files.empty() && reopened.validateTerrainBorders.empty() && published.empty(),
            "A no-change save after reopening scheduled output");
      previous = target;
    }
  }

  void checkHeightBatch(ShadowlandsADTBackingStore const& backing, HeightFixtureEdit const& valid,
                        HeightBrush wet, std::optional<HeightBrush> flooded = {},
                        std::optional<HeightBrush> coarse = {}, std::optional<HeightBrush> second_stroke = {})
  {
    constexpr auto root_part = ShadowlandsADTPart::Root;
    constexpr auto lod_part = ShadowlandsADTPart::Lod;
    auto const& original_root = backing.part(root_part).bytes;
    auto const& original_lod = backing.part(lod_part).bytes;
    ForeverSaveBatch batch;
    batch.files = {{"already-staged.adt", {7, 42}}};
    auto const earlier_tile = batch.files.front();
    ForeverSaveOptions options;
    options.batch = &batch;
    valid.applyTo(options);
    unsigned horizon_calls = 0;
    options.prepare_horizon = [&](auto const& old, auto const& updated, bool heights, bool holes)
      -> ForeverSaveOptions::HorizonFiles
    {
      check(old == original_root && heights && !holes,
            "The brush stage gave the horizon the wrong terrain changes");
      checkSavedHeights(old, updated, valid.heights);
      ++horizon_calls;
      return {{"azeroth.wdl", {18}}};
    };
    published.clear();
    check(saveNative(backing, valid.canonical, options) && published.empty() && horizon_calls == 1,
          "A valid dry brush stroke did not stage its terrain LOD and horizon");
    check(batch.files.size() == 4 && batch.files[0] == earlier_tile
          && batch.files[1] == ForeverSaveOptions::HorizonFiles::value_type{"azeroth.wdl", {18}}
          && batch.files[2].first == backing.source.paths[part_index(root_part)]
          && batch.files[3].first == backing.source.paths[part_index(lod_part)],
          "A dry stroke staged files beyond ROOT, terrain LOD and horizon");
    checkSavedHeights(original_root, batch.files[2].second, valid.heights);
    check(batch.files[3].second != original_lod
          && nonTerrainLod(batch.files[3].second) == nonTerrainLod(original_lod),
          "The staged LOD retained stale terrain or changed native liquid/other data");
    auto const staged_dry = batch.files;
    check(saveNative(backing, valid.canonical, options) && batch.files == staged_dry
          && published.empty() && horizon_calls == 2,
          "Staging the same brush stroke twice produced different files or duplicated a path");

    auto const reject_brush = [&](HeightBrush brush, char const* reason)
    {
      auto const invalid = canonicalBrushEdit(original_root, brush);
      invalid.applyTo(options);
      auto const message = expectFailure(backing, invalid.canonical, options, reason);
      check(batch.files == staged_dry && published.empty() && horizon_calls == 2,
            "A blocked brush damaged the staged dry terrain or reached horizon preparation");
      return message;
    };
    reject_brush(wet, "Terrain edit intersects native liquid coverage or its shoreline buffer");
    if (flooded)
      reject_brush(*flooded, "Terrain edit in a dry native ocean patch reaches its liquid plane");
    if (coarse)
    {
      auto const message = reject_brush(*coarse, "Terrain LOD changes would reach native liquid coverage or its shoreline buffer");
      check(message.find("Intersected protected cells") != std::string::npos
            && message.find("ROOT sample positions inside this projected triangle") != std::string::npos,
            "A coarse-mesh refusal did not identify the intersected region and the changed samples");
    }

    ShadowlandsADTCodec::commitForeverSaveBatch(batch);
    check(published == staged_dry, "Committing the staged brush changed the validated file set");
    auto reopened = backing;
    reopened.part(root_part).bytes = published[2].second;
    reopened.part(lod_part).bytes = published[3].second;
    ForeverSaveBatch repeated;
    options.batch = &repeated;
    valid.applyTo(options);
    expectFailure(reopened, valid.canonical, options, "Invalid or stale Forever height edit");
    check(repeated.files.empty() && horizon_calls == 2, "A stale height edit reached horizon or staging");
    options.chunks = {};
    options.heights = {};
    published.clear();
    check(!saveNative(reopened, valid.canonical, options) && repeated.files.empty()
          && published.empty() && horizon_calls == 2,
          "Reopening the saved split files did not make a repeated stroke save a no-op");

    if (!second_stroke) return;
    auto const& reopened_root = reopened.part(root_part).bytes;
    auto const followup = canonicalBrushEdit(reopened_root, *second_stroke);
    followup.applyTo(options);
    options.prepare_horizon = [&](auto const& old, auto const& updated, bool heights, bool holes)
      -> ForeverSaveOptions::HorizonFiles
    {
      check(old == reopened_root && heights && !holes,
            "A second brush did not use the reopened terrain as its reference");
      checkSavedHeights(old, updated, followup.heights);
      return {{"azeroth.wdl", {19}}};
    };
    check(saveNative(reopened, followup.canonical, options) && repeated.files.size() == 3
          && nonTerrainLod(repeated.files[2].second) == nonTerrainLod(original_lod)
          && published.empty(),
          "A second edit after reopening failed or disturbed the native liquid");
    checkSavedHeights(reopened_root, repeated.files[1].second, followup.heights);
  }

  void checkBrushBatch(ShadowlandsADTBackingStore const& backing, HeightBrush dry, HeightBrush wet,
                       std::optional<HeightBrush> flooded = {}, std::optional<HeightBrush> coarse = {})
  {
    auto const edit = canonicalBrushEdit(backing.part(ShadowlandsADTPart::Root).bytes, dry);
    dry.delta *= 0.5f;
    checkHeightBatch(backing, edit, wet, flooded, coarse, dry);
  }

  void checkWindowsStrokeSave(std::filesystem::path const& directory, std::filesystem::path const& snapshot_path)
  {
    auto const backing = nativeFixture(directory, "azeroth_32_26.adt");
    auto const& original_root = backing.part(ShadowlandsADTPart::Root).bytes;
    auto const& original_lod = backing.part(ShadowlandsADTPart::Lod).bytes;
    std::ifstream snapshot(snapshot_path);
    check(snapshot.is_open(), "Could not open the Windows stroke fixture");
    auto const captured_root = ForeverTerrainDiagnostic::replay(original_root, original_lod, snapshot);

    std::vector<HeightSamples> captured_cells;
    for (auto const cell : mcnks(captured_root))
      captured_cells.push_back(heightSamples(cell));
    auto const edit = canonicalHeightEdit(original_root, [&](unsigned chunk, unsigned vertex, float, float, float) {
      return captured_cells[chunk].absolute(vertex);
    });
    check(edit.changed_samples == 276, "The captured Windows stroke must contain 276 authored height changes");
    checkHeightBatch(backing, edit, {17.5f, 33.5f, 0.75f, 0.5f},
                     HeightBrush{17.5f, 34.5f, 0.8f, -8.f}, HeightBrush{31.5f, 65.5f, 2.5f, 20.f});
  }

  void checkUnrelatedLiquidSave(ShadowlandsADTBackingStore backing, Noggit::Tests::WetTileFixture const& fixture)
  {
    constexpr auto root_part = ShadowlandsADTPart::Root;
    constexpr auto tex_part = ShadowlandsADTPart::Tex0;
    auto& root = backing.part(root_part).bytes;
    auto const root_tables = Terrain::parse(root);
    auto const* liquid = Terrain::find(root_tables, Terrain::tag("MH2O"));
    check(liquid, "No MH2O in the regional wet fixture");
    auto const [wet_x, wet_y] = fixture.water_cell;
    auto const mh2o_entry = (wet_y / 8 * 16 + wet_x / 8) * 12;
    std::uint32_t instance = 0;
    std::memcpy(&instance, liquid->body.data() + mh2o_entry, sizeof(instance));
    check(instance && instance + 24 <= liquid->body.size(), "No source liquid instance for the fixture cell");
    auto const offset = liquid->body.data() - root.data() + instance + 2;
    root.at(offset) = 254;
    root.at(offset + 1) = 255; // Unsupported LiquidObject 65534.

    ForeverSaveBatch batch;
    ForeverSaveOptions options;
    options.batch = &batch;
    options.prepare_horizon = [](auto const&, auto const&, bool, bool) -> ForeverSaveOptions::HorizonFiles
    {
      throw std::runtime_error("An unrelated save queried terrain horizon files");
    };
    published.clear();
    check(!saveNative(backing, {}, options) && batch.files.empty() && published.empty(),
          "Reviewing an unrecognized water tile staged content");

    auto const texture_cells = mcnks(backing.part(tex_part).bytes);
    auto const layered = std::find_if(texture_cells.begin(), texture_cells.end(), [](auto const& cell)
    {
      auto const textures = Terrain::readTextures(Terrain::parse(cell));
      return textures.layers.size() > 1 && (textures.layers[1].flags & FLAG_USE_ALPHA);
    });
    check(layered != texture_cells.end(), "No editable native alpha layer in the wet fixture");
    auto const cell = static_cast<std::size_t>(layered - texture_cells.begin());
    options.chunks[cell] = editMask(Edit::Texture, Edit::GroundEffectMapping);
    auto const paint = canonicalEdit(backing, cell, true, false);
    check(!saveNative(backing, paint, options) && published.empty() && batch.files.size() == 2
       && batch.files[0].first == backing.source.paths[part_index(root_part)]
       && batch.files[1].first == backing.source.paths[part_index(tex_part)],
          "A texture-only edit did not stage only ROOT and TEX0 on an unrecognized water tile");
    auto const updated_tables = Terrain::parse(batch.files[0].second);
    auto const* updated_liquid = Terrain::find(updated_tables, Terrain::tag("MH2O"));
    check(updated_liquid && std::ranges::equal(updated_liquid->wire, liquid->wire),
          "A texture-only edit changed the unrecognized liquid bytes");

    auto const [dry_x, dry_y] = fixture.dry_cell;
    auto const height_cell = (dry_y / 8) * 16 + dry_x / 8;
    auto const height = canonicalSingleHeightEdit(root, height_cell, 17 * (dry_y % 8) + 9 + dry_x % 8, 1.f);
    height.applyTo(options);
    auto const preserved = batch.files;
    expectFailure(backing, height.canonical, options, "Unverified Forever MH2O LiquidObject layout");
    check(batch.files == preserved, "An unverified terrain edit disturbed earlier validated texture output");
  }

  void checkWetTileSave(std::filesystem::path const& directory, Noggit::Tests::WetTileFixture const& fixture)
  {
    constexpr auto root_part = ShadowlandsADTPart::Root;
    constexpr auto lod_part = ShadowlandsADTPart::Lod;
    auto const backing = nativeFixture(directory, fixture.rootName());
    auto const& original_root = backing.part(root_part).bytes;
    auto const& original_lod = backing.part(lod_part).bytes;
    check(original_root.size() == fixture.root_size && original_lod.size() == fixture.lod_size,
          "Wet fixture differs from stock Forever 71037 sizes");
    auto const root_tables = Terrain::parse(original_root);
    auto const lod_tables = Terrain::parse(original_lod);
    check(Terrain::find(root_tables, Terrain::tag("MH2O"))
          && Terrain::find(lod_tables, Terrain::tag("MLLD"))
          && Terrain::find(lod_tables, Terrain::tag("MALP"))
          && Terrain::find(lod_tables, Terrain::tag("MASD")), "Missing native wet fixture chunks");
    checkExactHeightEncoding(original_root, fixture.tile);
    auto const root_cells = mcnks(original_root);
    auto canonicalCenter = [&](ForeverSaveOptions& options, unsigned x, unsigned y, float delta)
    {
      auto const ordinal = (y / 8) * 16 + (x / 8);
      MapChunkHeader header{};
      std::memcpy(&header, root_cells.at(ordinal).data(), sizeof(header));
      check(header.ix == x / 8 && header.iy == y / 8, "Unexpected wet fixture MCNK ordering");
      auto edit = canonicalSingleHeightEdit(original_root, ordinal, 17 * (y % 8) + 9 + x % 8, delta);
      edit.applyTo(options);
      return edit;
    };

    ForeverSaveBatch batch;
    batch.files = {{"already-staged.adt", {7, 42}}};
    auto const prior = batch.files;
    ForeverSaveOptions options;
    options.batch = &batch;
    unsigned horizon_calls = 0;
    options.prepare_horizon = [&](auto const& old, auto const& updated, bool heights, bool holes)
      -> ForeverSaveOptions::HorizonFiles
    {
      check(old == original_root && old != updated && heights && !holes,
            "Wet-tile dry edit gave the horizon callback incorrect inputs");
      ++horizon_calls;
      return {{"azeroth.wdl", {18}}};
    };
    published.clear();
    check(!saveNative(backing, {}, options) && batch.files == prior && published.empty(),
          "Reviewing a wet tile staged content");

    auto const expected_root_path = backing.source.paths[part_index(root_part)];
    auto const expected_lod_path = backing.source.paths[part_index(lod_part)];
    auto const check_dry_save = [&](unsigned x, unsigned y, float delta)
    {
      auto const calls_before = horizon_calls;
      auto const dry_edit = canonicalCenter(options, x, y, delta);
      check(saveNative(backing, dry_edit.canonical, options) && published.empty() && horizon_calls == calls_before + 1,
            "Dry edit failed or published part of the wet tile before validation");
      check(batch.files.size() == 4 && batch.files[0] == prior[0]
          && batch.files[1] == ForeverSaveOptions::HorizonFiles::value_type{"azeroth.wdl", {18}}
          && batch.files[2].first == expected_root_path && batch.files[3].first == expected_lod_path,
            "Dry edit staged files beyond ROOT, terrain LOD, and the controlled horizon");

      check(batch.files[2].second == dry_edit.expected_root, "Dry edit changed unrelated ROOT data, including possible water");
      check(batch.files[3].second != original_lod
          && nonTerrainLod(batch.files[3].second) == nonTerrainLod(original_lod),
            "Dry edit changed native wet LOD data or failed to update terrain LOD");
    };

    auto const [dry_x, dry_y] = fixture.dry_cell;
    check_dry_save(dry_x, dry_y, 1.f);
    if (fixture.tile == "32_26")
      check_dry_save(17, 33, 0.25f);

    auto const after_dry = batch.files;
    auto const dry_horizon_calls = horizon_calls;
    auto const [wet_x, wet_y] = fixture.water_cell;
    auto const wet_edit = canonicalCenter(options, wet_x, wet_y, fixture.water_edit);
    expectFailure(backing, wet_edit.canonical, options, "Terrain edit intersects native liquid coverage or its shoreline buffer");
    if (fixture.tile == "32_26")
    {
      auto const flooded_edit = canonicalCenter(options, 17, 33, -4.f);
      expectFailure(backing, flooded_edit.canonical, options, "Terrain edit in a dry native ocean patch reaches its liquid plane at cell");
    }
    check(published.empty() && batch.files == after_dry && horizon_calls == dry_horizon_calls,
          "An unsupported liquid edit touched earlier staged files or the horizon");
    checkUnrelatedLiquidSave(backing, fixture);
    if (fixture.tile == "32_26")
    {
      // The wide rise is above the ocean fringe, while the inland dab at
      // (31.5,65.5) moves a coarse face that actually reaches protected water.
      checkBrushBatch(backing, {22.5f, 46.5f, 5.f, 10.f}, {17.5f, 33.5f, 0.75f, 0.5f},
                      HeightBrush{17.5f, 34.5f, 0.8f, -8.f}, HeightBrush{31.5f, 65.5f, 2.5f, 20.f});
      checkBrushBatch(backing, {17.5f, 35.5f, 1.25f, 0.75f}, {17.5f, 33.5f, 0.75f, 0.5f});
      // This stroke changes vertex zero and its three seam copies. Verified
      // protected cells share the target MCNK without intersecting the stroke.
      checkBrushBatch(backing, {112.f, 32.f, 0.25f, 0.125f}, {17.5f, 33.5f, 0.75f, 0.5f});
    }
    else
    {
      auto const radius = fixture.tile == "31_26" ? 1.25f : 2.5f;
      auto const delta = fixture.tile == "31_30" ? -1.f : 1.f;
      checkBrushBatch(backing, {dry_x + 0.5f, dry_y + 0.5f, radius, delta},
                              {wet_x + 0.5f, wet_y + 0.5f, 0.75f, fixture.water_edit});
    }
  }
}

int verifyNativeSave(int count, char** args)
{
  try
  {
    if (count == 3 && std::string_view{args[1]} == "--paired-seam")
    {
      checkSharedVertexSave(args[2]);
      std::cout << "Shared vertex passed Forever split-save integration on exact 71037 stock assets\n";
      return 0;
    }
    if ((count >= 3 && count <= 5) && std::string_view{args[1]} == "--forever-wet")
    {
      auto const& fixture = Noggit::Tests::wetTileFixture(count >= 4 ? args[3] : "31_27");
      if (count == 5)
      {
        check(fixture.tile == "32_26", "The captured Windows stroke requires the Azeroth 32,26 baseline");
        checkWindowsStrokeSave(args[2], args[4]);
        std::cout << "Captured Windows stroke passed Forever split-save integration on exact 71037 assets\n";
        return 0;
      }
      checkWetTileSave(args[2], fixture);
      std::cout << "Forever wet tile save integration passed on exact 71037 assets for Azeroth " << fixture.displayName() << '\n';
      return 0;
    }
    check(count <= 2, "Usage: forever_save [exact-original-asset-directory] or forever_save --paired-seam directory or "
                      "forever_save --forever-wet directory [31_26|31_27|31_30|32_26|33_49] [32_26-snapshot]");
    checkNativeSave(nativeFixture({}), false);
    if (count == 2)
      checkNativeSave(nativeFixture(args[1]), true);
    std::cout << "Forever save integration passed" << (count == 2 ? " on synthetic and exact fixtures" : " on synthetic fixtures")
              << '\n';
    return 0;
  }
  catch (std::exception const& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
