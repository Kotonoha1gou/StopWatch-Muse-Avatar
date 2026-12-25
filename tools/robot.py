# SPDX-License-Identifier: Apache-2.0
"""Build original 64x64 pixel poses for the StopWatch firmware. No external assets."""
from PIL import Image, ImageDraw

INK = "#17213c"
RIM = "#28365e"
NAVY = "#121b33"
SKY = "#386d8e"
AQUA = "#28b6bb"
MINT = "#68efdc"
FROST = "#c1ffef"
IVORY = "#fff4cc"
PEARL = "#fffdf6"
GOLD = "#ffba3d"
AMBER = "#eb6943"
BLUSH = "#ff819a"
PINK = "#ff548c"
LILAC = "#b198ff"


def frame(name):
    """Return a single RGBA frame. Phase 4 of spin shows the rear grille."""
    state, _, phase = name.rpartition("_f")
    i = int(phase) if state else 0
    turn = min(i, 8-i) if state == "spin" else 0
    happy = state == "happy"
    talking = state.startswith("speak_")
    listening = state == "listen"
    thinking = state == "think"
    trouble = state == "error"
    dark = name == "boot_closed"
    half = name in ("blink_half", "boot_half")
    closed = name in ("blink_closed", "boot_closed")
    lift = (0, -1, 1)[i % 3]
    if state == "spin":
        lift = (0, -1, -2, -2, -1, 0, 1, 1)[i]
    if happy:
        lift = (1, -2, 0)[i]
    if trouble:
        lift = (0, 2, 1, 2)[i]
    if closed:
        lift += 2
    canvas = Image.new("RGBA", (64, 64))
    d = ImageDraw.Draw(canvas)
    dx = (-1, 1, -1, 1)[i] if trouble else 0

    def rect(x0, y0, x1, y1, fill, radius=0):
        assert 0 <= x0+dx <= x1+dx < 64 and 0 <= y0+lift <= y1+lift < 64
        box = x0+dx, y0+lift, x1+dx, y1+lift
        if radius:
            d.rounded_rectangle(box, radius, fill)
        else:
            d.rectangle(box, fill)

    def point(x, y, pattern, colors):
        for v, row in enumerate(pattern):
            for u, c in enumerate(row):
                if c != ".":
                    rect(x+u, y+v, x+u, y+v, colors[c])

    def star(x, y, warm=True):
        point(x-3, y-3, ("...a...", "..aba..", "..aba..", "abbcbba",
                         "..aba..", "..aba..", "...a..."),
              {"a": AMBER if warm else AQUA, "b": GOLD if warm else MINT, "c": PEARL})

    def glove(x, y):
        rect(x-4, y-4, x+4, y+5, INK, 4)
        rect(x-3, y-3, x+3, y+3, AQUA, 3)
        rect(x-3, y-3, x+2, y+1, FROST, 2)
        rect(x-2, y-3, x, y-2, PEARL)

    # Twin magnet boots, body shell and battery window.
    for x in ((31,) if turn == 2 else (23+turn%2*2, 40-turn%2*2)):
        y = 54 + (x < 32 and i % 2)
        rect(x-6, y-5, x+6, y+5, INK, 4)
        rect(x-5, y-4, x+5, y+3, SKY, 3)
        rect(x-4, y-4, x+4, y+1, MINT, 2)
        rect(x-2, y-1, x+1, y, FROST)
    narrow = (0, 1, 3, 1, 0)[turn]
    rect(17+narrow, 35, 46-narrow, 55, INK, 7)
    rect(19+narrow, 37, 44-narrow, 53, AQUA, 5)
    rect(20+narrow, 39, 43-narrow, 51, FROST, 4)
    if turn in (0, 1):
        x = 31 + 6*turn
        rect(x-7, 43, x+7, 50, RIM, 3)
        for j in range(3):
            color = RIM if dark else BLUSH if trouble else (GOLD, MINT, FROST)[j]
            rect(x-5+j*4, 45, x-3+j*4, 48, color, 1)
    else:
        for y in (44, 47):
            rect(26, y, 37, y+1, SKY, 1)

    # Distinct 45-degree views rather than a rotated flat picture.
    hand_y = (47, 45, 48)[i % 3]
    hand_x = (12, 10, 12)[i % 3]
    if happy or state == "spin":
        hand_y = (40, 37, 39)[i % 3]
        hand_x = (6, 5, 6)[i % 3]
    if turn != 2:
        for side in (False, True):
            x = hand_x if not side else 63-hand_x
            y = hand_y
            if listening and side:
                x, y = (55, 57, 56)[i], (41, 38, 39)[i]
            if talking and side:
                y -= (3, 5, 2)[i]
            if trouble:
                y += 2
            shoulder = 20 if not side else 43
            rect(min(x, shoulder), min(y, 42)-1, max(x, shoulder), max(y, 42)+2, RIM, 2)
            glove(x, y)
    else:
        glove(31, 47)

    # Star beacon on an articulated stalk.
    ax = 32 + (0, 1, -1)[i % 3] + (3, 1, -2, -4, -3)[turn]
    rect(30, 8, 33, 14, INK, 1)
    rect(min(31, ax-1), 6, max(32, ax+1), 9, SKY, 1)
    star(ax, 6, not (thinking or dark))
    if happy:
        point(3, 6+i*2, (".aa.aa.", "aaaaaaa", "aaaaaaa", ".aaaaa.", "..aaa..", "...a..."), {"a": PINK})
        point(54, 9-i, (".aa.aa.", "aaaaaaa", "aaaaaaa", ".aaaaa.", "..aaa..", "...a..."), {"a": PINK})

    # Domed mint case. Look left/right by moving the face rather than the case.
    a = (8, 9, 13, 9, 8)[turn]
    b = 63-a
    if turn in (0, 4):
        for x in (7, 56):
            rect(x-4, 21, x+4, 34, INK, 4)
            rect(x-3, 23, x+3, 32, AMBER, 3)
            rect(x-2, 23, x+2, 29, GOLD, 2)
            rect(x-1, 23, x+1, 25, IVORY, 1)
    rect(a, 11, b, 41, INK, 11)
    rect(a+2, 13, b-2, 39, SKY, 9)
    rect(a+2, 13, b-2, 37, AQUA, 9)
    rect(a+3, 13, b-3, 35, FROST, 9)
    rect(a+9, 13, b-10, 15, PEARL, 1)
    rect(a+6, 15, a+10, 16, PEARL, 1)
    rect(a+10, 38, b-10, 39, MINT, 1)

    if turn in (0, 1, 2):
        l, r = ((13, 50), (23, 52), (41, 48))[turn]
        rect(l-1, 16, r+1, 37, AQUA, 7)
        rect(l, 17, r, 36, INK, 7)
        rect(l+1, 18, r-1, 34, NAVY, 6)
        rect(l+4, 18, min(r-2, l+13), 19, RIM, 1)
        if turn < 2:
            mid = 31+turn*8
            look = 2 if listening else (-2, 0, 2)[i] if thinking else 0
            eyes = (mid-9+turn*3, mid+10-turn*3)
            for x in eyes:
                x += look
                if trouble:
                    point(x-2, 23, ("aa.aa", "aaaaa", ".aaa.", "aaaaa", "aa.aa"), {"a": BLUSH})
                elif closed or half:
                    rect(x-3, 26 if closed else 24, x+3, 27, SKY if dark else MINT, 1)
                elif happy or state == "spin":
                    point(x-3, 23, ("..aaa..", ".aaaaa.", "aa...aa", "aa...aa"), {"a": MINT})
                else:
                    h = 23 if thinking else 21
                    rect(x-2, h, x+2, 28, AQUA, 2)
                    rect(x-2, h, x+2, 26, MINT, 2)
                    rect(x-1, h, x, h+2, PEARL)
                    if listening:
                        rect(x-2, 20, x+1, 20, IVORY)
                if not dark and not turn:
                    rect(x-3, 30, x+2, 31, BLUSH, 1)
            if not dark:
                if state == "speak_a" or happy:
                    rect(mid-3, 27, mid+3, 32, IVORY, 2)
                    rect(mid-2, 28, mid+2, 31, AMBER, 1)
                    rect(mid-1, 30, mid+1, 31, BLUSH, 1)
                elif state == "speak_i":
                    rect(mid-3, 28, mid+3, 30, IVORY, 1)
                elif state == "speak_u":
                    rect(mid-1, 28, mid+2, 31, IVORY, 1)
                    rect(mid, 29, mid+1, 30, AMBER)
                elif state == "speak_e":
                    rect(mid-3, 28, mid+3, 31, IVORY, 2)
                    rect(mid-2, 29, mid+2, 30, AMBER, 1)
                elif trouble or thinking:
                    rect(mid-2, 29, mid+2, 30, IVORY, 1)
                else:
                    point(mid-3, 28, ("aa....aa", ".aaaaaa.", "..aaaa.."), {"a": IVORY})
    else:
        x = 31 + (turn == 3)*5
        rect(x-10, 18, x+10, 33, MINT, 6)
        rect(x-9, 19, x+9, 32, FROST, 5)
        for y in (22, 25, 28):
            rect(x-6, y, x+6, y+1, SKY, 1)

    if turn in (1, 2, 3):
        x = (0, 15, 28, 15)[turn]
        rect(x-6, 20, x+6, 34, INK, 6)
        rect(x-4, 22, x+4, 32, AMBER, 4)
        rect(x-4, 22, x+4, 30, GOLD, 4)
        rect(x-2, 23, x+1, 25, IVORY, 2)
    if thinking:
        glove(34, 39)
        for k in range(i+1):
            rect(46+k*5, 7, 48+k*5, 9, LILAC, 1)
    if listening:
        for k in range(i+1):
            rect(53+k*3, 14-k*2, 54+k*3, 16-k*2, GOLD, 1)
    if state == "spin" and i > 4:
        return canvas.transpose(Image.Transpose.FLIP_LEFT_RIGHT)
    return canvas
