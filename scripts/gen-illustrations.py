"""Usage: python3 scripts/gen-illustrations.py ui/src/assets/illustrations

Isometric illustration set for sutra, matching designs/ (lime, ink, cool grays).

Everything is drawn on an isometric floor: a plane rect at height z maps to the screen through
one affine matrix, so rounded rects stay rounded. Slabs are extruded by stacking copies.
Lime is currentColor so <Illustration> (text-brand) themes it.
"""
import sys
from pathlib import Path

C, S = 0.8660254, 0.5
LIME = 'currentColor'
INK, INK_SIDE = '#18181B', '#000000'
TILE, TILE_SIDE = '#EEF0F3', '#D5D9DF'
WHITE, WHITE_SIDE = '#FFFFFF', '#DCDFE4'
BAR, BAR_DARK = '#D3D7DD', '#3F3F46'


class Scene:
    def __init__(self):
        self.out, self.pts = [], []

    def _m(self, z):
        return f'matrix({C} {S} {-C} {S} 0 {-z:g})'

    def _track(self, x, y, w, d, z):
        for u, v in ((x, y), (x + w, y), (x, y + d), (x + w, y + d)):
            self.pts.append(((u - v) * C, (u + v) * S - z))

    def rect(self, x, y, w, d, z, fill, r=0, extra=''):
        self._track(x, y, w, d, z)
        self.out.append(
            f'<rect x="{x:g}" y="{y:g}" width="{w:g}" height="{d:g}" rx="{r:g}" '
            f'fill="{fill}" transform="{self._m(z)}"{extra}/>'
        )

    def shadow(self, x, y, w, d, r):
        self.rect(x + 10, y + 10, w, d, 0, '#0B0B0F', r, ' opacity=".07"')

    def slab(self, x, y, w, d, z, h, top, side, r=24):
        steps = list(range(0, int(h), 2))
        if side == LIME:  # darken the lime sides once, as a group, so overlaps don't stack
            for k in steps:
                self.rect(x, y, w, d, z + k, LIME, r)
            self.out.append('<g opacity=".22">')
            for k in steps:
                self.rect(x, y, w, d, z + k, INK_SIDE, r)
            self.out.append('</g>')
        else:
            for k in steps:
                self.rect(x, y, w, d, z + k, side, r)
        self.rect(x, y, w, d, z + h, top, r)
        return z + h

    def card(self, x, y, w, d, z, kind, h=14):
        top, side, chip, bar = {
            'lime': (LIME, LIME, INK, INK),
            'ink': (INK, INK_SIDE, LIME, BAR_DARK),
            'white': (WHITE, WHITE_SIDE, LIME, BAR),
            'ghost': (TILE, TILE_SIDE, BAR, BAR),
        }[kind]
        t = self.slab(x, y, w, d, z, h, top, side, r=22)
        chip_d = min(d - 36, 52)
        self.rect(x + 18, y + (d - chip_d) / 2, chip_d, chip_d, t, chip, chip_d / 2)
        bx = x + 36 + chip_d
        self.rect(bx, y + d / 2 - 16, w - (bx - x) - 22, 12, t, bar, 6)
        self.rect(bx, y + d / 2 + 6, (w - (bx - x) - 22) * 0.55, 10, t, bar, 5)
        return t

    def line(self, pts, z, color=LIME, width=6, dash=''):
        """A path on the plane at height z (plane coords)."""
        for u, v in pts:
            self.pts.append(((u - v) * C, (u + v) * S - z))
        d = 'M' + ' L'.join(f'{u:g} {v:g}' for u, v in pts)
        da = f' stroke-dasharray="{dash}"' if dash else ''
        self.out.append(
            f'<path d="{d}" fill="none" stroke="{color}" stroke-width="{width}" '
            f'stroke-linecap="round" stroke-linejoin="round"{da} transform="{self._m(z)}"/>'
        )

    def poly(self, pts, z, fill):
        for u, v in pts:
            self.pts.append(((u - v) * C, (u + v) * S - z))
        d = 'M' + ' L'.join(f'{u:g} {v:g}' for u, v in pts) + 'Z'
        self.out.append(f'<path d="{d}" fill="{fill}" stroke="{fill}" stroke-width="6" stroke-linejoin="round" transform="{self._m(z)}"/>')

    def at(self, u, v, z):
        return (u - v) * C, (u + v) * S - z

    def badge(self, u, v, z, r=30, kind='asterisk'):
        """Screen-facing lime disc with an ink glyph, like the badge in designs/."""
        cx, cy = self.at(u, v, z)
        self.pts += [(cx - r, cy - r), (cx + r, cy + r + 8)]
        g = [f'<ellipse cx="{cx:g}" cy="{cy + r * 0.9:g}" rx="{r * 0.8:g}" ry="{r * 0.25:g}" fill="#0B0B0F" opacity=".08"/>',
             f'<circle cx="{cx:g}" cy="{cy:g}" r="{r}" fill="{LIME}"/>']
        k = r * 0.42
        if kind == 'asterisk':
            for a, b in ((0, 1), (C, S), (C, -S)):
                g.append(f'<line x1="{cx - a * k:g}" y1="{cy - b * k:g}" x2="{cx + a * k:g}" y2="{cy + b * k:g}" '
                         f'stroke="{INK}" stroke-width="{r * 0.16:g}" stroke-linecap="round"/>')
        elif kind == 'check':
            g.append(f'<path d="M{cx - k:g} {cy:g} L{cx - k * 0.25:g} {cy + k * 0.75:g} L{cx + k:g} {cy - k * 0.7:g}" '
                     f'fill="none" stroke="{INK}" stroke-width="{r * 0.16:g}" stroke-linecap="round" stroke-linejoin="round"/>')
        elif kind == 'clock':
            g.append(f'<path d="M{cx:g} {cy - k:g} L{cx:g} {cy:g} L{cx + k * 0.7:g} {cy + k * 0.4:g}" fill="none" '
                     f'stroke="{INK}" stroke-width="{r * 0.14:g}" stroke-linecap="round" stroke-linejoin="round"/>')
        elif kind == 'lock':
            g.append(f'<rect x="{cx - k:g}" y="{cy - k * 0.15:g}" width="{2 * k:g}" height="{k * 1.25:g}" rx="{k * 0.25:g}" fill="{INK}"/>')
            g.append(f'<path d="M{cx - k * 0.6:g} {cy - k * 0.15:g} V{cy - k * 0.6:g} A{k * 0.6:g} {k * 0.6:g} 0 0 1 {cx + k * 0.6:g} {cy - k * 0.6:g} V{cy - k * 0.15:g}" '
                     f'fill="none" stroke="{INK}" stroke-width="{r * 0.12:g}"/>')
        elif kind == 'plus':
            for a, b in ((1, 0), (0, 1)):
                g.append(f'<line x1="{cx - a * k:g}" y1="{cy - b * k:g}" x2="{cx + a * k:g}" y2="{cy + b * k:g}" '
                         f'stroke="{INK}" stroke-width="{r * 0.16:g}" stroke-linecap="round"/>')
        self.out += g

    def svg(self, pad=16):
        xs = [p[0] for p in self.pts]
        ys = [p[1] for p in self.pts]
        x0, y0 = min(xs) - pad, min(ys) - pad
        w, h = max(xs) - min(xs) + 2 * pad, max(ys) - min(ys) + 2 * pad
        return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{x0:.0f} {y0:.0f} {w:.0f} {h:.0f}" '
                f'fill="none">' + ''.join(self.out) + '</svg>\n')


def workflow():
    s = Scene()
    s.shadow(0, 0, 360, 420, 40)
    t = s.slab(0, 0, 360, 420, 0, 22, TILE, TILE_SIDE, 40)
    s.card(30, 30, 260, 98, t + 36, 'lime')
    s.card(70, 164, 260, 98, t + 22, 'ink')
    s.card(30, 298, 260, 98, t + 8, 'white')
    s.badge(330, 20, t + 120, 34, 'asterisk')
    return s


def empty():
    s = Scene()
    s.shadow(0, 0, 340, 340, 40)
    t = s.slab(0, 0, 340, 340, 0, 22, TILE, TILE_SIDE, 40)
    s.line([(40, 40), (300, 40), (300, 300), (40, 300), (40, 40)], t, BAR, 4, '14 12')
    s.card(80, 120, 200, 90, t + 40, 'ghost')
    s.badge(250, 80, t + 120, 30, 'plus')
    return s


def calendar():
    s = Scene()
    s.shadow(0, 0, 380, 380, 40)
    t = s.slab(0, 0, 380, 380, 0, 22, TILE, TILE_SIDE, 40)
    for i in range(4):
        for j in range(4):
            x, y = 28 + j * 84, 28 + i * 84
            if (i, j) == (1, 2):
                continue
            s.slab(x, y, 72, 72, t, 8, WHITE if (i + j) % 3 else '#F7F8FA', WHITE_SIDE, 16)
    s.slab(28 + 2 * 84, 28 + 84, 72, 72, t, 34, LIME, LIME, 16)
    s.badge(40, 330, t + 110, 34, 'clock')
    return s


def runs():
    s = Scene()
    s.shadow(0, 0, 340, 400, 40)
    t = s.slab(0, 0, 340, 400, 0, 22, TILE, TILE_SIDE, 40)
    for i, (h, kind) in enumerate([(70, INK), (110, INK), (54, INK), (150, LIME), (90, INK)]):
        x = 36 + i * 58
        side = LIME if kind == LIME else INK_SIDE
        s.slab(x, 150, 40, 40, t, h, kind, side, 20)
    s.card(30, 280, 280, 90, t + 6, 'white')
    s.badge(300, 40, t + 190, 30, 'check')
    return s


def connected():
    s = Scene()
    s.shadow(0, 0, 420, 300, 40)
    t = s.slab(0, 0, 420, 300, 0, 22, TILE, TILE_SIDE, 40)
    s.line([(160, 150), (260, 150)], t + 20, LIME, 10)
    s.card(24, 60, 150, 180, t + 8, 'ink', 20)
    s.card(246, 60, 150, 180, t + 8, 'white', 20)
    s.badge(210, 150, t + 90, 30, 'plus')
    return s


def vault():
    s = Scene()
    s.shadow(0, 0, 340, 340, 40)
    t = s.slab(0, 0, 340, 340, 0, 22, TILE, TILE_SIDE, 40)
    top = s.slab(60, 60, 220, 220, t, 80, INK, INK_SIDE, 36)
    s.rect(100, 100, 140, 140, top, '#27272A', 70)
    s.rect(140, 140, 60, 60, top, LIME, 30)
    s.badge(300, 30, top + 60, 32, 'lock')
    return s


def table():
    s = Scene()
    s.shadow(0, 0, 400, 340, 40)
    t = s.slab(0, 0, 400, 340, 0, 22, TILE, TILE_SIDE, 40)
    top = s.slab(30, 30, 340, 280, t, 14, WHITE, WHITE_SIDE, 26)
    s.rect(30, 30, 340, 56, top, INK, 26)
    s.rect(30, 60, 340, 26, top, INK, 0)
    for i in range(4):
        y = 106 + i * 50
        s.rect(54, y, 90, 14, top, LIME if i == 1 else BAR, 7)
        s.rect(170, y, 170, 14, top, BAR, 7)
    s.badge(360, 20, top + 100, 30, 'plus')
    return s


def sliders():
    s = Scene()
    s.shadow(0, 0, 360, 340, 40)
    t = s.slab(0, 0, 360, 340, 0, 22, TILE, TILE_SIDE, 40)
    for i, pos in enumerate([0.3, 0.7, 0.5]):
        y = 60 + i * 90
        s.rect(40, y, 280, 16, t, BAR, 8)
        s.rect(40, y, 280 * pos, 16, t, INK, 8)
        s.slab(40 + 280 * pos - 22, y - 14, 44, 44, t, 26, LIME if i == 1 else WHITE, LIME if i == 1 else WHITE_SIDE, 22)
    s.badge(320, 20, t + 140, 30, 'asterisk')
    return s


def mail():
    s = Scene()
    s.shadow(0, 0, 360, 300, 40)
    t = s.slab(0, 0, 360, 300, 0, 22, TILE, TILE_SIDE, 40)
    top = s.slab(50, 40, 260, 200, t + 30, 16, WHITE, WHITE_SIDE, 22)
    s.poly([(58, 48), (180, 150), (302, 48)], top, TILE)
    s.rect(160, 130, 40, 40, top, LIME, 20)
    s.badge(310, 30, top + 80, 30, 'check')
    return s


SCENES = {
    'iso-workflow': workflow, 'iso-empty': empty, 'iso-calendar': calendar, 'iso-runs': runs,
    'iso-connected': connected, 'iso-vault': vault, 'iso-table': table, 'iso-sliders': sliders,
    'iso-mail': mail,
}

if __name__ == '__main__':
    out = Path(sys.argv[1])
    for name, fn in SCENES.items():
        (out / f'{name}.svg').write_text(fn().svg())
        print(name)
