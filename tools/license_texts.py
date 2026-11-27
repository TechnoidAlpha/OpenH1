"""The licenses the game shows (Settings' PROFILES > ABOUT > LICENSES ›, the
screens screens/licenses.xml and screens/license_text.xml: port/linux/src/
licenses_page.c): GOAT H1's own and those of what a build carries, the
list tools/linux_package.py's notices() gives each platform's release, so
the game lists what its release has beside it, no more and no less.

tools/embed_assets.py embeds each text, reflowed here to the table's
column (WIDTH letters: a paragraph's lines joined and broken again at
spaces, a list's item, a heading and a copyright line each starting a line
of their own) and as plain ASCII (the menus' text draws no more), and its
table: each license's name, its kind, what it is for, the platforms whose
builds carry it (PLATFORM_*) and its lines. NAMES gives the first three;
a notice it does not name fails the build (tools/test_license_texts.py).
"""

import re
import sys
import textwrap
from pathlib import Path
from typing import Dict, List, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent))
import linux_package  # noqa: E402

# the letters of a line of the license's table (its column's: the NVIDIA
# DLSS license's, port/linux/src/dlss_addon.c's DLSS_LICENSE_WIDTH)
WIDTH = 50

# the platforms whose builds carry a license (licenses_page.c's)
PLATFORM_WINDOWS = 1
PLATFORM_LINUX = 2
PLATFORM_APPLE = 4
PLATFORM_ANDROID = 8
PLATFORMS = ((PLATFORM_WINDOWS, ("windows",)), (PLATFORM_LINUX, ("linux_x86_64",)),
             (PLATFORM_APPLE, ("macos", "ios")), (PLATFORM_ANDROID, ("android",)))

# GOAT H1's own license, first on the list
PROJECT = "LICENSE.txt"

# SDL3's zlib license: every platform's build carries SDL (Windows'
# SDL3.dll, Linux's libSDL3.so.0, linked into the Apple and Android
# builds), which the builds download (tools/windows_build.py's
# SDL_VERSION), so its license is kept here too, as release 3.4.16 has it,
# and listed beside the notices (the Linux and Android releases'
# SDL3-LICENSE.txt)
SDL = "SDL3-LICENSE.txt"
SDL_LICENSE = Path(__file__).resolve().parent.parent / "port/third_party/SDL3/LICENSE.txt"

# each license by its name in the release: its name in the list, its kind
# and what it is for (the panel's words)
NAMES: Dict[str, Tuple[str, str, str]] = {
    PROJECT: ("GOAT H1", "AGPL 3.0", "This game's own code."),
    "miniupnpc-LICENSE.txt": ("MINIUPNPC", "BSD", "Opens a port on your router for internet play (UPnP)."),
    "CyborgInterfaceGothic-OFL.txt": ("CYBORG INTERFACE GOTHIC", "OFL 1.1", "The menus' text font, by fizzy."),
    "Overpass-OFL.txt": ("OVERPASS", "OFL 1.1", "The font of the letters Cyborg Interface Gothic lacks."),
    "Hack-LICENSE.txt": ("HACK", "MIT, BITSTREAM VERA", "The console's font."),
    "OpenCE-OFL.txt": ("OPENCE", "OFL 1.1", "The menus' headings' font, made from Newtown."),
    "Newtown-LICENSE.txt": ("NEWTOWN", "PUBLIC DOMAIN", "The font OpenCE is made from, by Roger White."),
    "msdfgen-LICENSE.txt": ("MSDFGEN", "MIT", "Keeps the text sharp at any resolution."),
    "expat-COPYING.txt": ("EXPAT", "MIT", "Reads the menus' files."),
    "plutovg-LICENSE.txt": ("PLUTOVG", "MIT", "Draws the menus' vector art."),
    "plutovg-FTL.txt": ("FREETYPE", "FTL", "The rasterizer PlutoVG's is made from."),
    "bcdec-LICENSE.txt": ("BCDEC", "MIT OR PUBLIC DOMAIN", "Decodes the MCC maps' textures."),
    "opus-COPYING.txt": ("OPUS", "BSD", "Voice chat's sound."),
    "celt-COPYING.txt": ("CELT", "BSD", "Decodes the MCC import's dialogue."),
    "libogg-COPYING.txt": ("LIBOGG", "BSD", "The MCC import's dialogue files."),
    "libvorbis-COPYING.txt": ("LIBVORBIS", "BSD", "Encodes the MCC import's dialogue."),
    "ffmpeg-COPYING.LGPLv2.1.txt": ("FFMPEG", "LGPL 2.1", "Plays the game's movies."),
    "lucide-LICENSE.txt": ("LUCIDE", "ISC, MIT", "Voice chat's speaker icons."),
    "jsmn-LICENSE.txt": ("JSMN", "MIT", "Reads the server lists."),
    "smaa-LICENSE.txt": ("SMAA", "MIT", "Smooths the edges (anti-aliasing)."),
    "tomlc17-LICENSE.txt": ("TOMLC17", "MIT", "Reads and writes config.toml."),
    "fidelityfx-fsr3-LICENSE.txt": ("AMD FIDELITYFX FSR 3", "MIT", "The FSR upscaler."),
    "musl-COPYRIGHT.txt": ("MUSL", "MIT", "The C library the game is built on."),
    SDL: ("SDL3", "ZLIB", "The game's window, sound and controllers."),
    "mbedtls-LICENSE.txt": ("MBED TLS", "APACHE 2.0 OR GPL 2.0", "The self-updater's downloads."),
    "astc-encoder-LICENSE.txt": ("ASTC ENCODER", "APACHE 2.0", "Packs the textures for the GPU."),
}

# typographic marks as plain ones (the rest '?')
_ASCII = {"‘": "'", "’": "'", "“": '"', "”": '"', "–": "-", "—": "-",
          "•": "*", " ": " ", "©": "(c)", "™": "TM", "®": "(R)", "…": "..."}

# a line that starts one of its own: a list's item, a heading, a copyright
_STARTS = re.compile(r"^(?:[-*+]\s|\d+[.)]\s|\(?[0-9a-zA-Z]{1,3}\)\s|[A-Z]\.\s|#+\s|copyright\s+(?:\(c\)|\d)|\[)",
                     re.IGNORECASE)
# a line of dashes or equal signs alone (a rule)
_RULE = re.compile(r"^[-=*_~]{3,}$")


def ascii_text(text: str) -> str:
    """text with its typographic marks as plain ones and other letters as '?'"""
    return "".join(_ASCII.get(letter, letter if ord(letter) < 0x80 else "?") for letter in text)


def reflow(text: str, width: int = WIDTH) -> List[str]:
    """text's lines at most width letters: each paragraph's lines joined and
    broken again at spaces, a list's item, a heading or a copyright (and a
    line indented apart from the paragraph's second) starting a line of its own,
    rules shortened to the width, one blank line between paragraphs"""
    lines: List[str] = []
    run: List[str] = []
    indent = -1

    def end_run() -> None:
        if run:
            lines.extend(textwrap.wrap(re.sub(" {2,}", " ", " ".join(run)), width, break_long_words=True, break_on_hyphens=False))
            run.clear()

    for raw in ascii_text(text).replace("\r", "").expandtabs(4).split("\n"):
        line = raw.rstrip()
        words = line.strip()
        if not words:
            end_run()
            indent = -1
            if lines and lines[-1]:
                lines.append("")
            continue
        if _RULE.match(words):
            end_run()
            indent = -1
            lines.append(words[:width])
            continue
        here = len(line) - len(line.lstrip())
        if _STARTS.match(words) or (len(run) > 1 and here != indent):
            end_run()
        # (a paragraph's or a list item's next lines, indented under its
        # first or not, its own indent)
        if len(run) <= 1:
            indent = here
        run.append(words)
    end_run()
    while lines and not lines[-1]:
        lines.pop()
    return lines


def licenses() -> List[dict]:
    """each license the game lists, GOAT H1's first and then by name: its
    name, kind, what it is for, platforms (PLATFORM_* bits) and lines"""
    found: Dict[str, dict] = {}
    for bit, platforms in PLATFORMS:
        for platform in platforms:
            for source, name in [(linux_package.PROJECT_LICENSE, PROJECT), *linux_package.notices(platform),
                                 (SDL_LICENSE, SDL)]:
                if name not in NAMES:
                    raise KeyError(f"{name}: a license the releases carry that tools/license_texts.py's NAMES "
                                   "does not name")
                entry = found.setdefault(name, {"release": name, "source": source, "platforms": 0})
                entry["platforms"] |= bit
    entries = []
    for name, entry in found.items():
        label, kind, about = NAMES[name]
        text = Path(entry["source"]).read_text(encoding="utf-8")
        entries.append({**entry, "label": label, "kind": kind, "about": about, "lines": reflow(text)})
    entries.sort(key=lambda entry: (entry["release"] != PROJECT, entry["label"]))
    return entries


def sources() -> List[Path]:
    """the files the licenses are read from (the build's inputs)"""
    return [Path(entry["source"]) for entry in licenses()]


if __name__ == "__main__":
    for entry in licenses():
        print(f"{entry['label']:26} {entry['kind']:22} {entry['platforms']:2} {len(entry['lines']):4} lines")
