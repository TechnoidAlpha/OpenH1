"""The stock maps' records shipped with the game (port/assets/prepared, tools/prepared_records.py) are of the form
the code makes and plays records in: else the game passes every one over and walks each map as if none were shipped.
"""
import json
import re
import struct
import sys
import zlib
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import ROOT, build, read, run, structure, constant, mutated
sys.path.insert(0, str(ROOT / 'tools'))
import prepared_records

DEVICE = 'port/linux/src/d3d8_device.c'
PREPARED = 'port/linux/game/render_prepared.c'
FOLDER = ROOT / 'port/assets/prepared'
MANIFEST = json.loads((FOLDER / 'manifest.json').read_text())
RERUN = ('run tools/prepared_records.py again on a Linux machine with the stock maps (one command: see its '
         'header) and commit port/assets/prepared')


def generated(fault=None):
    device, prepared = read(DEVICE), read(PREPARED)
    xdk = read('port/include/xdk/xdk_d3d8.h') + read('port/include/xdk/xdk_pdb.h')
    lines = ['#define %s %d' % (name, constant(xdk, name)) for name in ('D3DTSS_MAXSTAGES', 'D3DRS_MAX', 'D3DTSS_MAX')]
    lines += ['#define JOURNAL_STREAM_WORDS %d' % constant(device, 'JOURNAL_STREAM_WORDS'),
              structure(device, 'journal_object'), structure(device, 'draw_inputs'), structure(device, 'journal_state'),
              '#define JOURNAL_FORM %d' % constant(device, 'JOURNAL_FORM'),
              re.search(r'^#define PREPARED_VERSION .*$', prepared, re.M).group(0)]
    text = '\n'.join(lines) + '\n'
    if fault == 'version':
        text = mutated(text, '#define PREPARED_VERSION ', '#define PREPARED_VERSION 1 + ')
    if fault == 'state':
        text = mutated(text, '\tuint32_t viewport[6];', '\tuint32_t viewport[7];')
    return (('form.inc', text),)


def code_form(fault=None):
    status, output = run(build('prepared_shipped', generated(fault)), '')
    assert status == 0, output
    version, form = output.split()
    return int(version), int(form)


def test_records_are_of_the_codes_form():
    version, form = code_form()
    assert (MANIFEST['prepared_version'], MANIFEST['journal_form']) == (version, form), (
        f"the shipped records are of form {MANIFEST['prepared_version']}, journal {MANIFEST['journal_form']:#x}, "
        f"and the code makes form {version}, journal {form:#x}: every player would walk every map again. "
        f"The records' form has changed: {RERUN}.")


def test_negative():
    """a changed PREPARED_VERSION or journal state is seen"""
    form = code_form()
    assert code_form('version') != form
    assert code_form('state') != form


def test_records_are_whole():
    """the shipped file (prepared_shipped.h's form) holds the manifest's records, each whole and of its map and key"""
    records = MANIFEST['records']
    assert len({record['map'] for record in records}) == 24, f"not every stock map's record is shipped: {RERUN}"
    assert {path.name for path in FOLDER.iterdir()} == {'manifest.json', MANIFEST['file']}, f"files not in the manifest: {RERUN}"
    pack = (FOLDER / MANIFEST['file']).read_bytes()
    assert struct.unpack_from('<3I', pack) == (0x5331484F, 1, len(records)), RERUN
    for at, record in enumerate(records):
        checksum, high, low, offset, compressed, size = struct.unpack_from('<6I', pack, 12 + 24 * at)
        key = int(record['key'], 16)
        assert (checksum, high, low) == (int(record['checksum'], 16), key >> 32, key & 0xFFFFFFFF), record['map']
        assert (offset, compressed, size) == (record['offset'], record['compressed_size'], record['size']), record['map']
        data = zlib.decompress(pack[offset:offset + compressed])
        magic, version, header_size, header_checksum, header_key = struct.unpack_from('<4IQ', data)
        assert len(data) == size, record['map']
        assert (magic, header_size) == (0x50314F48, 48), record['map']
        assert version == MANIFEST['prepared_version'], f"{record['map']}: {RERUN}"
        assert (header_checksum, header_key) == (checksum, key), record['map']


def shipped():
    """each shipped record's manifest entry and its bytes"""
    pack = (FOLDER / MANIFEST['file']).read_bytes()
    for record in MANIFEST['records']:
        yield record, zlib.decompress(pack[record['offset']:record['offset'] + record['compressed_size']])


def test_records_name_only_kept_tags():
    """every shipped record names the bitmaps it loads by tags a fresh start of the build has at those indices: the
    map's own and the menus' (the first of the table, as many as the game logged: its manifest's tags), and the menus'
    models' by their place among them, never by the index they had in the run that made it (ui.map's, which the
    first start's pass adds after the menus' once it has made their file); and ui.map's is shipped both without the
    models, as the first start loads it, and with them"""
    for record, data in shipped():
        assert prepared_records.unkept_tags(data, record['tags']) == [], f"{record['map']}: {RERUN}"
    models = [any(tag >> 16 == 1 for tag in prepared_records.record_tags(data))
              for record, data in shipped() if record['map'] == 'ui']
    assert sorted(models) == [False, True], f"ui.map's records: {RERUN}"


# the campaign levels whose later structures have materials no earlier structure has (render_enumerate.c: each
# walked through its own surfaces as the first start's pass switches to it, into the record); d20's second
# structure's coolant water is no other's (#1181). (b30's second structure's materials are all its first's)
LATER_STRUCTURES = {'a10', 'a30', 'a50', 'b40', 'c10', 'c20', 'c40', 'd20', 'd40'}


def later_structures(records):
    """the maps whose records hold a later structure's own walk"""
    seen = set()
    for record, data in records:
        structures = prepared_records.record_structures(data)
        assert structures is not None, f"{record['map']}: not of segments: {RERUN}"
        if len(set(structures)) > 1:
            seen.add(record['map'])
    return seen


def test_records_hold_their_later_structures():
    """each campaign level with later structures' own materials has their walks in its record (the first start's
    pass switched to each), d20's second among them, as the manifest says"""
    for record, data in shipped():
        assert record['structures'] == sorted(set(prepared_records.record_structures(data))), record['map']
    assert later_structures(shipped()) == LATER_STRUCTURES, RERUN
    assert any(1 in record['structures'] for record in MANIFEST['records'] if record['map'] == 'd20'), RERUN


def test_negative_a_record_without_its_later_structures():
    """the records cut after their first segment (as the walk of a map's first structure alone records it): no
    later structure is seen; and a segment cut short is no record of segments"""
    def cut(data):
        words = prepared_records.record_words(data)
        start = len(data) - 4 * len(words)
        return data[:start] + struct.pack(f'<{3 + words[2]}I', *words[:3 + words[2]])
    assert later_structures((record, cut(data)) for record, data in shipped()) == set()
    record, data = next(iter(shipped()))
    words = prepared_records.record_words(data)
    assert prepared_records.record_structures(data[:len(data) - 4 * len(words)] + struct.pack('<2I', *words[:2])) is None


def test_negative_a_models_tag_by_its_index():
    """the menus' models' tags named by the index they had as the record was made (the leak of a record made before
    PREPARED_MODELS_TAG): seen past the tags a fresh start has"""
    for record, data in shipped():
        tags = prepared_records.record_tags(data)
        if not any(tag >> 16 == 1 for tag in tags):
            continue
        header_size, = struct.unpack_from('<I', data, 8)
        draw_count, = struct.unpack_from('<I', data, 28)
        start = header_size + 8 * draw_count
        words = list(struct.unpack_from(f'<{(len(data) - start) // 4}I', data, start))
        at = 0
        while at < len(words):
            if words[at] & 0xFF == prepared_records.JOURNAL_TEXTURE:
                if words[at + 1] >> 16 == 1:
                    index = record['tags'] + (words[at + 1] & 0xFFFF)
                    words[at + 1] = (0xE176 + index) << 16 | index
                at += 3
            else:
                at += 1 + 2 * (words[at] >> 8)
        leaked = data[:start] + struct.pack(f'<{len(words)}I', *words)
        assert prepared_records.unkept_tags(leaked, record['tags'])
        return
    assert False, "no record names the menus' models"
