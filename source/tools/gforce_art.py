"""Generate the G-Force RHMI resources.

Writes native/manifests/GForce.manifest, GForce.xml, GForce_ALL_Images.zip, src/plugins/gforce_assets.h and a
preview PNG in native/build. Layout targets the content area LaunchDeck uses (x 52..1156, y 10..430).

The friction circle is a 12 x 12 grid of small image components; each shows nothing or one dot at one of 3 x 3
sub-positions, in four brightness levels (live dot + fading trail). The plugin only swaps the image of cells that
changed, so a frame costs a handful of updateModel calls and the images stay tiny (37 of 30 x 30 px).
"""
from io import BytesIO
from pathlib import Path
from xml.etree import ElementTree as ET
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

from PIL import Image, ImageDraw

from launch_art import font
from make_bars import add_props

NATIVE = Path(__file__).resolve().parents[1] / "native"
PLUGIN = NATIVE / "manifests"
NAME, TITLE = "GForce", "G-Force"
CONNECTOR = 250     # must be unique among the car's plugins (100/102/104/115/120/201/210/217/218 taken)
WEIGHT = 250

# Image IDs: a private block below BoostDeck's 55000.. range.
BACKGROUND = 52500
CELL_BASE = 52510   # + 0 empty, + 1 + level * 9 + sub
LEVELS = 4

LEFT, TOP, WIDTH, HEIGHT = 52, 10, 1104, 420
CELLS, SUB, CELL = 12, 3, 30
GRID_X, GRID_Y = 72, 24
RADIUS = CELLS * CELL // 2            # 180 px = 1.2 g
SCALE_G = 1.2

STATE = 100
ACTIONS = (("ResetSession", "Reset session peaks"), ("ResetRecords", "Reset all-time records"),
           ("SetZero", "Set zero (parked, level ground)"), ("SwapLateral", "Swap left / right"),
           ("SwapLongitudinal", "Swap accel / brake"))
ACTION_BASE = 41

# Text models (contiguous, the plugin indexes them from TEXT_BASE).
TEXT_BASE = 51
M_LAT, M_LON, M_STATUS, M_ABOVE, M_INFO = 51, 52, 53, 54, 55
M_SESSION, M_RECORD = 56, 61          # 5 each: accel, brake, left, right, combined
TEXT_COUNT = 15
M_BACKGROUND = 50
CELL_MODEL_BASE = 600

INK, MUTED, ACCENT, RING = "#f3f5f8", "#8a96a8", (255, 59, 48), (58, 70, 88)
PANEL, CARD, CARD_EDGE = (16, 20, 27), (25, 31, 41), (52, 63, 80)
ROWS = ("ACCEL", "BRAKE", "LEFT", "RIGHT", "COMBINED")


def background():
    image = Image.new("RGBA", (WIDTH, HEIGHT), PANEL + (255,))
    draw = ImageDraw.Draw(image)
    draw.rounded_rectangle((0, 0, WIDTH - 1, HEIGHT - 1), radius=18, outline=CARD_EDGE, width=2)
    cx, cy = GRID_X - LEFT + RADIUS, GRID_Y - TOP + RADIUS
    draw.ellipse((cx - RADIUS, cy - RADIUS, cx + RADIUS, cy + RADIUS), fill=CARD + (255,), outline=CARD_EDGE, width=3)
    for g in (0.5, 1.0):
        r = round(RADIUS * g / SCALE_G)
        draw.ellipse((cx - r, cy - r, cx + r, cy + r), outline=RING, width=2)
        draw.text((cx + r - 4, cy + 4), f"{g:.1f}", font=font(15, condensed=True), anchor="rt", fill=MUTED)
    draw.line((cx - RADIUS, cy, cx + RADIUS, cy), fill=RING, width=1)
    draw.line((cx, cy - RADIUS, cx, cy + RADIUS), fill=RING, width=1)
    small = font(16, condensed=True)
    draw.text((cx, cy - RADIUS + 10), "ACCEL", font=small, anchor="mt", fill=MUTED)
    draw.text((cx, cy + RADIUS - 10), "BRAKE", font=small, anchor="mb", fill=MUTED)
    draw.text((cx - RADIUS + 10, cy - 4), "L", font=small, anchor="lb", fill=MUTED)
    draw.text((cx + RADIUS - 10, cy - 4), "R", font=small, anchor="rb", fill=MUTED)
    x0 = 488 - LEFT
    draw.rounded_rectangle((x0, 10, WIDTH - 12, 112), radius=14, fill=CARD + (255,), outline=CARD_EDGE, width=2)
    draw.rounded_rectangle((x0, 118, WIDTH - 12, 386), radius=14, fill=CARD + (255,), outline=CARD_EDGE, width=2)
    return image


def cell(level, sub):
    image = Image.new("RGBA", (CELL, CELL))
    if level < 0:
        return image
    draw = ImageDraw.Draw(image)
    step = CELL / SUB
    x = (sub % SUB + 0.5) * step
    y = (sub // SUB + 0.5) * step
    if level == 0:
        draw.ellipse((x - 5, y - 5, x + 5, y + 5), fill=ACCENT + (255,))
        draw.ellipse((x - 2, y - 2, x + 2, y + 2), fill=(255, 255, 255, 255))
    else:
        r, alpha = ((4, 200), (3.5, 130), (3, 70))[level - 1]
        draw.ellipse((x - r, y - r, x + r, y + r), fill=ACCENT + (alpha,))
    return image


def assets():
    images = {BACKGROUND: background(), CELL_BASE: cell(-1, 0)}
    for level in range(LEVELS):
        for sub in range(SUB * SUB):
            images[CELL_BASE + 1 + level * 9 + sub] = cell(level, sub)
    return images


def save_xml(doc, name):
    ET.indent(doc, space="  ")
    ET.ElementTree(doc).write(PLUGIN / name, encoding="utf-8", xml_declaration=True)


def manifest():
    doc = ET.parse(PLUGIN / "LaunchDeck.manifest").getroot()
    doc.find("name").text = NAME
    doc.find("file").text = "{pluginDir}/" + NAME
    doc.find("config/dependencies/pluginAppConnector/id").text = str(CONNECTOR)
    params = doc.find("config/parameters")
    params.find("DescFile").text = f"{{pluginDir}}/{NAME}.xml"
    params.find("ImageDBFile").text = f"{{pluginDir}}/{NAME}_ALL_Images.zip"
    save_xml(doc, f"{NAME}.manifest")


def labels():
    """[(text or None, model or None, x, y, w, h)]"""
    items = [("LATERAL", None, 500, 18, 320, 34), (None, M_LAT, 500, 52, 320, 54),
             ("LONGITUDINAL", None, 830, 18, 310, 34), (None, M_LON, 830, 52, 310, 54),
             ("SESSION", None, 700, 122, 200, 34), ("RECORD", None, 920, 122, 220, 34)]
    for i, row in enumerate(ROWS):
        y = 156 + 38 * i
        items += [(row, None, 500, y, 190, 38), (None, M_SESSION + i, 700, y, 200, 38),
                  (None, M_RECORD + i, 920, y, 220, 38)]
    items += [(None, M_ABOVE, 500, 348, 640, 36), (None, M_INFO, 500, 392, 650, 36),
              (None, M_STATUS, 56, 390, 430, 38)]
    return items


def description():
    doc = ET.Element("pluginApps")
    app = ET.SubElement(doc, "pluginApp", applicationType="VehicleInformation",
                        applicationWeight=str(WEIGHT), text=TITLE)
    entry = ET.SubElement(app, "entryButton", id="1", action="10")
    ET.SubElement(ET.SubElement(entry, "properties"), "property", id="23", value="2")
    actions = ET.SubElement(app, "actions")
    ET.SubElement(actions, "hmiAction", id="10", target=str(STATE))
    for i in range(len(ACTIONS)):
        ET.SubElement(actions, "raAction", id=str(ACTION_BASE + i))
    models = ET.SubElement(app, "models")
    ET.SubElement(models, "imageIdModel", id=str(M_BACKGROUND), imageId=str(BACKGROUND))
    for i in range(TEXT_COUNT):
        ET.SubElement(models, "raDataModel", id=str(TEXT_BASE + i), modelType="Richtext")
    for i in range(CELLS * CELLS):
        ET.SubElement(models, "imageIdModel", id=str(CELL_MODEL_BASE + i), imageId=str(CELL_BASE))
    page = ET.SubElement(ET.SubElement(app, "hmiStates"), "hmiState", id=str(STATE), text=TITLE)
    options = ET.SubElement(page, "optionComponents")
    for i, (_, text) in enumerate(ACTIONS):
        ET.SubElement(options, "button", id=str(30 + i), action=str(ACTION_BASE + i), text=text)
    content = ET.SubElement(page, "components")
    component = [200]

    def place(tag, geometry, model=None, text=None):
        element = ET.SubElement(content, tag, id=str(component[0]))
        component[0] += 1
        if model is not None:
            element.set("model", str(model))
        if text is not None:
            element.set("text", text)
        add_props(element, *geometry, image=tag == "image")

    place("image", (LEFT, TOP, WIDTH, HEIGHT), model=M_BACKGROUND)
    for i in range(CELLS * CELLS):
        place("image", (GRID_X + (i % CELLS) * CELL, GRID_Y + (i // CELLS) * CELL, CELL, CELL), model=CELL_MODEL_BASE + i)
    for text, model, *geometry in labels():
        place("label", geometry, model=model, text=text)
    save_xml(doc, f"{NAME}.xml")


def header():
    names = "".join(f"    kGfAction{name} = {ACTION_BASE + i}u,\n" for i, (name, _) in enumerate(ACTIONS))
    (NATIVE / "src" / "plugins" / "gforce_assets.h").write_text(f"""// Generated by tools/gforce_art.py.
#ifndef GFORCE_ASSETS_H
#define GFORCE_ASSETS_H
enum GfIds {{
    kGfState = {STATE}u,
{names}    kGfModelLateral = {M_LAT}u, kGfModelLongitudinal = {M_LON}u, kGfModelStatus = {M_STATUS}u,
    kGfModelAbove = {M_ABOVE}u, kGfModelInfo = {M_INFO}u, kGfModelSession = {M_SESSION}u, kGfModelRecord = {M_RECORD}u,
    kGfTextModelBase = {TEXT_BASE}u, kGfTextModels = {TEXT_COUNT}u,
    kGfCellModelBase = {CELL_MODEL_BASE}u, kGfCellImageBase = {CELL_BASE}u
}};
#endif
""")


def archive(images):
    with ZipFile(PLUGIN / f"{NAME}_ALL_Images.zip", "w", ZIP_DEFLATED) as zip_file:
        for identifier in sorted(images):
            data = BytesIO()
            images[identifier].save(data, format="PNG", optimize=True)
            zip_file.writestr(ZipInfo(f"{identifier}.png"), data.getvalue(), ZIP_DEFLATED)


def preview(images, path):
    """A cornering sample: the dot left of centre under braking, its trail, and placeholder label boxes."""
    screen = Image.new("RGBA", (1280, 480), (0, 0, 0, 255))
    screen.alpha_composite(images[BACKGROUND], (LEFT, TOP))
    draw = ImageDraw.Draw(screen)
    trail = [(10, 22), (11, 22), (12, 21), (13, 21), (14, 20), (15, 20), (16, 19), (17, 19), (18, 18)]
    for age, (column, row) in reversed(list(enumerate(trail))):
        level = 0 if age == 0 else 1 + (age - 1) * 3 // (len(trail) - 1)
        c, r = column // SUB, row // SUB
        sub = (row % SUB) * SUB + column % SUB
        screen.alpha_composite(images[CELL_BASE + 1 + level * 9 + sub], (GRID_X + c * CELL, GRID_Y + r * CELL))
    sample = {M_LAT: "0.67 g  LEFT", M_LON: "0.32 g  BRAKE", M_STATUS: "Live", M_ABOVE: "Above 0.5 g  0:12",
              M_INFO: "Raw +0.55 / -0.52   Zero -0.12 / -0.20"}
    for i in range(5):
        sample[M_SESSION + i] = "0.71 g"
        sample[M_RECORD + i] = "0.94 g"
    for text, model, x, y, w, h in labels():
        draw.rectangle((x, y, x + w, y + h), outline=(40, 48, 60))
        draw.text((x + 4, y + h / 2), text or sample.get(model, ""), font=font(24 if model else 20, condensed=True),
                  anchor="lm", fill=INK if model else MUTED)
    screen.convert("RGB").save(path)


if __name__ == "__main__":
    images = assets()
    manifest()
    description()
    header()
    archive(images)
    out = NATIVE / "build"
    out.mkdir(exist_ok=True)
    preview(images, out / "gforce_preview.png")
    print(f"{len(images)} images written")
