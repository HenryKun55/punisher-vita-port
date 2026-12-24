#!/usr/bin/env python3
"""Vita3K instruction profile of a window of a QA run, per thread and per function.

Vita3K (the local fork) with VITA3K_PROFILE=<file> rewrites <file> every 5 s with
its cumulative samples ("thread pc lr weight", weight in guest instructions). This
script runs a QA command with it set, keeps every version of that file with the
host time it appeared, and timestamps the game log's lines as they appear, so a
window of the run in the game's log time (e.g. 10-40 s after "mark=gameplay") is
the difference of two snapshots, divided by the frames the game thread presented
in between (the log's "frametime 10s" lines, interpolated).

  record: tools/qa/vita_prof.py run <out dir> -- <QA command...>
          (sets VITA3K_PROFILE, MHZ/CORES are the caller's environment; <out> must not
          be the QA script's own out dir, which tools/qa/vita_mission.sh empties first)
  report: tools/qa/vita_prof.py report <out dir> <elf> [--mark gameplay] [--from 10]
          [--to 40] [--mhz 240] [--top 40] [--thread game|render|all] [--callers SYMBOL] [--lines SYMBOL] [--total 1: ms of the window, for a load]

ms/frame "at MHZ" = instructions / frames / (MHZ * 1000): Vita3K's model is one
instruction per cycle; HLE calls are billed at their import stub.
"""
import bisect
import os
import re
import shutil
import subprocess
import sys
import time

DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..',
                    'build-vita3k-qa', 'fs', 'ux0', 'data', 'punisher')


def run(out, cmd):
    os.makedirs(os.path.join(out, 'snaps'), exist_ok=True)
    prof = os.path.join(out, 'v3k.prof')
    if os.path.exists(prof):
        os.remove(prof)
    env = dict(os.environ, VITA3K_PROFILE=prof)
    p = subprocess.Popen(cmd, env=env)
    log = os.path.join(DATA, 'punisher.log')
    seen_mtime, n, log_pos = 0, 0, 0
    snaps = open(os.path.join(out, 'snaps.txt'), 'w')
    lines = open(os.path.join(out, 'loglines.txt'), 'w')
    # The QA runner deletes the old log before starting the app.
    time.sleep(3)
    while p.poll() is None:
        now = time.time()
        try:
            st = os.stat(prof)
            if st.st_mtime != seen_mtime and st.st_size > 0:
                time.sleep(0.05)   # let the writer finish
                seen_mtime = st.st_mtime
                dst = os.path.join(out, 'snaps', '%04d' % n)
                shutil.copyfile(prof, dst)
                snaps.write('%04d %.3f\n' % (n, st.st_mtime))
                snaps.flush()
                n += 1
        except OSError:
            pass
        try:
            with open(log, 'rb') as f:
                f.seek(log_pos)
                data = f.read()
            nl = data.rfind(b'\n')
            if nl >= 0:
                for ln in data[:nl].split(b'\n'):
                    m = re.match(rb'\[\s*([\d.]+)\]', ln)
                    if m:
                        lines.write('%.3f %s\n' % (now, m.group(1).decode()))
                log_pos += nl + 1
                lines.flush()
        except OSError:
            pass
        time.sleep(0.2)
    print('vita_prof: %d snapshots in %s' % (n, out))
    return p.returncode


LR_OF = {}


def load_prof(path):
    d = {}
    with open(path) as f:
        for ln in f:
            t, pc, lr, w = ln.split()
            k = (int(t), int(pc, 16))
            d[k] = d.get(k, 0) + int(w)
            LR_OF[k] = int(lr, 16)
    return d


def symbols(elf):
    nm = os.path.join(os.environ.get('VITASDK', os.path.expanduser('~/vitasdk')), 'bin', 'arm-vita-eabi-nm')
    out = subprocess.run([nm, '-n', '--defined-only', elf], capture_output=True, text=True).stdout
    addrs, names = [], []
    for ln in out.splitlines():
        parts = ln.split()
        if len(parts) == 3 and parts[1] in 'tTwW':
            addrs.append(int(parts[0], 16) & ~1)
            names.append(parts[2])
    return addrs, names


def report(out, elf, mark='gameplay', t_from=10.0, t_to=40.0, mhz=240.0, top=40, which='game', callers=None,
           lines=None, total=0):
    log = os.path.join(out, 'punisher.log')
    if not os.path.exists(log):
        log = os.path.join(DATA, 'punisher.log')
    text = open(log, errors='replace').read()
    m = re.search(r'\[\s*([\d.]+)\] \[input\] t=\d+ (?:mark=)?%s\b' % re.escape(mark), text)
    if not m:
        sys.exit('no mark=%s in %s' % (mark, log))
    t_mark = float(m.group(1))
    # Cumulative game-thread frames at the end of each 10 s window (log time).
    cum_t, cum_n, total = [], [], 0
    for m in re.finditer(r'\[\s*([\d.]+)\] frametime 10s \(([\d.]+) s\): game (\d+) frames', text):
        if not cum_t:
            cum_t.append(float(m.group(1)) - float(m.group(2)))
            cum_n.append(0)
        total += int(m.group(3))
        cum_t.append(float(m.group(1)))
        cum_n.append(total)

    def frames_at(t):
        i = bisect.bisect_right(cum_t, t)
        if i <= 0 or i >= len(cum_t):
            sys.exit('log time %.1f outside the frame windows' % t)
        a, b = cum_t[i - 1], cum_t[i]
        return cum_n[i - 1] + (cum_n[i] - cum_n[i - 1]) * (t - a) / (b - a)

    # Host time -> log time: the earliest observation of each line bounds the offset.
    off = None
    for ln in open(os.path.join(out, 'loglines.txt')):
        h, g = map(float, ln.split())
        off = h - g if off is None else min(off, h - g)
    snaps = []
    for ln in open(os.path.join(out, 'snaps.txt')):
        n, h = ln.split()
        snaps.append((float(h) - off, n))
    want_a, want_b = t_mark + t_from, t_mark + t_to
    a = min(snaps, key=lambda s: abs(s[0] - want_a))
    b = min(snaps, key=lambda s: abs(s[0] - want_b))
    frames = frames_at(b[0]) - frames_at(a[0])
    if total:
        frames = 1   # --total 1: ms of the whole window (a load), not per frame
    pa = load_prof(os.path.join(out, 'snaps', a[1]))
    pb = load_prof(os.path.join(out, 'snaps', b[1]))
    diff = {k: v - pa.get(k, 0) for k, v in pb.items() if v - pa.get(k, 0) > 0}
    addrs, names = symbols(elf)

    def sym(pc):
        i = bisect.bisect_right(addrs, pc) - 1
        return names[i] if i >= 0 else '?%x' % pc

    per_thread = {}
    for (t, pc), w in diff.items():
        per_thread.setdefault(t, {})
        s = sym(pc)
        per_thread[t][s] = per_thread[t].get(s, 0) + w
    scale = 1.0 / frames / (mhz * 1000.0)
    print('window: log %.1f-%.1f s (mark %s at %.1f; snapshots %s %s), %.0f game frames, %.1f s'
          % (a[0], b[0], mark, t_mark, a[1], b[1], frames, b[0] - a[0]))
    names_t = {}
    for t, fs in per_thread.items():
        tot = sum(fs.values())
        f_share = sum(w for s, w in fs.items() if s.startswith('f_'))
        render = sum(w for s, w in fs.items() if s.startswith(('render_', 'pk_exec', 'vgl', 'gl')))
        names_t[t] = 'game' if f_share > tot * 0.2 else ('render' if render > tot * 0.1 else 'other')
    if callers:
        # The samples of function `callers` by the function their LR is in (the LR of
        # a sample is the last one Vita3K saw at that pc: a leaf's caller).
        by = {}
        for (t, pc), w in diff.items():
            if sym(pc) == callers:
                c = '%s (thread %d)' % (sym(LR_OF.get((t, pc), 0) & ~1), t)
                by[c] = by.get(c, 0) + w
        for c, w in sorted(by.items(), key=lambda x: -x[1])[:top]:
            print('  %6.2f ms  %s <- %s' % (w * scale, callers, c))
        return
    if lines:
        # The samples of function `lines` by source line (the ELF's debug info).
        pcs = {}
        for (t, pc), w in diff.items():
            if sym(pc) == lines:
                pcs[pc] = pcs.get(pc, 0) + w
        a2l = os.path.join(os.environ.get('VITASDK', os.path.expanduser('~/vitasdk')), 'bin', 'arm-vita-eabi-addr2line')
        order = sorted(pcs)
        # -i: an inlined helper's line is billed to the outermost caller's line (the
        # function's own source); the helper is named after it.
        res = subprocess.run([a2l, '-i', '-a', '-e', elf] + ['%x' % (pc & ~1) for pc in order],
                             capture_output=True, text=True).stdout.split('\n')
        frames, cur = {}, None
        for ln in res:
            if ln.startswith('0x'):
                cur = int(ln, 16)
                frames[cur] = []
            elif ln and cur is not None:
                ln = ln.split(' (')[0]
                frames[cur].append(ln[ln.rfind('/') + 1:])
        by = {}
        for pc in order:
            fr = frames.get(pc & ~1) or ['?']
            ln = fr[-1] + (' (in %s)' % fr[0].split(':')[0] if len(fr) > 1 else '')
            by[ln] = by.get(ln, 0) + pcs[pc]
        for ln, w in sorted(by.items(), key=lambda x: -x[1])[:top]:
            print('  %6.3f ms  %s' % (w * scale, ln))
        return
    for t, fs in sorted(per_thread.items(), key=lambda x: -sum(x[1].values())):
        tot = sum(fs.values())
        if tot * scale < 0.3:
            continue
        print('thread %d (%s): %.2f ms%s at %d MHz' % (t, names_t[t], tot * scale, '' if total else '/frame', mhz))
        if which != 'all' and names_t[t] != which:
            continue
        for s, w in sorted(fs.items(), key=lambda x: -x[1])[:top]:
            print('  %6.2f ms %5.1f%%  %s' % (w * scale, 100.0 * w / tot, s))


def main():
    if len(sys.argv) >= 4 and sys.argv[1] == 'run' and '--' in sys.argv:
        i = sys.argv.index('--')
        sys.exit(run(sys.argv[2], sys.argv[i + 1:]))
    if len(sys.argv) >= 4 and sys.argv[1] == 'report':
        kw = {}
        args = sys.argv[4:]
        conv = {'--mark': ('mark', str), '--from': ('t_from', float), '--to': ('t_to', float),
                '--mhz': ('mhz', float), '--top': ('top', int), '--thread': ('which', str),
                '--callers': ('callers', str), '--lines': ('lines', str), '--total': ('total', int)}
        for k, v in zip(args[::2], args[1::2]):
            kw[conv[k][0]] = conv[k][1](v)
        report(sys.argv[2], sys.argv[3], **kw)
        return
    sys.exit(__doc__)


if __name__ == '__main__':
    main()
