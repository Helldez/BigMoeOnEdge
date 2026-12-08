#!/usr/bin/env python3
"""Adds or refreshes a device photograph from Wikimedia Commons, credit and all.

    python3 scripts/device-photo.py "File:Some part.jpg" memory-ddr5.jpg \\
        --id memory-ddr5 --alt "A memory module" --kind memory --before memory

The photographs the Machine screen shows a device with (catalog/devices.json, docs/screens.md) are
all from Commons, and naming the file is the only choice made by hand. From the file's page this
reads the author, the licence and the source page, and refuses a licence that does not allow
redistribution: only CC0, public domain, CC BY and CC BY-SA are taken. It then downloads the image
scaled by Commons, turns it to sRGB, drops every piece of metadata (EXIF, XMP, ICC, comments),
scales it to the photographs' common width and writes it under ui/public/devices/photos as NAME
(.jpg or .png, by its extension). Last, it writes the credit: the row of devices.json whose `src`
is the photo gets `credit`, `license` and `source`, and the photo list in THIRD_PARTY_LICENSES its
line. A photo with no row yet needs `--id`, `--alt` and at least one match field; the row is put
before `--before` (a row id), else before the first fallback row, so specific rows stay first.

A photo whose part fills only some of the frame takes `--crop LEFT,TOP,RIGHT,BOTTOM`, the edges as
fractions of the original's width and height (0,0,1,1 is the whole frame), so the plate shows the
part rather than the table it lies on. The crop is kept in the row as `crop` and used again when the
script is run without one.

Running it again with the same arguments changes nothing. Needs Pillow; the requests carry a
generic User-Agent and nothing else.
"""
import argparse
import html
import io
import json
import os
import re
import sys
import urllib.parse
import urllib.request

from PIL import Image, ImageCms, ImageOps

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CATALOG = os.path.join(ROOT, "catalog", "devices.json")
LICENSES = os.path.join(ROOT, "THIRD_PARTY_LICENSES")
PHOTOS = os.path.join(ROOT, "ui", "public", "devices", "photos")
API = "https://commons.wikimedia.org/w/api.php"
USER_AGENT = "BigMoeOnEdge-device-photo-script (https://github.com/Helldez/BigMoeOnEdge)"

# Every photograph is this wide (the plate draws it smaller; twice the plate's width for sharp
# screens). Taller than wide is allowed, up to MAX_HEIGHT.
WIDTH = 800
MAX_HEIGHT = 1000
# A photo is a few dozen KB; JPEG quality steps down until it fits, never below the floor.
MAX_BYTES = 150 * 1024
QUALITIES = (85, 80, 75, 70)

# Licences that allow redistribution with credit, as Commons writes their short names.
ACCEPTED = re.compile(r"^(CC0( 1\.0)?|Public domain|CC BY(-SA)? \d\.\d( [A-Za-z-]+)?)$")


def fail(msg):
    print(f"device-photo: {msg}", file=sys.stderr)
    sys.exit(1)


def fetch(url):
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(req, timeout=60) as r:
        return r.read()


def plain(value):
    """Commons metadata is HTML: the text a person reads, on one line."""
    text = re.sub(r"<[^>]+>", " ", str(value) if value is not None else "")
    return re.sub(r"\s+", " ", html.unescape(text)).strip()


def file_info(title):
    if not title.startswith("File:"):
        title = "File:" + title
    query = urllib.parse.urlencode({"action": "query", "prop": "imageinfo", "iiprop": "url|extmetadata",
                                    "iiurlwidth": 1200, "titles": title, "format": "json"})
    data = json.loads(fetch(f"{API}?{query}"))
    page = next(iter(data.get("query", {}).get("pages", {}).values()), {})
    if "imageinfo" not in page:
        fail(f"{title}: no such file on Commons")
    info = page["imageinfo"][0]
    meta = {k: plain(v.get("value", "")) for k, v in info.get("extmetadata", {}).items()}
    license_name = meta.get("LicenseShortName", "")
    if meta.get("NonFree", "").lower() == "true" or not ACCEPTED.match(license_name):
        fail(f"{page['title']}: licence '{license_name}' is not CC0, public domain, CC BY or CC BY-SA; refused")
    author = meta.get("Artist", "")
    if not author:
        if license_name.startswith("CC BY"):
            fail(f"{page['title']}: {license_name} needs credit but the page names no author; refused")
        author = "Unknown author"
    name = page["title"][len("File:"):].replace(" ", "_")
    source = "https://commons.wikimedia.org/wiki/File:" + urllib.parse.quote(name, safe="()_,-.!'~:@*;=+$&")
    return {"url": info.get("thumburl") or info["url"], "author": author, "license": license_name, "source": source}


def parse_crop(text):
    try:
        box = [float(v) for v in text.split(",")]
    except ValueError:
        box = []
    if len(box) != 4 or not (0 <= box[0] < box[2] <= 1 and 0 <= box[1] < box[3] <= 1):
        fail("--crop is LEFT,TOP,RIGHT,BOTTOM, fractions from 0 to 1 with LEFT < RIGHT and TOP < BOTTOM")
    return box


def prepare(raw, out_name, crop=None):
    im = Image.open(io.BytesIO(raw))
    im.load()
    im = ImageOps.exif_transpose(im)
    if crop:
        l, t, r, b = crop
        im = im.crop((round(l * im.width), round(t * im.height), round(r * im.width), round(b * im.height)))
    icc = im.info.get("icc_profile")
    keep_alpha = out_name.lower().endswith(".png") and ("A" in im.getbands() or "transparency" in im.info)
    im = im.convert("RGBA" if keep_alpha else "RGB")
    if icc:
        try:
            src = ImageCms.ImageCmsProfile(io.BytesIO(icc))
            im = ImageCms.profileToProfile(im, src, ImageCms.createProfile("sRGB"), outputMode=im.mode)
        except (ImageCms.PyCMSError, OSError):
            pass  # a broken profile: the pixels as they are
    if im.width > WIDTH or im.height > MAX_HEIGHT:
        scale = min(WIDTH / im.width, MAX_HEIGHT / im.height)
        im = im.resize((max(1, round(im.width * scale)), max(1, round(im.height * scale))), Image.LANCZOS)
    # A fresh image holds the pixels only: no EXIF, XMP, ICC or comment can ride along.
    clean = Image.frombytes(im.mode, im.size, im.tobytes())
    if out_name.lower().endswith(".png"):
        buf = io.BytesIO()
        clean.save(buf, "PNG", optimize=True)
        return buf.getvalue()
    for q in QUALITIES:
        buf = io.BytesIO()
        clean.save(buf, "JPEG", quality=q, optimize=True, progressive=True)
        if buf.tell() <= MAX_BYTES:
            break
    return buf.getvalue()


def row_crop(src):
    with open(CATALOG, encoding="utf-8") as f:
        rows = json.load(f)["pictures"]
    return next((r.get("crop") for r in rows if r.get("src") == src), None)


def update_catalog(args, src, credit, crop):
    with open(CATALOG, encoding="utf-8") as f:
        catalog = json.load(f)
    rows = catalog["pictures"]
    row = next((r for r in rows if r.get("src") == src), None)
    match = {k: v for k, v in (("kind", args.kind), ("description", args.description), ("backend", args.backend)) if v}
    if row is None:
        if not args.id or not args.alt or not match:
            fail(f"{src} has no row in devices.json yet: give --id, --alt and a --kind, --description or --backend")
        if any(r.get("id") == args.id for r in rows):
            fail(f"a row with id '{args.id}' already exists and shows another picture")
        row = {"id": args.id, "match": match, "src": src, "alt": args.alt}
        if args.before:
            at = next((i for i, r in enumerate(rows) if r.get("id") == args.before), None)
            if at is None:
                fail(f"--before {args.before}: no row with that id")
        else:
            at = next((i for i, r in enumerate(rows) if list(r.get("match", {})) == ["kind"]), len(rows))
        rows.insert(at, row)
    else:
        if match:
            row["match"] = match
        if args.alt:
            row["alt"] = args.alt
    row.update({"credit": credit["author"], "license": credit["license"], "source": credit["source"]})
    if crop:
        row["crop"] = crop
    text = json.dumps(catalog, indent=2, ensure_ascii=False) + "\n"
    with open(CATALOG, "w", encoding="utf-8") as f:
        f.write(text)


def update_licenses(name, credit):
    with open(LICENSES, encoding="utf-8") as f:
        lines = f.read().split("\n")
    entry = f"  - {name}: {credit['author']}, {credit['license']}, {credit['source']}"
    photo_lines = [i for i, l in enumerate(lines) if l.startswith("  - ") and "commons.wikimedia.org" in l]
    if not photo_lines:
        fail("THIRD_PARTY_LICENSES has no device photo list to add the credit to")
    mine = next((i for i in photo_lines if lines[i].startswith(f"  - {name}:")), None)
    if mine is None:
        lines.insert(photo_lines[-1] + 1, entry)
    else:
        lines[mine] = entry
    with open(LICENSES, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("title", help='the Commons file, "File:Name.jpg"')
    p.add_argument("name", help="the file written under ui/public/devices/photos (.jpg or .png)")
    p.add_argument("--id", help="the row's id, for a photo with no row yet")
    p.add_argument("--alt", help="the picture's text for a screen reader")
    p.add_argument("--kind", help="match: the device's kind (cpu, card, shared, memory, storage)")
    p.add_argument("--description", help="match: a pattern on the device's description or name")
    p.add_argument("--backend", help="match: a pattern on the backend that drives it")
    p.add_argument("--before", help="put a new row before the row with this id")
    p.add_argument("--crop", help="LEFT,TOP,RIGHT,BOTTOM as fractions of the original: the part kept")
    args = p.parse_args()
    if not re.fullmatch(r"[a-z0-9][a-z0-9-]*\.(jpg|png)", args.name):
        fail("NAME is lower-case letters, digits and dashes, ending .jpg or .png")

    src = "devices/photos/" + args.name
    crop = parse_crop(args.crop) if args.crop else row_crop(src)
    credit = file_info(args.title)
    data = prepare(fetch(credit["url"]), args.name, crop)
    os.makedirs(PHOTOS, exist_ok=True)
    path = os.path.join(PHOTOS, args.name)
    with open(path, "wb") as f:
        f.write(data)
    update_catalog(args, src, credit, crop)
    update_licenses(args.name, credit)
    print(f"{args.name}: {len(data) // 1024} KB, {credit['author']}, {credit['license']}, {credit['source']}")


if __name__ == "__main__":
    main()
