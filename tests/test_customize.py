#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Local synthetic examples only. No board, source artwork or network required."""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

from PIL import Image, ImageDraw
from PIL.PngImagePlugin import PngInfo

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/"tools"))
import customize as c

NAMES = """idle_f0 idle_f1 idle_f2 blink_half blink_closed boot_closed boot_half boot_open
listen_f0 listen_f1 listen_f2 think_f0 think_f1 think_f2
speak_a_f0 speak_a_f1 speak_a_f2 speak_i_f0 speak_i_f1 speak_i_f2
speak_u_f0 speak_u_f1 speak_u_f2 speak_e_f0 speak_e_f1 speak_e_f2
error_f0 error_f1 error_f2 error_f3 happy_f0 happy_f1 happy_f2
spin_f0 spin_f1 spin_f2 spin_f3 spin_f4 spin_f5 spin_f6 spin_f7""".split()


class TestCustomize(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.out = self.root/"build"
        self.image = self.root/"input.png"
        self.frames = self.root/"poses"
        self.frames.mkdir()
        self.base = Image.new("RGBA",(150,75))
        draw = ImageDraw.Draw(self.base)
        draw.rectangle((0,0,149,74), fill="#146faa")
        draw.rectangle((22,12,54,42), fill=(0,0,0,0))
        draw.ellipse((70,34,120,62), fill="#44ff99")
        metadata = PngInfo()
        metadata.add_text("Comment", "never-export-this-synthetic-metadata")
        self.base.save(self.image, pnginfo=metadata)

    def run_tool(self, *args, ok=True):
        cmd = [sys.executable,"-B",str(ROOT/"tools"/"customize.py"),*map(str,args)]
        result = subprocess.run(cmd,cwd=self.root,text=True,capture_output=True)
        if ok:
            self.assertEqual(result.returncode,0,result.stderr)
        else:
            self.assertNotEqual(result.returncode,0)
            self.assertNotIn("Traceback",result.stderr)
        return result.stdout

    def test_names_and_safe_example(self):
        self.assertEqual(self.run_tool("--list-frames").splitlines(),[p+".png" for p in NAMES])
        self.run_tool("--out",self.out)
        text = (self.out/c.SPRITES).read_text()
        self.assertIn("#define CUSTOM_PORTRAIT 1",text)
        self.assertEqual(re.findall(r"SAK_FR_(\w+),",text),[p.upper() for p in NAMES])
        self.assertEqual((self.out/c.BADGES).read_text(),c.badges(c.sample(),"https://example.org/"))
        self.assertEqual((self.out/".gitignore").read_text(),"*\n")
        self.run_tool("--avatar",self.image,"--out",self.out,ok=False)
        self.assertEqual((self.out/c.SPRITES).read_text(),text)

    def test_default_robot(self):
        frames = {pose: c.pose_image(None, pose) for pose in NAMES}
        for pose, im in frames.items():
            self.assertEqual(im.size, (64,64))
            pal, pix = c.indexed(im)
            self.assertLessEqual(max(pix), len(pal))
            self.assertLessEqual(len(pal), 112)
            self.assertEqual(c.rgb565(255,84,140) in pal, pose.startswith("happy_"))
        raw = {pose: im.tobytes() for pose, im in frames.items()}
        self.assertEqual(len({raw[pose] for pose in c.group("spin",8)}), 8)
        self.assertEqual(len({raw[f"speak_{v}_f0"] for v in "aiue"}), 4)
        self.assertEqual(len({raw[p] for p in ("idle_f0","blink_half","blink_closed")}), 3)
        self.assertNotEqual(raw["idle_f0"], raw["listen_f0"])
        self.assertEqual(frames["idle_f0"].getpixel((31,30))[:3], (255,244,204))
        # No user image means the badge and sprite have the same default art.
        self.assertEqual(raw["idle_f0"], c.sample().tobytes())
        # An explicit custom image must never silently revert to the robot.
        self.assertNotEqual(c.sprites(self.base, None), c.sprites(None, None))

    def test_masks_movement_hearts_and_palette(self):
        heart = c.rgb565(255,84,140)
        poses = {}
        for pose in c.POSES:
            im = c.pose_image(self.base,pose)
            pal, pix = c.indexed(im)
            self.assertEqual(len(pix),4096)
            self.assertTrue(0 < len(pal) <= 112 and max(pix) <= len(pal))
            self.assertEqual(heart in pal,pose.startswith("happy_"))
            self.assertFalse(pix[0])
            poses[pose] = (pal,bytes(pix))
        self.assertEqual(len({poses[p] for p in c.group("spin",8)}),8)
        self.assertNotEqual(poses["speak_a_f0"],poses["speak_u_f0"])
        self.assertEqual(poses["idle_f0"][1][28*64+18],0)
        self.assertNotEqual(poses["idle_f0"][1][28*64+42],0)
        gradient = Image.frombytes("RGB",(64,64),bytes(k*11%256 for k in range(64*64*3)))
        palette,pixels = c.indexed(gradient.convert("RGBA"))
        self.assertLessEqual(len(palette),112)
        self.assertTrue(0 not in pixels and 1 <= max(pixels) <= 112)
        for pose in c.POSES:
            l,t,r,b = c.pose_image(self.base,pose).getbbox()
            self.assertTrue(0 < min(l,t) and max(r,b)<64)
        self.assertEqual(c.fit(self.base,54).size,(54,27))

    def test_individual_overrides(self):
        art = Image.new("RGB",(64,64),"#f89022")
        art.save(self.frames/"idle_f0.png")
        partial = c.sprites(self.base,self.frames)
        self.assertIn("sak_pal_idle_f0[1]", partial)
        self.assertNotIn("sak_pal_spin_f0[1]",partial)
        for pose in c.POSES:
            art.save(self.frames/(pose+".png"))
        self.run_tool("--frames",self.frames,"--out",self.out)
        text = (self.out/c.SPRITES).read_text()
        self.assertEqual(len(re.findall(r"uint16_t sak_pal_\w+\[1\]",text)),41)
        self.assertEqual(text.count("0x%04x" % c.rgb565(248,144,34)),41)

    def test_qr_and_rejected_inputs(self):
        for n in (84,85,106):
            grid = c.modules(c.DEFAULT_URL.ljust(n,"x"))
            self.assertEqual(len(grid),45*45)
            for k,v in enumerate(grid):
                x,y = k%45,k//45
                self.assertIn(v,(0,1))
                if min(x,y,44-x,44-y)<4:
                    self.assertFalse(v)
            self.assertEqual(grid[4*45+4:4*45+11],b"\x01"*7)
        for bad in (c.DEFAULT_URL.ljust(107,"x"), "ftp://example.org", "https://x@example.org", "a\nb"):
            with self.assertRaises(ValueError):
                c.modules(bad)
        self.run_tool("--avatar",self.image,ok=False)
        Image.new("RGBA",(8,8)).save(self.image)
        self.run_tool("--avatar",self.image,"--out",self.out,ok=False)
        self.assertFalse(self.out.exists())
        self.base.save(self.frames/"typo.png")
        self.run_tool("--frames",self.frames,"--out",self.out,ok=False)
        self.assertFalse(self.out.exists())

    def test_generated_headers(self):
        badge = self.root/"photo.jpg"
        self.base.convert("RGB").save(badge)
        url = "https://example.org/hello"
        self.run_tool("--avatar",self.image,"--badge",badge,"--url",url,"--out",self.out)
        for path in self.out.glob("*.h"):
            text = path.read_text()
            for private in ("never-export-this",url,self.image.name,badge.name,str(self.root)):
                self.assertNotIn(private,text)
        codes = (self.out/c.BADGES).read_text().split("link_modules[45*45] = {")[1]
        self.assertEqual(bytes(map(int,re.findall("[01]",codes))),c.modules(url))
        cc = shutil.which("cc")
        if not cc:
            self.skipTest("C compiler unavailable")
        main = self.root/"check.c"
        main.write_text(r"""
#include "sakuramochi_sprites.h"
#include "badge_data.h"
_Static_assert(SAK_FR_COUNT==41 && CUSTOM_PORTRAIT==1, "interface");
_Static_assert(sizeof bird_rgb == 256*256*2 && sizeof link_modules == 45*45, "badge");
int main(void) {
    for (int i=0; i<SAK_FR_COUNT; i++) {
        const sakura_frame_t *f = SAKURA_FRAMES+i;
        if (!f->palette || !f->palette_count || f->palette_count>112) return 1;
        for (int j=0; j<4096; j++) if (f->pixels[j]>f->palette_count) return 2;
    }
    return link_modules[0] || !bird_rgb[0];
}
""")
        binary = self.root/"check"
        subprocess.run([cc,"-std=c11","-Wall","-Wextra","-Werror","-I",str(self.out),
                        str(main),"-o",str(binary)],cwd=self.root,check=True)
        subprocess.run([str(binary)],cwd=self.root,check=True)


if __name__ == "__main__":
    unittest.main()
