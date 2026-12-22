#!/usr/bin/env python3
"""The port's Brazilian Portuguese text (data/lang/pt_br.txt) against the game's tables.

The game's text is the "En:" column of tables in tables.vpp (strings.tbl by its
#id, the others by the order of their "En:" entries). The repo keeps only our
translation, keyed like that; this tool reads the English from the user's own
installation, never writes it into the repo.

  ptbr.py sheet <game dir> <out file>   English and pt-BR side by side (a work
                                        file: keep it under build/ or /tmp)
  ptbr.py check <game dir>              keys, format tokens, characters, widths
  ptbr.py todo <game dir>               the entries not yet translated

Same tokenizer as shim/src/lang.c: an entry is `En:`, blanks, then a quoted
string; in strings.tbl the key is the last `#<digits>` line before it. A level's
`<level>_text.tbl` (its speech subtitles and prompts, in the level's packfile)
has the English in `Text:` and its entries start with a `<digits> "x.wav"` line,
the key.
"""
import glob
import os
import re
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
PT_FILE = os.path.join(ROOT, 'data', 'lang', 'pt_br.txt')
TABLES = ['strings.tbl', 'levels.tbl', 'extras.tbl', 'inter_voice.tbl', 'hints.tbl',
          'env_kills.tbl', 'crime_punishment.tbl']
ENTRY_RE = re.compile(rb'En:[ \t\r\n]*"([^"]*)"')
TEXT_RE = re.compile(rb'Text:[ \t\r\n]*"([^"]*)"')
ID_RE = re.compile(rb'(?m)^#(\d+)[ \t]*\r?$')
LINE_ID_RE = re.compile(rb'(?m)^(\d+)[ \t]+"')


def vpp_files(path):
    """name -> bytes of a Volition packfile (version 3, uncompressed entries)."""
    with open(path, 'rb') as f:
        d = f.read()
    _, ver, n, _ = struct.unpack_from('<IIII', d, 0)
    assert ver == 3, path
    off = 2048 + ((n * 32 + 2047) // 2048) * 2048
    out = {}
    for i in range(n):
        e = 2048 + i * 32
        name = d[e:e + 24].split(b'\0')[0].decode('latin1').lower()
        size, csize = struct.unpack_from('<II', d, e + 24)
        blob = d[off:off + csize]
        if size != csize:
            blob = zlib.decompressobj().decompress(blob)
        out[name] = blob
        off += ((csize + 2047) // 2048) * 2048
    return out


def entries(name, text):
    """[(key, English)] of one table, as shim/src/lang.c keys them."""
    out = []
    level = name.endswith('_text.tbl')
    ids = [(m.start(), m.group(1).decode()) for m in (LINE_ID_RE if level else ID_RE).finditer(text)] \
        if name == 'strings.tbl' or level else []
    j = -1
    for n, m in enumerate((TEXT_RE if level else ENTRY_RE).finditer(text)):
        if ids:
            while j + 1 < len(ids) and ids[j + 1][0] < m.start():
                j += 1
            key = ids[j][1] if j >= 0 else None
        else:
            key = str(n)
        out.append((key, m.group(1).decode('cp1252', 'replace')))
    return out


def game_tables(game_dir):
    data = os.path.join(game_dir, 'dvd_pc', 'data')
    files = vpp_files(os.path.join(data, 'tables.vpp'))
    out = {t: entries(t, files[t]) for t in TABLES}
    for vpp in sorted(glob.glob(os.path.join(data, 'shipping', '*', '*.vpp'))):
        for name, blob in vpp_files(vpp).items():
            if name.endswith('_text.tbl'):
                out[name] = entries(name, blob)
    return out


def load_pt(path=PT_FILE):
    """{table: {key: text}} from data/lang/pt_br.txt (UTF-8)."""
    out, table = {}, None
    with open(path, encoding='utf-8') as f:
        for ln, line in enumerate(f, 1):
            s = line.strip()
            if not s or s.startswith('#'):
                continue
            if s.startswith('[') and s.endswith(']'):
                table = s[1:-1].lower()
                out.setdefault(table, {})
                continue
            m = re.match(r'^([\w.]+)\s*=\s*"(.*)"\s*$', s)
            if not m or table is None:
                raise SystemExit('%s:%d: bad line: %s' % (path, ln, s))
            out[table][m.group(1)] = m.group(2)
    return out


# printf conversions, $BUTTON$ names, @ (a line break in env_kills.tbl), the
# escapes the game expands (\n, \r, \xB1 icons).
TOKEN_RE = re.compile(r'%%|%[-+0#]*\d*(?:\.\d+)?[a-zA-Z]|\$[A-Z_0-9]+\$|\\[nr]|\\x[0-9A-Fa-f]{2}|@')


def tokens(s):
    t = TOKEN_RE.findall(s)
    # the order of the printf arguments must stay; the rest may move
    return [x for x in t if x.startswith('%')], sorted(x for x in t if not x.startswith('%'))


def cmd_sheet(game_dir, out):
    tabs, pt = game_tables(game_dir), load_pt()
    with open(out, 'w', encoding='utf-8') as f:
        for t, ents in tabs.items():
            f.write('[%s]\n' % t)
            for key, en in ents:
                f.write('%s\tEN %s\n%s\tPT %s\n' % (key, en, key, pt.get(t, {}).get(key, '')))
    print(out)


def cmd_check(game_dir):
    tabs, pt = game_tables(game_dir), load_pt()
    bad = 0
    for t, ents in tabs.items():
        en = dict(ents)
        for key, text in pt.get(t.lower(), {}).items():
            if key not in en:
                print('%s %s: no such entry in the game' % (t, key)); bad += 1; continue
            if tokens(text) != tokens(en[key]):
                print('%s %s: tokens %s, English %s' % (t, key, tokens(text), tokens(en[key]))); bad += 1
            try:
                text.encode('cp1252')
            except UnicodeEncodeError as e:
                print('%s %s: not in cp1252: %s' % (t, key, e)); bad += 1
            if '"' in text:
                print('%s %s: a quote cannot be in the game text' % (t, key)); bad += 1
    for t in pt:
        if t.lower() not in tabs:
            print('unknown table [%s]' % t); bad += 1
    print('check: %d problems' % bad)
    return bad


def cmd_todo(game_dir):
    tabs, pt = game_tables(game_dir), load_pt()
    total = left = 0
    for t, ents in tabs.items():
        miss = [k for k, en in ents if en.strip() and k not in pt.get(t, {})]
        if t.endswith('_text.tbl') and not miss and '-v' not in sys.argv:
            total += len([1 for _, en in ents if en.strip()]); continue
        n = sum(1 for _, en in ents if en.strip())
        total += n; left += len(miss)
        print('%-22s %4d/%4d translated%s' % (t, n - len(miss), n, (' missing: ' + ' '.join(miss[:20]) + (' ...' if len(miss) > 20 else '')) if miss else ''))
    print('total %d/%d' % (total - left, total))


if __name__ == '__main__':
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    cmd = sys.argv[1]
    if cmd == 'sheet':
        cmd_sheet(sys.argv[2], sys.argv[3])
    elif cmd == 'check':
        sys.exit(1 if cmd_check(sys.argv[2]) else 0)
    elif cmd == 'todo':
        cmd_todo(sys.argv[2])
    else:
        raise SystemExit(__doc__)
