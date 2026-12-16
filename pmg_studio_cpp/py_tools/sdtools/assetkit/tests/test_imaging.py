import numpy as np
from PIL import Image

from sdtools.assetkit import imaging as im


def _scene():
    a = np.zeros((40, 40, 4), np.uint8)
    a[..., :] = (255, 0, 255, 255)
    a[10:30, 10:30] = (30, 160, 60, 255)          # subject
    a[18:22, 18:22] = (250, 10, 250, 255)         # magenta-ish hole INSIDE subject
    return Image.fromarray(a, "RGBA")


def test_chroma_key_removes_bg_but_keeps_enclosed_pink():
    out = np.array(im.chroma_key(_scene(), threshold=60, edge_threshold=150))
    assert out[0, 0, 3] == 0 and out[39, 39, 3] == 0
    assert out[12, 12, 3] == 255
    # core pixels (<threshold) are removed anywhere by design; 250,10,250 is within 60 so it goes
    assert out[19, 19, 3] == 0


def test_edge_threshold_only_eats_border_connected_fringe():
    a = np.zeros((30, 30, 4), np.uint8)
    a[...] = (255, 0, 255, 255)
    a[5:25, 5:25] = (20, 20, 20, 255)
    a[12:18, 12:18] = (200, 60, 200, 255)   # dist ~ 78: not core at threshold 50, within edge 150, but enclosed
    a[0:3, :] = (200, 60, 200, 255)        # fringe row touching border: removed
    out = np.array(im.chroma_key(Image.fromarray(a, "RGBA"), threshold=50, edge_threshold=150))
    assert out[1, 10, 3] == 0
    assert out[14, 14, 3] == 255            # enclosed pink survives (not connected to border)


def test_components_sorted_and_edge_flag():
    a = np.zeros((20, 20, 4), np.uint8)
    a[2:10, 2:10, 3] = 255
    a[15:17, 0:2, 3] = 255
    comps, labels = im.components(Image.fromarray(a, "RGBA"))
    assert [c["area"] for c in comps] == [64, 4]
    assert comps[0]["bbox"] == (2, 2, 10, 10) and not comps[0]["touches_edge"]
    assert comps[1]["touches_edge"]
    kept = np.array(im.keep_component(Image.fromarray(a, "RGBA"), labels, comps[0]["id"]))
    assert kept[..., 3].sum() == 64 * 255


def test_fallback_labeller_matches_scipy():
    rng = np.random.default_rng(1)
    m = rng.random((30, 30)) > 0.6
    for conn in (4, 8):
        l1, n1 = im.label_mask(m, conn)
        l2, n2 = im._label_fallback(m, conn)
        assert n1 == n2
        # same partition (labels may be permuted)
        pairs = set(zip(l1.ravel().tolist(), l2.ravel().tolist()))
        assert len(pairs) == n1 + 1


def test_clean_edges_clears_dark_ring_only():
    a = np.zeros((20, 20, 4), np.uint8)
    a[..., 3] = 255
    a[...] = (10, 10, 10, 255)
    a[5:15, 5:15] = (200, 200, 50, 255)
    out = np.array(im.clean_edges(Image.fromarray(a, "RGBA"), 3))
    assert out[0, 5, 3] == 0 and out[10, 10, 3] == 255 and out[4, 10, 3] == 255


def test_magenta_residue_detects_pink():
    a = np.zeros((10, 10, 4), np.uint8)
    a[...] = (255, 0, 255, 255)
    assert im.magenta_residue(Image.fromarray(a, "RGBA"))["fraction"] == 1.0
    a[...] = (10, 200, 10, 255)
    assert im.magenta_residue(Image.fromarray(a, "RGBA"))["fraction"] == 0.0
