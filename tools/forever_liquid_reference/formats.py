"""Decode the native research corpus and retain its original liquid planes."""

from collections import defaultdict
from dataclasses import dataclass
from math import isfinite
from struct import iter_unpack, pack, unpack, unpack_from
from typing import NamedTuple

SIDE = 128
RASTER_SIDE = 132
MH2O_HEADER = 16 * 16 * 12

# Checked against LiquidObject, LiquidType, LiquidMaterial and the exact
# build payload lengths. Ocean selector 42 is a native token, not a DB2 row.
OBJECT_FORMATS = {
    (type_id, selector): fmt
    for type_id, fmt, selectors in (
        (7, 1, (5941, 5942, 5943, 5944, 5945, 6015)),
        (1240, 0, (5946, 5962, 5966, 6017, 6018, 20303, 20335, 20346, 20354)),
        (1250, 0, (42,)),
        (1288, 0, (20340, 20347, 20352, 20355, 21520)),
        (1324, 0, (20345,)),
        (1325, 0, (5988, 5989, 5990)),
    )
    for selector in selectors
}


class FormatError(ValueError):
    """An input chunk or source layout could not be authenticated or decoded."""


class CellLayer(NamedTuple):
    type_id: int
    selector: int
    heights: tuple[float, float, float, float] | None
    depths: tuple[int, int, int, int] | None


class MasdSample(NamedTuple):
    distance: float
    direction: float
    depth: float
    surface: float


class TerrainEncoding(NamedTuple):
    base: float
    offsets: bytes


class Patch(NamedTuple):
    x0: int
    y0: int
    x1: int
    y1: int
    type_id: int
    selector: int
    field8: int
    field12: int
    minimum: float
    maximum: float
    field24: int
    field28: int


@dataclass(frozen=True)
class Layer:
    chunk_x: int
    chunk_y: int
    type_id: int
    selector: int
    vertex_format: int | None
    x: int
    y: int
    width: int
    height: int
    minimum: float
    maximum: float
    mask: int
    heights: tuple[float, ...] | None
    depths: bytes | None


@dataclass(frozen=True)
class Tile:
    x: int
    y: int
    root_chunks: dict[str, bytes]
    lod_chunks: dict[str, bytes]
    terrain: tuple[tuple[float, ...], ...]
    layers: tuple[Layer, ...]
    cells: dict[tuple[int, int], tuple[CellLayer, ...]]
    attributes: dict[tuple[int, int], tuple[int, int]]
    masd: tuple[MasdSample, ...]
    patches: tuple[Patch, ...]
    legacy_mesh: tuple[tuple[str, bytes], ...]
    depth: bytes
    visibility: bytes
    mlhd: tuple
    terrain_encoding: tuple[TerrainEncoding, ...] | None = None

    def terrain_cell(self, x, y):
        """Four absolute corner heights and the center, from this cell's MCNK."""
        if not 0 <= x < SIDE or not 0 <= y < SIDE:
            raise IndexError((x, y))
        chunk = self.terrain[(y // 8) * 16 + x // 8]
        vertex = (y % 8) * 17 + x % 8
        return tuple(chunk[vertex + offset] for offset in (0, 1, 17, 18, 9))


def read_chunks(data):
    result = []
    pos = 0
    while pos < len(data):
        if len(data) - pos < 8:
            raise FormatError(f"truncated chunk header at {pos}")
        tag, size = unpack_from("<4sI", data, pos)
        try:
            name = tag[::-1].decode("ascii")
        except UnicodeError as error:
            raise FormatError(f"invalid chunk tag at {pos}") from error
        pos += 8
        end = pos + size
        if end > len(data):
            raise FormatError(f"{name} extends beyond its parent")
        result.append((name, data[pos:end]))
        pos = end
    return result


def chunk_map(chunks, skip=()):
    result = {}
    for tag, data in chunks:
        if tag in skip:
            continue
        if tag in result:
            raise FormatError(f"duplicate {tag}")
        result[tag] = data
    return result


def floats(values, label):
    if not all(map(isfinite, values)):
        raise FormatError(f"non-finite {label}")
    return values


def float32(value):
    return unpack("<f", pack("<f", value))[0]


def decode_terrain(chunks, *, include_encoding=False):
    grid = {}
    encodings = {}
    for tag, data in chunks:
        if tag != "MCNK":
            continue
        if len(data) < 128:
            raise FormatError("truncated ROOT MCNK")
        x, y = unpack_from("<II", data, 4)
        if x >= 16 or y >= 16 or (x, y) in grid:
            raise FormatError("invalid or duplicate ROOT MCNK coordinates")
        base, = unpack_from("<f", data, 112)
        samples = chunk_map(read_chunks(data[128:])).get("MCVT", b"")
        if len(samples) != 145 * 4:
            raise FormatError("ROOT MCNK requires 145 MCVT heights")
        floats((base,), "MCNK base height")
        relative = floats(unpack("<145f", samples), "MCVT height")
        try:
            grid[x, y] = tuple(float32(base + offset) for offset in relative)
        except OverflowError as error:
            raise FormatError("ROOT MCNK absolute height overflows binary32") from error
        if include_encoding:
            encodings[x, y] = TerrainEncoding(base, samples)
    if len(grid) != 256:
        raise FormatError("ROOT requires all 256 MCNKs")
    terrain = tuple(grid[x, y] for y in range(16) for x in range(16))
    if include_encoding:
        return terrain, tuple(encodings[x, y] for y in range(16) for x in range(16))
    return terrain


def decode_mh2o(data, liquid_formats=None):
    if data is None:
        return (), {}, {}
    if len(data) < MH2O_HEADER:
        raise FormatError("truncated MH2O table")
    known = OBJECT_FORMATS if liquid_formats is None else OBJECT_FORMATS | liquid_formats
    records, attributes, ranges = [], {}, {}

    def claim(offset, size):
        if offset < MH2O_HEADER or offset > len(data) or offset in ranges:
            raise FormatError("invalid or duplicate MH2O data offset")
        if size is not None and size > len(data) - offset:
            raise FormatError("truncated MH2O data")
        ranges[offset] = size

    for index, (instances, count, attrs) in enumerate(iter_unpack("<III", data[:MH2O_HEADER])):
        chunk = index % 16, index // 16
        if not count:
            if instances or attrs:
                raise FormatError("nonempty MH2O table offsets without layers")
            continue
        if count > 64:
            raise FormatError("unsupported MH2O layer count")
        claim(instances, count * 24)
        if attrs:
            claim(attrs, 16)
            attributes[chunk] = unpack_from("<QQ", data, attrs)
        for ordinal in range(count):
            fields = unpack_from("<HHffBBBBII", data, instances + 24 * ordinal)
            type_id, selector, minimum, maximum, x, y, w, h, mask_offset, vertices = fields
            floats((minimum, maximum), "MH2O height bounds")
            if not type_id or minimum > maximum or not w or not h or x + w > 8 or y + h > 8:
                raise FormatError("invalid MH2O layer bounds")
            mask_size = (w * h + 7) // 8
            if mask_offset:
                claim(mask_offset, mask_size)
                mask = int.from_bytes(data[mask_offset:mask_offset + mask_size], "little")
            else:
                mask = (1 << (w * h)) - 1
            layout = selector if selector <= 5 else known.get((type_id, selector))
            size = (w + 1) * (h + 1)
            stride = (5, 8, 1, 9, 8, 12)
            if vertices:
                claim(vertices, size * stride[layout] if layout is not None else None)
            records.append((chunk, fields, layout, size, mask))

    offsets = sorted(ranges) + [len(data)]
    if offsets[0] != MH2O_HEADER:
        raise FormatError("unrecognized leading MH2O data")
    for start, end in zip(offsets, offsets[1:]):
        size = ranges[start]
        if start == end or (size is not None and start + size != end):
            raise FormatError("overlapping or unrecognized MH2O data")

    layers = []
    for chunk, fields, layout, size, mask in records:
        type_id, selector, minimum, maximum, x, y, w, h, _, vertices = fields
        heights = None
        depth = None
        if vertices:
            if layout in (0, 1, 3):
                heights = floats(unpack_from(f"<{size}f", data, vertices), "MH2O water height")
            if layout == 2 and minimum == maximum:
                heights = (minimum,) * size
            if layout in (0, 2, 3):
                depth_offset = vertices + {0: 4 * size, 2: 0, 3: 8 * size}[layout]
                depth = data[depth_offset:depth_offset + size]
        elif minimum == maximum:
            heights = (minimum,) * size
        layers.append(Layer(*chunk, type_id, selector, layout, x, y, w, h, minimum, maximum, mask, heights, depth))
    return tuple(layers), assemble_cells(layers), attributes


def assemble_cells(layers):
    """Project authored layers into active cells in their original record order."""
    cells = defaultdict(list)
    for layer in layers:
        stride = layer.width + 1
        for row in range(layer.height):
            for col in range(layer.width):
                if not layer.mask & (1 << (row * layer.width + col)):
                    continue
                start = row * stride + col
                corners = start, start + 1, start + stride, start + stride + 1
                cell = CellLayer(
                    layer.type_id, layer.selector,
                    tuple(layer.heights[i] for i in corners) if layer.heights is not None else None,
                    tuple(layer.depths[i] for i in corners) if layer.depths is not None else None,
                )
                cells[layer.chunk_x * 8 + layer.x + col, layer.chunk_y * 8 + layer.y + row].append(cell)
    return {cell: tuple(values) for cell, values in cells.items()}


def expand_mlld(data, size):
    result = bytearray()
    offset = 0
    while offset < len(data):
        if len(data) - offset < 2:
            raise FormatError("truncated MLLD run")
        control, = unpack_from(">H", data, offset)
        count = control & 0x7FFF
        fill = bool(control & 0x8000)
        length = 1 if fill else count
        offset += 2
        if not count or offset + length > len(data) or len(result) + count > size:
            raise FormatError("invalid MLLD run")
        block = data[offset:offset + length]
        result.extend(block * count if fill else block)
        offset += length
    if len(result) != size:
        raise FormatError("incomplete MLLD raster")
    return bytes(result)


def decode_mlld(data):
    if data is None:
        return b"", b""
    if len(data) < 12:
        raise FormatError("truncated MLLD header")
    encoding, depth_size, visibility_size, reserved = unpack_from("<IHHI", data)
    end = 12 + depth_size + visibility_size
    if encoding not in (3, 7) or reserved or len(data) != ((end + 3) & ~3) or any(data[end:]):
        raise FormatError("unsupported MLLD header, length, or padding")
    depth = expand_mlld(data[12:12 + depth_size], SIDE * SIDE)
    bits = data[12 + depth_size:end]
    if encoding == 3:
        # Exact 71037 Azeroth 34,37 stores raw visibility with RLE depth.
        if len(bits) != SIDE * SIDE // 8:
            raise FormatError("incorrect size for raw MLLD visibility")
    else:
        bits = expand_mlld(bits, SIDE * SIDE // 8)
    return depth, bytes((value >> bit) & 1 for value in bits for bit in range(8))


def decode_tile(x, y, root_bytes, lod_bytes, liquid_formats=None):
    root = read_chunks(root_bytes)
    lod_parts = read_chunks(lod_bytes)
    legacy_tags = {"MLLN", "MLLI", "MLLV"}
    legacy_mesh = tuple((tag, data) for tag, data in lod_parts if tag in legacy_tags)
    root_chunks, lod = chunk_map(root, {"MCNK"}), chunk_map(lod_parts, legacy_tags)
    if any(parts.get("MVER") != pack("<I", 18) for parts in (root_chunks, lod)):
        raise FormatError("unsupported ROOT or LOD MVER")
    if len(lod.get("MLHD", b"")) != 28:
        raise FormatError("missing or unsupported LOD MLHD")
    mlhd = unpack("<I6f", lod["MLHD"])
    floats(mlhd[1:], "MLHD")
    layers, cells, attributes = decode_mh2o(root_chunks.get("MH2O"), liquid_formats)
    masd = ()
    if "MASD" in lod:
        if len(lod["MASD"]) != RASTER_SIDE * RASTER_SIDE * 8:
            raise FormatError("unsupported MASD size")
        masd = tuple(MasdSample(*floats(values, "MASD")) for values in iter_unpack("<4e", lod["MASD"]))
    patches = ()
    if "MALP" in lod:
        if len(lod["MALP"]) % 32 or not lod["MALP"]:
            raise FormatError("unsupported MALP size")
        patches = tuple(Patch(*values) for values in iter_unpack("<4BHHIIffII", lod["MALP"]))
        for p in patches:
            floats((p.minimum, p.maximum), "MALP height bounds")
            if not (0 <= p.x0 < p.x1 <= SIDE and 0 <= p.y0 < p.y1 <= SIDE and p.minimum <= p.maximum):
                raise FormatError("invalid MALP bounds")
    depth, visibility = decode_mlld(lod.get("MLLD"))
    terrain, terrain_encoding = decode_terrain(root, include_encoding=True)
    return Tile(x, y, root_chunks, lod, terrain, layers, cells, attributes, masd,
                patches, legacy_mesh, depth, visibility, mlhd, terrain_encoding)
