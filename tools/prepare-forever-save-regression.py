#!/usr/bin/env python3
"""Build a test translation unit with the native save code and an in-memory output sink."""

import argparse
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CODEC = ROOT / "src/noggit/formats/adt/ShadowlandsADTCodec.cpp"
FIXTURE = ROOT / "tests/forever-save-regression.inc"

HEAD = r"""
#include "qt_keywords.hpp"
#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>
#include <noggit/formats/adt/ForeverTerrainDiagnostic.hpp>
#include <noggit/formats/adt/ForeverTerrainLayout.hpp>
#include <noggit/formats/adt/RetailObjectTables.hpp>
#include <noggit/formats/adt/RetailRootLayout.hpp>
#include <noggit/formats/adt/TerrainLodAnchorPlan.hpp>
#include <noggit/formats/adt/TerrainLodUpdater.hpp>
#include <noggit/formats/adt/TextureMetadata.hpp>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>

namespace BlizzardArchive { enum class ClientVersion { WOTLK, SL, RETAIL }; }
struct TestListfile
{
  unsigned getFileDataID(std::string const& path) const { return std::stoul(path); }
};
struct TestClient
{
  TestListfile entries;
  TestListfile* listfile() { return &entries; }
  BlizzardArchive::ClientVersion version() { return BlizzardArchive::ClientVersion::RETAIL; }
};
namespace Noggit::Application
{
  struct NoggitApplication
  {
    TestClient client;
    static NoggitApplication* instance() { static NoggitApplication app; return &app; }
    TestClient* clientData() { return &client; }
  };
}
namespace Noggit::Formats::ADT
{
  namespace
  {
"""

MOCK_SAVE = r"""
    ForeverSaveOptions::HorizonFiles published;
    void save_parts(ForeverSaveOptions::HorizonFiles const& parts) { published = parts; }
    void capture_forever_terrain_failure(std::string const&, std::vector<std::uint8_t> const&,
      std::vector<std::uint8_t> const&, std::vector<std::uint8_t> const&, bool) {}
    auto& Log = std::clog;
    bool prepare_lod_for_save(ShadowlandsADTBackingStore const&,
      std::vector<std::uint8_t> const&, std::vector<std::uint8_t>&,
      std::vector<std::uint8_t>&, ForeverSaveOptions::HorizonFiles&, derived_save_policy)
    {
      throw std::logic_error("This fixture requires the Forever save path");
    }
"""


def extract(source, first, following):
    start = source.index(first)
    end = source.index(following, start + len(first))
    return source[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    source = CODEC.read_text(encoding="utf-8")
    parts = [
        HEAD,
        extract(source, "    struct ChunkView", "    ShadowlandsADTRawPart read_part("),
        extract(source, "    std::vector<ChunkView> parse_chunks(", "    void save_parts("),
        MOCK_SAVE,
        "  }\n",
        extract(source, "  bool ShadowlandsADTBackingStore::has(", "  std::string ShadowlandsADTCodec::lodReferenceDirectory("),
        extract(source, "  ShadowlandsADTRawPart const& ShadowlandsADTBackingStore::part(", "  ShadowlandsADTBackingStore ShadowlandsADTCodec::loadBackingStore("),
        extract(source, "  namespace\n  {\n    using Bytes", "  std::vector<std::uint8_t> ShadowlandsADTCodec::repairObjectLod("),
        FIXTURE.read_text(encoding="utf-8"),
        "\n}\n\nint main(int count, char** args) { return Noggit::Formats::ADT::verifyNativeSave(count, args); }\n",
    ]
    args.output.write_text("".join(parts), encoding="utf-8")


if __name__ == "__main__":
    main()
