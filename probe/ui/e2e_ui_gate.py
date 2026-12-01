r"""E2E: gate G5 (native 2D pipeline from a hook after the HUD). Builds nothing; run probe\ui\build.bat first.
Installs SACoopUiGate.asi, waits for the gate's log, screenshots the game window before (baseline) and after the UI is
drawn, pixel-checks the rects/text/sprite regions and writes tools/e2e/out/ui_gate.txt (deterministic lines only).
Usage: py -3.12 probe/ui/e2e_ui_gate.py   (hands off; ~3 min)"""
import os, re, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools", "e2e"))
import game, gamelock  # noqa: E402

LOG = os.path.join(tempfile.gettempdir(), "SACoopUiGate.log")
OUT = os.path.join(ROOT, "tools", "e2e", "out", "ui_gate.txt")
SHOT = os.path.join(ROOT, "tools", "e2e", "out", "ui_gate.png")
BASE = os.path.join(ROOT, "tools", "e2e", "out", "ui_gate_base.png")
ASI = os.path.join(HERE, "bin", "SACoopUiGate.asi")


def near(p, c, tol=40): return all(abs(a - b) <= tol for a, b in zip(p[:3], c))


def count(img, x0, y0, x1, y1, pred):
    n = 0
    for y in range(int(y0), int(y1)):
        for x in range(int(x0), int(x1)):
            if pred(img.getpixel((x, y))): n += 1
    return n


def diff(img, base, x0, y0, x1, y1):
    n = 0
    for y in range(int(y0), int(y1), 2):
        for x in range(int(x0), int(x1), 2):
            if sum(abs(a - b) for a, b in zip(img.getpixel((x, y))[:3], base.getpixel((x, y))[:3])) > 60: n += 1
    return n


def run():
    if os.path.exists(LOG): os.remove(LOG)
    before = game.crashes()
    with game.install({"SACoopUiGate.asi": ASI}):
        g = game.launch()
        try:
            game.to_gameplay(g)
            g.wait_log(r"UI_BASELINE", LOG, timeout=300)
            g.screenshot(BASE)
            g.wait_log(r"UI_DRAWING", LOG, timeout=120)
            img = g.screenshot(SHOT)
        finally:
            g.kill()
    text = open(LOG, encoding="utf-8", errors="replace").read()
    return text, img, game.crashes_since(before)


def main():
    from PIL import Image
    with gamelock.hold("UINative"):
        text, img, crashes = run()
    base = Image.open(BASE).convert("RGB"); img = img.convert("RGB")
    m = re.search(r"UI virtual screen (\d+) x (\d+)", text)
    vw, vh = (int(m.group(1)), int(m.group(2))) if m else (1920, 1080)
    cw, ch = img.size
    sx, sy = cw / vw, ch / vh
    X = lambda f: f * vw * sx; Y = lambda f: f * vh * sy  # noqa: E731
    lines = [f"client {cw}x{ch} virtual {vw}x{vh} scale {sx:.3f}x{sy:.3f}", f"crash_dumps={len(crashes)}"]
    res = {}
    res["hook after HUD (Render2dStuff) draws"] = "UI_DRAWING" in text and "EXCEPTION" not in text
    res["solid rect (magenta centre)"] = near(img.getpixel((int(X(.65)), int(Y(.23)))), (255, 0, 255))
    res["solid rect (alpha-blended red)"] = (lambda p: p[0] > p[1] + 40 and p[0] > p[2] + 40)(img.getpixel((int(X(.65)), int(Y(.33)))))
    res["outlined rect (cyan edge)"] = near(img.getpixel((int(X(.80)), int(Y(.20) + 1.5 * sy * vh / 1080))), (0, 255, 255))
    res["outlined rect (interior empty)"] = not near(img.getpixel((int(X(.80)), int(Y(.23)))), (0, 255, 255))
    yel = lambda p: near(p, (255, 220, 80), 30)  # noqa: E731
    res["Latin text drawn (white pixels)"] = count(img, X(.05), Y(.16), X(.40), Y(.195), lambda p: min(p[:3]) > 230) > 150
    cy = {s: count(img, X(.05), Y(y), X(.40), Y(y) + 50 * sy, yel) for s, y in ((1, .21), (0, .26), (2, .31), (3, .36))}
    # styles 0/1 (gothic, subtitles) have no Cyrillic glyphs with the game in English (only ", CJ" is drawn); the
    # Renderer falls back to style 2 for them, so the menu font must draw the whole line
    res["Cyrillic text drawn in the menu font (style 2, the fallback)"] = cy[2] > 4 * max(cy[1], 1)
    res["menu-font text drawn"] = diff(img, base, X(.05), Y(.56), X(.30), Y(.60)) > 100
    res["layering: later rect covers earlier text"] = near(img.getpixel((int(X(.33)), int(Y(.43)))), (255, 0, 0))
    # the name built by the game for weapon type 22 must be the same texture as "colt45icon" (a missing texture is a
    # white square): compare the icon's opaque pixels (black/white in colt45icon; the scene shows through the rest)
    sz = 96 * vh / 1080 * sy
    a = img.crop((int(X(.60)), int(Y(.40)), int(X(.60) + sz), int(Y(.40) + sz)))
    b = img.crop((int(X(.75)), int(Y(.40)), int(X(.75) + sz), int(Y(.40) + sz)))
    mask = [(x, y) for y in range(0, b.height, 2) for x in range(0, b.width, 2) if min(b.getpixel((x, y))) > 230 or max(b.getpixel((x, y))) < 30]
    bad = sum(sum(abs(i - j) for i, j in zip(a.getpixel(q), b.getpixel(q))) > 60 for q in mask)
    res["game texture quad (weapon-type-derived name = colt45icon)"] = len(mask) > 300 and bad < len(mask) // 20
    res["game texture quad (colt45icon)"] = diff(img, base, X(.75), Y(.40), X(.75) + 96 * sx, Y(.40) + 96 * sy) > 200
    # info only: Cyrillic glyph pixels per style, measured extent of the 10-W calibration lines (px)
    def extent(x0, y0, x1, y1):
        xs = [x for y in range(int(y0), int(y1), 2) for x in range(int(x0), int(x1)) if min(img.getpixel((x, y))[:3]) > 200]
        return (max(xs) - min(xs)) if xs else 0
    info = [f"info cyrillic pixels style1={cy[1]} style0={cy[0]} style2={cy[2]} style3={cy[3]}",
            f"info W10 extent @34px-line {extent(X(.05), Y(.51), X(.24), Y(.55)):.0f}px @68px-line {extent(X(.25), Y(.50), X(.52), Y(.56)):.0f}px"]
    res["no crash"] = not crashes
    for k, v in res.items(): lines.append(("PASS " if v else "FAIL ") + k)
    keep = re.compile(r"UI (virtual|weapon|width)|EXCEPTION|failed|hooked")
    # widths/virtual size are deterministic; icon name too
    lines += [l for l in text.splitlines() if keep.search(l)]
    lines += info
    lines.append(f"screenshot {SHOT}")
    lines.append("RESULT " + ("PASS" if all(res.values()) else "FAIL"))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w").write("\n".join(lines) + "\n")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
