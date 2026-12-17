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

SKY BOXES (2026-12-17). A sky box's six faces are not textures that tile: each edge
meets another face at an edge of the cube. They lie under textures/ and were sent
wrapped like any texture, so each face's far edge stood next to its near one - a
side face's dark bottom row over its bright top row - and the colour correction's
blur, done by FFT, wrapped the same way. venice's 2x faces came out with a first
row 9-13% too dark and a second too bright (ft 68, 79 against 74, 75), and its sky
had thin dark lines along the cube's edges, a V and an upright one, that stock ET
has not. Now a sky face is sent with what lies past each edge in the sky itself:
the next faces, by tr_sky.c's own table of which way each face looks, so the model
sees the sky go on. Whatever does not tile (sky faces, models, sprites) keeps that
border through the colour correction and loses it only after, so nothing wraps.
Pictures made before stay as they were in <out folder>/2x: delete one there and
run this again to have it made anew. ET_2X_OLD_EDGES=1 makes every picture as
before, for an A/B.
"""
import io
import json
import os
import re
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
# 1: as before 2026-12-17 - sky faces wrapped like tiling textures, and the colour correction
# wrapped for every picture (see SKY BOXES above)
OLD_EDGES = os.environ.get("ET_2X_OLD_EDGES", "0") == "1"
# A sky box as ET draws it. tr_shader.c ParseSkyParms loads <box>_<side>.tga in this
# order; tr_sky.c draws axis i with the picture sky_texorder[i] of it (SKY_AXES) and
# lays a face's s, t (each -1..1, t = 1 at the picture's top row) and the box's depth
# (3) on the world's x, y, z by MakeSkyVec's st_to_vec (ST_TO_VEC). Checked on venice's
# own 256 px faces: across every seam this way the colour steps as little as between
# two rows inside a face (0.3-3.1 of 255), and 1.4-43 with the faces mirrored.
SKY_SUF = ("rt", "bk", "lf", "ft", "up", "dn")
SKY_AXES = ("rt", "lf", "bk", "ft", "up", "dn")
ST_TO_VEC = ((3, -1, 2), (-3, 1, 2), (1, 3, 2), (-1, -3, 2), (-2, -1, 3), (2, -1, -3))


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


def sampled(a, u, v):
    """a picture at u, v (0..1 across it, v = 0 its top row), bilinear, held at its edges"""
    h, w = a.shape[:2]
    x, y = np.clip(u * w - .5, 0, w - 1), np.clip(v * h - .5, 0, h - 1)
    x0, y0 = x.astype(int), y.astype(int)
    x1, y1 = np.minimum(x0 + 1, w - 1), np.minimum(y0 + 1, h - 1)
    fx, fy = (x - x0)[..., None], (y - y0)[..., None]
    return (a[y0, x0] * (1 - fx) + a[y0, x1] * fx) * (1 - fy) + (a[y1, x0] * (1 - fx) + a[y1, x1] * fx) * fy


def sky_dir(axis, s, t):
    """MakeSkyVec: the direction of s, t on the face of this axis"""
    b = (s, t, np.ones_like(s))
    return np.stack([np.sign(k) * b[abs(k) - 1] for k in ST_TO_VEC[axis]], -1)


def sky_st(d):
    """MakeSkyVec backwards: the face each direction meets, and its s, t there"""
    def part(a, n):
        return next(np.sign(k) * d[..., j] for j, k in enumerate(ST_TO_VEC[a]) if abs(k) == n)
    depth = np.stack([part(a, 3) for a in range(6)])
    axis = depth.argmax(0)
    near = depth.max(0)
    return (axis, np.choose(axis, [part(a, 1) for a in range(6)]) / near,
            np.choose(axis, [part(a, 2) for a in range(6)]) / near)


def sky_boxes(files):
    """{picture: (box, side, {side: picture})} for each face of the sky boxes the shaders name,
    far and near; ET asks for <box>_<side>.tga and takes a .jpg of that name in its place"""
    have = {}
    for n in sorted(files, key=lambda n: n.endswith(".tga")):
        have[pack.noext(n)] = n
    sky = {}
    for low in sorted(files):
        if low.startswith("scripts/") and low.endswith(".shader"):
            z, n = files[low]
            for _, body in pack.shader_blocks(z.read(n).decode("latin-1")):
                for m in re.finditer(r"(?im)^[ \t]*skyparms[ \t]+(\S+)(?:[ \t]+\S+(?:[ \t]+(\S+))?)?", body):
                    for box in (pack.noext(b) for b in m.groups() if b and b != "-"):
                        faces = {s: have[box + "_" + s] for s in SKY_SUF if box + "_" + s in have}
                        sky.update((p, (box, s, faces)) for s, p in faces.items())
    return sky


def box_faces(files, faces):
    """{side: picture as floats} of a sky box's faces"""
    return {s: np.asarray(Image.open(io.BytesIO(files[p][0].read(files[p][1]))).convert("RGB"), np.float32)
            for s, p in faces.items()}


def cube_border(faces, side, edge=EDGE):
    """The face of this side with EDGE texels round it of what the sky shows past each
    edge: the next faces, read where the face's own plane, carried on, meets them (so
    the model sees the horizon go on round the corner, not the zenith come up under
    it). A side the box lacks leaves the face's own edge there. None if the faces do
    not meet as tr_sky.c lays them (a step across a seam far above the step inside):
    they were not made for this cube, and the caller pads with the face's own edge."""
    face = faces[side]
    h, w = face.shape[:2]
    out = np.pad(face, ((edge, edge), (edge, edge), (0, 0)), "edge")
    y, x = np.mgrid[-edge:h + edge, -edge:w + edge]
    axis, s, t = sky_st(sky_dir(SKY_AXES.index(side), 2 * (x + .5) / w - 1, 1 - 2 * (y + .5) / h))
    past = (x < 0) | (x >= w) | (y < 0) | (y >= h)
    for a, other in enumerate(SKY_AXES):
        m = past & (axis == a)
        if other != side and other in faces and m.any():
            out[m] = sampled(faces[other], (s[m] + 1) / 2, (1 - t[m]) / 2)
    for row, inside, beyond in ((face[0], face[1], out[edge - 1, edge:edge + w]),
                                (face[-1], face[-2], out[edge + h, edge:edge + w]),
                                (face[:, 0], face[:, 1], out[edge:edge + h, edge - 1]),
                                (face[:, -1], face[:, -2], out[edge:edge + h, edge + w])):
        if np.abs(row - beyond).mean() > 3 * np.abs(row - inside).mean() + 8:
            return None
    return np.clip(out + .5, 0, 255).astype(np.uint8)


def enlarge(inv, im, tiles, border=None):
    """2x: the model's edges, the original's colours; alpha apart. border: the picture with
    EDGE texels round it already (a sky face's, cube_border); else its own, wrapped if it tiles"""
    w, h = im.size
    rgb = np.asarray(im.convert("RGB"))
    padded = border if border is not None else np.pad(rgb, ((EDGE, EDGE), (EDGE, EDGE), (0, 0)), "wrap" if tiles else "edge")
    big = inv.upscale(Image.fromarray(padded))
    k = big.width // (w + 2 * EDGE)
    if k < 2 or big.size != ((w + 2 * EDGE) * k, (h + 2 * EDGE) * k):
        raise RuntimeError("the model made %s of %s" % (big.size, (w + 2 * EDGE, h + 2 * EDGE)))
    # The correction's blur is by FFT and so wraps: right for a texture that tiles, whose
    # far edge is its neighbour, wrong for anything else - a sky face's top row took the
    # horizon's error from its bottom row. What does not tile is corrected with its border
    # still round it (the blur wraps the border's far side, 2 x EDGE texels away and far
    # past its reach) and cut only after. A tiling texture is done as before, unchanged.
    keep = 0 if tiles or OLD_EDGES else EDGE
    a = (padded if keep else rgb).astype(np.float32)
    b = np.asarray(big.crop(((EDGE - keep) * k, (EDGE - keep) * k, (EDGE + w + keep) * k, (EDGE + h + keep) * k)), np.float32)
    cw, ch = w + 2 * keep, h + 2 * keep
    if k != 2:
        b = resized(b, (cw * 2, ch * 2), Image.LANCZOS)
    for _ in range(3):
        e = a - resized(b.astype(np.float32), (cw, ch), Image.BOX)
        broad = blurred(e, 1.5)
        b = b + resized((broad + FINE * (e - broad)).astype(np.float32), (cw * 2, ch * 2), Image.BICUBIC)
    b = b[2 * keep:2 * (keep + h), 2 * keep:2 * (keep + w)]
    out = Image.fromarray(np.clip(b + .5, 0, 255).astype(np.uint8))
    if im.mode == "RGBA" or "transparency" in im.info:
        out.putalpha(im.convert("RGBA").getchannel("A").resize(out.size, Image.BICUBIC))
    return out


def save(im, path, name):
    """as the pack keeps it (a .tga run-length coded, a .jpg at 95), whole or not at all"""
    im.save(path + ".tmp", {".tga": "TGA", ".png": "PNG", ".jpg": "JPEG", ".jpeg": "JPEG"}[os.path.splitext(name)[1]],
            **({"quality": 95, "subsampling": 0} if name.endswith((".jpg", ".jpeg")) else {"compression": "tga_rle"} if name.endswith(".tga") else {}))
    os.replace(path + ".tmp", path)


def wanted(game, outdir):
    """(name, picture, border): what the maps draw first, then the rest. border: a sky
    face's, with its cube round it (cube_border), or its own edge where the cube does not
    fit - a sky face never tiles; None for any other picture"""
    files, _ = pack.read_packs(game)
    sky = {} if OLD_EDGES else sky_boxes(files)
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
            border = None
            if n in sky:
                border = cube_border(box_faces(files, sky[n][2]), sky[n][1])
                if border is None:
                    print("sky face %s does not meet its neighbours as ET lays them: its own edge round it" % n)
                    border = np.pad(np.asarray(im.convert("RGB")), ((EDGE, EDGE), (EDGE, EDGE), (0, 0)), "edge")
            yield n, im, border


def main(game, outdir, host, model=MODEL):
    keep = os.path.join(outdir, "2x")
    inv, done, t = Invoke(host, model), 0, time.time()
    todo = list(wanted(game, outdir))
    print("%d pictures, model %s" % (len(todo), inv.model["name"]), flush=True)
    names = []
    try:
        for out, im, border in todo:
            path = os.path.join(keep, *out.split("/"))
            names.append((out, path))
            if os.path.exists(path):
                continue
            big = enlarge(inv, im, out.startswith("textures/") and border is None, border)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            save(big, path, out)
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
