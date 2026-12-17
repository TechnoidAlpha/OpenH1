"""Build the local, serverless material review from existing offline captures.

Run build/materials/venv/bin/python tools/study_review/build.py after a render.
The viewer also stores full-size composites for studies with a separate overlay.
"""

import filecmp
import hashlib
import json
import re
import shutil
from pathlib import Path

from PIL import Image

HERE = Path(__file__).resolve().parent
BUILD = HERE.parents[1] / "build"
OUT = BUILD / "studies"
TERRAIN = BUILD / "terrain"
SCENE = BUILD / "scenery/reference"
RIDGE = SCENE / "valley/ridge"
ART = BUILD / "ar-study/v2"


def path(file):
    return "../" + file.relative_to(BUILD).as_posix()


def catalog():
    result = []

    def group(collection, name, page):
        result.append(
            {"collection": collection, "name": name, "page": path(page), "shots": []}
        )

    def add(
        label,
        study,
        original=None,
        ref="Stock PT",
        *,
        crop=None,
        layer=None,
        clip=None,
        stock=None,
        prior=None,
        prior_label=None,
        clay=None,
        flat_pigment=None,
        material_regions=None,
        page=None,
        revision=None,
    ):
        relit = None
        if study.name.endswith("new.png"):
            alternative = study.with_name(study.name[:-7] + "relit.png")
            if alternative.is_file():
                relit = alternative
            neutral = study.with_name(study.name[:-7] + "clay.png")
            if clay is None and neutral.is_file() and study.is_file() and neutral.stat().st_mtime_ns >= study.stat().st_mtime_ns:
                clay = neutral
        images = [original, layer, stock, prior, relit, clay, flat_pigment, material_regions]
        files = [f for f in [study, clip, *images] if f]
        missing = [f for f in files if not f.is_file()]
        if missing:
            print("Missing", *missing)
            return
        with Image.open(study) as im:
            width, height = im.size
        for f in images:
            if f:
                with Image.open(f) as im:
                    if im.size != (width, height):
                        raise ValueError(f"Check alignment of {study} and {f}")
        name = result[-1]["name"]
        key = re.sub("[^a-z0-9]+", "-", (name + " " + label).lower()).strip("-")
        thumb = OUT / (key + ".webp")
        composite = OUT / (key + "-full.png") if layer else None
        last_change = max(f.stat().st_mtime_ns for f in files)
        if any(not f.exists() or f.stat().st_mtime_ns < last_change
               for f in (thumb, composite) if f):
            with Image.open(study) as im:
                preview = im.convert("RGBA")
            if layer:
                with Image.open(layer) as im:
                    preview.alpha_composite(im.convert("RGBA"))
                preview.save(composite, compress_level=2)
            if crop:
                x, y, w, h = crop
                preview = preview.crop((x, y, x + w, y + h))
            preview.thumbnail((260, 168))
            preview.save(thumb, quality=86)
        # Badge identity follows rendered content. Rebuilding the catalog,
        # changing a caption or switching references should not mark a view new.
        render = hashlib.sha256()
        for media in (study, layer, clip, relit):
            if media:
                with media.open("rb") as fp:
                    render.update(hashlib.file_digest(fp, "sha256").digest())
        row = {
            "render": render.hexdigest()[:16],
            "id": key,
            "label": label,
            "study": path(study),
            "thumb": thumb.name,
            "size": [width, height],
            "crop": crop,
        }
        if revision:
            row["revision"] = revision
        if prior and prior_label:
            row["priorLabel"] = prior_label
        if composite:
            row["fullStudy"] = composite.name
        if page:
            row["page"] = path(page)
        if original:
            row.update(original=path(original), ref=ref)
        for field, file in [
            ("layer", layer),
            ("clip", clip),
            ("stock", stock),
            ("prior", prior),
            ("relit", relit),
            ("clay", clay),
            ("flatPigment", flat_pigment),
            ("materialRegions", material_regions),
        ]:
            if file:
                row[field] = path(file)
        result[-1]["shots"].append(row)

    def valley(label, n, clip=None):
        previous = RIDGE / f"straw-strawland-0-{n}-0.webp"
        bank = RIDGE / "fullbank"
        revised = (bank / "verified").is_file()
        add(
            label,
            bank / f"bank-{n}-0.webp" if revised else previous,
            SCENE / f"valleyBase{n}.webp",
            clip=bank / "bank.mp4" if revised and clip else clip,
            prior=previous if revised else None,
            prior_label="Previous grass density",
        )

    gulch = "Blood Gulch"
    gallery = SCENE / "index.html"
    bed = TERRAIN / "relief-bed"

    def ground_relief(place):
        if not (bed / "verified").is_file():
            return
        ref = "Tufts" if place == "grass" else "Study 06"
        for view, label in [("0-0", "Ground relief"), ("1-0", "Relief close up"), ("1-1", "Relief in low sun")]:
            previous = (TERRAIN / "grass-light" / f"habit-{view}.webp" if place == "grass"
                        else TERRAIN / f"earth6dirt-{view}.webp")
            shot = bed / f"mineral-{place}-{view}.webp"
            add(label, shot, previous, ref, page=shot,
                clay=bed / f"mineral-{place}-1-2.webp" if view != "0-0" else None,
                clip=bed / f"{place}.mp4" if view == "1-0" else None)
        if place == "grass":
            add("Under the grass", bed / "soil-after-0.webp", bed / "soil-before-0.webp",
                "Previous soil", clay=bed / "soil-after-2.webp",
                prior=bed / "soil-before-2.webp", prior_label="Previous soil · Neutral clay",
                page=bed / "soil-after-0.webp")

    group(gulch, "Desert dirt", TERRAIN / "dust.html#dirt")
    add(
        "Map view",
        TERRAIN / "earth6dirt-0-0.webp",
        TERRAIN / "bgdclassic380.png",
        "Classic",
        stock=TERRAIN / "bgdstock380.png",
    )
    for i, name in enumerate(["Close up", "Low sun", "Clay"]):
        add(name, TERRAIN / f"earth6dirt-1-{i}.webp")
    valley("Dirt trail", 114)
    ground_relief("dirt")
    group(gulch, "Grass bank", SCENE / "index.html#V159")
    live = TERRAIN / "live"
    if (live / "grassTest.png").is_file():
        add("Gameplay", live / "grassTest.png", live / "grassRef.png",
            clip=live / "grass.mp4", page=live / "index.html")
    valley("Grass bank", 159, RIDGE / "dry.webm")
    valley("Ring vista", 204)
    add(
        "Grass edge",
        TERRAIN / "earth6grass-0-0.webp",
        TERRAIN / "bgdclassic440.png",
        "Classic",
        stock=TERRAIN / "bgdstock440.png",
    )
    for i, name in enumerate(["Close up", "Low sun", "Clay"]):
        add(name, TERRAIN / f"earth6grass-1-{i}.webp")
    leaf = TERRAIN / "grass-light"
    for view, label in [("0-0", "Tufts at trail edge"), ("1-0", "Tufts close up"), ("1-1", "Tufts in low sun")]:
        growth = leaf / f"habit-{view}.webp"
        shading = leaf / f"leaf-{view}.webp"
        if growth.is_file() and shading.is_file():
            add(label, growth, TERRAIN / f"earth6grass-{view}.webp", "Grass · Study 06",
                prior=shading, prior_label="Material only", page=growth)
    ground_relief("grass")
    group(gulch, "Canyon wall", SCENE / "index.html#D159")
    for n, name in [(159, "Sunlit slope"), (144, "Canyon scale"), (114, "Shade")]:
        add(name, RIDGE / f"proof-blank-0-{n + 300}-0.webp", SCENE / f"baseD{n}.webp")
    group(gulch, "Cliff base", SCENE / "index.html#daylight")
    for n, name in [(0, "Daylight"), (1, "Sunset"), (3, "Overcast")]:
        add(
            name,
            RIDGE / f"proof-apron-{n}-600-0.webp",
            RIDGE / f"base-floor-{n}-600-0.webp",
            "Source mesh",
            clip=RIDGE / f"track-{n}.webm",
        )
    group(gulch, "Boulder", gallery)
    for n, name in [(189, "Sunlit face"), (174, "Shadow"), (204, "Detail")]:
        add(name, SCENE / f"finalD{n}.webp", SCENE / f"baseD{n}.webp")

    fp = "First person"
    versions = [
        ART / f"study{i}/final"
        for i in (24, 23, 22, 21)
        if all((ART / f"study{i}/final/{n}.png").is_file() for n in (395, 440))
    ]
    pistol = versions[0] if versions else ART / "study21/final"
    version = pistol.parent.name.replace("study", "R")
    stitched = ART / "study24/edge/final"
    if (
        version == "R24"
        and (stitched / "verification.txt").is_file()
        and all((stitched / f"{i}.png").is_file() for i in (395, 440))
    ):
        pistol = stitched
        version = "R24b"
    satin_insert = ART / "study24/satin/final"
    if version == "R24b" and (satin_insert / "verification.txt").is_file() and all(
        (satin_insert / f"{i}.png").is_file() for i in (395, 440)
    ):
        pistol, version = satin_insert, "R24c"
    group(fp, "Pistol", pistol / "395.png")
    for n, name, crop in [
        (395, "Daylight", (1178, 885, 640, 555)),
        (440, "Shade", (1148, 879, 640, 555)),
        (395, "Rear", (1380, 1100, 282, 340)),
        (440, "Rear in shade", (1350, 1070, 282, 340)),
    ]:
        old = versions[1] / f"{n}.png" if len(versions) > 1 else None
        if pistol == satin_insert:
            old = stitched / f"{n}.png"
        add(
            name,
            pistol / f"{n}.png",
            page=pistol / f"{n}.png",
            revision=version,
            prior=old,
            original=ART / f"study13/og{n}.png",
            ref="Classic",
            crop=crop,
            stock=ART / ("pistolstock.png" if n == 395 else "study13/p13stock440.png"),
        )
    finish = ART / "shotgun-polish"
    latest = ART / "shotgun-finish"
    group(fp, "Shotgun", finish / "final420/capture.png")
    for n, name, crop in [
        (420, "Daylight", (1120, 690, 1080, 750)),
        (540, "Grass", (1120, 690, 1080, 750)),
        (420, "Detail", (1480, 909, 470, 467)),
    ]:
        previous = finish / f"final{n}/capture.png"
        printed = latest / ("print420" if n == 420 else "matched540") / "capture.png"
        if n == 540 and not (latest / "stockGrass/capture.png").is_file():
            printed = None
        revised = (
            printed
            if printed and printed.is_file()
            else latest / f"final{n}/capture.png"
        )
        ready = revised.is_file()
        shot = revised if ready else previous
        stock = (
            ART / "study12/shotgunbase.png"
            if n == 420
            else finish / "stock540/capture.png"
        )
        if n == 540 and shot == printed:
            stock = latest / "stockGrass/capture.png"
        satin = ART / "shotgun-satin/final/capture.png" if n == 420 else None
        add(
            name,
            shot,
            stock,
            prior=previous if ready else satin,
            page=shot,
            crop=crop,
            revision="R3" if shot == printed else "R2" if ready else "R1",
        )
    low = latest / "printLow/capture.png"
    if low.is_file():
        add(
            "Low sun",
            low,
            latest / "stockLow/capture.png",
            ref="Stock PT · low sun",
            page=low,
            prior=latest / "finalLow/capture.png",
            revision="R3",
            crop=(1120, 690, 1080, 750),
        )
    # Keep the live shader correction distinct from the offline art study.
    replay = BUILD / "moments/f8-2026-12-16_18.38.10/finish"
    for name, before, after, frame in [
        ("F8 · Ceiling light", "native", "fixed1440", 408),
        ("F8 · Turn", "native", "fixed1440", 192),
        ("F8 · Sunlight", "day", "dayfix", 368),
    ]:
        a, b = replay / before / f"{frame}.png", replay / after / f"{frame}.png"
        if a.is_file() and b.is_file():
            add(name, b, a, "Beta2 replay", revision="Corrected replay", page=b)
    group(fp, "Sniper", ART / "sniper-polish/index.html")
    sniper = ART / "sniper-study"
    for n, name in [(365, "Daylight"), (420, "Reverse light")]:
        previous = ART / f"sniper-polish/final/{n}.png"
        stock = sniper / f"stock/{n}.png"
        shot = sniper / f"final/{n}.png"
        revision = "R2"
        corrected = sniper / f"r3/{n}.png"
        if corrected.is_file() and shot.is_file():
            previous, shot, revision = shot, corrected, "R3"
        if not shot.is_file():
            shot = sniper / f"trial/{n}.png"
            revision = "Preview"
        if not shot.is_file():
            shot, revision = previous, "R1"
        if not stock.exists():
            stock = ART / "sniperstock.png" if n == 365 else None
        add(
            name,
            shot,
            stock,
            prior=previous if shot != previous else None,
            page=shot,
            revision=revision,
            crop=(1180, 685, 1230, 755),
        )
    classic = sniper / "live/classic.png"
    if classic.is_file():
        add("Classic · separate capture", classic, page=classic)
    group(fp, "Assault rifle", ART / "refined.html")
    for n, name in [(302, "Daylight"), (258, "Flash"), (365, "Sidelight")]:
        add(
            name,
            ART / f"refined{n}.png",
            ART / f"stock{n}.png",
            crop=(2000, 1120, 1300, 1040),
        )
    group(fp, "Arms & hands", ART / "first-person.html")
    add(
        "Shade",
        ART / "armfinish.png",
        ART / "armstock.png",
        crop=(250, 840, 1650, 1320),
    )
    group(fp, "Needler", ART / "study11.html")
    add(
        "Daylight",
        ART / "study11/polished11.png",
        ART / "study11/original11.png",
        crop=(1310, 440, 1250, 1000),
    )
    group(fp, "Plasma pistol", ART / "study05.html#plasma")
    add(
        "Daylight",
        ART / "study05/finalplasma.png",
        ART / "plasmastock.png",
        crop=(1260, 780, 825, 660),
    )
    for key, name in [
        ("rocket", "Launcher"),
        ("flame", "Flamethrower"),
        ("frag", "Frag grenade"),
    ]:
        group(fp, name, ART / f"study12.html#{key}")
        launcher = ART / "launcher-study"
        if key == "rocket" and (launcher / "trial/capture.png").exists():
            for light, view, preview, stock in [
                (420, "Shade", "trial", ART / "study12/rocketbase.png"),
                (270, "Daylight", "sunTrial", launcher / "stock270/capture.png"),
            ]:
                shot = launcher / preview / "capture.png"
                prior = ART / "study12/rocketnew.png" if light == 420 else None
                revision = "Preview"
                for series, version in [
                    ("final", "R2"),
                    ("satin", "R2"),
                    ("material", "R3"),
                    ("layered", "R4"),
                    ("smooth", "R5"),
                    ("coat", "R6"),
                ]:
                    candidate = launcher / f"{series}{light}/capture.png"
                    if candidate.is_file():
                        if version != "R2" and shot.is_file():
                            prior = shot
                        shot, revision = candidate, version
                if stock.is_file() and shot.is_file():
                    add(
                        view,
                        shot,
                        stock,
                        prior=prior,
                        page=shot,
                        revision=revision,
                        crop=(1460, 210, 1100, 1230),
                    )
            previous = launcher / "layeredLow/capture.png"
            current = launcher / "smoothLow/capture.png"
            polished = launcher / "coatLow/capture.png"
            if polished.is_file():
                previous, current = current, polished
            low = current if current.is_file() else previous
            reference = launcher / "stockLow/capture.png"
            if low.is_file() and reference.is_file():
                add("Low sun", low, reference, page=low,
                    prior=previous if low == current and previous.is_file() else None,
                    revision="R6" if low == polished else "R5" if low == current else "R4",
                    crop=(1460, 210, 1100, 1230))
            continue
        flame = ART / "flame-study"
        if key == "flame" and (flame / "studio.png").is_file():
            add(
                "Studio",
                flame / "studio.png",
                ART / "study12/flamebase.png",
                "Xbox mesh · studio",
                page=flame / "studio.png",
                prior=ART / "study12/flamenew.png",
                revision="R2",
            )
            if (flame / "rim.png").is_file() and (flame / "rimbase.png").is_file():
                add(
                    "Rim",
                    flame / "rim.png",
                    flame / "rimbase.png",
                    "Xbox mesh · rim",
                    page=flame / "rim.png",
                    revision="R2",
                )
            continue
        frag = ART / "frag-study"
        if key == "frag" and (frag / "studio.png").is_file():
            for label, filename, reference in [
                ("Studio", "studio.png", ART / "study12/fragbase.png"),
                ("Rim", "rim.png", frag / "rimbase.png"),
            ]:
                previous = frag / filename
                polished = frag / "r2" / filename
                if not previous.is_file():
                    continue
                ready = polished.is_file()
                shot = polished if ready else previous
                add(
                    label,
                    shot,
                    reference,
                    f"Xbox mesh · {label.lower()}",
                    prior=previous
                    if ready
                    else (ART / "study12/fragnew.png" if label == "Studio" else None),
                    page=shot,
                    crop=(855, 163, 475, 410)
                    if label == "Rim"
                    else (624, 106, 620, 432),
                    revision="R3" if ready else "R2",
                )
            continue
        add(
            "Daylight" if key == "rocket" else "Studio",
            ART / f"study12/{key}new.png",
            ART / f"study12/{key}base.png",
            "Stock PT" if key == "rocket" else "Xbox mesh",
        )

    pickups = ART / "health-study"
    for key, name in [
        ("health", "Health pack"),
        ("camo", "Active camouflage"),
        ("shield", "Overshield"),
    ]:
        group("Pickups", name, pickups)
        for light, view in [(0, "Daylight"), (2, "Rear"), (1, "Rim")]:
            folders = (
                ("molded", "revision", "final")
                if key == "health"
                else ("emissive", "volume", "traced", "aligned")
            )
            for folder in folders:
                source = "traced" if folder in ("emissive", "volume") else folder
                old = pickups / source / f"{key}-old{light}.webp"
                prior = {"emissive": "volume", "volume": "traced", "molded": "revision"}.get(folder)
                previous = pickups / prior / f"{key}-new{light}.webp" if prior else None
                motion = pickups / folder / (f"{key}-0.mp4" if folder == "emissive" else f"{key}.mp4")
                new = pickups / folder / f"{key}-new{light}.webp"
                if old.is_file() and new.is_file():
                    if not result[-1]["shots"]:
                        result[-1]["page"] = path(new)
                    add(
                        view,
                        new,
                        old,
                        "Xbox mesh · studio"
                        if key == "health"
                        else "Xbox mesh · approx. FX",
                        crop=(235, 600, 505, 410)
                        if key == "health"
                        and light == 0
                        and folder in ("revision", "molded")
                        else None,
                        page=new,
                        prior=previous if previous and previous.exists() else None,
                        clip=motion if light == 0 and motion.is_file() else None,
                        revision={
                            "molded": "R3",
                            "emissive": "PT · emission",
                            "volume": "PT · volume",
                            "revision": "R2",
                            "traced": "PT",
                            "aligned": "Preview",
                            "final": "R1",
                        }[folder],
                    )
                    break

        if key in ("camo", "shield"):
            emitted = pickups / "emissive"
            control = emitted / f"{key}-new4.webp"
            lit = emitted / f"{key}-new3.webp"
            clip = emitted / f"{key}-3.mp4"
            if lit.is_file() and control.is_file():
                add(
                    "Dusk",
                    lit,
                    control,
                    "Spill off",
                    revision="Spill on",
                    page=lit,
                    clip=clip if clip.is_file() else None,
                )

    plants = BUILD / "flora"
    if (plants / "plants.json").is_file():
        inventory = json.loads((plants / "plants.json").read_text())
        families = [
            ("Ferns & shrubs", (6, 10, 8, 9)),
            ("Snow bushes", (7,)),
            ("Leafy trees", (0,)),
            ("Pines", (1, 2)),
            ("Desert trees", (3, 5)),
            ("Fallen timber", (4, 11)),
        ]
        labels = {
            "plant_broadleaf_short": "Broadleaf",
            "plant_fern": "Fern",
            "plant_yellowbig": "Yellow",
            "plant_yellowsmall": "Small yellow",
            "c10_bigplant": "Swamp",
            "c10_smallplant": "Small swamp",
            "c10_plantclump": "Clump",
            "b40_snowbush": "Snow bush",
            "b40_snowbushsmall": "Small bush",
            "c40_snowbush_dark": "Dark bush",
            "c40_snowbushsmall_dark": "Small dark",
            "tree_desert_dead": "Dead tree",
            "tree_desert_whitebark": "White bark",
            "tree_wall1": "Cliff tree",
            "tree_wallbig": "Large cliff",
            "tree_leafy": "Coastal",
            "tree_leafy_medium": "Medium",
            "tree_leafy_sapling": "Sapling",
            "tree_leafy_doublewide": "Wide",
            "tree_leafydense_doublewide": "Dense",
            "tree_leafy_fallentrunk": "Log",
            "tree_leafy_fallentrunk_short": "Short log",
            "tree_leafy_stump": "Stump",
            "tree_leafy_stump_crouch": "Low stump",
            "tree_pine": "Pine",
            "tree_pine_tall": "Tall pine",
            "tree_pine_snow": "Snow pine",
            "tree_pine_snowsmall": "Small snowy",
        }
        for title, ids in families:
            group("Vegetation", title, SCENE.parent / "index.html")
            for plant in sorted(inventory, key=lambda r: r["species"] != ids[0]):
                if plant["species"] not in ids:
                    continue
                key = plant["key"]
                url = SCENE.parent / f"index.html#{plant['level']}:{plant['tag']}"
                close = "stems" if plant["species"] in (8, 10) else "trunk"
                for prefix, light, suffix in [
                    ("study", 0, ""),
                    ("edge", 1, " · rim"),
                    ("bark", 2, f" · {close} only"),
                ]:
                    if (plants / f"{prefix}-{key}-new{light}.webp").exists():
                        add(
                            labels[key] + suffix,
                            plants / f"{prefix}-{key}-new{light}.webp",
                            plants / f"{prefix}-{key}-old{light}.webp",
                            "Xbox mesh",
                            page=url,
                        )
    world = "Landscapes"
    group(world, "Halo ring", SCENE / "index.html#D249")
    add("Blood Gulch", RIDGE / "proof-blank-0-249-0.webp", SCENE / "baseD249.webp")
    add("Sidewinder", SCENE / "planetN219.webp", SCENE / "baseN219.webp")
    group(world, "Snow pine", SCENE / "index.html#N144")
    for n, name in [
        (144, "Full tree"),
        (189, "Canopy"),
        (129, "Backlight"),
        (159, "Branches"),
        (174, "Planet"),
        (204, "Grove"),
    ]:
        add(
            name,
            SCENE / f"{'planet' if n in (144, 189) else 'fir'}N{n}.webp",
            SCENE / f"baseN{n}.webp",
        )
    captures = [
        ("Waterfall wall", "a30-cliffs", "waterfall", "23.50.03"),
        ("High canyon wall", "a30-cliffs", "canyon", "23.50.19"),
        ("Valley below the bridge", "valley", "valley", "23.50.34"),
        ("Silent Cartographer boulder", "f8-rock", "boulder", "23.07.31"),
    ]
    for label, folder, stem, stamp in captures:
        directory = TERRAIN / folder
        images = [directory / f"{stem}{kind}.png" for kind in ("new", "base", "relit")]
        pt = TERRAIN / "bridge-pt"
        frame = {"waterfall": 93, "canyon": 102}.get(stem)
        # Keep the two wall angles and the offset on one material revision.
        rock = "strata" if all((pt / f"strata{i}.png").is_file() for i in (93, 102, 111)) else "final"
        rendered = [pt / f"{kind}{frame}.png" for kind in (rock, "stock")]
        game = frame is not None and all(im.is_file() for im in rendered)
        if game:
            images = rendered
        if not all(im.is_file() for im in images):
            continue
        if any(Image.open(im).size != (1600, 900) for im in images):
            continue
        if result[-1]["name"] != "F8 terrain":
            group(world, "F8 terrain", images[0])
        ref = "Xbox sky mesh · offline CPU" if stem == "valley" else "Xbox mesh · offline CPU"
        if game:
            ref = "Game PT · beta replay"
        revision = ("R3" if rock == "strata" else "R2") if game else "R1"
        add(label, images[0], images[1], ref, revision=revision, page=images[0])
        # Playtest framing and lighting differ. Keep the original capture
        # separate from the aligned pair so a wipe cannot imply a match.
        capture = BUILD / "f8-review/20261216" / f"2026-12-16_{stamp}.png"
        if capture.is_file():
            result[-1]["shots"][-1]["playtest"] = path(capture)
        if game and stem == "waterfall" and all((pt / f"{k}111.png").is_file() for k in (rock, "stock")):
            add("Waterfall · offset camera", pt / f"{rock}111.png", pt / "stock111.png",
                ref, revision=revision, page=pt / f"{rock}111.png")
        neutral = pt / f"neutral{frame}.png"
        if game and rock == "strata" and neutral.is_file():
            add(label + " · relief", neutral, images[0], "Game PT · rock finish",
                revision=revision, page=neutral)
    group(world, "Beach sand", TERRAIN / "weathered.html")
    if (live / "beachTest.png").is_file():
        add("Gameplay", live / "beachTest.png", live / "bstock.png",
            clip=live / "beach.mp4", page=live / "index.html")
    for name, base, n, file in [
        ("Beach", "beach", 40, "wide40"),
        ("Low angle", "shore", 47, "slope47"),
        ("Waterline", "shore", 40, "slope40"),
        ("Boulder", "face", 40, "reef80"),
        ("Wide rock", "face", 41, "reef81"),
    ]:
        add(
            name,
            TERRAIN / f"weathered{file}.png",
            TERRAIN / f"{base}classic{n}.png",
            "Classic",
            stock=TERRAIN / f"{base}stock{n}.png",
        )
    for key in ("dry", "wet"):
        for n, detail in [(1, "sand"), (2, "shell")]:
            add(f"{key.title()} {detail}", TERRAIN / f"pearl{key}-{n}-0.webp")

    tank = ART / "scorpion-study"
    group("Vehicles", "Scorpion", tank)
    for number, view in enumerate(["Overview", "Side", "Tracks"]):
        for prefix in ("day" if number == 0 else "studio", "prev"):
            original = tank / f"{prefix}{number}base.png"
            shot = tank / f"{prefix}{number}new.png"
            if original.exists() and shot.exists():
                prior = None
                revision = "Preview" if prefix == "prev" else "R1"
                for version in ("r2", "r3", "r4"):
                    polished = tank / version / shot.name
                    if polished.is_file():
                        prior, shot = shot, polished
                        revision = version.upper()
                if not result[-1]["shots"]:
                    result[-1]["page"] = path(shot)
                add(
                    view,
                    shot,
                    original,
                    "Xbox mesh · day" if prefix == "day" else "Xbox mesh · studio",
                    page=shot,
                    crop=(568, 294, 1260, 760)
                    if prefix == "studio" and number == 2
                    else (727, 438, 1104, 586) if number == 1 else None,
                    prior=prior,
                    revision=revision,
                )
                break

    group("Vehicles", "Warthog", ART / "study08.html")
    for i, name in enumerate(
        [
            "Overview",
            "Hood",
            "Tire",
            "Cabin",
            "Profile",
            "Tread",
            "Step",
            "Rim",
            "Chassis",
            "Rear",
            "Deck",
        ]
    ):
        hog = ART / "study08"
        for light in ([1, 0] if i in (3, 6, 10) else [1]):
            frame = f"{i}{light}"
            shot = hog / f"final{frame}new.png"
            prior = revision = None
            for version in ("r4", "r5", "r6", "r7", "r8"):
                candidate = hog / version / f"proof{frame}.png"
                if candidate.is_file():
                    reference = candidate.with_name(f"previous{frame}.png")
                    prior = reference if reference.is_file() else shot
                    shot, revision = candidate, version.upper()
            if not light and not revision:
                continue
            crop = {
                2: (238, 58, 1320, 926),
                3: (480, 24, 1190, 695),
                6: (320, 420, 1260, 454),
                10: (690, 420, 884, 590),
            }.get(i)
            add(
                name if light else f"{name} studio",
                shot,
                hog / f"final{frame}base.png",
                "Xbox mesh",
                prior=prior,
                revision=revision,
                crop=crop,
                page=shot if revision else None,
            )
        if i == 6 and (hog / "r8/clay110.png").is_file() and (hog / "r8/original110.png").is_file():
            add(
                "Step geometry", hog / "r8/clay110.png", hog / "r8/original110.png",
                "Xbox mesh · neutral material", revision="R8", crop=crop,
                page=hog / "r8/clay110.png",
            )
    # Keep matched pairs together when a new study changes the integrator.
    # Earlier finishes are optional visual references under the previous rig.
    for name, subdir, release in [
        ("Pelican", "pelican-study", 6),
        ("Bumblebee escape pod", "lifepod-study", 3),
        ("Banshee", "covenant-air/banshee", 3),
        ("Spirit dropship", "covenant-air/spirit", 11),
        ("Ghost", "covenant-ground/ghost", 7),
        ("Wraith", "covenant-ground/wraith", 4),
        ("Shade turret", "shade-study", 5),
    ]:
        folder = ART / subdir
        # Keep the previous review intact during a new batch of renders.
        while release > 1 and not all(
            (folder / f"r{release}/{stem}{kind}.png").is_file()
            for stem in ("day0", "studio1", "detail2") for kind in ("base", "new")
        ):
            release -= 1
        latest = folder / f"r{release}"
        created = False
        for prefix, view in [
            ("day0", "Daylight"),
            ("studio1", "Side profile" if subdir == "lifepod-study" else "Rear studio"),
            ("detail2", "Cockpit" if subdir in ("pelican-study", "lifepod-study") else "Detail"),
            ("rear3", "Rear hatch"),
            ("entry4", "Atmospheric entry"),
            ("cabin5", "Passenger cabin"),
            ("flight6", "Flight deck"),
            ("wing7", "Deployed wings"),
            ("bay3", "Cargo bay"),
            ("front3", "Front"),
            ("wing4", "Wing"),
            ("pod5", "Engine pod"),
            ("exhaust6", "Aft exhaust"),
            ("mark7", "Lettering"),
            ("hold8", "Cabin"),
            ("rack9", "Bench seats"),
            ("jade3", "Jade insets"),
            ("flank4", "Flank"),
            ("cover8", "Side cover"),
            ("joint9", "Wing joint"),
            ("crown5", "Canopy detail"),
            ("raised6", "Raised hood"),
            ("seat3", "Seat"),
            ("leg4", "Leg and foot"),
            ("controls5", "Controls"),
            ("bridge5", "Bridge"),
            ("spine10", "Bridge crown"),
            ("turret11", "Hanging turret"),
            ("doors6", "Doors"),
            ("rear7", "Aft machinery"),
            ("nose8", "Leading face"),
            ("liner9", "Inner bay"),
            ("anchor12", "Field anchor"),
            ("conduits13", "Bridge conduits"),
        ]:
            ready = release > 1 and all(
                (latest / f"{prefix}{kind}.png").is_file() for kind in ("base", "new")
            )
            source = latest if ready else folder
            original = source / f"{prefix}base.png"
            shot = source / f"{prefix}new.png"
            if not (original.is_file() and shot.is_file()):
                continue
            if not created:
                group("Vehicles", name, shot)
                created = True
            previous = (folder if ready else folder / "r1") / shot.name
            if release > 2 and ready and (folder / f"r{release-1}" / shot.name).is_file():
                previous = folder / f"r{release-1}" / shot.name
            saved = {
                ("Wraith", 4): "pre-arch",
                ("Pelican", 3): "pre-wear",
                ("Spirit dropship", 3): "pre-slats",
            }.get((name, release))
            if saved:
                earlier = latest / "diagnostics" / saved / shot.name
                if earlier.is_file() and not filecmp.cmp(earlier, shot, shallow=False):
                    previous = earlier
            revision = f"R{release if ready else max(1, release-1)}"
            if subdir == "lifepod-study" and prefix in ("flight6", "cabin5"):
                cabin = folder / "r4"
                if (cabin / shot.name).is_file() and (cabin / original.name).is_file():
                    previous, shot = shot, cabin / shot.name
                    original, revision = cabin / original.name, "R4"
            sweep_file = {"detail2": "sweep.mp4", "cover8": "cover-sweep.mp4",
                          "bridge5": "bridge-sweep.mp4", "spine10": "spine-sweep.mp4",
                          "turret11": "turret-sweep.mp4", "anchor12": "anchor-sweep.mp4",
                          "nose8": "nose-sweep.mp4",
                          "entry4": "entry-sweep.mp4"}.get(prefix)
            sweep = source / sweep_file if sweep_file else None
            add(
                view, shot, original, "Xbox mesh · matched light", page=shot,
                revision=revision,
                prior=previous if previous.is_file() else None,
                clip=sweep if sweep and sweep.is_file() else None,
            )
        if not created:
            continue
        if name == "Pelican" and release >= 6:
            for stem, label in [("neutral4", "Wing geometry"), ("neutral9", "Seat geometry")]:
                clay = latest / f"{stem}new.png"
                reference = latest / f"{stem}base.png"
                if clay.is_file() and reference.is_file():
                    add(
                        label, clay, reference, "Xbox mesh · neutral material",
                        revision=f"R{release}", page=clay,
                    )
        if name == "Banshee":
            for angle, num, prefix in [("Front", 3, "front3"), ("Side", 0, "day0")]:
                film = latest / f"glass{num}.png"
                orig = latest / f"{prefix}base.png"
                paint = latest / f"{prefix}new.png"
                if all(f.is_file() for f in (film, orig, paint)):
                    add(
                        f"Canopy · {angle}", film, orig, "Xbox mesh · matched light",
                        page=film, prior=paint, revision="Tinted laminate",
                    )
        if name == "Ghost":
            for prefix, label in [("seat6", "Seat"), ("seat7", "Seat · Reverse")]:
                shot = latest / f"{prefix}new.png"
                original = latest / f"{prefix}base.png"
                prior = folder / f"r{release-1}" / shot.name
                sweep = latest / "seat-sweep.mp4"
                if shot.is_file() and original.is_file():
                    add(
                        label, shot, original, "Xbox mesh · matched light",
                        page=shot, revision=f"R{release}",
                        prior=prior if prior.is_file() else None,
                        clip=sweep if prefix == "seat6" and sweep.is_file() else None,
                    )
            play = folder / "gameplay"
            for n, angle in [(350, "Side"), (444, "Front"), (210, "Shade")]:
                base = play / f"base/{n}.png"
                prior = play / f"final{release-1}/{n}.png"
                shot = play / f"final{release}/{n}.png"
                if not shot.is_file():
                    shot = prior
                if base.is_file() and shot.is_file():
                    add(
                        f"Blood Gulch · {angle}", shot, base, "Stock PT replay",
                        page=shot, revision=f"R{release - int(shot == prior)} replay",
                        prior=prior if prior.is_file() and shot != prior else None,
                    )
            tests = latest if (latest / "clay.png").is_file() else folder / "diagnostic"
            pigment, clay = tests / "pigment.png", tests / "clay.png"
            if pigment.is_file() and clay.is_file():
                add("Surface check", clay, pigment, "Unlit pigment",
                    page=clay, revision="Neutral material")
        for source, file in [
            (latest, "moving3new.png"),
            (latest, "moving4new.png"),
            (folder, "diagnostic/reverse.png"),
        ]:
            moved, still = source / file, source / "detail2new.png"
            if moved.is_file() and still.is_file():
                add("Moving light", moved, still, "Studio light",
                    page=moved, revision="Key moved")
                break

    # Keep the original Xbox camera pair as the default for each prop.
    for folder, name, detail in [
        ("storage", "Covenant crate", "Front panel"),
        ("large", "Large crate", "Panel joints"),
        ("uplink", "Uplink", "Displays"),
        ("field", "Field generator", "Detail"),
    ]:
        prop = ART / "covenant-props" / folder
        created = False
        for stem, label in [
            ("day0", "Daylight"), ("studio1", "Rear studio"), ("detail2", detail),
            ("mast3", "Antenna"), ("core3", "Generator core"),
        ]:
            shot, base = (prop / f"{stem}{suffix}.png" for suffix in ("new", "base"))
            if not (shot.is_file() and base.is_file()):
                continue
            if not created:
                group("Covenant scenery", name, shot)
                created = True
            clip = prop / "sweep.mp4"
            prior = prop / "r2" / shot.name
            if not prior.is_file():
                prior = prop / "prior" / shot.name
            revised = prior.is_file() and not filecmp.cmp(prior, shot, shallow=False)
            revision = "R2" if revised or stem == "core3" else "R1"
            if prior.parent.name == "r2" and revised:
                revision = "R3"
            add(label, shot, base, "Xbox mesh · matched light", page=shot,
                revision=revision,
                prior=prior if revised else None,
                clip=clip if stem == "detail2" and clip.is_file() else None)

    first = ART / "chief-study"
    finishes = [(rev, path) for rev, path in [
        ("R1", first), ("R2", first / "r2"), ("R3", first / "r3"),
        ("R4", first / "r4"), ("R5", first / "r5"), ("R6", first / "r6"),
        ("R7", first / "r7"), ("R8", first / "r8"),
    ] if (path / "verified").is_file()]
    if finishes:
        revision, latest_chief = finishes[-1]
        group("Characters", "Master Chief", latest_chief / "chief1new.png")
        chief_views = [
            (1, "Armor"), (0, "Daylight"), (2, "Helmet"), (5, "Chest"),
            (3, "Backpack"), (6, "Shoulder and forearm"), (7, "Glove"), (4, "Legs"),
        ]
        crops = {}
        if revision in ("R4", "R5", "R6", "R7", "R8"):
            crops.update({2: (197, 378, 332, 278), 3: (596, 160, 489, 567)})
        if revision in ("R6", "R7", "R8"):
            crops[1] = (582, 420, 403, 443)
            if all((latest_chief / f"chief10{mode}.png").is_file()
                   for mode in ("base", "new", "clay", "materials", "relit")):
                chief_views.insert(3, (10, "Crown"))
            chief_views.extend([(8, "Boot tread"), (9, "Sole")])
        if revision == "R8":
            chief_views.insert(chief_views.index((5, "Chest")) + 1, (11, "Waist"))
        for i, label in chief_views:
            # A revision can cover just the cameras that see the changed part.
            views = [(rev, folder) for rev, folder in finishes
                     if (folder / f"chief{i}new.png").is_file()]
            if not views:
                continue
            shot_revision, chief = views[-1]
            shot = chief / f"chief{i}new.png"
            clip = chief / f"chief{i}.mp4"
            comparison = chief / "compare.html"
            clay = chief / f"chief{i}clay.png"
            reference = first / f"chief{i}base.png"
            if not reference.is_file():
                reference = chief / reference.name
            previous = views[-2][1] / shot.name if len(views) > 1 else chief / "prior" / shot.name
            page = shot
            if comparison.is_file():
                if shot_revision == "R8":
                    page = chief / f"compare.html#view{i}"
                elif i in (1, 2, 3, 5, 8, 9, 10):
                    page = comparison
            add(label, shot, reference,
                "Xbox mesh · matched light", revision=shot_revision,
                page=page,
                prior=previous if previous.is_file() else None,
                clay=clay if clay.is_file() else first / clay.name,
                crop=crops.get(i),
                material_regions=chief / f"chief{i}materials.png",
                clip=clip if clip.is_file() else None)
    group("Characters", "Helmet", ART / "study20.html")
    latest = ART / "study20/latest.js"
    if latest.exists():
        batch = re.search(r"useBatch\('([a-z0-9]+)'", latest.read_text())[1]
        for n, name in [
            (6, "Three-quarter"),
            (24, "Front"),
            (23, "Profile"),
            (26, "Rear"),
            (21, "Near"),
            (25, "Far"),
        ]:
            base = ART / f"study{17 if n == 6 else 20}/g{n}/original.png"
            add(name, base, base, "Classic", layer=ART / f"study20/{batch}/{n}-13.webp")
        for n, name in [
            (27, "Visor"),
            (28, "Side"),
            (29, "Neck seal"),
            (31, "Crown"),
            (32, "Clay"),
        ]:
            add(name, ART / f"study20/{batch}/{n}-13.webp")
    group("Characters", "Armor", ART / "study16.html")
    for n, name in [
        (12, "Front"),
        (8, "Back"),
        (6, "Legs"),
        (10, "Gloves"),
        (15, "Lineup"),
    ]:
        add(
            name,
            ART / f"study16/stage/{n}.png",
            ART / f"study16/g{n}/original.png",
            "Classic",
            layer=ART / f"study16/art/{n}-13.webp",
        )
    for who, num in [("grunt", "07"), ("elite", "06")]:
        group("Characters", who.title(), ART / f"study{num}.html")
        for n, name in [(1, "Close up"), (0, "Portrait"), (2, "Full body")]:
            new = (
                f"study07/final{n}.png"
                if who == "grunt"
                else f"study06/studyelite{n}new.png"
            )
            add(name, ART / new, ART / f"study06/study{who}{n}base.png", "Xbox mesh")
        if who == "grunt":
            add("Mask", ART / "study07/final4.png")
            add("Back", ART / "study07/final3.png")
    human_root = ART / "human-study"
    for actor, name in [
        ("armor", "Armored Marine"),
        ("marine", "Field Marine"),
        ("crew", "Crewman"),
        ("pilot", "Pilot"),
    ]:
        views = [(1, "Portrait"), (0, "Daylight")]
        if actor == "armor":
            views.append((2, "Helmet"))
        extended = views + [(5, "Equipment"), (3, "Back"), (4, "Legs")]
        humans = human_root
        previous = human_root
        revision = "R1"
        marine_views = extended + [(6, "Equipment angle")]
        if actor in ("armor", "marine") and all(
            (human_root / "r3" / f"{actor}{i}{kind}.png").is_file()
            for i, _ in marine_views for kind in ("base", "new")
        ):
            humans = human_root / "r3"
            previous = human_root / "r2"
            revision = "R3"
            views = marine_views
        elif all((human_root / "r2" / f"{actor}{i}{kind}.png").is_file()
                 for i, _ in extended for kind in ("base", "new")):
            humans = human_root / "r2"
            revision = "R2"
            views = extended
        elif actor == "armor":
            views.extend([(3, "Back"), (4, "Legs")])
        candidates = {"armor": ("r4", "r5", "r6"), "marine": ("r4", "r5", "r6"),
                      "crew": ("crew-r3", "crew-r4")}
        for folder in candidates.get(actor, ()):
            target = human_root / folder
            if all((target / f"{actor}{i}{kind}.png").is_file()
                   for i, _ in views for kind in ("base", "new")):
                previous, humans = humans, target
                revision = folder.split("-")[-1].upper()
        if actor == "pilot" and (human_root / "pilot-r3" / "verified").is_file():
            previous, humans = humans, human_root / "pilot-r3"
            revision = "R3"
            views = views.copy()
            views.insert(2, (2, "Helmet"))
            if (human_root / "pilot-r4" / "verified").is_file():
                previous, humans = humans, human_root / "pilot-r4"
                revision = "R4"
        if not all((humans / f"{actor}{i}{kind}.png").is_file()
                   for i, _ in views for kind in ("base", "new")):
            continue
        group("Characters", name, humans / f"{actor}1new.png")
        for i, label in views:
            shot = humans / f"{actor}{i}new.png"
            prior = previous / shot.name
            if not prior.is_file():
                prior = humans / "prior" / shot.name
            sweep = None
            if i == 5:
                sweep = humans / f"{actor}-sweep.mp4"
            elif actor == "pilot" and i == 2:
                sweep = humans / "pilot2-sweep.mp4"
            add(label, shot, humans / f"{actor}{i}base.png",
                "Xbox mesh · matched light", revision=revision,
                clay=humans / f"{actor}{i}clay.png" if actor == "pilot" and revision in ("R3", "R4") else None,
                clip=sweep if sweep and sweep.is_file() else None,
                prior=prior if prior != shot and prior.is_file() else None, page=shot)

    flood = ART / "flood-study"
    for actor, name, detail, lower in (
        ("infection", "Flood infection form", "Sac and feelers", "Walking tendrils"),
        ("carrier", "Flood carrier", "Spore cluster", "Limbs"),
        ("human", "Flood human combat form", "Torso and host", "Torn uniform"),
        ("elite", "Flood Elite combat form", "Torso and host", "Armor and claws"),
        ("captain", "Flood Keyes", "Embedded face", "Wall attachments"),
    ):
        views = ["Full form", detail, "Daylight", "Rear", lower]
        revised = flood / ("infection-r2" if actor == "infection" else "r2")
        combat = actor in ("human", "elite")
        if combat:
            views.append("Knee detail" if actor == "human" else "Thigh detail")
        # Publish the entire set together once the matched views, geometry
        # and light sweeps have passed the study's checks.
        revisions = ("r3", "r4", "r5", "r6") if combat else ("r3", "r4")
        if actor in ("human", "captain"):
            revisions += ("r10",)
        if actor == "elite":
            revisions += ("r7", "r8", "r9")
            if any((flood / rev / "verified").is_file() for rev in ("r7", "r8", "r9")):
                views.append("Host head")
            if (flood / "r9" / "verified").is_file():
                views.extend(("Split toes", "Heel guards", "Foot profile"))
        published_flood = [flood / rev for rev in revisions
                           if (flood / rev / "verified").is_file()]
        published = bool(published_flood)
        for i, label in enumerate(views):
            ready = (combat or actor == "infection") and all(
                (revised / f"{actor}{i}{suffix}.png").is_file()
                for suffix in ("base", "new", "relit")
            )
            previous = revised if ready else flood
            if len(published_flood) > 1:
                previous = published_flood[-2]
            folder = published_flood[-1] if published else previous
            shot = folder / f"{actor}{i}new.png"
            original = folder / f"{actor}{i}base.png"
            if not (shot.is_file() and original.is_file()):
                break
            if i == 0:
                group("Characters", name, shot)
            numbered = published or ready
            sweep = folder / (f"{actor}{i}-sweep.mp4" if numbered else f"{actor}-sweep.mp4")
            prior = (previous if published else flood) / shot.name
            if not prior.is_file():
                prior = folder / "prior" / shot.name
            flat_pigment = folder / "pigment" / shot.name
            regions = folder / "regions" / shot.name
            add(label, shot, original, "Xbox mesh · matched light",
                revision=folder.name.upper() if published else "R2" if ready else "R1", page=shot,
                clay=folder / f"{actor}{i}clay.png" if published else None,
                flat_pigment=flat_pigment if flat_pigment.is_file() else None,
                material_regions=regions if regions.is_file() else None,
                prior=prior if numbered and prior.is_file() else None,
                clip=sweep if sweep.is_file() and (numbered or i == 1) else None)

    jackal = ART / "jackal-study"
    poses = [
        ("body0", "Full body"), ("shield1", "Shield"),
        ("head2", "Close up"), ("dusk3", "Dusk"),
        ("off4", "Shield off"), ("chest5", "Chest"),
        ("feet6", "Feet"),
    ]
    for version in ("r4", "r3", "r2"):
        batch = poses + ([("waist7", "Waist and thighs")] if version == "r4" else [])
        if all((jackal / version / f"{stem}{suffix}.png").is_file()
               for stem, _ in batch for suffix in ("new", "base")):
            jackal = jackal / version
            poses = batch
            break
    if all((jackal / f"body0{k}.png").is_file() for k in ("base", "new")):
        group("Characters", "Jackal", jackal / "body0new.png")
        for stem, label in poses:
            shot = jackal / f"{stem}new.png"
            base = jackal / f"{stem}base.png"
            if shot.is_file() and base.is_file():
                pulse = jackal / "motion/pulse.mp4"
                prior = jackal.parent / shot.name
                if jackal.name in ("r3", "r4"):
                    for n in range(int(jackal.name[1:]) - 1, 1, -1):
                        candidate = jackal.parent / f"r{n}" / shot.name
                        if candidate.is_file() and not filecmp.cmp(candidate, shot, shallow=False):
                            prior = candidate
                            break
                earlier = jackal / "diagnostics/pre-clothes" / shot.name
                if earlier.is_file() and not filecmp.cmp(earlier, shot, shallow=False):
                    prior = earlier
                add(
                    label, shot, base, "Xbox mesh · matched light", page=shot,
                    prior=prior if prior.is_file() else None,
                    revision=jackal.name.upper() if jackal.name in ("r2", "r3", "r4") else "R1",
                    clip=pulse if stem == "shield1" and pulse.is_file() else None,
                )
    rocks = BUILD / "rocks"
    names = {
        "a50_rock_large": "Large ridge",
        "snowrock": "Snow rock",
        "snowrocksmall": "Small snow rock",
        "boulder_crouch": "Low boulder",
        "boulder_doublewide": "Wide boulder",
        "boulder_large_grey": "Grey boulder",
        "rock_sharphole": "Stone arch",
        "rock_sharptall": "Stone spire",
        "rock_sharpwedge": "Rock wedge",
    }
    cases = {
        f.name.removesuffix("-case.json"): json.loads(f.read_text())
        for f in sorted(rocks.glob("*-case.json"))
    }
    for profile in ("desert", "beach", "forest", "snow", "volcanic"):
        keys = [k for k, v in cases.items() if v["profile"] == profile]
        if not keys:
            continue
        group(
            "Rock models", profile.title() + " rocks", rocks / f"index.html#{keys[0]}"
        )
        for k in keys:
            label = names.get(
                k,
                k.removeprefix("boulder_")
                .replace("rock_shard", "Shard ")
                .replace("_", " ")
                .capitalize(),
            )
            add(
                label,
                rocks / f"lab-{k}-new0.webp",
                rocks / f"lab-{k}-old0.webp",
                "Xbox mesh",
                page=rocks / f"index.html#{k}",
            )
    report = SCENE.parent / "report"
    if (report / "review.json").exists():
        samples = [
            row
            for row in json.loads((report / "review.json").read_text())["draws"]
            if row["label"] == "source"
        ]
        for name, labels in [
            ("Cliffs", ["Blood Gulch", "Beach", "Snow wall", "Sidewinder"]),
        ]:
            rows = samples[:4]
            group(
                "Scenery previews",
                name,
                SCENE.parent / f"index.html#{rows[0]['map']}:{rows[0]['tag']}",
            )
            for row, label in zip(rows, labels):
                add(
                    label,
                    report / row["file"].replace("-source", "-near"),
                    report / row["file"],
                    "Source",
                    page=SCENE.parent / f"index.html#{row['map']}:{row['tag']}",
                )
    for g in result:
        if g["collection"] == fp and g["name"] in {"Assault rifle", "Pistol", "Shotgun"}:
            g["imported"] = True
    return [g for g in result if g["shots"]]


if __name__ == "__main__":
    OUT.mkdir(exist_ok=True, parents=True)
    groups = catalog()
    ids = [s["id"] for g in groups for s in g["shots"]]
    assert groups and len(ids) == len(set(ids))
    catalog_js = "const groups = " + json.dumps(groups, indent=2) + ";\n"
    (OUT / "catalog.js").write_text(catalog_js)
    digest = hashlib.sha256(catalog_js.encode())
    for name in ("review.css", "review.js"):
        digest.update((HERE / name).read_bytes())
        shutil.copyfile(HERE / name, OUT / name)
    html = (HERE / "index.html").read_text()
    if (OUT.parent / "mp-surfaces/index.html").is_file():
        html = html.replace('id="mapAudit" hidden', 'id="mapAudit"')
    digest.update(html.encode())
    for group in groups:
        for shot in group["shots"]:
            digest.update(str((OUT / shot["thumb"]).stat().st_mtime_ns).encode())
    revision = digest.hexdigest()[:12]
    (OUT / "index.html").write_text(html.replace("__VERSION__", revision))
    # Signal a completed refresh to tabs which still have the old catalog loaded.
    versions = {g["name"]: {s["id"]: s["render"] for s in g["shots"]} for g in groups}
    signal = OUT / "revision.js"
    pending = signal.with_suffix(".tmp")
    pending.write_text(f'checkRevision("{revision}",{json.dumps(versions)});\n')
    pending.replace(signal)
    print(len(groups), "subjects,", len(ids), "views.", (OUT / "index.html").as_uri())
