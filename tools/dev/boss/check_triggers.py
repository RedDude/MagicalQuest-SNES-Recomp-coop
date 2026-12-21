#!/usr/bin/env python3
"""Headless check of every boss / mid-boss trigger in 2P co-op.

  python tools/dev/boss/check_triggers.py OUTDIR [stage-hex ...] [--shared|--dead|--mickey|--again]

Per stage: boots the level, puts Minnie alone in the arena (dump "a": no lock,
no fight), then Mickey too (dump "b": lock on, picture 256 px wide).
--mickey: Mickey alone in the arena instead of Minnie, then she comes.
--again: win the fight, both go away and come back: it must not start again
  (mid-bosses only: stages 01 05 08 1C 1D 1F).
--shared: one 384-px wide view instead of the split (Minnie cannot be alone there).
--dead: Mickey out of lives instead of coming (she must be able to start it).
"""
import concurrent.futures as cf, contextlib, os, socket, struct, subprocess, sys, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '../../..'))
EXE = os.path.join(ROOT, 'build', 'MagicalQuestStarringMickeyMouseTheSNESRecomp.exe')
N = 'Magical Quest Starring Mickey Mouse, The (USA) (Rev 1)'
ROM = os.path.join(ROOT, N, N + '.sfc')
# stage: (world, area, x, y in the arena, lock camera x, camera y, controller / fight types)
S = {
    0x01: (0, 1, 0xCC0, 0x850, 0xC00, 0x800), 0x03: (0, 3, 0x1C0, 0x90, 0x100, 0),
    0x05: (1, 2, 0x5B0, 0x80, 0x530, 0),      0x07: (1, 4, 0x37A, 0x184, 0x300, 0x100),
    0x08: (2, 1, 0x380, 0x780, 0x300, 0x700), 0x0B: (2, 4, 0x280, 0xA0, 0x200, 0),
    0x0F: (3, 2, 0x180, 0x90, 0x100, 0),      0x13: (4, 2, 0x1E0, 0x70, 0x100, 0),
    0x1B: (6, 4, 0x80, 0x90, 0, 0),           0x1C: (6, 7, 0x100, 0x80, 0x80, 0),
    0x1D: (6, 6, 0x100, 0x90, 0x80, 0),       0x1F: (6, 8, 0x100, 0x90, 0x80, 0),
}
P1, P2 = 0x490, 0x1EE10


@contextlib.contextmanager
def boot_lock():
    """Two boots at once clash writing the mod state file: one at a time, also between runs of this script."""
    while True:
        k = socket.socket()
        try: k.bind(('127.0.0.1', 47613)); break
        except OSError: k.close(); time.sleep(0.1)
    try: yield
    finally: k.close()


def le(v): return '%02X%02X' % (v & 255, v >> 8)


def boot(sp, env, out, tag):
    with open(os.path.join(out, tag + '.log'), 'w') as f:
        with boot_lock():
            p = subprocess.Popen([EXE, '--no-launcher', '--rom', ROM, '--script', sp], cwd=os.path.dirname(EXE),
                                 env=env, stdout=f, stderr=f)
            time.sleep(0.5)
        try: p.wait(110)
        finally:
            if p.poll() is None: p.kill()


def run(st, out, dead, wide, mickey=False):
    w, a, x, y, cx, cy = S[st]
    tag = 's%02X' % st
    # the dev boot leaves 0 hearts
    L = ['turbo on', 'wait 560', 'poke 02B0 0505', 'poke 1EEE0 0505', 'wait 60', 'dump %s_0' % tag]
    if st == 0x08:                      # the end of the descent (idle, they would be crushed on the way)
        L += ['poke 1AF1 %s0000%s' % (le(0x130), le(0x6E0))] + ['poke %X %s00%s' % (p + 0x0C, le(0x1B0), le(0x790)) for p in (P1, P2)]
        L += ['until16 1AF5 == 700 3000', 'wait 60']
    if mickey:
        L += ['poke 1AF1 %s0000%s' % (le(max(cx - 0x20, 0)), le(cy)), 'poke %X %s00%s' % (P1 + 0x0C, le(x), le(y))]
        L += ['wait 20', 'press right %d' % (1 if st == 0x1D else 30)]   # $1D: a pit right after
        if st == 5:                     # pages 5-6 exist only at y 0: walk along the top
            L = L[:-4] + ['poke %X %s' % (P1 + 0x0F, le(0x80)), 'poke 1AF1 %s00000000' % le(0x490),
                          'poke %X %s008000' % (P1 + 0x0C, le(0x540)), 'wait 5', 'press right 90']
    elif not wide: L += ['poke %X %s00%s' % (P2 + 0x0C, le(x), le(y))]
    L += ['wait 300', 'turbo off', 'wait 20', 'turbo on', 'dump %s_a' % tag]
    if mickey:
        L += ['poke %X %s00%s' % (P2 + 0x0C, le(x), le(y)), 'wait 200']
    elif dead:
        L += ['forcepoke 0372 00', 'poke 02B1 00', 'poke %X %s' % (P1 + 0x0F, le(0x900)), 'wait 700']
    else:
        if wide and st == 5:            # both up first: a camera above them is a pit fall
            L += ['poke %X %s' % (p + 0x0F, le(y)) for p in (P1, P2)]
        # the camera first, or the screen's edge pulls Mickey back
        L += ['poke 1AF1 %s0000%s' % (le(max(cx - 0x20, 0)), le(cy))]
        L += ['poke %X %s00%s' % (P1 + 0x0C, le(x if st in (7, 0xB) else x - 0x20), le(y))]
        if wide: L += ['poke %X %s00%s' % (P2 + 0x0C, le(x), le(y))]
        L += ['wait 20', 'press right %d' % (1 if st in (7, 0xB) else 60), 'wait 180']
    if wide and st == 5:                # pages 5-6 exist only at y 0: come walking along the top
        L = L[:L.index('dump %s_a' % tag) + 1]
        L += ['poke %X %s' % (p + 0x0F, le(0x80)) for p in (P1, P2)] + ['poke 1AF1 %s00000000' % le(0x490)]
        L += ['poke %X %s008000' % (p + 0x0C, le(v)) for p, v in ((P1, 0x540), (P2, 0x530), (P1, 0x540))]
        L += ['wait 5', 'press right+p2:right 90', 'wait 150']
    L += ['turbo off', 'wait 20', 'dump %s_b' % tag, 'quit']
    sp = os.path.join(out, tag + '.txt')
    open(sp, 'w').write('\n'.join(L) + '\n')
    env = dict(os.environ, SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy', SNESRECOMP_DUMP_DIR=out,
               MQ_START_LEVEL='%d:%d:2p:0' % (w, a), MQ_CHEATS='3', MQ_COOP='1', MQ_COOP_SPLIT='0' if wide else '1')
    shots = os.path.join(out, tag); os.makedirs(shots, exist_ok=True)
    for f in os.listdir(shots): os.remove(os.path.join(shots, f))
    env.update(MQ_COOP_SHOT_DIR=shots, MQ_COOP_SHOT_EVERY='4')
    if wide: env['MQ_WS'] = '64'
    boot(sp, env, out, tag)
    R = []
    # width of the composed picture: last shot of the run, and the widest one
    ws = [struct.unpack('<i', open(os.path.join(shots, f), 'rb').read(22)[18:22])[0] for f in sorted(os.listdir(shots))]
    R.append('  picture width: %s' % ' '.join('%d' % v for i, v in enumerate(ws) if i == 0 or v != ws[i - 1]))
    for k in '0ab':
        m = open(os.path.join(out, '%s_%s.wram.bin' % (tag, k)), 'rb').read()
        g = lambda p: m[p] | m[p + 1] << 8
        ob = ['%02X.%d/s%X' % (m[b + 6], m[b + 7], m[b]) for n in range(1, 31) for b in [0x490 + 0x50 * n]
              if m[b] and m[b + 6] in (0x6C, 0x49, 0x74, 0x8C, 0x94, 0x5D, 0x4C, 0xB5)]
        R.append('  %s st%02X lock %d/%d cam %X,%X cmax %X P1 %X,%X hp%d ph%d  P2 %X,%X hp%d ph%d  %s' % (
            k, m[0x2AD], m[0x1D8D], m[0x1D8F], g(0x1AF1), g(0x1AF5), g(0x1D82), g(P1 + 12), g(P1 + 15), m[0x2B1], m[0x1EE04],
            g(P2 + 12), g(P2 + 15), m[0x1EEE1], m[0x1EED2], ' '.join(ob)))
        if k == 'a':
            alone = m[0x1D8D]
            # the player alone must really be in the arena, or the check proves nothing
            q = P1 if mickey else P2
            there = wide or st == 0x1B or cx <= g(q + 12) < cx + 256 and cy <= g(q + 15) < cy + 224
        # alone and idle she may lose and restart before the last dump: the fight having begun is enough
        if k == 'b': ok = 256 in ws if dead else (m[0x1D8D] or st == 0x1B) and ws[-1] == 256 and g(0x1AF1) == cx
    return tag, ('ok ' if ok and there and (not alone or wide) else 'BAD'), R


FIGHT = {0x01: 0x4C, 0x05: 0x5D, 0x08: 0x8C, 0x1C: 0x5D, 0x1D: 0x4C, 0x1F: 0x8C}


def again(st, out):
    """Same start as run() (deterministic), then the winning blow, away and back."""
    tag, v, R = run(st, out, False, False)
    if v == 'BAD': return tag, 'BAD start', R
    w, a, x, y, cx, cy = S[st]
    m = open(os.path.join(out, tag + '_b.wram.bin'), 'rb').read()
    slot = [b for n in range(1, 31) for b in [0x490 + 0x50 * n] if m[b] and m[b + 6] == FIGHT[st] and m[b + 7] == 0][0]
    m0 = open(os.path.join(out, tag + '_0.wram.bin'), 'rb').read()
    home = {0x01: (0xA40, 0x7D0), 0x05: (0x540, 0x90), 0x08: (0x1B0, 0x790)}.get(st, (0x50, 0x80))
    L = open(os.path.join(out, tag + '.txt')).read().split('\n')
    L = [l for l in L if l not in ('quit', '')]
    # hurt state ($00 = $80) with no hits left: the game's own defeat runs
    L += ['turbo on', 'poke %X FF' % (slot + 0x11), 'poke %X 80' % slot, 'until 1D8D == 00 2500', 'wait 120', 'dump %s_won' % tag]
    for k, (px, py) in enumerate((home, (x, y), home, (x, y))):
        L += ['poke 1AF1 %s0000%s' % (le(max(px - 0x80, 0)), le(cy))]
        L += ['poke %X %s00%s' % (p + 0x0C, le(px), le(py)) for p in (P1, P2)]
        L += ['wait 20', 'press right+p2:right 20', 'wait 200', 'dump %s_k%d' % (tag, k)]
    L += ['turbo off', 'wait 10', 'quit']
    sp = os.path.join(out, tag + '_again.txt')
    open(sp, 'w').write('\n'.join(L) + '\n')
    env = dict(os.environ, SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy', SNESRECOMP_DUMP_DIR=out,
               MQ_START_LEVEL='%d:%d:2p:0' % (w, a), MQ_CHEATS='3', MQ_COOP='1', MQ_COOP_SPLIT='1')
    boot(sp, env, out, tag + '_again')
    bad = False
    for k in ('won', 'k0', 'k1', 'k2', 'k3'):
        m = open(os.path.join(out, '%s_%s.wram.bin' % (tag, k)), 'rb').read()
        g = lambda p: m[p] | m[p + 1] << 8
        ob = ['%02X.%d' % (m[b + 6], m[b + 7]) for n in range(1, 31) for b in [0x490 + 0x50 * n]
              if m[b] and m[b + 6] in (0x74, 0x8C, 0x5D, 0x4C, 0xB5)]
        if m[0x1D8D] or (k != 'won' and ob): bad = True
        R.append('  %-3s st%02X lock %d/%d cam %X,%X P1 %X,%X ph%d P2 %X,%X ph%d  %s' % (k, m[0x2AD], m[0x1D8D], m[0x1D8F],
                 g(0x1AF1), g(0x1AF5), g(P1 + 12), g(P1 + 15), m[0x1EE04], g(P2 + 12), g(P2 + 15), m[0x1EED2], ' '.join(ob)))
    return tag, 'BAD' if bad else 'ok ', R


if __name__ == '__main__':
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    out = os.path.abspath(args[0]); os.makedirs(out, exist_ok=True)
    todo = [int(a, 16) for a in args[1:]] or (list(FIGHT) if '--again' in sys.argv else list(S))
    with cf.ThreadPoolExecutor(4) as ex:
        jobs = [ex.submit(again, s, out) if '--again' in sys.argv else
                ex.submit(run, s, out, '--dead' in sys.argv, '--shared' in sys.argv, '--mickey' in sys.argv) for s in todo]
        for f in jobs:
            try: t, v, r = f.result()
            except Exception as e: print('ERR', e); continue
            print(t, v); print('\n'.join(r))
