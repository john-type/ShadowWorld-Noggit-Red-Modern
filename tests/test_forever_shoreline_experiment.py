# This file is part of Noggit3, licensed under GNU General Public License (version 3).
"""Exercise the fixed Forever shoreline probe with authenticated local assets."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


REPOSITORY = Path(__file__).resolve().parents[1]
TOOLS = REPOSITORY / "tools"
CLI = TOOLS / "probe_forever_shoreline.py"
ROOT = "azeroth_31_26.adt"
LOD = "azeroth_31_26_lod.adt"
REPORT = "comparison.json"
sys.path.insert(0, str(TOOLS))
from forever_liquid_reference.formats import decode_tile, read_chunks


def run_probe(assets, terrain_tool, output, *options):
    return subprocess.run(
        [sys.executable, "-B", str(CLI), "--assets", str(assets), "--terrain-tool", str(terrain_tool),
         "--output", str(output), *options], capture_output=True, text=True
    )


def native_hashes(directory):
    return {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
            for path in directory.iterdir() if path.is_file() and path.suffix in {".adt", ".wdl", ".wdt"}}


def read_report(directory):
    return json.loads((directory / REPORT).read_text(encoding="utf-8"))


def verify_root(case, original, candidate):
    changed = []
    for (tag, baseline), (out_tag, output) in zip(read_chunks(original), read_chunks(candidate), strict=True):
        case.assertEqual(tag, out_tag)
        if baseline == output:
            continue
        case.assertEqual(tag, "MCNK")
        case.assertEqual(baseline[:128], output[:128])
        before = dict(read_chunks(baseline[128:]))
        after = dict(read_chunks(output[128:]))
        case.assertEqual(tuple(before), tuple(after))
        case.assertEqual({name for name in before if before[name] != after[name]}, {"MCVT", "MCNR"})
        for name, width, indices in (("MCVT", 4, [117]), ("MCNR", 3, [108, 109, 117, 125, 126])):
            case.assertEqual(len(before[name]), len(after[name]))
            case.assertEqual([i // width for i in range(0, len(before[name]), width)
                              if before[name][i:i + width] != after[name][i:i + width]], indices)
        changed.append(struct.unpack_from("<II", output, 4))
    case.assertEqual(changed, [(1, 2)])


def verify_lod(case, original, candidate):
    before = dict(read_chunks(original))
    after = dict(read_chunks(candidate))
    case.assertEqual(tuple(before), tuple(after))
    changed = {name for name in before if before[name] != after[name]}
    case.assertTrue({"MLVH", "MASD"} <= changed)
    case.assertLessEqual(changed, {"MLHD", "MLVH", "MLVI", "MLLL", "MLND", "MASD"})
    case.assertEqual(before["MLHD"][:4], after["MLHD"][:4])
    case.assertEqual(before["MLHD"][12:], after["MLHD"][12:])
    old_heights, new_heights = before["MLVH"], after["MLVH"]
    case.assertEqual(len(old_heights), len(new_heights))
    case.assertEqual([i // 4 for i in range(0, len(old_heights), 4)
                      if old_heights[i:i + 4] != new_heights[i:i + 4]], [19471])
    case.assertEqual(struct.unpack_from("<f", new_heights, 19471 * 4), (0.25,))

    old_samples = list(struct.iter_unpack("<4H", before["MASD"]))
    new_samples = list(struct.iter_unpack("<4H", after["MASD"]))
    pairs = list(zip(old_samples, new_samples, strict=True))
    positions = [(index % 132, index // 132) for index, (old, new) in enumerate(pairs) if old != new]
    case.assertEqual(len(positions), 45)
    xs, ys = zip(*positions)
    case.assertEqual((min(xs), min(ys), max(xs), max(ys)), (16, 9, 32, 24))
    case.assertEqual([sum(old[channel] != new[channel] for old, new in pairs) for channel in range(4)],
                     [40, 45, 1, 0])
    seed = 24 * 132 + 16
    case.assertEqual(old_samples[seed], (0x3C00, 0xBE48, 0x38A8, 0))
    case.assertEqual(new_samples[seed], (0, 0, 0, 0))


def verify_report(case, report, *, emitted):
    case.assertEqual(report["build"], "1.60.1.71037")
    case.assertEqual(report["tile"], [31, 26])
    case.assertEqual(report["structural_validation"], "passed")
    case.assertEqual(report["delivery"], "experimental_native_pair" if emitted else "report-only")
    case.assertEqual(report["candidate_files"], [ROOT, LOD] if emitted else [])
    case.assertEqual(report["authenticated_input_count"], 24)
    case.assertIs(report["native_exact"], False)
    case.assertIs(report["liquid"]["native_exact"], False)
    case.assertEqual(report["liquid"]["propagation"]["status"], "consensus_candidate")
    case.assertEqual(len(report["liquid"]["propagation"]["changes"]), 45)
    case.assertEqual(report["liquid"]["masd_overlay"]["changed_words"],
                     {"distance": 40, "direction": 45, "depth": 1, "surface": 0})
    overlaps = report["liquid"]["masd_overlap_comparisons"]
    case.assertEqual(sorted(peer["overlap_samples"] for peer in overlaps), [16] * 4 + [528] * 4)
    case.assertTrue(all(peer["candidate_changed_target_words"] == 0 for peer in overlaps))
    case.assertEqual(len(report["root"]["normal_changes"]), 5)
    case.assertAlmostEqual(report["root"]["above_ocean_square_yards"]["after"], 0.2644370337)
    case.assertEqual(report["lod"]["changed_border_directions"], [])
    levels = report["lod"]["levels"]
    case.assertEqual([level["level"] for level in levels], [0, 1, 2, 3])
    case.assertEqual([len(level["removed_faces"]) for level in levels], [0, 0, 2, 2])
    case.assertEqual([len(level["added_faces"]) for level in levels], [0, 0, 4, 4])
    case.assertEqual([len(level["changed_projection_samples"]) for level in levels], [0, 0, 9, 1])
    for level in levels:
        case.assertLessEqual(level["maximum_added_error_yards"], level["allowed_error_yards"])


def verify_experiment(assets, terrain_tool):
    case = unittest.TestCase()
    original = native_hashes(assets)
    with tempfile.TemporaryDirectory() as temporary:
        scratch = Path(temporary)
        report_folder = scratch / "report-only"
        report_only = run_probe(assets, terrain_tool, report_folder)
        case.assertEqual(report_only.returncode, 0, report_only.stdout + report_only.stderr)
        case.assertEqual({path.name for path in report_folder.iterdir()}, {REPORT})
        report = read_report(report_folder)
        verify_report(case, report, emitted=False)

        candidate_folder = scratch / "isolated-pair"
        emitted = run_probe(assets, terrain_tool, candidate_folder, "--emit-experimental")
        case.assertEqual(emitted.returncode, 0, emitted.stdout + emitted.stderr)
        case.assertEqual({path.name for path in candidate_folder.iterdir()}, {ROOT, LOD, REPORT})
        generated_report = read_report(candidate_folder)
        verify_report(case, generated_report, emitted=True)
        payload_fields = {"delivery", "candidate_files"}
        case.assertEqual({name for name in report if report[name] != generated_report[name]}, payload_fields)
        root_before, lod_before = ((assets / name).read_bytes() for name in (ROOT, LOD))
        root_after, lod_after = ((candidate_folder / name).read_bytes() for name in (ROOT, LOD))
        verify_root(case, root_before, root_after)
        verify_lod(case, lod_before, lod_after)
        old = decode_tile(31, 26, root_before, lod_before)
        new = decode_tile(31, 26, root_after, lod_after)
        case.assertEqual(old.cells, new.cells)
        case.assertEqual(old.depth, new.depth)
        case.assertEqual(old.visibility, new.visibility)
        case.assertEqual(sum(a != b for left, right in zip(old.terrain, new.terrain, strict=True)
                             for a, b in zip(left, right, strict=True)), 1)
        case.assertEqual(old.terrain_cell(14, 22)[-1], -2.7044119834899902)
        case.assertEqual(new.terrain_cell(14, 22)[-1], 0.25)
        for key, generated in (("root", root_after), ("lod", lod_after)):
            case.assertEqual(generated_report[key]["after"],
                             {"size": len(generated), "sha256": hashlib.sha256(generated).hexdigest()})

        old_report = (candidate_folder / REPORT).read_bytes()
        duplicate = run_probe(assets, terrain_tool, candidate_folder, "--emit-experimental")
        case.assertNotEqual(duplicate.returncode, 0)
        case.assertEqual((candidate_folder / REPORT).read_bytes(), old_report)
        case.assertEqual((candidate_folder / ROOT).read_bytes(), root_after)
        case.assertEqual((candidate_folder / LOD).read_bytes(), lod_after)

        missing_output = scratch / "missing-tool-output"
        missing_tool = run_probe(assets, scratch / "missing-terrain-tool", missing_output, "--emit-experimental")
        case.assertNotEqual(missing_tool.returncode, 0)
        case.assertFalse(missing_output.exists())

        corrupt = scratch / "corrupt"
        corrupt.mkdir()
        tampered = bytearray((assets / "azeroth.wdt").read_bytes())
        tampered[-1] ^= 1
        (corrupt / "azeroth.wdt").write_bytes(tampered)
        corrupt_output = scratch / "corrupt-output"
        refused = run_probe(corrupt, terrain_tool, corrupt_output, "--emit-experimental")
        case.assertNotEqual(refused.returncode, 0)
        case.assertRegex(refused.stdout.lower() + refused.stderr.lower(), r"sha-?256|digest|hash")
        case.assertFalse(corrupt_output.exists())
        case.assertEqual(set(scratch.iterdir()), {report_folder, candidate_folder, corrupt})
    case.assertEqual(native_hashes(assets), original)
    print("Verified the exact Forever shoreline report and opt-in native pair without modifying the inputs")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--assets", type=Path, required=True)
    parser.add_argument("--terrain-tool", type=Path, required=True)
    args = parser.parse_args()
    verify_experiment(args.assets, args.terrain_tool)


if __name__ == "__main__":
    main()
