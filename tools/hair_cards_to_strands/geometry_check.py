"""Exercise mixed geometry and conservative fallback with the production converter.

    python tools/hair_cards_to_strands/geometry_check.py build/cards_to_strands.exe
"""

import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

import ctsio
import synth


def objects():
    # Split every face at UV and normal seams, like a flat-shaded export.
    vertices, texcoords, normals, triangles = [], [], [], []

    def quad(a, b, c, d, mapped=True):
        i = len(vertices)
        vertices.extend([a, b, c, d])
        texcoords.extend([(0, 0), (1, 0), (1, 1), (0, 1)] if mapped else [(0.5, 0.5)] * 4)
        n = np.cross(b - a, c - a)
        normals.extend([n / np.linalg.norm(n)] * 4)
        triangles.extend([(i, i + 1, i + 2), (i, i + 2, i + 3)])

    # Closed clasp, with no continuous UVs, sitting on the scalp.
    bottom = np.array([[-1, -1, 13], [1, -1, 13], [1, 1, 13], [-1, 1, 13]])
    top = bottom + [0, 0, 2]
    quad(*bottom[::-1])
    quad(*top)
    for i in range(4):
        quad(bottom[i - 1], bottom[i], top[i], top[i - 1])

    # Bent uncapped loc, also with hard seams, and without any naming hints.
    angle = np.arange(8) * np.pi / 4
    ring = np.stack([np.cos(angle), np.sin(angle), np.zeros_like(angle)], axis=1)
    for k in range(13):
        current = 0.6 * ring + [6.5, -0.04 * k * k, 9 - k]
        if k:
            for i in range(8):
                quad(previous[i - 1], previous[i], current[i], current[i - 1])
        previous = current

    # An unmapped patch in contact with valid hair cannot borrow its flow.
    quad(*(bottom + [0, 0, 0.1]), mapped=False)
    return tuple(map(np.asarray, (vertices, texcoords, triangles, normals)))


def check(exe, work):
    mesh, out = work / "mixed.ctsm", work / "mixed.ctsr"
    p, uv, tri, n = objects()
    ctsio.write_mesh(mesh, p, uv, tri, normals=n)
    run = subprocess.run([exe, mesh, out], capture_output=True)
    assert run.returncode == 1 and b"no loose hair" in run.stderr, run

    hair, _, _ = synth.bob()
    hp, hu, ht, hn = hair.arrays()
    indices = np.vstack((ht, tri + len(hp)))
    positions = np.vstack((hp, p))
    ctsio.write_mesh(mesh, positions, np.vstack((hu, uv)), indices, normals=np.vstack((hn, n)))
    subprocess.run([exe, mesh, out], check=True)
    result = ctsio.read_result(out)
    assert len(result["strands"]) > 0
    assert np.isfinite(result["positions"]).all()
    owners = result["groomGuideOf"]
    count = result["guideCount"]
    assert len(np.unique(owners)) <= count
    np.testing.assert_array_equal(np.unique(owners[:count]), np.unique(owners))
    assert np.all(result["strands"]["guide"] < count)
    np.testing.assert_array_equal(result["strands"]["guide"][:count], np.arange(count))
    assert np.all(result["triangleRegions"][:len(ht)] == 0)
    # The clasp and the patch stay on the head; the loc lies on it at its top and swings below.
    objectRegions = result["triangleRegions"][len(ht):]
    loc = objectRegions[12:-2]
    assert np.all(objectRegions[:12] == 1) and np.all(objectRegions[-2:] == 1)
    assert np.all((loc == 1) | (loc == 2)) and np.all(loc[-64:] == 2)
    cards = result["cards"]
    source = cards["vertices"]["source"][cards["indices"]]
    np.testing.assert_array_equal(source, indices[len(ht):].ravel())
    np.testing.assert_allclose(cards["vertices"]["position"][cards["indices"]], positions[source])

    # A head of locs alone: hair with no card on it.
    turns = np.arange(8) * np.pi / 4
    turn = np.stack([np.stack([np.cos(turns), np.sin(turns), 0 * turns], axis=1), np.stack([-np.sin(turns), np.cos(turns), 0 * turns], axis=1), np.tile([0, 0, 1], (8, 1))], axis=1)
    lp, ln = ((a[None] @ turn).reshape(-1, 3) for a in (p, n))
    lt = (tri[None, 12:-2] + len(p) * np.arange(8)[:, None, None]).reshape(-1, 3)
    ctsio.write_mesh(mesh, lp, np.tile(uv, (8, 1)), lt, normals=ln)
    subprocess.run([exe, mesh, out], check=True)
    assert np.all(ctsio.read_result(out)["triangleRegions"] != 0)

    bad = positions.copy()
    bad[1, 0] = np.nan
    ctsio.write_mesh(mesh, bad, np.vstack((hu, uv)), indices)
    run = subprocess.run([exe, mesh, out], capture_output=True)
    assert run.returncode == 1 and b"invalid hair vertex" in run.stderr, run

    indices[-1, -1] = len(positions)
    ctsio.write_mesh(mesh, positions, np.vstack((hu, uv)), indices)
    run = subprocess.run([exe, mesh, out], capture_output=True)
    assert run.returncode == 1 and b"invalid triangle indices" in run.stderr, run
    print("PASS mixed hair, hard seams, clasp, curved loc, locs alone, collapsed UVs and invalid index")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        check(Path(sys.argv[1]).resolve(), Path(directory))
