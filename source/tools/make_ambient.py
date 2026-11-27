"""Generate the Ambient app's native menu (Ambient.xml) and its one-image DB. IDs match src/plugins/ambient.cpp."""

import struct
import zlib
from pathlib import Path
from xml.etree import ElementTree as ET
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

MANIFESTS = Path(__file__).resolve().parents[1] / "native/manifests"
MODES = ["Sport", "Comfort", "Eco Pro"]
KNOWN = {3: "bronze", 7: "white", 8: "blue"}          # car-verified slots of this G30
SLOTS = list(KNOWN) + [n for n in range(15) if n not in KNOWN]


def add(parent, tag, **attrs):
    return ET.SubElement(parent, tag, {key: str(value) for key, value in attrs.items()})


def model(parent, number):
    add(parent, "raDataModel", id=number, modelType="Richtext")


def page(states, number, title, parent=None):
    attrs = {"id": number, "text": title}
    if parent is not None:
        attrs["parentId"] = parent
    return add(states, "hmiState", **attrs)


def app(title, weight):
    root = ET.Element("pluginApps")
    plugin = add(root, "pluginApp", applicationType="VehicleInformation",
                 applicationWeight=weight, text=title)
    entry = add(plugin, "entryButton", id=1, action=10)
    add(add(entry, "properties"), "property", id=23, value=2)
    actions, models, states = (add(plugin, tag) for tag in ("actions", "models", "hmiStates"))
    add(actions, "hmiAction", id=10, target=100)
    return root, actions, models, states


def png(width, height, rgba):
    """A solid-colour PNG, without Pillow."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + bytes(rgba) * width for _ in range(height))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def slot_text(n):
    return f"Colour {n} ({KNOWN[n]})" if n in KNOWN else f"Colour {n} (once learned)"


def main():
    root, actions, models, states = app("Ambient", 247)
    for i in range(5):
        model(models, 50 + i)
    main_state = page(states, 100, "Ambient")
    comps = add(main_state, "components")
    add(comps, "label", id=50, model=50)
    add(actions, "raAction", id=20)
    add(comps, "button", id=20, action=20, text="Follow driving mode: on / off")
    for g, title in enumerate(MODES + ["Pick colour now"]):
        add(actions, "hmiAction", id=11 + g, target=101 + g)
        add(comps, "button", id=11 + g, action=11 + g,
            text=f"{title} colour" if g < 3 else title)
        sub = add(page(states, 101 + g, f"{title} colour" if g < 3 else title, 100), "components")
        add(sub, "label", id=51 + g, model=51 + g)
        rows = ([(0, "Leave as is"), (1, "Use the colour showing now")] if g < 3 else [])
        rows += [(2 + n, slot_text(n)) for n in SLOTS]
        for k, text in rows:
            ident = 110 + 17 * g + k        # ambient.cpp kRowBase / kRows
            add(actions, "raAction", id=ident)
            add(sub, "button", id=ident, action=ident, text=text)
    ET.indent(root, space="  ")
    ET.ElementTree(root).write(MANIFESTS / "Ambient.xml", encoding="utf-8", xml_declaration=True)
    with ZipFile(MANIFESTS / "Ambient_ALL_Images.zip", "w", ZIP_DEFLATED) as archive:
        archive.writestr(ZipInfo("59470.png"), png(8, 8, (255, 140, 60, 255)), ZIP_DEFLATED)


if __name__ == "__main__":
    main()
