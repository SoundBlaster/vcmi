# SPDX-License-Identifier: GPL-2.0-or-later
"""Compare C++20 inference with the original toroidal PyTorch model.

PYTHONPATH=../HeroesMaps/cpu python tools/region_transformer/verify.py weights.pt BUILD_DIR
"""

import argparse
import os
from pathlib import Path
import subprocess

import numpy as np
import torch

from export import TARGET, export
from regional_plan import choose_plan, NoCoherentPlan
from terrain_regions import END, SIDE, load_model, rasterize


def compile_probe(build):
    build.mkdir(parents=True, exist_ok=True)
    binary = build / "region_probe"
    source = Path(__file__).with_name("probe.cpp")
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-O2", "-Wall", "-Wextra",
                    str(source), "-o", str(binary)], check=True, env=dict(os.environ, TMPDIR=str(build)))
    return binary


def compare_logits(model, binary):
    # Cover the BOS, both seams, aliases, a complete 144-step stream and forced END.
    prefixes = [[0, 11, 12, 72, 132, 143], [6, 19, 34, 88, 103, 133], list(range(END))]
    maxima = np.zeros(4)
    names = ["position", "hidden", "center", "terrain"]
    for path in prefixes:
        positions = torch.tensor([[END, *path]])
        types = torch.tensor([[model.types] + [(i * 5 + 2) % model.types for i in range(len(path))]])
        targets = torch.tensor([[*path, END]])
        rows = torch.stack((positions, types, targets), dim=-1)[0]
        data = "".join(f"{p} {t} {c}\n" for p, t, c in rows.tolist())
        actual = subprocess.check_output([binary], text=True, input=data).splitlines()
        hidden, logits = model(positions, types)
        reference = [model.position(positions), hidden, logits, model.colors(hidden, targets)]
        if len(actual) != 4 * len(rows):
            raise AssertionError("Unexpected probe output length")
        for i, expected in enumerate(reference):
            native = np.array([np.fromstring(s, sep=" ") for s in actual[i::4]])
            expected = expected[0].numpy()
            np.testing.assert_allclose(native, expected, rtol=0, atol=3e-5)
            valid = np.isfinite(expected)
            maxima[i] = max(maxima[i], np.max(abs(native[valid] - expected[valid])))
    print(f"{model.pos.weight.dtype}, {sum(len(p)+1 for p in prefixes)} prefixes, max absolute errors",
          dict(zip(names, maxima.tolist())))


def draw(logits, rng):
    # The native sampler uses fixed integer masses and the raw MT19937 stream.
    weights = np.floor(np.exp((logits - logits.max()).numpy() / .8) * 2**24 + .5).astype(np.int64)
    target = (int(rng.randint(2**32, dtype=np.uint32)) * int(weights.sum())) >> 32
    return int(weights.cumsum().searchsorted(target, side="right"))


def reference_plan(model, vocabulary, seed):
    rng = np.random.RandomState(seed)
    for _ in range(64):
        centers, types = [END], [model.types]
        while True:
            hidden, logits = model(torch.tensor([centers]), torch.tensor([types]))
            center = draw(logits[0, -1], rng)
            if center == END:
                break
            color = draw(model.colors(hidden[0, -1], torch.tensor(center)), rng)
            centers.append(center)
            types.append(color)
        dy, dx = [int(rng.randint(2**32, dtype=np.uint32)) % SIDE for _ in range(2)]
        pairs = [(((i // SIDE + dy) % SIDE) * SIDE + (i % SIDE + dx) % SIDE, t)
                 for i, t in zip(centers[1:], types[1:])]
        grid = rasterize(pairs, toroidal=True)
        try:
            return choose_plan([grid], vocabulary, toroidal=True)
        except NoCoherentPlan:
            continue
    raise AssertionError(f"No coherent reference grid for seed {seed}")


@torch.inference_mode()
def verify(checkpoint, build):
    torch.set_num_threads(1)
    if export(checkpoint) != TARGET.read_text(encoding="ascii"):
        raise AssertionError("Embedded tensors do not match checkpoint")
    binary = compile_probe(build)
    model, vocabulary = load_model(checkpoint)
    compare_logits(model, binary)
    compare_logits(model.double(), binary)
    seeds = [0, 1, 42, 12345, 99473, 99536, 2**31, 2**32 - 1]
    plans = subprocess.check_output([binary, *map(str, seeds)], text=True).splitlines()
    for seed, plan in zip(seeds, plans, strict=True):
        if reference_plan(model, vocabulary, seed) != plan:
            raise AssertionError(f"Plan mismatch for seed {seed}")
    print(f"Exact match for {len(seeds)} reference plans")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkpoint", type=Path)
    parser.add_argument("build_dir", type=Path)
    args = parser.parse_args()
    verify(args.checkpoint, args.build_dir.resolve())
