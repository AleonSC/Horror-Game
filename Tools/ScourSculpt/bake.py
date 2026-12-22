#!/usr/bin/env python3
"""Bakes the scour's body: sculpt.cpp -> Assets/Scripts/Resources/ScourBody.bytes (read by ScourBody.cs).

    pip install numpy fast-simplification
    python3 Tools/ScourSculpt/bake.py        (needs g++; takes about a minute)

File, little-endian: int32 parts, then for each part: byte length + name, 3 floats pivot (from its parent's),
3 floats the way it faces, then two meshes (close up, far off): int32 vertices, int32 indices, 3 floats min,
3 floats size, vertices (3 x uint16 position in that box, 3 x int8 normal, 2 x uint8 uv, padding byte), uint16 indices.
"""
import ctypes, os, struct, subprocess, tempfile
import numpy as np
import fast_simplification

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "..", "Assets", "Scripts", "Resources", "ScourBody.bytes")
COLUMNS = 4  # materials across the texture: skin, tar, flesh, bone


def tubes(lib, i, n, sides):
    """The strands, stitches and teeth: open-ended tapering tubes."""
    v, a, t, buf = [], [], [], (ctypes.c_float * 8)()
    for j in range(n):
        m = lib.tube(i, j, buf)
        p, q, ra, rb = np.array(buf[0:3]), np.array(buf[3:6]), buf[6], buf[7]
        d = (q - p) / max(np.linalg.norm(q - p), 1e-9)
        x = np.cross(d, [0, 0, 1] if abs(d[2]) < .9 else [1, 0, 0]); x /= np.linalg.norm(x); y = np.cross(d, x)
        base = len(v)
        for end, r in ((p, ra), (q, rb)):
            for k in range(sides):
                n_ = x * np.cos(k * 2 * np.pi / sides) + y * np.sin(k * 2 * np.pi / sides)
                v.append(end + n_ * r); a.append([*n_, m, .35, .9])
        for k in range(sides):
            l = (k + 1) % sides
            t += [[base + k, base + l, base + sides + l], [base + k, base + sides + l, base + sides + k]]
    return np.array(v).reshape(-1, 3), np.array(a).reshape(-1, 6), np.array(t, int).reshape(-1, 3)


def surface(lib, i, target):
    nv, nt = ctypes.c_int(), ctypes.c_int()
    lib.mesh(i, ctypes.byref(nv), ctypes.byref(nt))
    if nt.value == 0:
        return np.zeros((0, 3)), np.zeros((0, 6)), np.zeros((0, 3), int)
    v, t = np.zeros((nv.value, 3), np.float32), np.zeros((nt.value, 3), np.int32)
    lib.fetch(v.ctypes.data_as(ctypes.c_void_p), t.ctypes.data_as(ctypes.c_void_p))
    if len(t) > target:
        v, t = fast_simplification.simplify(v, t, target_count=target, agg=4)
        v, t = np.ascontiguousarray(v, np.float32), t.astype(int)
    a = np.zeros((len(v), 6), np.float32)
    lib.attributes(i, len(v), v.ctypes.data_as(ctypes.c_void_p), a.ctypes.data_as(ctypes.c_void_p))
    # Each triangle is all one material (the texture's columns mustn't bleed across it): split corners that aren't.
    m = np.median(a[t][:, :, 3], axis=1).astype(int)
    key, inverse = np.unique(np.stack([t.ravel(), np.repeat(m, 3)], 1), axis=0, return_inverse=True)
    v, a = v[key[:, 0]], a[key[:, 0]].copy(); a[:, 3] = key[:, 1]
    return v, a, inverse.reshape(-1, 3)


def pack(v, a, t):
    v, a = v * [-1, 1, 1], a * [-1, 1, 1, 1, 1, 1]  # into Unity's left-handed space...
    # ...where a front face's corners go so that (b-a)x(c-a) points out of it.
    face = np.cross(v[t[:, 1]] - v[t[:, 0]], v[t[:, 2]] - v[t[:, 0]])
    back = np.einsum("ij,ij->i", face, a[t][:, :, :3].sum(1)) < 0
    t = np.where(back[:, None], t[:, [0, 2, 1]], t)
    assert len(v) < 65536
    lo = v.min(0); size = np.maximum(v.max(0) - lo, 1e-6)
    out = np.zeros(len(v), np.dtype([("p", "<u2", 3), ("n", "i1", 3), ("uv", "u1", 2), ("pad", "u1")]))
    out["p"] = np.round((v - lo) / size * 65535)
    out["n"] = np.round(a[:, :3] * 127)
    out["uv"][:, 0] = np.round((a[:, 3] + .06 + .88 * a[:, 4]) / COLUMNS * 255)
    out["uv"][:, 1] = np.round(np.clip(a[:, 5], 0, 1) * 255)
    return struct.pack("<ii3f3f", len(v), t.size, *lo, *size) + out.tobytes() + t.astype("<u2").tobytes()


def main():
    with tempfile.TemporaryDirectory() as tmp:
        so = os.path.join(tmp, "sculpt.so")
        subprocess.check_call(["g++", "-O3", "-march=native", "-ffast-math", "-shared", "-fPIC", "-pthread", os.path.join(HERE, "sculpt.cpp"), "-o", so])
        lib = ctypes.CDLL(so)
        lib.info.restype = ctypes.c_char_p
        n, buf, total = lib.count(), (ctypes.c_float * 9)(), [0, 0]
        data = struct.pack("<i", n)
        for i in range(n):
            name = lib.info(i, buf)
            pivot, face, full, low, tube_count = buf[0:3], buf[3:6], int(buf[6]), int(buf[7]), int(buf[8])
            data += bytes([len(name)]) + name + struct.pack("<6f", -pivot[0], pivot[1], pivot[2], -face[0], face[1], face[2])
            for level, (target, sides) in enumerate(((full, 5), (low, 3))):
                v, a, t = surface(lib, i, target)
                tv, ta, tt = tubes(lib, i, tube_count, sides)
                data += pack(np.concatenate([v, tv]), np.concatenate([a, ta]), np.concatenate([t, tt + len(v)]))
                total[level] += len(t) + len(tt)
    with open(OUT, "wb") as f:
        f.write(data)
    print(f"{n} parts, {total[0]} triangles close up, {total[1]} far off, {len(data) // 1024} KB")


if __name__ == "__main__":
    main()
