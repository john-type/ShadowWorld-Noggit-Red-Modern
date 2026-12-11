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
                      bool alpha_change, bool effect_change, bool height_change,
                      std::size_t height_sample = 0, float height_delta = 1.f)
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
      if (i == selected && height_change)
      {
        auto const sub = Terrain::parse(root[i].subspan(sizeof(header)));
        auto const* mcv = Terrain::find(sub, Terrain::tag("MCVT"));
        check(mcv && mcv->body.size() == 580, "Missing fixture heights");
        Bytes heights(mcv->body.begin(), mcv->body.end());
        float sample;
        check(height_sample < 145, "Fixture height sample is out of range");
        auto* const vertex = heights.data() + height_sample * sizeof(float);
        std::memcpy(&sample, vertex, sizeof(sample));
        sample += height_delta;
        std::memcpy(vertex, &sample, sizeof(sample));
        Terrain::appendPart(cell, Terrain::tag("MCVT"), heights);
      }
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

  void expectFailure(ShadowlandsADTBackingStore const& backing, Bytes const& canonical,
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
      return;
    }
    throw std::runtime_error("Malformed/missing horizon unexpectedly passed validation");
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

    options.chunks = {};
    options.chunks[136] = editMask(Edit::Height);
    auto const height_edit = canonicalEdit(backing, 136, false, false, true);
    expectFailure(backing, height_edit, options, "requires native LOD and WDL sources");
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
    auto const texture_edit = canonicalEdit(backing, 0, true, false, false);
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
    auto const effect_edit = canonicalEdit(backing, 0, false, true, false);
    check(!saveNative(backing, effect_edit, options) && published.size() == 1
          && published[0].first == backing.source.paths[part_index(tex_part)],
          "Ground-effect metadata edit staged unrelated files");
    checkChangedOnly(backing.part(tex_part).bytes, published.front().second, 0);

    constexpr std::size_t height_cell = 136;
    options.chunks = {};
    options.chunks[height_cell] = editMask(Edit::Height);
    auto const height_edit = canonicalEdit(backing, height_cell, false, false, true);
    expectFailure(backing, height_edit, options, "requires native LOD and WDL sources");
    if (!exact) return;

    options.prepare_horizon = [](auto const&, auto const&, bool, bool) -> ForeverSaveOptions::HorizonFiles
    {
      throw std::runtime_error("Fixture horizon unavailable");
    };
    expectFailure(backing, height_edit, options, "Fixture horizon unavailable");
    options.prepare_horizon = [&](auto const& old, auto const& updated, bool heights, bool holes)
      -> ForeverSaveOptions::HorizonFiles
    {
      check(old == backing.part(root_part).bytes && old != updated && heights && !holes,
            "Incorrect inputs passed to the horizon writer");
      return {{"azeroth.wdl", {18}}};
    };
    check(saveNative(backing, height_edit, options) && published.size() == 3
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
    auto const paint = canonicalEdit(backing, cell, true, false, false);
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
    options.chunks = {};
    options.chunks[height_cell] = editMask(Edit::Height);
    auto const height = canonicalEdit(backing, height_cell, false, false, true, 17 * (dry_y % 8) + 9 + dry_x % 8, 1.f);
    auto const preserved = batch.files;
    expectFailure(backing, height, options, "Unverified Forever MH2O LiquidObject layout");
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
    auto const root_cells = mcnks(original_root);
    auto canonicalCenter = [&](ForeverSaveOptions& options, unsigned x, unsigned y, float delta)
    {
      auto const ordinal = (y / 8) * 16 + (x / 8);
      MapChunkHeader header{};
      std::memcpy(&header, root_cells.at(ordinal).data(), sizeof(header));
      check(header.ix == x / 8 && header.iy == y / 8, "Unexpected wet fixture MCNK ordering");
      options.chunks = {};
      options.chunks[ordinal] = editMask(Edit::Height);
      return canonicalEdit(backing, ordinal, false, false, true, 17 * (y % 8) + 9 + x % 8, delta);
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
      check(saveNative(backing, dry_edit, options) && published.empty() && horizon_calls == calls_before + 1,
            "Dry edit failed or published part of the wet tile before validation");
      check(batch.files.size() == 4 && batch.files[0] == prior[0]
          && batch.files[1] == ForeverSaveOptions::HorizonFiles::value_type{"azeroth.wdl", {18}}
          && batch.files[2].first == expected_root_path && batch.files[3].first == expected_lod_path,
            "Dry edit staged files beyond ROOT, terrain LOD, and the controlled horizon");

      auto expected_root = original_root;
      auto const dry_root = Terrain::parse(root_cells.at((y / 8) * 16 + x / 8).subspan(sizeof(MapChunkHeader)));
      auto const* heights = Terrain::find(dry_root, Terrain::tag("MCVT"));
      check(heights && heights->body.size() == 580, "Dry fixture cell lacks an authored height grid");
      auto const sample = heights->body.data() + (17 * (y % 8) + 9 + x % 8) * sizeof(float);
      float changed;
      std::memcpy(&changed, sample, sizeof(changed));
      changed += delta;
      std::memcpy(expected_root.data() + (sample - original_root.data()), &changed, sizeof(changed));
      check(batch.files[2].second == expected_root, "Dry edit changed unrelated ROOT data, including possible water");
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
    expectFailure(backing, wet_edit, options, "Terrain edit intersects native liquid coverage or its shoreline buffer");
    if (fixture.tile == "32_26")
    {
      auto const flooded_edit = canonicalCenter(options, 17, 33, -4.f);
      expectFailure(backing, flooded_edit, options, "Terrain edit in a dry native ocean patch reaches its liquid plane at cell");
    }
    check(published.empty() && batch.files == after_dry && horizon_calls == dry_horizon_calls,
          "An unsupported liquid edit touched earlier staged files or the horizon");
    checkUnrelatedLiquidSave(backing, fixture);
  }
}

int verifyNativeSave(int count, char** args)
{
  try
  {
    if ((count == 3 || count == 4) && std::string_view{args[1]} == "--forever-wet")
    {
      auto const& fixture = Noggit::Tests::wetTileFixture(count == 4 ? args[3] : "31_27");
      checkWetTileSave(args[2], fixture);
      std::cout << "Forever wet tile save integration passed on exact 71037 assets for Azeroth " << fixture.displayName() << '\n';
      return 0;
    }
    check(count <= 2, "Usage: forever_save [exact-original-asset-directory] or forever_save --forever-wet directory [31_26|31_27|31_30|32_26]");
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
