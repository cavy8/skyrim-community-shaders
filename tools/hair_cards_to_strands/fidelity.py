"""How closely converted hair (.ctsr) keeps to the cards it was converted from (.ctsm).

For each conversion given:
- distance from its strand points to the nearest painted card (median and 95th percentile, and at
  the tips), over points 0.25 apart across every triangle where the texture's alpha is at least 0.3
  (every triangle without a texture);
- the share of those painted points with a strand point within 0.5: the cards' hair it reproduces;
- area-weighted coverage of painted triangles assigned to strands within 0.6 units of the
  strand paths, both overall and in the lowest height quartile (Z up);
- lift over the top of the head: per 10-degree direction above the scalp sphere's centre (higher
  than 0.6 of its radius), the 95th percentile height of the hair off the sphere against the
  outermost card's there, the median of those ratios (1: as high off the head as the cards).

    python tools/hair_cards_to_strands/fidelity.py mesh.ctsm before.ctsr after.ctsr [...]

Measured over the first conversion's scalp sphere, so they compare. Needs numpy and scipy.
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
from showthrough import dense  # noqa: E402

STEP = 0.25        # painted points this far apart
PAINTED = 0.3      # alpha at least this is hair
COVERED = 0.5      # a painted point with a strand point this near is reproduced
LIFT_BIN = 10.0    # degrees
LIFT_HEIGHT = 3.0  # cards up to this far off the sphere count for lift


def painted_points(positions, uvs, triangles, alpha):
    """Points about STEP apart over every triangle, kept where the texture is painted."""
    rng = np.random.default_rng(0)
    a, b, c = positions[triangles[:, 0]], positions[triangles[:, 1]], positions[triangles[:, 2]]
    area = 0.5 * np.linalg.norm(np.cross(b - a, c - a), axis=1)
    counts = np.maximum(1, np.ceil(area / (STEP * STEP)).astype(int))
    tri = np.repeat(np.arange(len(triangles)), counts)
    r1, r2 = np.sqrt(rng.random(len(tri))), rng.random(len(tri))
    w = np.stack([1 - r1, r1 * (1 - r2), r1 * r2], axis=1)
    points = np.einsum("sk,skd->sd", w, positions[triangles[tri]])
    if alpha is None:
        return points
    uv = np.einsum("sk,skd->sd", w, uvs[triangles[tri]]) % 1.0
    h, wd = alpha.shape
    a = alpha[np.clip((uv[:, 1] * h).astype(int), 0, h - 1), np.clip((uv[:, 0] * wd).astype(int), 0, wd - 1)]
    return points[a >= PAINTED * 255]


def path_coverage(positions, uvs, triangles, alpha, result):
    """Compare the painted source with entire strand paths, excluding retained geometry."""
    regions = result["triangleRegions"]
    if regions is None or len(regions) != len(triangles):
        return None
    loose = triangles[regions == 0]
    v = positions[loose]
    areas = np.linalg.norm(np.cross(v[:, 1] - v[:, 0], v[:, 2] - v[:, 0]), axis=1)
    if not areas.sum():
        return None
    rng = np.random.default_rng(42)
    sample = rng.choice(len(loose), 40000, p=areas / areas.sum())
    weights = rng.dirichlet([1, 1, 1], size=len(sample))
    source = np.einsum("ij,ijk->ik", weights, v[sample])
    if alpha is not None:
        uv = np.einsum("ij,ijk->ik", weights, uvs[loose[sample]]) % 1
        h, w = alpha.shape
        source = source[alpha[(uv[:, 1] * h).astype(int), (uv[:, 0] * w).astype(int)] >= PAINTED * 255]
    if not len(source):
        return None
    if not len(result["positions"]):
        return 0.0, 0.0
    paths = cKDTree(dense(result["positions"], 0.32))
    covered = paths.query(source, distance_upper_bound=0.6)[0] < 0.6
    lower = source[:, 2] <= np.percentile(source[:, 2], 25)
    return covered.mean(), covered[lower].mean()


def lift_bins(points, centre, radius):
    """Per direction bin over the top of the head: the points' heights off the sphere."""
    d = points - centre
    length = np.linalg.norm(d, axis=1)
    up = d[:, 2] > 0.6 * radius
    height = length - radius
    keep = up & (height < LIFT_HEIGHT) & (height > -0.5)
    d, height = d[keep], height[keep]
    azimuth = np.degrees(np.arctan2(d[:, 1], d[:, 0]))
    elevation = np.degrees(np.arcsin(np.clip(d[:, 2] / np.linalg.norm(d, axis=1), -1, 1)))
    key = (np.floor(azimuth / LIFT_BIN) * 1000 + np.floor(elevation / LIFT_BIN)).astype(int)
    return key, height


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    positions, uvs, triangles, alpha = ctsio.read_mesh(sys.argv[1])
    cards = painted_points(positions, uvs, triangles, alpha)
    tree = cKDTree(cards)
    results = [(p, ctsio.read_result(p)) for p in sys.argv[2:]]
    centre, radius = results[0][1]["scalpCentre"], results[0][1]["scalpRadius"]
    card_key, card_height = lift_bins(cards, centre, radius)
    outermost = {}
    for k, h in zip(card_key, card_height):
        outermost[k] = max(outermost.get(k, -1.0), h)
    print(f"{os.path.basename(sys.argv[1])}: {len(cards)} painted points, scalp sphere radius {radius:.2f}")
    for path, result in results:
        pts = result["positions"]
        coverage = path_coverage(positions, uvs, triangles, alpha, result)
        if coverage is not None:
            print(f"  {os.path.basename(path)}: strand path coverage {100 * coverage[0]:.2f}%, lowest quartile {100 * coverage[1]:.2f}%")
        if not len(pts):
            print(f"  {os.path.basename(path)}: no strands")
            continue
        dist = tree.query(pts.reshape(-1, 3))[0].reshape(pts.shape[:2])
        near = cKDTree(pts.reshape(-1, 3)).query(cards, distance_upper_bound=COVERED)[0]
        key, height = lift_bins(pts.reshape(-1, 3), centre, radius)
        ratios = []
        for k in np.unique(key):
            card = outermost.get(k, -1.0)
            if card > 0.3:
                ratios.append(np.percentile(height[key == k], 95) / card)
        lift = float(np.median(ratios)) if ratios else math.nan
        print(f"  {os.path.basename(path)}: {len(pts)} strands; off the cards median {np.median(dist):.2f}, 95% within {np.percentile(dist, 95):.2f}"
              f" (tips {np.percentile(dist[:, -1], 95):.2f}); cards reproduced {100 * np.mean(np.isfinite(near)):.1f}%; lift over the top {lift:.2f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
