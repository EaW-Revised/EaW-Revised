"""The Revised layer's planet finder art (PS-11), for test layers that ship RevisedPlanetSearch.xml."""
import pathlib
import shutil

ICON = "i_eawr_planet_finder.tga"
SOURCE = pathlib.Path(__file__).resolve().parents[3] / "tools/revised_planet_search" / ICON


def install_art(layer: pathlib.Path) -> None:
    textures = pathlib.Path(layer) / "Data/Art/Textures"
    textures.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(SOURCE, textures / ICON)
