// The scour's body ("The Seam"), sculpted as a signed distance field and turned into meshes.
// bake.py builds this, thins the meshes out and packs them into Assets/Scripts/Resources/ScourBody.bytes.
//
// Units are metres for the 2.4m figure, y up, +z the way it faces. (Unity's x is this x negated: bake.py flips it.)
#include <algorithm>
#include <cmath>
#include <string>
#include <thread>
#include <atomic>
#include <unordered_map>
#include <vector>
using namespace std;

// ---------------------------------------------------------------- Maths

typedef float F;
struct V { F x, y, z; V(F a = 0, F b = 0, F c = 0) : x(a), y(b), z(c) {} };
V operator+(V a, V b) { return V(a.x + b.x, a.y + b.y, a.z + b.z); }
V operator-(V a, V b) { return V(a.x - b.x, a.y - b.y, a.z - b.z); }
V operator*(V a, F b) { return V(a.x * b, a.y * b, a.z * b); }
V operator*(V a, V b) { return V(a.x * b.x, a.y * b.y, a.z * b.z); }
F dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
F len(V a) { return sqrtf(dot(a, a)); }
V nrm(V a) { return a * (1 / max(len(a), 1e-9f)); }
V cross(V a, V b) { return V(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
F cl(F x, F a = 0, F b = 1) { return x < a ? a : x > b ? b : x; }
F mix(F a, F b, F t) { return a + (b - a) * t; }
V mix(V a, V b, F t) { return a + (b - a) * t; }
F ss(F a, F b, F x) { x = cl((x - a) / (b - a)); return x * x * (3 - 2 * x); }
F h3(int x, int y, int z)
{
    unsigned n = (unsigned)x * 374761393u + (unsigned)y * 668265263u + (unsigned)z * 2147483645u + (unsigned)z * 1274126177u;
    n = (n ^ (n >> 13)) * 1274126177u;
    n ^= n >> 16;
    return (n & 0xffffff) / 16777215.f;
}
F noi(V p)
{
    int x = floorf(p.x), y = floorf(p.y), z = floorf(p.z);
    F a = p.x - x, b = p.y - y, c = p.z - z;
    a = a * a * (3 - 2 * a); b = b * b * (3 - 2 * b); c = c * c * (3 - 2 * c);
    return mix(mix(mix(h3(x, y, z), h3(x + 1, y, z), a), mix(h3(x, y + 1, z), h3(x + 1, y + 1, z), a), b),
               mix(mix(h3(x, y, z + 1), h3(x + 1, y, z + 1), a), mix(h3(x, y + 1, z + 1), h3(x + 1, y + 1, z + 1), a), b), c);
}
F fbm(V p, int o = 4) { F s = 0, a = .5; for (int i = 0; i < o; i++) { s += a * noi(p); p = p * 2.03f + V(3.1, 1.7, 5.3); a *= .5; } return s; }
F R(int i, int j = 0) { return h3(i * 7 + 1, j * 13 + 5, 91); }

// ---------------------------------------------------------------- Shapes

enum { SKIN, TAR, FLESH, BONE }; // the columns of the texture ShadowEntity makes
struct P { bool ell; V a, b; F ra, rb, k; int m; V r; bool sub; };
F smin(F a, F b, F k) { if (k <= 0) return min(a, b); F h = max(k - fabsf(a - b), 0.f) / k; return min(a, b) - h * h * k * .25f; }
F coneD(V p, const P &q) { V ba = q.b - q.a, pa = p - q.a; F h = cl(dot(pa, ba) / max(dot(ba, ba), 1e-9f)); return len(pa - ba * h) - mix(q.ra, q.rb, h); }
F ellD(V p, const P &q)
{
    V d = p - q.a;
    F k0 = len(V(d.x / q.r.x, d.y / q.r.y, d.z / q.r.z)), k1 = len(V(d.x / (q.r.x * q.r.x), d.y / (q.r.y * q.r.y), d.z / (q.r.z * q.r.z)));
    return k1 < 1e-6 ? -min(q.r.x, min(q.r.y, q.r.z)) : k0 * (k0 - 1) / k1;
}
struct G { vector<P> p; F k = .015; V c; F br = 0; };

struct Part
{
    string name;
    V pivot;              // from its parent's pivot
    V dir = V(0, 0, 1);   // the way its +z faces
    vector<G> g;          // what's meshed
    vector<P> tubes;      // what's thin enough to be drawn as tubes: strands, stitches, teeth
    F cell = .004f, detail = 1;
    int full = 0, low = 0; // triangles, close up and far off
    bool warp = false, dark = false;
    int clip = 0;         // the half of the head it is
    G &add(F k) { g.emplace_back(); g.back().k = k; return g.back(); }

    F raw(V p, int &m) const;
    F map(V p, int &m) const;
    F d(V p) const { int m; return map(p, m); }
    void bounds(V &lo, V &hi);
};

// The torso leans and hunches, one shoulder hitched up.
V wp(V p)
{
    F y = p.y;
    p.x -= .055f * sinf((y - .5f) * 2.3f);
    p.z -= .10f * ss(1.35f, 2.2f, y) - .05f * ss(1.5f, .9f, y);
    p.y -= .10f * p.x * (ss(1.2f, 1.9f, y) - ss(2.05f, 2.3f, y));
    return p;
}
V unwp(V q) { V p = q; for (int i = 0; i < 30; i++) p = p + (q - wp(p)); return p; }

F Part::raw(V p, int &m) const
{
    if (warp) p = wp(p);
    F out = 1e3; m = SKIN;
    for (auto &q : g)
    {
        F bd = len(p - q.c) - q.br;
        if (bd > out + .05f) continue;
        if (bd > .12f) { out = min(out, bd + .02f); continue; }
        F d = 1e3, best = 1e3; int mm = SKIN;
        for (auto &s : q.p)
        {
            F e = s.ell ? ellD(p, s) : coneD(p, s);
            if (!s.sub) { if (e < best) { best = e; mm = s.m; } d = smin(d, e, s.k); }
            else { F nd = -smin(-d, e, s.k); if (-e > d - .004f && s.m != SKIN) mm = s.m; d = nd; best = max(best, -e); }
        }
        if (clip) { F c = -p.x * clip; if (c > d - .003f) mm = FLESH; d = max(d, c); }
        if (d < out) m = mm;
        out = smin(out, d, q.k);
    }
    return out;
}
F Part::map(V p, int &m) const
{
    F h = raw(p, m);
    if (h > .03f || h < -.03f) return h;
    F v;
    if (m == FLESH) v = (fbm(p * 60, 3) - .45f) * .010f;
    else if (m == BONE) v = 0;
    else
    {
        F w = fabsf(noi(p * V(70, 16, 70) + V(noi(p * 20) * 2, 0, 0)) - .5f);
        v = (noi(V(p.x * 95, p.y * 11 + noi(p * 9) * 3, p.z * 95)) - .5f) * .0050f + (fbm(p * 22, 2) - .4f) * .009f - ss(.10f, 0, w) * .0016f;
    }
    return h - v * detail;
}
void Part::bounds(V &lo, V &hi)
{
    lo = V(9, 9, 9); hi = V(-9, -9, -9);
    for (auto &q : g)
    {
        V l(9, 9, 9), h(-9, -9, -9);
        for (auto &p : q.p) if (!p.sub)
        {
            F r = max(p.ra, p.rb); V e = p.ell ? p.r : V(r, r, r), B = p.ell ? p.a : p.b;
            l = V(min(l.x, min(p.a.x, B.x) - e.x), min(l.y, min(p.a.y, B.y) - e.y), min(l.z, min(p.a.z, B.z) - e.z));
            h = V(max(h.x, max(p.a.x, B.x) + e.x), max(h.y, max(p.a.y, B.y) + e.y), max(h.z, max(p.a.z, B.z) + e.z));
        }
        q.c = (l + h) * .5; q.br = len(h - l) * .5f + .01f;
        lo = V(min(lo.x, l.x), min(lo.y, l.y), min(lo.z, l.z)); hi = V(max(hi.x, h.x), max(hi.y, h.y), max(hi.z, h.z));
    }
    F pad = warp ? .17f : .03f; V e(pad, pad, pad); lo = lo - e; hi = hi + e;
}

// ---------------------------------------------------------------- Modelling

void cn(vector<P> &o, V a, V b, F ra, F rb, F k = .02, int m = SKIN) { o.push_back({false, a, b, ra, rb, k, m, V(), false}); }
void cn(G &g, V a, V b, F ra, F rb, F k = .02, int m = SKIN) { cn(g.p, a, b, ra, rb, k, m); }
void eo(G &g, V a, V r, F k = .02, int m = SKIN, bool s = false) { g.p.push_back({true, a, a, 0, 0, k, m, r, s}); }
void tb(vector<P> &o, vector<V> c, F ra, F rb, F k = .01, int m = SKIN, int n = 5)
{
    int N = c.size() - 1; V pr = c[0]; F pt = 0;
    for (int i = 0; i < N; i++) for (int j = 1; j <= n; j++)
    {
        F t = j / (F)n; V a = c[max(i - 1, 0)], b = c[i], d = c[i + 1], e = c[min(i + 2, N)];
        V q = (b * 2 + (d - a) * t + (a * 2 - b * 5 + d * 4 - e) * (t * t) + (b * 3 - a - d * 3 + e) * (t * t * t)) * .5;
        F u = (i + t) / N; cn(o, pr, q, mix(ra, rb, pt), mix(ra, rb, u), k, m); pr = q; pt = u;
    }
}
void tb(G &g, vector<V> c, F ra, F rb, F k = .01, int m = SKIN, int n = 5) { tb(g.p, c, ra, rb, k, m, n); }

/// Wet strands and rags hanging from a line.
void strands(vector<P> &o, V a, V b, int n, F L, int seed, F r, F drift)
{
    for (int i = 0; i < n; i++)
    {
        V q = mix(a, b, (i + R(seed, i)) / n) + V(0, (R(seed, i + 2) - .5f) * .04f, (R(seed, i + 20) - .5f) * .05f);
        F l = L * (.35f + .9f * R(seed, i + 40)); V dx((R(seed, i + 3) - .5f) * drift, 0, (R(seed, i + 5) - .5f) * drift);
        tb(o, {q, q + dx * .6f + V(0, -l * .33f, .01), q + dx * .3f + V((R(seed, i + 6) - .5f) * drift * .5f, -l * .68f, 0), q + dx + V(0, -l, 0)},
           r * (.6f + R(seed, i + 9)), r * .12f, 0, TAR, 2);
    }
}

vector<Part> parts;
Part &part(string name, V pivot, F cell, int full, int low) { parts.emplace_back(); auto &p = parts.back(); p.name = name; p.pivot = pivot; p.cell = cell; p.full = full; p.low = low; return p; }

V Shoulder(int s) { return unwp(V(s * .265f, 1.92, .02)); }
V Hip(int s) { return unwp(V(s * .095f, 1.10, -.02)); }

void torso(V head)
{
    auto &T = part("Torso", V(), .0040f, 34000, 3000); T.warp = true;
    G &g = T.add(.03f);
    tb(g, {V(0, 1.08, -.05), V(0, 1.28, -.09), V(0, 1.5, -.13), V(0, 1.72, -.13), V(0, 1.88, -.05), V(0, 1.97, .05)}, .034, .03, .02, SKIN, 4);
    for (int i = 0; i < 16; i++) // vertebrae
    {
        F y = 1.1f + i * .054f, z = -.075f - .075f * sinf((y - 1.05f) * 3.4f); if (y > 1.9) z = -.04f;
        cn(g, V(0, y, z), V(0, y - .02f, z - .055f), .02, .006, .014); eo(g, V(0, y, z + .05f), V(.026, .017, .022), .012);
    }
    for (int s = -1; s <= 1; s += 2)
    {
        tb(g, {V(s * .02f, 1.12, -.08), V(s * .11f, 1.21, -.06), V(s * .142f, 1.17, .02), V(s * .095f, 1.09, .055), V(s * .03f, 1.03, .05)}, .018, .010, .04, SKIN, 4); // hips
        tb(g, {V(0, 1.93, .075), V(s * .12f, 1.955, .075), V(s * .25f, 1.93, .02)}, .014, .02, .02, SKIN, 4); // collarbone
        eo(g, V(s * .13f, 1.8, -.12), V(.07, .12, .022), .03); cn(g, V(s * .2f, 1.92, -.06), V(s * .07f, 1.7, -.15), .018, .01, .02); // shoulder blade
        cn(g, V(s * .05f, 1.85, .075), V(s * .2f, 1.88, .03), .03, .03, .05); cn(g, V(s * .03f, 1.42, .05), V(s * .04f, 1.12, .05), .012, .012, .03);
        cn(g, V(s * .09f, 1.45, -.05), V(s * .11f, 1.2, -.05), .018, .014, .04);
        eo(g, V(s * .265f, 1.92, .02), V(.046, .05, .046), .03); // the shoulder the arm turns in
        eo(g, V(s * .095f, 1.10, -.02), V(.05, .05, .05), .03);
    }
    eo(g, V(0, 1.68, -.012), V(.156, .235, .108), .05); eo(g, V(0, 1.27, -.045), V(.082, .24, .056), .08); eo(g, V(0, 1.09, -.01), V(.115, .08, .055), .06);
    cn(g, V(-.19, 1.90, -.03), V(.19, 1.90, -.03), .036, .036, .06); cn(g, V(0, 1.86, .095), V(0, 1.55, .10), .014, .008, .03);

    G &r = T.add(.018f); int n = 9;
    for (int s = -1; s <= 1; s += 2) for (int i = 0; i < n; i++) // ribs
    {
        F t = i / (F)(n - 1), y = 1.87f - t * .42f, wd = .095f + .075f * sinf((.18f + t * .72f) * 3.14159f), jt = (R(i, s + 3) - .5f) * .02f;
        tb(r, {V(s * .02f, y + .02f, -.115f), V(s * wd * .85f, y + .015f, -.085f), V(s * (wd + .012f), y - .03f + jt, .02),
               V(s * .05f, y - .085f + jt, .112f - t * .015f), V(s * .012f, y - .10f + jt, .122f - t * .02f)}, .0115, .009, .012, SKIN, 4);
    }

    G &k = T.add(.03f); V b(0, 1.93, .04); // neck: windpipe and cords
    V hb = head;
    tb(k, {b + V(0, .0, -.04), mix(b, hb, .5f) + V(0, .02, -.045), hb + V(0, .02, -.045)}, .034, .028, .02, SKIN, 4);
    cn(k, b + V(0, 0, .03), hb + V(0, -.02, .02), .017, .014, .02);
    for (int i = 0; i < 5; i++) eo(k, mix(b + V(0, 0, .036), hb + V(0, -.02, .03), i / 4.5f), V(.018, .006, .014), .008);
    for (int s = -1; s <= 1; s += 2)
    {
        cn(k, V(s * .025f, 1.935, .085), hb + V(s * .05f, .03, -.03), .009, .012, .012);
        cn(k, V(s * .14f, 1.95, .04), hb + V(s * .045f, .0, -.05), .012, .01, .03);
        cn(k, V(s * .07f, 1.95, .07), hb + V(s * .035f, .0, -.01), .006, .007, .01);
    }

    // The seam goes on down its breastbone; rags of it hang from its hips and shoulder blades.
    for (int i = 0; i < 9; i++) { F y = 1.845f - i * .032f, z = .113f - i * .0004f; cn(T.tubes, V(-.017, y + .004f * R(i), z - .003f), V(.017, y, z - .003f), .0022, .0022, 0, BONE); }
    strands(T.tubes, V(-.13, 1.12, .04), V(.13, 1.12, .04), 20, .52, 100, .011, .06);
    strands(T.tubes, V(-.12, 1.14, -.07), V(.12, 1.14, -.07), 10, .6, 101, .012, .08);
    strands(T.tubes, V(-.24, 1.86, -.10), V(.24, 1.86, -.10), 16, .75, 102, .010, .16);
}

/// Where the seam runs down the front of the skull.
F seamZ(F y) { return .123f - (y > .17 ? powf((y - .17f) / .19f, 2) * .13f : 0) - (y < .02 ? .018f * (.02f - y) / .1f : 0); }

/// One half of the head, split down the seam and hollow: it hinges at the neck.
void half(int s, string side, V pivot)
{
    auto &H = part("Head" + side, pivot, .0025f, 20000, 1500); H.clip = s; G &g = H.add(.006f);
    eo(g, V(0, .215, -.015), V(.085, .145, .108)); eo(g, V(0, .09, .035), V(.062, .14, .072), .05); eo(g, V(0, -.065, .078), V(.026, .032, .026), .03);
    tb(g, {V(s * .006f, .165, .108), V(s * .045f, .192, .1), V(s * .08f, .16, .045)}, .012, .012, .02, SKIN, 4);
    tb(g, {V(s * .018f, .07, .1), V(s * .058f, .088, .077), V(s * .08f, .13, .01)}, .010, .009, .015, SKIN, 4);
    tb(g, {V(s * .008f, -.07, .088), V(s * .042f, -.035, .06), V(s * .066f, .05, -.005)}, .014, .011, .018, SKIN, 4);
    cn(g, V(s * .05f, .27, .055), V(s * .07f, .2, .05), .006, .004, .02);
    eo(g, V(s * .039f, .128, .112), V(.026, .030, .034), .014, SKIN, true); eo(g, V(s * .060f, .022, .082), V(.02, .045, .028), .03, SKIN, true);
    eo(g, V(s * .010f, .075, .118), V(.006, .017, .02), .006, SKIN, true);
    for (int i = 0; i < 30; i++) { F y = -.08f + i / 29.f * .40f; eo(g, V(0, y, seamZ(y) + .004f), V(.0045, .012, .016), .004, FLESH, true); }
    eo(g, V(0, .14, .012), V(.050, .17, .055), .006, FLESH, true); eo(g, V(0, .11, .058), V(.013, .185, .052), .006, FLESH, true); // hollow, but not through its face
    for (int i = 1; i < 27; i++) // half of each stitch: they tear when it opens
    {
        F y = -.08f + i / 29.f * .40f, q = R(i, 2);
        F z = seamZ(y) - .003f + .010f * expf(-powf((y - .172f) / .022f, 2)) + .012f * expf(-powf((y + .072f) / .02f, 2));
        cn(H.tubes, V(s * (.012f + .005f * q), y + s * -.004f * R(i, 4), z - .007f), V(0, y, z + .002f), .0016, .0023, 0, BONE);
    }
    auto &T = part("Teeth" + side, V(), .003f, 0, 0);
    for (int i = 0; i < 19; i++)
    {
        F u = i / 18.f, y = -.07f + u * .40f, z = seamZ(y + .02f) - .017f, l = (.036f + .03f * R(i, s + 5)) * mix(.45f, 1, ss(0, .45f, u));
        auto tooth = [&](V a, V b, F r) { cn(T.tubes, a, mix(a, b, .55f), r, r * .62f, 0, BONE); cn(T.tubes, mix(a, b, .55f), b, r * .62f, r * .08f, 0, BONE); };
        tooth(V(s * .014f, y, z), V(-s * l * .75f, y - .012f + .012f * R(i, 8), z + .012f), .0062);
        if (i % 2) tooth(V(s * .016f, y + .008f, z - .03f), V(-s * l * .45f, y, z - .025f), .005);
    }
}

void arm(int s, string side)
{
    V sh = Shoulder(s), e = s < 0 ? V(-.155, -.58, -.18) : V(.185, -.50, -.16), w = s < 0 ? V(-.085, -1.18, .10) : V(.065, -.99, .24);
    auto &A = part("Arm" + side, sh, .0035f, 12000, 900); F r = .036f; G &g = A.add(.035f);
    V d = nrm(w - e), o = nrm(cross(d, V(.1, .2, 1))), u = nrm(e), o2 = nrm(cross(u, V(0, 0, 1)));
    eo(g, V(), V(r * 1.35f, r * 1.45f, r * 1.35f), .03); cn(g, V(), e, r * .62f, r * .5f);
    cn(g, u * .06f + o2 * (r * .5f), e * .62f + o2 * (r * .3f), r * .42f, r * .2f); cn(g, u * .03f - o2 * (r * .4f), e * .8f - o2 * (r * .35f), r * .36f, r * .18f, .015);
    eo(g, e, V(r * .95f, r * .95f, r * .95f), .018); cn(g, e, e - d * (r * 1.1f) + u * (r * .6f), r * .5f, r * .25f);
    cn(g, e + o * (r * .35f), w + o * (r * .28f), r * .4f, r * .3f, .008); cn(g, e - o * (r * .4f), w - o * (r * .28f), r * .46f, r * .27f, .008);
    cn(g, e, mix(e, w, .4f) + V(0, 0, r * .4f), r * .55f, r * .12f); eo(g, w, V(r * .55f, r * .5f, r * .55f), .012);

    // The palm, facing back, and the fingers: each its own part, so they can curl. In the fingers' own frame
    // -y runs down them and -z is the way they curl.
    const F L = .46f; V n = nrm(V(-s * .45f, 0, -.89f)), dn = V(0, -1, 0), sd = cross(dn, n);
    G &p = A.add(.02f); cn(p, w, w + dn * (L * .22f), .017, .021);
    V t0 = w + dn * (L * .06f) - sd * (s * .018f); cn(p, w, t0, .014, .012, .012);
    for (int f = 0; f < 5; f++) { F v = (f - 2) / 2.5f; cn(p, w + sd * (v * .012f), w + dn * (L * .30f) + sd * (v * .042f), .010, .0115, .016); }
    auto drip = [&](string nm, V at) -> Part & { auto &D = part(nm, at, .004f, 0, 0); strands(D.tubes, V(-.02, .01, 0), V(.02, -.05, .02), 9, .22, 5 + s, .0065, .07); return D; };
    for (int f = 0; f < 6; f++)
    {
        bool thumb = f == 5; F v = (f - 2) / 2.5f; int seed = 17 + s * 6;
        auto &Fi = part("Finger" + side + to_string(f), thumb ? t0 : w + dn * (L * .30f) + sd * (v * .042f), .0022f, 1100, 170); Fi.dir = n * -1; Fi.detail = .3f;
        G &h = Fi.add(.006f); F l = thumb ? L * .62f : L * (1 - .16f * v * v) * (.9f + .2f * R(seed, f)), an = thumb ? .1f : .08f + R(seed, f + 9) * .12f;
        V out = nrm(V(thumb ? s * .75f : -v * .5f, -1, 0)), pr; F seg[4] = {.34f, .27f, .21f, .24f}, rad[5] = {.0105, .0085, .0072, .006, .0012};
        for (int j = 0; j < 4; j++)
        {
            an += j ? .5f * (.32f + .12f * R(seed + j, f)) : 0; V q = pr + (out * cosf(an) + V(0, 0, -1) * sinf(an)) * (l * seg[j]);
            if (j < 3) cn(h, pr, q, rad[j], rad[j + 1], .008); else cn(Fi.tubes, pr, q, rad[j], rad[j + 1], 0, TAR); // the claw
            eo(h, pr, V(rad[j] * 1.45f, rad[j] * 1.45f, rad[j] * 1.45f), .008); pr = q;
        }
    }
    drip("Drips" + side, e);
}

void leg(int s, string side)
{
    V h = Hip(s), k = V(s * .135f - .02f, .63, .13 + s * .05f) - h, a = V(s * .115f - .02f, .0, -.17 + s * .04f) - h;
    auto &T = part("Thigh" + side, h, .004f, 5000, 450); T.dark = true; G &g = T.add(.04f);
    cn(g, V(), k, .046, .026); cn(g, V(s * .03f, -.02, .02), k * .75f + V(s * .018f, 0, .012), .03, .012); cn(g, V(-s * .02f, -.02, .02), k * .8f + V(-s * .016f, 0, 0), .024, .01);
    auto &S = part("Shin" + side, k, .0045f, 1300, 260); G &c = S.add(.04f); a = a - k;
    eo(c, V(), V(.039, .047, .041)); cn(c, V(), a, .03, .011); cn(c, V(0, -.03, -.02), a * .5f + V(0, 0, -.025), .02, .008);
}

void build()
{
    V neck(.01, 2.10, .17), head = unwp(neck);
    torso(neck);
    for (int s = -1; s <= 1; s += 2)
    {
        string side = s < 0 ? "R" : "L"; // (Unity's x is the other way)
        half(s, side, head); arm(s, side); leg(s, side);
    }
    // Inside: a tongue, and the threads of it that string across between the halves.
    auto &M = part("Tongue", V(), .004f, 0, 0);
    cn(M.tubes, V(0, -.02, .05), V(.006, .07, .10), .015, .010, 0, FLESH); cn(M.tubes, V(.006, .07, .10), V(.012, .13, .13), .010, .006, 0, FLESH); cn(M.tubes, V(.012, .13, .13), V(-.02, .175, .19), .006, .0015, 0, FLESH);
    auto &S = part("Threads", V(), .004f, 0, 0);
    for (int i = 0; i < 8; i++)
    {
        F y = .05f + i * .027f, w = .040f + y * .45f; V a(-w, y, .085 - .02 * R(i)), b(w, y + .03f * (R(i, 4) - .5f), .085), m((R(i, 6) - .5f) * .03f, y - .022f - .02f * R(i, 1), .09);
        tb(S.tubes, {a, m, b}, .0022, .0022, 0, TAR, 3);
    }
    for (auto &p : parts) { V a, b; p.bounds(a, b); }
}

// ---------------------------------------------------------------- Meshing (surface nets), for bake.py

vector<F> outV; vector<int> outT;
extern "C"
{
int count() { if (parts.empty()) build(); return parts.size(); }
const char *info(int i, float *o)
{
    auto &p = parts[i]; F v[] = {p.pivot.x, p.pivot.y, p.pivot.z, p.dir.x, p.dir.y, p.dir.z, (F)p.full, (F)p.low, (F)p.tubes.size()};
    copy(v, v + 9, o); return p.name.c_str();
}
int tube(int i, int j, float *o) { auto &q = parts[i].tubes[j]; V a = q.a, b = q.b; if (parts[i].warp) { a = unwp(a); b = unwp(b); } F v[] = {a.x, a.y, a.z, b.x, b.y, b.z, q.ra, q.rb}; copy(v, v + 8, o); return q.m; }
void mesh(int i, int *nv, int *nt)
{
    outV.clear(); outT.clear(); *nv = *nt = 0;
    auto &p = parts[i]; if (p.full == 0) return;
    V lo, hi; p.bounds(lo, hi); F c = p.cell;
    int X = (hi.x - lo.x) / c + 2, Y = (hi.y - lo.y) / c + 2, Z = (hi.z - lo.z) / c + 2;
    vector<F> D((size_t)X * Y * Z); atomic<int> zz(0); vector<thread> T;
    auto at = [&](int x, int y, int z) -> F & { return D[((size_t)z * Y + y) * X + x]; };
    for (int q = 0; q < 4; q++) T.emplace_back([&] { int z; while ((z = zz++) < Z) for (int y = 0; y < Y; y++) for (int x = 0; x < X;)
    {
        F d = p.d(lo + V(x, y, z) * c); at(x, y, z) = d; x++;
        for (int skip = (int)((fabsf(d) - .05f) * .6f / c); skip > 0 && x < X; skip--) at(x++, y, z) = d; // well clear of the surface
    } });
    for (auto &t : T) t.join();
    unordered_map<size_t, int> id;
    for (int z = 0; z < Z - 1; z++) for (int y = 0; y < Y - 1; y++) for (int x = 0; x < X - 1; x++)
    {
        int in = 0; for (int k = 0; k < 8; k++) in += at(x + (k & 1), y + (k >> 1 & 1), z + (k >> 2)) < 0;
        if (in == 0 || in == 8) continue;
        V s; int n = 0;
        for (int a = 0; a < 8; a++) for (int b = 1; b < 8; b <<= 1) if (!(a & b))
        {
            int e = a | b; V A(a & 1, a >> 1 & 1, a >> 2), B(e & 1, e >> 1 & 1, e >> 2); F da = at(x + A.x, y + A.y, z + A.z), db = at(x + B.x, y + B.y, z + B.z);
            if ((da < 0) != (db < 0)) { s = s + mix(A, B, da / (da - db)); n++; }
        }
        s = lo + (V(x, y, z) + s * (1.f / n)) * c; id[((size_t)z * Y + y) * X + x] = outV.size() / 3; outV.insert(outV.end(), {s.x, s.y, s.z});
    }
    auto v = [&](int x, int y, int z) { return id[((size_t)z * Y + y) * X + x]; };
    for (int z = 1; z < Z - 1; z++) for (int y = 1; y < Y - 1; y++) for (int x = 1; x < X - 1; x++)
    {
        bool a = at(x, y, z) < 0;
        auto quad = [&](int q, int r, int s, int t, bool f) { if (f) swap(r, t); outT.insert(outT.end(), {q, r, s, q, s, t}); };
        if (a != (at(x + 1, y, z) < 0)) quad(v(x, y - 1, z - 1), v(x, y, z - 1), v(x, y, z), v(x, y - 1, z), !a);
        if (a != (at(x, y + 1, z) < 0)) quad(v(x - 1, y, z - 1), v(x - 1, y, z), v(x, y, z), v(x, y, z - 1), !a);
        if (a != (at(x, y, z + 1) < 0)) quad(v(x - 1, y - 1, z), v(x, y - 1, z), v(x, y, z), v(x - 1, y, z), !a);
    }
    *nv = outV.size() / 3; *nt = outT.size() / 3;
}
void fetch(float *v, int *t) { copy(outV.begin(), outV.end(), v); copy(outT.begin(), outT.end(), t); }
/// For each point on the surface: normal, material, how pale its mottling is, how open to the light it is.
void attributes(int i, int n, const float *v, float *o)
{
    auto &p = parts[i];
    for (int j = 0; j < n; j++, v += 3, o += 6)
    {
        V q(v[0], v[1], v[2]); const F e = .0016f; int m;
        V N = nrm(V(1, -1, -1) * p.d(q + V(e, -e, -e)) + V(-1, -1, 1) * p.d(q + V(-e, -e, e)) + V(-1, 1, -1) * p.d(q + V(-e, e, -e)) + V(1, 1, 1) * p.d(q + V(e, e, e)));
        p.map(q, m); F ao = 0, s = 1; int mm;
        for (int k = 1; k <= 5; k++) { F h = .0084f * k * k; ao += max(0.f, h - p.raw(q + N * h, mm)) * s; s *= .62f; }
        ao = mix(.06f, 1, cl(1 - ao * 7));
        if (p.dark) ao *= ss(-.45f, -.22f, q.y); // the thigh, blackening down to the shin, which is a shadow
        F mot = m == FLESH ? ss(.25, .6, fbm(q * 13)) : ss(.28, .56, fbm(q * 13));
        F r[] = {N.x, N.y, N.z, (F)m, 1 - mot, ao}; copy(r, r + 6, o);
    }
}
}
