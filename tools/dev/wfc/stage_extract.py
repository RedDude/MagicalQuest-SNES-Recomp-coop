"""Extract a stage's background layer from a headless dump (WRAM/VRAM/CGRAM).

Level data in WRAM (see docs/COOP_RE_NOTES.md, "BG streaming"):
  layer record  $1AB6 + n*$156   (+$4F on, +$2E tilemap base, +$02 of tracker 0 = block-table index)
  block table   $7F:FC00, $20 bytes a block row (16 blocks a row), word = $7F address of the block
  block         256x256 px = 16x16 metatiles, $20 bytes a metatile row
  metatile      word [$7F:block+off] | $8000 -> 4 tilemap words in ROM bank $0B (TL, TR, BL, BR)

Usage as a module: load_stage(rom, dumpprefix, layer) -> Stage
"""
import json
import numpy as np

BLOCKS = 0x1FC00


def ra(bank, addr):
    return (bank & 0x7F) * 0x8000 + (addr - 0x8000)


class Stage:
    pass


def _bgr555(c):
    return ((c & 31) << 3, (c >> 5 & 31) << 3, (c >> 10 & 31) << 3)


def load_stage(rom, prefix, layer=0):
    w = open(prefix + '.wram.bin', 'rb').read()
    vram = open(prefix + '.vram.bin', 'rb').read()
    cg = open(prefix + '.cgram.bin', 'rb').read()
    regs = json.load(open(prefix + '.regs.json'))

    def w16(a):
        return w[a] | w[a + 1] << 8

    rec = 0x1AB6 + layer * 0x156
    tbl_idx = w16(rec + 2)                 # any tracker's block index tells which table half
    tbl_base = BLOCKS + (tbl_idx & ~0x1FF)  # $FC00 for BG1, $FE00 for BG2 in every dump seen

    # Origin: the left tracker (+$00) sits 2 columns left of the layer camera,
    # the top tracker (+$14) on the camera row; their block index minus the
    # camera's block gives the table cell of the layer's (0,0). Block value 0
    # is a real address ($7F:0000), so the table can't be bbox'd by zeros.
    camx, camy = w16(rec + 0x3B), w16(rec + 0x3F)
    li, ti = w16(rec + 0x02) & 0x1FF, w16(rec + 0x16) & 0x1FF
    c0 = (li & 0x1F) // 2 - (camx - 16) // 256
    r0 = (ti >> 5) - (camy - 16) // 256
    if layer == 0:
        bw = (w16(0x1D82) + 256 + 255) // 256
        bh = (w16(0x1D84) + 224 + 255) // 256
    else:  # parallax layer: as far as the table holds non-zero blocks
        used = [(r, c) for r in range(r0, 16) for c in range(c0, 16) if w16(tbl_base + r * 0x20 + c * 2)]
        bh = max(r for r, _ in used) - r0 + 1 if used else 1
        bw = max(c for _, c in used) - c0 + 1 if used else 1
    rows, cols = range(r0, r0 + bh), range(c0, c0 + bw)
    s_origin = (r0, c0)

    H, W = len(rows) * 16, len(cols) * 16
    meta = np.zeros((H, W), np.uint16)
    for bi, r in enumerate(rows):
        for bj, c in enumerate(cols):
            blk = w16(tbl_base + r * 0x20 + c * 2)
            if blk & 0x8000:  # $01:C23A: negative entry -> block 0
                blk = 0
            for y in range(16):
                for x in range(16):
                    meta[bi * 16 + y, bj * 16 + x] = w16(0x10000 + blk + y * 0x20 + x * 2)

    # graphics
    nba = regs['bg_tile_adr']
    chr_base = ((nba >> (4 * layer)) & 0xF) * 0x1000   # VRAM word address
    pal = [_bgr555(cg[i * 2] | cg[i * 2 + 1] << 8) for i in range(256)]

    tile_cache = {}

    def tile8(word):
        if word in tile_cache:
            return tile_cache[word]
        t = word & 0x3FF; p = (word >> 10) & 7
        a = ((chr_base + t * 16) & 0x7FFF) * 2
        img = np.zeros((8, 8, 4), np.uint8)
        for y in range(8):
            b0, b1, b2, b3 = vram[a + y * 2], vram[a + y * 2 + 1], vram[a + 16 + y * 2], vram[a + 17 + y * 2]
            for x in range(8):
                s = 7 - x
                ci = (b0 >> s & 1) | (b1 >> s & 1) << 1 | (b2 >> s & 1) << 2 | (b3 >> s & 1) << 3
                if ci:
                    img[y, x, :3] = pal[p * 16 + ci]; img[y, x, 3] = 255
        if word & 0x4000: img = img[:, ::-1]
        if word & 0x8000: img = img[::-1]
        tile_cache[word] = img
        return img

    meta_cache = {}
    meta_bank = w[rec + 0x4C]  # long pointer [$4A] in the layer's DP ($01:C24F): $0B or $0E

    def metatile(mid):
        if mid in meta_cache:
            return meta_cache[mid]
        a = mid | 0x8000
        o = ra(meta_bank, a)
        words = [rom[o + i * 2] | rom[o + i * 2 + 1] << 8 for i in range(4)]
        img = np.zeros((16, 16, 4), np.uint8)
        img[:8, :8] = tile8(words[0]); img[:8, 8:] = tile8(words[1])
        img[8:, :8] = tile8(words[2]); img[8:, 8:] = tile8(words[3])
        meta_cache[mid] = img
        return img

    if layer == 0:  # the visible area only (blocks round it up to 256 px)
        meta = meta[:(w16(0x1D84) + 224) // 16, :(w16(0x1D82) + 256) // 16]
    s = Stage()
    s.meta, s.metatile, s.layer = meta, metatile, layer
    s.backdrop = pal[0]
    return s


def render(meta, metatile, backdrop=(0, 0, 0), mask=None, tint=None):
    H, W = meta.shape
    out = np.zeros((H * 16, W * 16, 3), np.uint8); out[:] = backdrop
    for y in range(H):
        for x in range(W):
            if meta[y, x] == 0xFFFF:
                out[y*16:y*16+16, x*16:x*16+16] = (255, 0, 255)
                continue
            m = metatile(int(meta[y, x]))
            a = m[..., 3:4] / 255.0
            cell = out[y*16:y*16+16, x*16:x*16+16]
            cell[:] = (cell * (1 - a) + m[..., :3] * a).astype(np.uint8)
            if mask is not None and tint is not None and mask[y, x]:
                cell[:] = (cell * 0.75 + np.array(tint) * 0.25).astype(np.uint8)
    return out
