#!/usr/bin/env python3
# This file is part of Noggit3, licensed under GNU General Public License (version 3).
"""Verify the fixed f4c93e4 publication plan against local, decoded files."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re

from inspect_forever_liquid import BUILD, read_asset
from probe_forever_shoreline import MANIFEST as FIXTURE_PATH, TILE, require

REPO = Path(__file__).resolve().parents[1]
PLAN = REPO / "docs/forever-shoreline-31-26-publication.json"
RECEIPT_PATH = REPO / "docs/forever-shoreline-31-26-comparison.json"
CANDIDATE_COMMIT = "f4c93e46137195cfa874380c85ad8ee4eb19fc59"
DRY_BASELINE_COMMIT = "075765bee5781d468a93370d867930fd7e304c73"
TARGET = {"product": "wowf", "build": BUILD, "map": "Azeroth", "tile": list(TILE)}
FDIDS = {"root": 777717, "lod": 1286884}


def load_json(data):
    def unique_fields(pairs):
        obj = dict(pairs)
        require(len(obj) == len(pairs), "Duplicate JSON field in publication metadata")
        return obj

    return json.loads(data.decode("utf-8"), object_pairs_hook=unique_fields)


def text_digest(data):
    return sha256(data.replace(b"\r\n", b"\n")).hexdigest()


def asset_identity(record):
    return {key: record[key] for key in ("file", "size", "cascContentKey", "sha256")}


def verify_activation(plan):
    activation = plan["activation"]
    require(activation == {"scope": "isolated_development_profile", "replacementMode": "atomic_group",
                           "originalArchiveMode": "read_only", "dependenciesMode": "verify_only",
                           "clientStoppedDuringChanges": True} and activation["clientStoppedDuringChanges"] is True,
            "Activation must be an atomic pair in a stopped, isolated profile with read-only originals")
    checks = plan["effectiveResolutionChecks"]
    expected = [{"phase": phase, "freshClientProcess": True, "replacements": view, "dependencies": "expected"}
                for phase, view in (("before_activation", "original"), ("after_activation", "modified"),
                                    ("after_rollback", "original"))]
    require(checks == expected and all(check["freshClientProcess"] is True for check in checks),
            "Effective resolution checks must cover cold stock, candidate and rollback states")
    evidence = plan["effectiveResolutionEvidence"]
    require(evidence["lookup"] == "file_data_id_in_active_profile" and evidence["requireActualResolverReadback"] is True
            and set(evidence["record"]) == {"active_product_build_profile_and_process", "active_resolution_context",
                                            "file_data_id", "decoded_size_content_key_and_sha256",
                                            "resolution_path_and_encoding_key_when_applicable"},
            "Effective asset readback must include the product, build, context and decoded identity")
    rollback = plan["rollback"]
    capture, restore, observation = (rollback[key] for key in ("captureBeforeFirstMutation", "restore", "verification"))
    require(rollback["requirePriorJournalReconciledBeforeActivation"] is True
            and rollback["requiredAfterAcceptance"] is True and rollback["requiredOnActivationFailureOrUnverifiedResolution"] is True
            and rollback["requiredOnClientAcceptanceFailureOrAbort"] is True,
            "Rollback is mandatory after acceptance and on failure, interruption or missing resolution evidence")
    require(capture["journal"] == "durable" and capture["inventory"] == "all_publisher_owned_mutations"
            and set(capture["include"]) == {"active_build_and_configuration", "content_and_file_resolution_metadata",
                                           "overlays_and_resolution_order", "candidate_owned_local_data_and_cache"}
            and capture["recordPreimageContentAndMetadata"] is True and capture["recordPreviouslyAbsentState"] is True
            and capture["retainUntil"] == "after_rollback_effective_resolution_verified",
            "Rollback must capture every publisher-owned change and retain its preimage through verified restoration")
    require(restore == {"preimages": "restore_exactly", "createdState": "remove", "activationAndResolutionOrder": "restore_exactly"}
            and observation["phase"] == "after_rollback"
            and all(observation[field] is True for field in ("requireUnchangedDependencyIdentities",
                        "requireNoActiveCandidateResolution", "requireJournalReconciled")),
            "Rollback must restore the baseline profile, remove new state and prove the resulting effective identities")


def verify_metadata(plan, fixture_bytes, receipt_bytes):
    require(plan["format"] == "casc-editor.asset-publication"
            and type(plan["formatVersion"]) is int and plan["formatVersion"] == 1 and plan["target"] == TARGET,
            "Expected the version 1 wowf 71037 Azeroth 31,26 publication plan")
    provenance, validation = plan["provenance"], plan["validation"]
    require(provenance["noggitCommit"] == CANDIDATE_COMMIT and provenance["windowsDryTerrainBaselineCommit"] == DRY_BASELINE_COMMIT,
            "The plan does not pin the original experiment and Windows dry-terrain revisions")
    require(provenance["sourceFixtureManifest"] == {"repositoryPath": FIXTURE_PATH.relative_to(REPO).as_posix(),
                                                        "sha256Utf8Lf": text_digest(fixture_bytes)},
            "Source fixture manifest identity differs")
    require(provenance["comparisonReceipt"] == {"repositoryPath": RECEIPT_PATH.relative_to(REPO).as_posix(),
                             "file": "comparison.json", "sha256Utf8Lf": text_digest(receipt_bytes)},
            "Preserved comparison receipt identity differs")
    require(validation["structural"] == "passed" and validation["native_exact"] is False
            and validation["clientAcceptance"] == "pending" and validation["productionLiquidWritesEnabled"] is False,
            "The plan must retain experimental status and disabled production writes")
    require(plan["bundleLayout"] == {"stockDirectory": "stock", "candidateDirectory": "candidate"},
            "The preserved stock and candidate locations must be distinct")
    fixture, receipt = map(load_json, (fixture_bytes, receipt_bytes))
    require(all(fixture[field] == TARGET[field] for field in ("product", "build", "map"))
            and all(receipt[field] == TARGET[field] for field in ("build", "map"))
            and receipt["tile"] == TARGET["tile"] and receipt["native_exact"] is False
            and receipt["structural_validation"] == "passed" and receipt["delivery"] == "experimental_native_pair",
            "The preserved receipt must be for the same structurally validated experimental pair")
    verify_activation(plan)

    tiles = {(tile["x"], tile["y"]): tile for tile in fixture["tiles"]}
    replacements = plan["replacements"]
    require([row["role"] for row in replacements] == list(FDIDS), "Expected exactly ROOT and LOD replacements")
    for row in replacements:
        role = row["role"]
        original, modified = row["original"], row["modified"]
        expected = tiles[TILE][role]
        require(row["fileDataID"] == FDIDS[role] == expected["fileDataID"] and original == asset_identity(expected)
                and receipt["input_root_and_lod"][role] == expected, f"Original {role} identity differs")
        require(modified["file"] == original["file"] and re.fullmatch(r"[0-9a-f]{32}", modified["cascContentKey"])
                and modified["cascContentKey"] != original["cascContentKey"]
                and row["logicalPath"] == "World/Maps/Azeroth/" + original["file"].capitalize()
                and {key: modified[key] for key in ("size", "sha256")} == receipt[role]["after"],
                f"Modified {role} identity differs from the receipt")
    dependencies = [{"role": role, "fileDataID": record["fileDataID"], "expected": asset_identity(record)}
                    for role, record in (("wdt", fixture["wdt"]), *fixture["companions"].items())]
    for tile, records in sorted(tiles.items()):
        if tile != TILE:
            dependencies.extend({"role": role, "tile": list(tile), "fileDataID": records[role]["fileDataID"],
                                 "expected": asset_identity(records[role])} for role in FDIDS)
    require(plan["dependencies"] == dependencies and len(dependencies) == 22
            and len({row["fileDataID"] for row in dependencies + replacements}) == receipt["authenticated_input_count"] == 24,
            "The 22 verify-only dependencies must match the authenticated fixture set")


def verify_files(plan, stock, candidate):
    for row in plan["replacements"]:
        read_asset(stock, row["original"])
        read_asset(candidate, row["modified"])
    for row in plan["dependencies"]:
        read_asset(stock, row["expected"])
    receipt = plan["provenance"]["comparisonReceipt"]
    require(text_digest((candidate / receipt["file"]).read_bytes()) == receipt["sha256Utf8Lf"],
            "Candidate comparison receipt identity differs")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=PLAN)
    parser.add_argument("--stock", type=Path, required=True, help="directory of the 24 decoded stock inputs")
    parser.add_argument("--candidate", type=Path, required=True, help="directory of the emitted ADT pair and receipt")
    args = parser.parse_args()
    try:
        plan = load_json(args.manifest.read_bytes())
        verify_metadata(plan, FIXTURE_PATH.read_bytes(), RECEIPT_PATH.read_bytes())
        verify_files(plan, args.stock, args.candidate)
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.exit(1, f"error: {error}\n")
    print("Verified the pinned publication plan, 24 stock identities, both replacement identities and the receipt.")
    print("Effective client resolution, rendering and rollback evidence remain pending.")


if __name__ == "__main__":
    main()
