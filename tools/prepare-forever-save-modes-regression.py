#!/usr/bin/env python3
"""Exercise the production tile edit and save lifecycle without UI or filesystem I/O."""

import argparse
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/noggit"


def extract(source, start, following):
    first = source.index(start)
    return source[first:source.index(following, first + len(start))]


def read(name):
    return (SOURCE / name).read_text(encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    fixture = (ROOT / "tests/forever-save-modes-regression.inc").read_text(encoding="utf-8")
    declarations, tests = fixture.split("// PRODUCTION EDIT AND SAVE METHODS")
    index = read("map_index.cpp")
    chunk = read("MapChunk.cpp")
    tile = read("MapTile.cpp")
    modern = read("MapTileModern.cpp")
    alpha = read("Alphamap.cpp")
    action = read("Action.cpp")
    world = read("World.cpp")
    terrain_tool = extract(read("ui/TerrainTool.cpp"), "    void TerrainTool::changeTerrain", "    void TerrainTool::moveVertices")
    terrain_tool = terrain_tool.replace("TerrainTool::changeTerrain", "TerrainToolFixture::changeTerrain", 1)
    render = extract(
        read("rendering/TileRender.cpp"),
        "    // grow the alphamap array",
        "\n    for (int i = 0; i < 256; ++i)\n    {\n      int chunk_x",
    )
    def action_block(name):
        return extract(
            action.split(f"void Noggit::Action::{name}", 1)[1],
            "  if (_flags & ActionFlags::eCHUNKS_TERRAIN)",
            "  if (_flags & ActionFlags::eCHUNKS_TEXTURE)",
        )

    undo = action_block("undo(bool redo)")
    finish = action_block("finish()")
    register_action = extract(
        action, "void Noggit::Action::registerChunkTerrainChange(", "void Noggit::Action::registerChunkTextureChange("
    ).replace("Noggit::Action::", "TerrainActionFixture::", 1)
    terrain_ranges = extract(
        read("World.inl"),
        "template<typename Fun>\nbool World::for_all_chunks_in_range",
        "template<typename Fun>\nbool World::for_all_chunks_in_rect",
    )
    distances = extract(read("Misc.cpp"), "  float dist(float x1", "  float getShortestDist(glm::vec3 const&")
    track_normals = extract(
        chunk, "  if (_saved_heights && !explicit_edit)", "void MapChunk::updateNormalsData()"
    )
    commit = extract(
        read("formats/adt/ShadowlandsADTCodec.cpp"),
        "  void ShadowlandsADTCodec::commitForeverSaveBatch(",
        "  bool ShadowlandsADTCodec::saveFromLegacy(",
    )
    methods = (
        extract(read("MapChunk.h"), "enum ChunkUpdateFlags", "class MapChunk"),
        f"\nnamespace Noggit::Formats::ADT\n{{\n{commit}}}\n",
        extract(tile, "  void validate_forever_terrain_borders(", "\n}\n\n\nMapTile::MapTile("),
        extract(index, "bool MapIndex::canSaveForeverCoverage(", "MapIndex::TileRange<false>"),
        extract(index, "bool MapIndex::saveall ", "void MapIndex::save()"),
        extract(index, "bool MapIndex::saveTile(", "bool MapIndex::hasAGlobalWMO()"),
        extract(index, "void MapIndex::setChanged(const TileIndex&", "void MapIndex::unsetChanged("),
        f"\nnamespace misc\n{{\n{distances}}}\n",
        extract(tile, "std::vector<MapChunk*> MapTile::chunks_in_range", "std::vector<MapChunk*> MapTile::chunks_in_rect"),
        extract(tile, "bool MapTile::GetVertex(", "void MapTile::getVertexInternal("),
        terrain_ranges,
        extract(world, "bool World::GetVertex(", "void World::changeShader("),
        extract(world, "void World::move_model(", "void World::move_selected_models(glm::vec3 const&"),
        extract(world, "void World::changeObjectsWithTerrain(", "MapChunk* World::loadedForeverTerrainChunk("),
        extract(world, "MapChunk* World::loadedForeverTerrainChunk(", "std::vector<selected_object_type> World::getObjectsInRange("),
        extract(world, "std::vector<selected_object_type> World::getObjectsInRange(", "void World::flattenTerrain("),
        extract(world, "void World::flattenTerrain(", "std::vector<std::pair<SceneObject*, float>> World::getObjectsGroundDistance("),
        extract(world, "void World::blurTerrain(", "void World::recalc_norms "),
        extract(chunk, "bool MapChunk::GetVertex(", "void MapChunk::getVertexInternal("),
        extract(chunk, "bool MapChunk::changeTerrain(", "bool MapChunk::ChangeMCCV("),
        extract(chunk, "bool MapChunk::flattenTerrain(", "auto MapChunk::stamp("),
        terrain_tool,
        extract(chunk, "int MapChunk::addTexture(", "bool MapChunk::switchTexture("),
        extract(chunk, "void MapChunk::requeueChunkUpdate(", "bool MapChunk::doodadMappingNeedsUpdate()"),
        chunk[chunk.index("void MapChunk::endChunkUpdates()"):],
        extract(tile, "void MapTile::markForeverObjectEdited(", "bool MapTile::saveTile("),
        extract(tile, "void MapTile::registerChunkUpdate(", "std::array<float, 145 * 256 * 4>& MapTile::getChunkHeightmapBuffer()"),
        extract(read("texture_set.cpp"), "int TextureSet::addTexture (", "bool TextureSet::replace_texture"),
        extract(modern, "  struct ModernTextureLayer", "  ModernTex0Data inspect_modern_tex0("),
        extract(modern, "  std::size_t bind_modern_texture_layers(", "\n}\n\nvoid MapTile::finishLoadingShadowlandsTerrainOnly()"),
        extract(alpha, "Alphamap::Alphamap()", "Alphamap::Alphamap(BlizzardArchive"),
        extract(alpha, "void Alphamap::createNew()", "std::vector<uint8_t> Alphamap::compress()"),
        f"\nvoid MapChunk::recordCalculatedNormals(bool explicit_edit)\n{{\n{track_normals}",
        f"\nvoid TerrainRenderFixture::ensureAlphaStorage()\n{{\n{render}\n}}\n",
        f"\nvoid TerrainActionFixture::apply(bool redo)\n{{\n{undo}\n}}\n",
        f"\nvoid TerrainActionFixture::finish()\n{{\n{finish}\n}}\n",
        register_action,
    )
    args.output.write_text("".join((declarations, *methods, tests)), encoding="utf-8")


if __name__ == "__main__":
    main()
