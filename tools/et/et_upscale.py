"""Twice the size for all of ET's own pictures: pak0's, the etl maps' and ET: Legacy's.

Sends every picture under textures/, models/ and sprites/ of at most 1024 pixels
through InvokeAI's upscaler and packs the results:

    python et_upscale.py <game folder> <out folder> <http://host:9090> [model]

    writes <game folder>/etmain/q2rtx_et_2x.pkz, which the engine lays over the
    pk3s (files.c add_et_dir). ET itself does not read it, and no shader needs a
    change: a texture is laid by shares of itself, not by pixels.

Run et_media_pack.py classify before it (what the maps draw is done first) and
build after it: the normal and roughness maps are then made from these. Finished
pictures are kept in <out folder>/2x and not made again. Needs Pillow and numpy.
The result is ET's and the map makers' art made larger: for your own use, not to
be passed on.

HOW (chosen by eye on ten textures, 2026-12-16). SwinIR has the best edges, but
turns brown soil grey and drops fine grain, as RealESRGAN does more. So its 4x
picture is brought down to 2x and then corrected until, shrunk back, it is the
original again: wholly in broad colour, by a third in the finest grain, which in
a jpg is partly the compression's. Edges are the model's, colours are ET's.

A texture is sent with its own edges wrapped round it, so that it still tiles; alpha
(cut-outs, blends) is enlarged by itself, plainly, so no edge is invented.
"""
import io
import json
import os
import sys
import time
import urllib.request
import uuid
import zipfile

import csv

import numpy as np
from PIL import Image

import et_media_pack as pack

OUT = "q2rtx_et_2x.pkz"
MODEL = "SwinIR"
FOLDERS = ("textures/", "models/", "sprites/")
MAX = 1024
# packs whose art its maker has enlarged already (a pk3's name begins with it): left as it is
SHARP = ("erdenberg",)
EDGE = 16
FINE = .35


class Invoke:
    def __init__(self, host, model):
        self.host, self.mine = host.rstrip("/"), []
        m = [m for m in self.call("/api/v2/models/")["models"] if m["type"].startswith("spandrel") and model.lower() in m["name"].lower()]
        if not m:
            sys.exit("this InvokeAI has no upscaler called " + model)
        self.model = {k: m[0][k] for k in ("key", "hash", "name", "base", "type")}

    def call(self, path, data=None, method=None, ctype="application/json", raw=False):
        r = urllib.request.Request(self.host + path, data=data, method=method, headers={"Content-Type": ctype} if data is not None else {})
        b = urllib.request.urlopen(r, timeout=120).read()
        return b if raw else json.loads(b or b"null")

    def upscale(self, im):
        b, edge = io.BytesIO(), uuid.uuid4().hex
        im.save(b, "PNG")
        body = (('--%s\r\nContent-Disposition: form-data; name="file"; filename="t.png"\r\nContent-Type: image/png\r\n\r\n' % edge).encode()
                + b.getvalue() + ("\r\n--%s--\r\n" % edge).encode())
        name = self.call("/api/v1/images/upload?image_category=general&is_intermediate=true", body, "POST",
                         "multipart/form-data; boundary=" + edge)["image_name"]
        self.mine.append(name)
        node = {"id": "n", "type": "spandrel_image_to_image", "image": {"image_name": name}, "image_to_image_model": self.model,
                "tile_size": 0 if max(im.size) <= 640 else 512, "is_intermediate": True, "use_cache": False}
        item = self.call("/api/v1/queue/default/enqueue_batch", json.dumps(
            {"batch": {"graph": {"id": "g", "nodes": {"n": node}, "edges": []}, "runs": 1}}).encode(), "POST")["item_ids"][0]
        end = time.time() + 300
        while True:
            s = self.call("/api/v1/queue/default/i/%d" % item)
            if s["status"] in ("completed", "failed", "canceled"):
                break
            if time.time() > end:
                self.call("/api/v1/queue/default/i/%d/cancel" % item, b"", "PUT")
                raise TimeoutError("no picture in 300 s")
            time.sleep(0.1)
        if s["status"] != "completed":
            raise RuntimeError(s.get("error_message") or s["status"])
        got = list(s["session"]["results"].values())[0]["image"]["image_name"]
        self.mine.append(got)
        out = Image.open(io.BytesIO(self.call("/api/v1/images/i/%s/full" % got, raw=True)))
        out.load()
        self.clean()
        return out.convert("RGB")

    def clean(self):
        for n in self.mine[:]:
            try:
                self.call("/api/v1/images/i/" + n, method="DELETE")
                self.mine.remove(n)
            except OSError:
                pass


def resized(a, size, how):
    return np.dstack([np.asarray(Image.fromarray(a[..., c]).resize(size, how)) for c in range(3)])


def blurred(a, s):
    h, w = a.shape[:2]
    g = np.exp(-2 * np.pi ** 2 * s * s * (np.fft.fftfreq(h)[:, None] ** 2 + np.fft.fftfreq(w)[None] ** 2))
    return np.dstack([np.real(np.fft.ifft2(np.fft.fft2(a[..., c]) * g)) for c in range(3)]).astype(np.float32)


def enlarge(inv, im, tiles):
    """2x: the model's edges, the original's colours; alpha apart"""
    w, h = im.size
    rgb = np.asarray(im.convert("RGB"))
    big = inv.upscale(Image.fromarray(np.pad(rgb, ((EDGE, EDGE), (EDGE, EDGE), (0, 0)), "wrap" if tiles else "edge")))
    k = big.width // (w + 2 * EDGE)
    if k < 2 or big.size != ((w + 2 * EDGE) * k, (h + 2 * EDGE) * k):
        raise RuntimeError("the model made %s of %s" % (big.size, (w + 2 * EDGE, h + 2 * EDGE)))
    a, b = rgb.astype(np.float32), np.asarray(big.crop((EDGE * k, EDGE * k, (EDGE + w) * k, (EDGE + h) * k)), np.float32)
    if k != 2:
        b = resized(b, (w * 2, h * 2), Image.LANCZOS)
    for _ in range(3):
        e = a - resized(b.astype(np.float32), (w, h), Image.BOX)
        broad = blurred(e, 1.5)
        b = b + resized((broad + FINE * (e - broad)).astype(np.float32), (w * 2, h * 2), Image.BICUBIC)
    out = Image.fromarray(np.clip(b + .5, 0, 255).astype(np.uint8))
    if im.mode == "RGBA" or "transparency" in im.info:
        out.putalpha(im.convert("RGBA").getchannel("A").resize(out.size, Image.BICUBIC))
    return out


def wanted(game, outdir):
    """(name, extension, picture): what the maps draw first, then the rest"""
    files, _ = pack.read_packs(game)
    with open(os.path.join(outdir, "et_materials.csv"), encoding="utf-8") as f:
        first = {p for r in csv.DictReader(f) if r["maps"] != "0" for p in r["pictures"].split()}
    names = [n for n in files if n.startswith(FOLDERS) and n.endswith(pack.EXTS)
             and not os.path.basename(files[n][0].filename).lower().startswith(SHARP)]
    for n in sorted(names, key=lambda n: (pack.noext(n) not in first, n)):
        try:
            im = Image.open(io.BytesIO(files[n][0].read(files[n][1])))
            im.load()
        except OSError as e:
            print("unreadable:", n, e)
            continue
        if max(im.size) <= MAX and min(im.size) >= 8:
            yield n, im


def main(game, outdir, host, model=MODEL):
    keep = os.path.join(outdir, "2x")
    inv, done, t = Invoke(host, model), 0, time.time()
    todo = list(wanted(game, outdir))
    print("%d pictures, model %s" % (len(todo), inv.model["name"]), flush=True)
    names = []
    try:
        for out, im in todo:
            path = os.path.join(keep, *out.split("/"))
            names.append((out, path))
            if os.path.exists(path):
                continue
            big = enlarge(inv, im, out.startswith("textures/"))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            big.save(path + ".tmp", {".tga": "TGA", ".png": "PNG", ".jpg": "JPEG", ".jpeg": "JPEG"}[os.path.splitext(out)[1]],
                     **({"quality": 95, "subsampling": 0} if out.endswith((".jpg", ".jpeg")) else {"compression": "tga_rle"} if out.endswith(".tga") else {}))
            os.replace(path + ".tmp", path)
            done += 1
            if done % 50 == 0:
                print("%d made, %.0f s" % (done, time.time() - t), flush=True)
    finally:
        inv.clean()
        print("temporary pictures left in InvokeAI:", len(inv.mine))
    dst = os.path.join(game, "etmain", OUT)
    with zipfile.ZipFile(dst + ".new", "w", zipfile.ZIP_DEFLATED, compresslevel=3) as z:
        for out, path in names:
            z.write(path, out)
    os.replace(dst + ".new", dst)
    print("%s: %d pictures, %.0f MB" % (dst, len(names), os.path.getsize(dst) / 1e6))


if __name__ == "__main__":
    if len(sys.argv) not in (4, 5):
        sys.exit(__doc__)
    main(*sys.argv[1:])
