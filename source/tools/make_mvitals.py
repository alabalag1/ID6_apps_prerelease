"""Generate the M Vitals layout and artwork. Stays inside WarmDeck's envelope (32,14 / 1160x428), proven on the G30."""
from io import BytesIO
from pathlib import Path
from xml.etree import ElementTree as ET
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

from PIL import Image, ImageDraw

from make_bars import add_props

PLUGIN = Path(__file__).resolve().parents[1] / "native" / "manifests"
BAR_FIRST, STEPS, NO_BAR, BACKGROUND = 62600, 20, 62699, 62650
TILE_W, TILE_H, GAP = 284, 208, 8
BAR_W = 252


def main():
    tree = ET.Element("pluginApps")
    app = ET.SubElement(tree, "pluginApp", applicationType="VehicleInformation",
                        applicationWeight="207", text="M Vitals")
    entry = ET.SubElement(app, "entryButton", id="1", action="10")
    ET.SubElement(ET.SubElement(entry, "properties"), "property", id="23", value="2")
    actions = ET.SubElement(app, "actions")
    ET.SubElement(actions, "hmiAction", id="10", target="100")
    for action in (41, 42, 43, 44):   # Engine, Thermals, Fuel & ignition, Reset peaks (mvitals.cpp addHandler)
        ET.SubElement(actions, "raAction", id=str(action))
    models = ET.SubElement(app, "models")
    state = ET.SubElement(ET.SubElement(app, "hmiStates"), "hmiState", id="100", text="M Vitals")
    options = ET.SubElement(state, "optionComponents")   # before components, as in ShiftDeck / LaunchDeck
    content = ET.SubElement(state, "components")

    def place(tag, identifier, model, geometry):
        component = ET.SubElement(content, tag, id=str(identifier), model=str(model))
        add_props(component, *geometry, image=tag == "image")

    ET.SubElement(models, "imageIdModel", id="65", imageId=str(BACKGROUND))
    place("image", 200, 65, (32, 14, 1160, 428))
    for i in range(8):
        x, y = 32 + (i % 4) * (TILE_W + GAP), 14 + (i // 4) * (TILE_H + 12)
        for model in (300 + i, 310 + i, 320 + i):   # caption, value, sub line
            ET.SubElement(models, "raDataModel", id=str(model), modelType="Richtext")
        ET.SubElement(models, "imageIdModel", id=str(330 + i), imageId=str(BAR_FIRST))
        place("label", 400 + i, 300 + i, (x + 16, y + 10, BAR_W, 40))
        place("label", 410 + i, 310 + i, (x + 16, y + 52, BAR_W, 72))
        place("image", 420 + i, 330 + i, (x + 16, y + 134, BAR_W, 14))
        place("label", 430 + i, 320 + i, (x + 16, y + 156, BAR_W, 44))
    for identifier, action, text in ((30, 41, "Engine"), (31, 42, "Thermals"), (32, 43, "Fuel & ignition"),
                                     (33, 44, "Reset peaks")):
        ET.SubElement(options, "button", id=str(identifier), action=str(action), text=text)
    ET.indent(tree, space="  ")
    ET.ElementTree(tree).write(PLUGIN / "MVitals.xml", encoding="utf-8", xml_declaration=True)

    with ZipFile(PLUGIN / "MVitals_ALL_Images.zip", "w", ZIP_DEFLATED) as archive:
        def save(identifier, image):
            buffer = BytesIO()
            image.save(buffer, format="PNG", optimize=True)
            archive.writestr(ZipInfo(f"{identifier}.png"), buffer.getvalue(), ZIP_DEFLATED)

        image = Image.new("RGBA", (1160, 428))
        draw = ImageDraw.Draw(image)
        for i in range(8):
            x, y = (i % 4) * (TILE_W + GAP), (i // 4) * (TILE_H + 12)
            draw.rounded_rectangle((x, y, x + TILE_W - 1, y + TILE_H - 1), radius=14, fill="#151b23")
            draw.rectangle((x + 16, y + 4, x + 16 + 48, y + 6), fill=("#1c69d4", "#6f2da8", "#e22718")[i % 3])
        save(BACKGROUND, image)
        for step in range(STEPS + 1):
            image = Image.new("RGBA", (BAR_W, 14))
            draw = ImageDraw.Draw(image)
            draw.rounded_rectangle((0, 0, BAR_W - 1, 13), radius=5, fill="#2a3442")
            if step:
                color = "#2f8ff0" if step < 15 else "#f08a2f" if step < 19 else "#e22718"
                draw.rounded_rectangle((0, 0, max(10, round(BAR_W * step / STEPS)) - 1, 13), radius=5, fill=color)
            save(BAR_FIRST + step, image)
        save(NO_BAR, Image.new("RGBA", (BAR_W, 14)))


if __name__ == "__main__":
    main()
