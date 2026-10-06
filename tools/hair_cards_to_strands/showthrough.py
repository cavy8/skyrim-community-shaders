"""How much of the head shows through converted hair (.ctsr), compared over the same scalp.

Of the head's surface under the hair (the fitted scalp's sphere, where a root of any of the
conversions given lies within 2 units, the face and neck left out), the share no strand covers,
seen orthographically from eight directions round the head and eight more from 30 degrees above,
the strands drawn as 0.08-unit dots. Every conversion given is measured over the first one's
sphere and the same surface, so they compare.

    python tools/hair_cards_to_strands/showthrough.py before.ctsr after.ctsr [...]

Prints, per conversion: strands, and the share of the head showing through. Needs numpy and scipy.
"""

import math
import os
import sys

import numpy as np
from scipy.spatial import cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True  # no __pycache__ in the source tree

import ctsio  # noqa: E402

DOT = 0.08          # strand dot size, and the pixel size
UNDER_HAIR = 2.0    # the head counts where a root lies within this
SURFACE_POINTS = 40000


def sphere_points(count):
    """Evenly spread unit directions (a Fibonacci sphere)."""
    i = np.arange(count) + 0.5
    z = 1.0 - 2.0 * i / count
    r = np.sqrt(1.0 - z * z)
    phi = i * math.pi * (3.0 - math.sqrt(5.0))
    return np.stack([r * np.cos(phi), r * np.sin(phi), z], axis=1)


def dense(positions, spacing):
    """Points along every strand no further apart than spacing."""
    seg = positions[:, 1:] - positions[:, :-1]
    length = np.linalg.norm(seg, axis=2)
    steps = np.maximum(np.ceil(length / spacing).astype(int), 1)
    out = []
    for k in range(1, steps.max() + 1):
        mask = steps >= k
        t = np.where(mask, k / steps, 0.0)[..., None]
        out.append((positions[:, :-1] + seg * t)[mask])
    out.append(positions[:, 0])
    return np.concatenate(out)


def views():
    for elevation in (0.0, 30.0):
        for k in range(8):
            a, e = math.radians(45.0 * k), math.radians(elevation)
            yield np.array([math.cos(e) * math.cos(a), math.cos(e) * math.sin(a), math.sin(e)])


def basis(v):
    other = np.array([0.0, 0.0, 1.0]) if abs(v[2]) < 0.9 else np.array([1.0, 0.0, 0.0])
    e1 = np.cross(v, other)
    e1 /= np.linalg.norm(e1)
    return e1, np.cross(v, e1)


def show_through(head, normals, strand_points):
    shown = total = 0
    for v in views():
        e1, e2 = basis(v)
        facing = normals @ v > 0.0
        h = head[facing]
        px, py, depth = np.floor(h @ e1 / DOT).astype(np.int64), np.floor(h @ e2 / DOT).astype(np.int64), h @ v
        sx, sy, sd = np.floor(strand_points @ e1 / DOT).astype(np.int64), np.floor(strand_points @ e2 / DOT).astype(np.int64), strand_points @ v
        # The nearest strand dot to the viewer in each pixel.
        keys = sx * 1000003 + sy
        order = np.argsort(keys, kind="stable")
        keys, sd = keys[order], sd[order]
        unique, first = np.unique(keys, return_index=True)
        front = np.maximum.reduceat(sd, first)
        hk = px * 1000003 + py
        at = np.searchsorted(unique, hk)
        at = np.minimum(at, len(unique) - 1)
        covered = (unique[at] == hk) & (front[at] > depth)
        shown += int((~covered).sum())
        total += len(h)
    return shown / max(total, 1)


def main():
    paths = sys.argv[1:]
    if not paths:
        print(__doc__)
        return 2
    results = [ctsio.read_result(p) for p in paths]
    centre, radius = results[0]["scalpCentre"], results[0]["scalpRadius"]
    directions = sphere_points(SURFACE_POINTS)
    head = centre + directions * radius
    roots = np.concatenate([r["positions"][:, 0] for r in results])
    near, _ = cKDTree(roots).query(head, distance_upper_bound=UNDER_HAIR)
    # Under the hair, not the face (+Y is forward) nor the neck.
    keep = np.isfinite(near) & (directions[:, 2] > -0.3) & ~((directions[:, 1] > 0.5) & (directions[:, 2] < 0.2))
    head, normals = head[keep], directions[keep]
    print(f"head surface under the hair: {len(head)} of {SURFACE_POINTS} points of the scalp sphere (radius {radius:.2f})")
    for path, result in zip(paths, results):
        share = show_through(head, normals, dense(result["positions"], 0.5 * DOT))
        print(f"{os.path.basename(path)}: {len(result['positions'])} strands, {100.0 * share:.1f}% of the head shows through")
    return 0


if __name__ == "__main__":
    sys.exit(main())
