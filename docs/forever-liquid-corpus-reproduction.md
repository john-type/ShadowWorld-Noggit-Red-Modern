# Reproducing the Forever 71037 liquid corpora

Export the files listed in each manifest from **wowf 1.60.1.71037** using the read-only CASC extraction procedure. Use their exact filenames and keep all assets outside Git. Each manifest uses the same original Azeroth WDT. Put the WDT and all sets of decompressed files in one external asset directory for convenience. [CASC extraction procedure](forever-azeroth-export-validation.md#export-the-original-assets)

| Manifest | Purpose |
| --- | --- |
| [34-tile reference](../tests/fixtures/forever-liquid-reference-71037.json) | Reproduce the original measurements on 28 PBR, three dry, and three legacy magma tiles. |
| [41-tile holdout](../tests/fixtures/forever-liquid-holdout-71037.json) | Independently evaluate the candidates on 36 PBR and five dry tiles, including sparse seeds, steep water surfaces, dense layer overlaps, and 11 complete groups of four adjoining tiles. |
| [Seven-tile neighbor support](../tests/fixtures/forever-liquid-neighbor-support-71037.json) | Supply missing north and east apron data for selected holdout tiles. Azeroth 34,37 also provides the original format-3 MLLD sample. |
| [Five-tile MALP support](../tests/fixtures/forever-liquid-malp-support-71037.json) | Complete the edge and corner context for the original 34-tile tessellation audit. |

Run the analyzer with Python 3.10 or newer. Replace `C:/NoggitLab/Original` and the report paths with local paths. Use `python3` if your system installs Python under that name. The loader verifies SHA-256 and confirms each tile's ROOT and LOD FileDataIDs in WDT MAID slots 0 and 4. The holdout and support manifests also verify the exact build's CASC content key and decompressed file size, and link to the DB2 provenance for supplemental `LiquidObject` layouts.

```text
python -B tools/inspect_forever_liquid.py analyze --assets C:/NoggitLab/Original --terrain-lod --json C:/NoggitLab/liquid-reference.json
python -B tools/inspect_forever_liquid.py analyze --assets C:/NoggitLab/Original --manifest tests/fixtures/forever-liquid-holdout-71037.json --terrain-lod --json C:/NoggitLab/liquid-holdout.json
python -B tools/inspect_forever_liquid.py analyze --assets C:/NoggitLab/Original --manifest tests/fixtures/forever-liquid-neighbor-support-71037.json --tile "34,37" --json C:/NoggitLab/liquid-mode3.json
```

The independent holdout results use the 41-tile manifest alone. For an apron experiment, merge the holdout and support manifests with the following Python code. Save the script outside the repository or run it from your Python console with the repository as its working directory. Set `target` to a new file in an existing external directory.

```python
import json
from pathlib import Path

fixtures = Path("tests/fixtures")
target = Path("C:/NoggitLab/liquid-with-neighbors.json")
holdout = json.loads((fixtures / "forever-liquid-holdout-71037.json").read_text(encoding="utf-8"))
support = json.loads((fixtures / "forever-liquid-neighbor-support-71037.json").read_text(encoding="utf-8"))
for field in ("formatVersion", "product", "build", "map", "wdt"):
    if holdout[field] != support[field]:
        raise ValueError(f"Manifests disagree on {field}")

tiles = holdout["tiles"] + support["tiles"]
if len({(tile["x"], tile["y"]) for tile in tiles}) != len(tiles):
    raise ValueError("The two manifests contain duplicate tiles")
layouts = {}
for layout in holdout["liquidLayouts"] + support["liquidLayouts"]:
    key = (layout["typeId"], layout["selector"])
    if layouts.setdefault(key, layout) != layout:
        raise ValueError(f"Conflicting vertex layouts for {key}")

combined = dict(holdout, corpus="holdout with neighbor support", tiles=tiles,
                liquidLayouts=list(layouts.values()))
with target.open("x", encoding="utf-8") as report:
    json.dump(combined, report, indent=2)
    report.write("\n")
```

Use `--tile` to select the same report rows in each run. The added tiles supply context, and the reports show only the requested tile measurements.

```text
python -B tools/inspect_forever_liquid.py analyze --assets C:/NoggitLab/Original --manifest tests/fixtures/forever-liquid-holdout-71037.json --tile "35,38" --tile "36,38" --tile "37,38" --json C:/NoggitLab/before-neighbor-context.json
python -B tools/inspect_forever_liquid.py analyze --assets C:/NoggitLab/Original --manifest C:/NoggitLab/liquid-with-neighbors.json --tile "35,38" --tile "36,38" --tile "37,38" --json C:/NoggitLab/with-neighbor-context.json
```

To reproduce the completed MALP comparison, load the original and five-tile MALP manifests separately with `load_corpus` from `tools/inspect_forever_liquid.py`. Iterate only over the original 34 tiles and pass `original_tiles | support_tiles` as `neighbors` to `patches.analyze`. Sum `matched` and `compared` under `inferred_tessellation` for both `edges` and `corners`. Both totals should be 676 of 676.

The optional regression accepts the same directory for both corpora. It verifies the independent holdout separately from the original reference measurements.

```text
cmake -S tests -B build-forever-liquid -DNOGGIT_FOREVER_LIQUID_REFERENCE_DIR=C:/NoggitLab/Original -DNOGGIT_FOREVER_LIQUID_HOLDOUT_DIR=C:/NoggitLab/Original
ctest --test-dir build-forever-liquid --output-on-failure -R "forever_liquid_(reference|holdout)_71037"
```
