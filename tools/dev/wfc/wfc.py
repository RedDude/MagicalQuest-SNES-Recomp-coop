"""Wave Function Collapse experiment: grow a stage past its rectangle.

The stage's own metatile grid (stage_extract.py) is the sample. Overlapping
model: every NxN window of the stage is a pattern (weighted by how often it
occurs); the output is the stage plus a margin of unknown cells around it,
the stage's cells are fixed and WFC fills the margin so that every NxN window
of the result also occurs somewhere in the stage. If N fails to resolve
(contradiction on every try) it falls back to N-1.

  python wfc.py ROM DUMPPREFIX OUTDIR [--layer 0] [--margin 8] [--vmargin 0]
                [--n 3] [--seed 1] [--tries 10]

Writes OUTDIR/<name>_original.png, _wfc.png, _wfc_marked.png (generated
cells tinted) and _wfc.tmx (+ _tiles.png tileset; layers "stage" = full
result, "generated" = margin cells only).
"""
import argparse, os, sys, time
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stage_extract import load_stage, render

UNK = 0xFFFF
BORDER = 0xFFFE  # fixed cells above/below the stage, so its top/bottom rows are learned as edges
DIRS = [(0, -1), (1, 0), (0, 1), (-1, 0)]  # (dx, dy): up, right, down, left
OPP = [2, 3, 0, 1]
POP8 = np.array([bin(i).count('1') for i in range(256)], np.uint8)


def popcount(bits):  # bits: [..., words] uint64
    return POP8[bits.view(np.uint8)].reshape(bits.shape[:-1] + (-1,)).sum(-1, dtype=np.int32)


def extract_patterns(sample, N):
    H, W = sample.shape
    wins = {}
    for y in range(H - N + 1):
        for x in range(W - N + 1):
            k = sample[y:y + N, x:x + N].tobytes()
            wins[k] = wins.get(k, 0) + 1
    pats = np.array([np.frombuffer(k, np.uint16).reshape(N, N) for k in wins])
    weights = np.array(list(wins.values()), np.float64)
    return pats, weights


def build_keys(pats, N):
    """Overlapping model: q may sit at p's neighbour in direction d iff the part
    of p seen from that side equals the part of q seen from the other side.
    keys[d][0][p] = id of p's overlap facing d, keys[d][1][q] = id of q's overlap
    facing back; same id = compatible. Propagation then only needs to mark the
    ids present in a cell and look them up, O(P) a step."""
    P = len(pats); keys = []
    for d, (dx, dy) in enumerate(DIRS):
        ys = slice(max(0, dy), N + min(0, dy)); xs = slice(max(0, dx), N + min(0, dx))
        yq = slice(max(0, -dy), N + min(0, -dy)); xq = slice(max(0, -dx), N + min(0, -dx))
        a = pats[:, ys, xs].reshape(P, -1); b = pats[:, yq, xq].reshape(P, -1)
        ids = {}
        ka = np.array([ids.setdefault(r.tobytes(), len(ids)) for r in a])
        kb = np.array([ids.setdefault(r.tobytes(), len(ids)) for r in b])
        keys.append((ka, kb, len(ids)))
    return keys


def _pack(boolrow, words):
    padded = np.zeros(words * 64, bool); padded[:len(boolrow)] = boolrow
    return np.packbits(padded, bitorder='little').view(np.uint64)


def bits_to_idx(bits, P):
    b = np.unpackbits(bits.view(np.uint8), bitorder='little')[:P]
    return np.nonzero(b)[0]


class Solver:
    """grid: HxW uint16, UNK = cells to fill. Windows touching an unknown cell
    are solved; their fixed cells restrict them. Each such window has its own
    relax level: it accepts patterns that disagree with up to `relax` fixed
    cells more than the best-fitting pattern (the stage edge may have no exact
    continuation anywhere in the sample)."""

    def __init__(self, grid, pats, weights, keys, N):
        self.grid, self.pats, self.weights, self.keys, self.N = grid, pats, weights, keys, N
        H, W = grid.shape; P = self.P = len(pats)
        PH, PW = H - N + 1, W - N + 1
        unk = grid == UNK
        touch = np.zeros((PH, PW), bool)
        for dy in range(N):
            for dx in range(N):
                touch |= unk[dy:dy + PH, dx:dx + PW]
        self.pos = pos = np.argwhere(touch)
        pid = -np.ones((PH, PW), np.int64); pid[pos[:, 0], pos[:, 1]] = np.arange(len(pos))
        self.nb = np.full((len(pos), 4), -1, np.int64)
        for d, (dx, dy) in enumerate(DIRS):
            yy, xx = pos[:, 0] + dy, pos[:, 1] + dx
            inb = (yy >= 0) & (yy < PH) & (xx >= 0) & (xx < PW)
            self.nb[inb, d] = pid[yy[inb], xx[inb]]
        flat = pats.reshape(P, -1)
        self.score = [None] * len(pos)   # None = no fixed cell in the window
        self.exact = np.ones(len(pos), bool)
        for i, (y, x) in enumerate(pos):
            win = grid[y:y + N, x:x + N].reshape(-1); m = win != UNK
            if m.any():
                sc = (flat[:, m] == win[m]).sum(1).astype(np.int16)
                self.score[i] = (sc, sc.max())
                self.exact[i] = sc.max() == m.sum()
        self.fixed = np.array([sc is not None for sc in self.score])
        self.pid = pid

    def run(self, relax, rng):
        P, pos, nb, keys = self.P, self.pos, self.nb, self.keys
        wave = np.ones((len(pos), P), bool)
        for i, sc in enumerate(self.score):
            if sc is not None:
                wave[i] = sc[0] >= sc[1] - relax[i]
        cnt = wave.sum(1)
        queued = np.zeros(len(pos), bool)
        fail = [None]

        def propagate(stack):
            queued[stack] = True
            while stack:
                i = stack.pop(); queued[i] = False
                if cnt[i] == P:
                    continue  # unconstrained: restricts nothing
                idx = np.nonzero(wave[i])[0]
                for d in range(4):
                    j = nb[i, d]
                    if j < 0:
                        continue
                    ka, kb, nk = keys[d]
                    mark = np.zeros(nk, bool); mark[ka[idx]] = True
                    new = wave[j] & mark[kb]
                    c = int(new.sum())
                    if c != cnt[j]:
                        if c == 0:
                            fail[0] = j; return False
                        wave[j] = new; cnt[j] = c
                        if not queued[j]:
                            queued[j] = True; stack.append(j)
            return True

        if not propagate(list(np.nonzero(self.fixed)[0])):
            return None, 'init', fail[0]
        while True:
            open_ = cnt > 1
            if not open_.any():
                break
            c = np.where(open_, cnt + rng.random(len(cnt)) * 0.5, np.inf)
            i = int(np.argmin(c))
            idx = np.nonzero(wave[i])[0]
            w = self.weights[idx]; p = idx[rng.choice(len(idx), p=w / w.sum())]
            wave[i] = False; wave[i, p] = True; cnt[i] = 1
            if not propagate([i]):
                return None, 'step', fail[0]
        wave_idx = wave.argmax(1)
        out = self.grid.copy(); N = self.N
        for i, (y, x) in enumerate(pos):
            p = wave_idx[i]
            win = out[y:y + N, x:x + N]
            m = win == UNK
            win[m] = self.pats[p][m]
        return out, None, None

    def bump(self, j, r=1):
        """Loosen the fixed windows around window j (where propagation died)."""
        y, x = self.pos[j]
        ids = []
        for dy in range(-r, r + 1):
            for dx in range(-r, r + 1):
                yy, xx = y + dy, x + dx
                if 0 <= yy < self.pid.shape[0] and 0 <= xx < self.pid.shape[1]:
                    k = self.pid[yy, xx]
                    if k >= 0 and self.fixed[k]:
                        ids.append(k)
        return ids


def write_tmx(path, layers, tiles_png, tile_ids, W, H):
    gid = {t: i + 1 for i, t in enumerate(tile_ids)}
    cols = 16
    rows = (len(tile_ids) + cols - 1) // cols
    with open(path, 'w') as f:
        f.write('<?xml version="1.0" encoding="UTF-8"?>\n')
        f.write(f'<map version="1.10" orientation="orthogonal" renderorder="right-down" width="{W}" height="{H}" tilewidth="16" tileheight="16" infinite="0" nextlayerid="{len(layers)+1}" nextobjectid="1">\n')
        f.write(f' <tileset firstgid="1" name="metatiles" tilewidth="16" tileheight="16" tilecount="{len(tile_ids)}" columns="{cols}">\n')
        f.write(f'  <image source="{os.path.basename(tiles_png)}" width="{cols*16}" height="{rows*16}"/>\n')
        for i, t in enumerate(tile_ids):
            f.write(f'  <tile id="{i}"><properties><property name="metatile" value="0x{t:04X}"/></properties></tile>\n')
        f.write(' </tileset>\n')
        for li, (name, grid) in enumerate(layers):
            f.write(f' <layer id="{li+1}" name="{name}" width="{W}" height="{H}">\n  <data encoding="csv">\n')
            lines = [','.join(str(gid.get(int(v), 0)) for v in row) for row in grid]
            f.write(',\n'.join(lines) + '\n  </data>\n </layer>\n')
        f.write('</map>\n')


def solve_region(grid, sample, a, rng, max_runs=400):
    for N in range(a.n, 1, -1):
        pats, weights = extract_patterns(sample, N)
        keep = ~np.any((pats >= a.ban_from) & (pats < BORDER), axis=(1, 2))
        pats, weights = pats[keep], weights[keep]
        print(f'  N={N}: {len(pats)} patterns', flush=True)
        sv = Solver(grid, pats, weights, build_keys(pats, N), N)
        relax = np.zeros(len(sv.pos), np.int16)
        print(f'  {int(sv.fixed.sum())} seam windows, {int((~sv.exact & sv.fixed).sum())} with no exact match', flush=True)
        for it in range(max_runs):
            result, why, j = sv.run(relax, rng)
            if result is not None:
                print(f'  solved: N={N} after {it+1} runs; relaxed windows {int((relax>0).sum())}, max {int(relax.max())}', flush=True)
                return result
            if why == 'init':
                ids = sv.bump(j) or [j]
                relax[ids] = np.minimum(relax[ids] + 1, N * N)
            # 'step': a random choice dead-ended; just try again
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('rom'); ap.add_argument('dump'); ap.add_argument('out')
    ap.add_argument('--layer', type=int, default=0)
    ap.add_argument('--margin', type=int, default=8, help='metatiles added left and right')
    ap.add_argument('--vmargin', type=int, default=0, help='metatiles added top and bottom')
    ap.add_argument('--n', type=int, default=3)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--tries', type=int, default=10)
    ap.add_argument('--local', type=int, default=48,
                    help='each side learns only from this many stage columns next to it (0 = whole stage)')
    ap.add_argument('--ban-from', type=lambda x: int(x, 0), default=0x7F00,
                    help='metatiles >= this are interactive (blocks, fruit, chests): never generated')
    a = ap.parse_args()

    rom = open(a.rom, 'rb').read()
    st = load_stage(rom, a.dump, a.layer)
    stage = st.meta
    H, W = stage.shape
    m, v = a.margin, a.vmargin
    b = 0 if v else a.n - 1          # border rows (only when not growing vertically)
    sample = np.full((H + 2 * b, W), BORDER, np.uint16); sample[b:b + H] = stage
    grid = np.full((H + 2 * b + 2 * v, W + 2 * m), UNK, np.uint16)
    grid[:b] = BORDER; grid[grid.shape[0] - b:] = BORDER
    grid[b + v:b + v + H, m:m + W] = stage
    name = os.path.basename(a.dump) + f'_bg{a.layer}'
    os.makedirs(a.out, exist_ok=True)
    Image.fromarray(render(stage, st.metatile, st.backdrop)).save(os.path.join(a.out, name + '_original.png'))

    rng = np.random.default_rng(a.seed)
    if v or a.local <= 0:
        result = solve_region(grid, sample, a, rng)
    else:
        # each side learns from the stage columns next to it, so the margin
        # continues the local scenery (whole stage as fallback)
        result = grid.copy(); K = min(a.local, W)
        for side, sub_s, cols in (('left', sample[:, :K], slice(0, m + K)),
                                  ('right', sample[:, W - K:], slice(m + W - K, 2 * m + W))):
            print(f'{side}: learning from {K} columns', flush=True)
            r = solve_region(grid[:, cols], sub_s, a, rng, max_runs=150)
            if r is None:
                print(f'{side}: local rules failed, using the whole stage', flush=True)
                r = solve_region(grid[:, cols], sample, a, rng)
            if r is None:
                sys.exit('WFC failed')
            result[:, cols] = r

    gen = grid == UNK
    if b:
        result, gen = result[b:-b], gen[b:-b]
    Image.fromarray(render(result, st.metatile, st.backdrop)).save(os.path.join(a.out, name + '_wfc.png'))
    Image.fromarray(render(result, st.metatile, st.backdrop, gen, (255, 60, 60))).save(os.path.join(a.out, name + '_wfc_marked.png'))

    ids = sorted(set(int(x) for x in np.unique(result)))
    cols = 16; rows = (len(ids) + cols - 1) // cols
    ts = np.zeros((rows * 16, cols * 16, 4), np.uint8)
    for i, t in enumerate(ids):
        mt = st.metatile(t).copy()
        bg = np.array(st.backdrop + (255,), np.uint8)
        a_ = mt[..., 3:4] == 0
        mt = np.where(a_, bg, mt)  # opaque tileset, backdrop under transparent pixels
        ts[(i // cols) * 16:(i // cols) * 16 + 16, (i % cols) * 16:(i % cols) * 16 + 16] = mt
    tpng = os.path.join(a.out, name + '_tiles.png')
    Image.fromarray(ts).save(tpng)
    write_tmx(os.path.join(a.out, name + '_wfc.tmx'),
              [('stage', result), ('generated', np.where(gen, result, UNK))],
              tpng, ids, result.shape[1], result.shape[0])
    print('wrote', os.path.join(a.out, name + '_*'))


if __name__ == '__main__':
    main()
