"""Build the optional Revised game-data layer from private advisor takes."""
from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import re
import shutil
import xml.etree.ElementTree as ET

VOICES = (("empire", "Empire", "f0_fx"), ("rebel", "Rebel", "plain"),
          ("underworld", "Underworld", "f0_fx"))
SKIP_LOCAL = "964037908"
# The layer configuration files the repository owns: their path in the layer and
# their template under tools/. The installer writes them; a kit or a release takes
# them from its own commit (tools/release/finish_kit.py, cut_kit.py), so a layer
# folder only has to carry the private part. Each must equal its row in
# tools/release/revised-layer-manifest.json (tests/ci/test_package_release.py).
REPO_LAYER_FILES = {
    "Data/XML/SelectionControls.xml": "revised_gift_sfx/SelectionControls.xml",
    "Data/XML/SFXEventFilesAdditions.xml": "revised_gift_sfx/SFXEventFilesAdditions.xml",
    "Data/XML/RevisedGiftSFX.xml": "revised_gift_sfx/RevisedGiftSFX.xml",
    "Data/XML/RevisedPlanetSearch.xml": "revised_planet_search/RevisedPlanetSearch.xml",
    # The finder's minimap button icon (PS-11), project art.
    "Data/Art/Textures/i_eawr_planet_finder.tga": "revised_planet_search/i_eawr_planet_finder.tga",
    "Data/XML/RevisedBuildTray.xml": "revised_build_tray/RevisedBuildTray.xml",
    "Data/XML/RevisedBuildTrayGroups.xml": "revised_build_tray/RevisedBuildTrayGroups.xml",
    "Data/XML/RevisedMpChat.xml": "revised_mp_chat/RevisedMpChat.xml",
    "Data/XML/RevisedMpRoster.xml": "revised_build_tray/RevisedMpRoster.xml",
    "Data/XML/RevisedTweaks.xml": "revised_tweaks/RevisedTweaks.xml",
    "Data/XML/RevisedFeatures.xml": "revised_features/RevisedFeatures.xml",
    "Data/XML/RevisedFixes.xml": "revised_fixes/RevisedFixes.xml",
    "Data/XML/RevisedIncomeBreakdown.xml": "revised_income_breakdown/RevisedIncomeBreakdown.xml",
    "Data/XML/RevisedLightScale.xml": "revised_light_scale/RevisedLightScale.xml",
    # The Revised logo the launcher shows for the built-in Revised row (Revised/ is the first folder it looks in, an .ico
    # first); the same file is the EAWR.exe and Revised Launcher.exe icon (apps/launcher). Owner art (12-01).
    "revised.ico": "revised_icon/revised.ico",
}
# sha256 of every earlier shipped version of the layer configuration files. A
# destination file equal to one of these (or to the current template) was never
# hand-edited, so the installer may update it; anything else is the owner's.
KNOWN_TEMPLATES = {
    "RevisedPlanetSearch.xml": frozenset({
        "809ffab5a9d901a7cc31ae4a3a946a239d9efe940c00627253d264905316becb",
        "d4c0dc2125bd528de275c1e65d42e731a47b3afaa4ecfa75c461e57887834916",
        "2742807e69106b97896574e0d6076632d6ec78ee7c8ac8d86863e454eaa2fdaa"}),
    "i_eawr_planet_finder.tga": frozenset(),
    "RevisedBuildTray.xml": frozenset({
        "3948efca4b18893e8e5115c276388c66c85c293aed9dcd5479b0fcb6fe3885e3",
        "b8ceec600211b402f1cde59b6bf2661b5ff32c0f55fa15baf04b269d6be51702",
        "25316256074227093717e5df1fc86a4116385ed7e2a8c65563085aceae1210a6",
        "9d7f2ca9ba55cf4ef6fa2d09e3a1fee224b24ff47762e426bd6b24635816c077",
        "aef644c3cd5efdd1208125b81ea79b0d3e4ded393f5fabb866ce6de643e7ce0b",
        "8bbc3b8d5d98b8ea2fb6da76eca5809084124b8ab27a080ee5f2c688a3839b99"}),
    "RevisedBuildTrayGroups.xml": frozenset(),
    "RevisedMpChat.xml": frozenset(),
    "RevisedMpRoster.xml": frozenset(),
    "RevisedTweaks.xml": frozenset(),
    "RevisedFeatures.xml": frozenset({
        "624a53bf6bd8e39d806da11aee852ac8f604e865c406e8a0670c4ca1461d5d13",
        "f78aeba9ff901904b364d8ef85852b5c76a71c5e3e8080dfce1adf6db956a98d",
        "0ff6d02aff0c4e6b1a7108df45814a83e1640a2266cfaa2b244324f915c1a224"}),
    "RevisedFixes.xml": frozenset(),
    "RevisedIncomeBreakdown.xml": frozenset(),
    "RevisedLightScale.xml": frozenset(),
    "revised.ico": frozenset(),
    "SelectionControls.xml": frozenset({
        "1fea04d62f745b14dd6b6687184f0322805c46246d4e481e8856d4129fa98c17",
        "ce653c486d245cc3168c5ce112b88b4c7632655377a63c6b1653335c92b2385d"}),
    "SFXEventFilesAdditions.xml": frozenset({
        "3f418c91cd83797506ef992676014df4c852e842976768fb11c84d7801f51eef"}),
    "RevisedGiftSFX.xml": frozenset({
        "20b0e80f3be6c3b0dadc32c6a4f0691bdc716a1da7d6b64c2cfdb7bdfd47c680",
        "83a44237b6679fe082af1f6fd48e2ca7831f44ec5bbc25d30966d03a23894238"}),
}


def install(source: Path, destination: Path, force: bool = False,
            kept: list[str] | None = None) -> dict[str, dict[str, int]]:
    destination = destination.resolve()
    repository = Path(__file__).resolve().parents[1]
    if destination.is_relative_to(repository):
        raise ValueError("Install private voices outside the repository")
    # Accept either the layer folder itself or its parent; its public name is Revised.
    if destination.name != "Revised":
        destination = destination / "Revised"
    events = ET.Element("SFXEvents")
    # Keep the recoverable configuration byte-identical on every platform.
    tools = Path(__file__).parent
    config_bytes = {name: (tools / template).read_bytes() for name, template in REPO_LAYER_FILES.items()}
    copies = []
    counts = {}
    # Validate the complete selection before changing the destination.
    for voice, faction, suffix in VOICES:
        counts[faction] = {}
        for action, expected in (("allunits", 7), ("localunits", 4)):
            pattern = re.compile(rf"{action}_(\d+)_{suffix}\.wav")
            files = []
            for path in sorted((source / voice).glob("*.wav")):
                match = pattern.fullmatch(path.name)
                if match and not (action == "localunits" and match[1] == SKIP_LOCAL):
                    files.append(path)
            if len(files) != expected:
                raise ValueError(f"{voice}/{action}: expected {expected} approved takes, found {len(files)}")
            counts[faction][action] = len(files)
            event_name = f"Revised_Selection_{faction}_{action}"
            event = ET.SubElement(events, "SFXEvent", Name=event_name)
            for tag, value in (("Is_2D", "Yes"), ("Is_HUD_VO", "Yes"),
                               ("Localize", "Yes"), ("Play_Sequentially", "Yes")):
                ET.SubElement(event, tag).text = value
            samples = []
            for path in files:
                relative = Path("Revised", voice, path.name)
                samples.append((Path("Data/Audio/SFX") / relative).as_posix())
                copies.append((path, destination / "Data" / "Audio" / "SFX" / relative))
            ET.SubElement(event, "Samples").text = "\n".join(samples)
    for source_file, target in copies:
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source_file, target)
    xml_root = destination / "Data" / "XML"
    xml_root.mkdir(parents=True, exist_ok=True)
    for filename, root in (("RevisedSelectionSFX.xml", events),):
        ET.indent(root)
        temporary = xml_root / (filename + ".tmp")
        ET.ElementTree(root).write(temporary, encoding="utf-8", xml_declaration=True)
        temporary.replace(xml_root / filename)
    # Gift WAVs are optional and owner-managed: configuration only, no audio copies.
    # Each at its own path in the layer (the XML under Data/XML, the logo at the layer root).
    for name, contents in config_bytes.items():
        filename = Path(name).name
        target = destination / name
        if not force and target.exists():
            existing = hashlib.sha256(target.read_bytes()).hexdigest()
            if existing != hashlib.sha256(contents).hexdigest()                     and existing not in KNOWN_TEMPLATES[filename]:
                if kept is not None:
                    kept.append(filename)
                continue
        target.parent.mkdir(parents=True, exist_ok=True)
        temporary = target.with_name(filename + ".tmp")
        temporary.write_bytes(contents)
        temporary.replace(target)
    return counts


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True, help="Private voice source root")
    parser.add_argument("--destination", type=Path, required=True, help="Revised layer folder or its parent, outside the repository")
    parser.add_argument("--force", action="store_true", help="Replace hand-edited configuration files with the shipped templates")
    args = parser.parse_args()
    kept: list[str] = []
    for faction, counts in install(args.source, args.destination, args.force, kept).items():
        print(f"{faction}: {counts['allunits']} all-units, {counts['localunits']} local-units takes")
    if kept:
        print(f"Kept your edited {', '.join(kept)} (use --force to reset to the shipped version)")
    print(f"Layer: {args.destination.resolve() if args.destination.name == 'Revised' else args.destination.resolve() / 'Revised'}")


if __name__ == "__main__":
    main()
