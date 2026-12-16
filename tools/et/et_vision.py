"""A vision model's word for what the surfaces are made of whose names do not say (plan Step 10).

Asks InvokeAI's LLaVA OneVision about the picture of each surface that
et_media_pack.py classify could class by no steps and no telling name, and
writes <out folder>/et_vision.csv, which the next classify reads.

    python et_vision.py <game folder> <out folder> <http://host:9090>

Needs Pillow. Pictures go up as temporary images and are deleted at the end.
Asked before are not asked again (delete et_vision.csv to start over).

How far to trust it (110 surfaces whose steps the mapper set, 2026-12-16):
where the name said nothing it was right on 21 of 24, where it disagreed with
a telling name the name was right on 27 of 34 - so it is asked for the first
only. It knows metal, wood and carpet; not snow (2 of 11) or roofs (0 of 6).
Stone against brick, concrete or plaster could not be checked: ET has no
steps for them.
"""
import csv
import io
import json
import os
import sys
import time
import urllib.request
import uuid

from PIL import Image

import et_media_pack as pack

WORDS = ["metal", "wood", "glass", "brick", "stone", "concrete", "plaster", "gravel", "dirt", "sand", "snow", "grass",
         "foliage", "carpet", "cloth", "roof", "tile", "paper", "water"]
ASK = ("This is a flat texture from a World War II video game. What is the main surface made of? "
       "Answer with exactly one word from this list: " + ", ".join(WORDS) + ".")


class Invoke:
    def __init__(self, host):
        self.host, self.mine = host.rstrip("/"), []
        m = [m for m in self.call("/api/v2/models/")["models"] if m["type"] == "llava_onevision"]
        if not m:
            sys.exit("this InvokeAI has no LLaVA OneVision model")
        self.model = {k: m[0][k] for k in ("key", "hash", "name", "base", "type")}

    def call(self, path, data=None, method=None, ctype="application/json"):
        r = urllib.request.Request(self.host + path, data=data, method=method,
                                   headers={"Content-Type": ctype} if data is not None else {})
        return json.loads(urllib.request.urlopen(r, timeout=60).read() or b"null")

    def ask(self, im):
        b, edge = io.BytesIO(), uuid.uuid4().hex
        im.save(b, "PNG")
        body = (('--%s\r\nContent-Disposition: form-data; name="file"; filename="t.png"\r\nContent-Type: image/png\r\n\r\n'
                 % edge).encode() + b.getvalue() + ("\r\n--%s--\r\n" % edge).encode())
        name = self.call("/api/v1/images/upload?image_category=general&is_intermediate=true", body, "POST",
                         "multipart/form-data; boundary=" + edge)["image_name"]
        self.mine.append(name)
        node = {"id": "n", "type": "llava_onevision_vllm", "images": [{"image_name": name}], "prompt": ASK,
                "vllm_model": self.model, "is_intermediate": True}
        item = self.call("/api/v1/queue/default/enqueue_batch", json.dumps(
            {"batch": {"graph": {"id": "g", "nodes": {"n": node}, "edges": []}, "runs": 1}}).encode(), "POST")["item_ids"][0]
        end = time.time() + 240
        while True:
            s = self.call("/api/v1/queue/default/i/%d" % item)
            if s["status"] in ("completed", "failed", "canceled"):
                break
            if time.time() > end:
                self.call("/api/v1/queue/default/i/%d/cancel" % item, b"", "PUT")
                raise TimeoutError("no answer in 240 s")
            time.sleep(0.15)
        if s["status"] != "completed":
            raise RuntimeError(s.get("error_message") or s["status"])
        return str(list(s["session"]["results"].values())[0].get("value", "")).strip().lower().strip(".")

    def clean(self):
        left = 0
        for n in self.mine:
            try:
                self.call("/api/v1/images/i/" + n, method="DELETE")
            except OSError:
                left += 1
        print("%d temporary images deleted, %d left behind" % (len(self.mine) - left, left))


def main(game, outdir, host):
    files, _ = pack.read_packs(game)
    path = os.path.join(outdir, "et_vision.csv")
    said = {}
    if os.path.exists(path):
        said = {r["picture"]: r["answer"] for r in csv.DictReader(open(path, encoding="utf-8"))}
    with open(os.path.join(outdir, "et_materials.csv"), encoding="utf-8") as f:
        rows = [r for r in csv.DictReader(f) if r.get("without_vision", r["evidence"]) in pack.ASK_VISION and r["pictures"]]
    want = [p for p in dict.fromkeys(r["pictures"].split()[0] for r in rows) if p not in said]
    print("%d pictures to ask about, %d answered before" % (len(want), len(said)))
    inv = Invoke(host)
    try:
        for i, p in enumerate(want):
            got = next((files[p + e] for e in pack.EXTS if p + e in files), None)
            if not got:
                continue
            try:
                im = Image.open(io.BytesIO(got[0].read(got[1]))).convert("RGB")
            except OSError as e:
                print("unreadable picture:", p, e)
                continue
            k = max(1, 384 // max(im.size))
            said[p] = inv.ask(im.resize((im.width * k, im.height * k), Image.LANCZOS))
            if i % 50 == 49:
                print(i + 1, flush=True)
    finally:
        with open(path, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(("picture", "answer"))
            w.writerows(sorted(said.items()))
        inv.clean()


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
