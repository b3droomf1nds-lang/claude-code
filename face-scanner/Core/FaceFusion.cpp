#include "FaceFusion.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace {

struct V3 { float x = 0, y = 0, z = 0; };
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 unit(V3 a) { float l = len(a); return l > 1e-9f ? a * (1 / l) : V3{0, 0, 0}; }

struct Pose {  // p' = R p + t
    double R[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, t[3] = {0, 0, 0};
    V3 rot(V3 p) const {
        return {float(R[0] * p.x + R[1] * p.y + R[2] * p.z), float(R[3] * p.x + R[4] * p.y + R[5] * p.z),
                float(R[6] * p.x + R[7] * p.y + R[8] * p.z)};
    }
    V3 operator()(V3 p) const { V3 q = rot(p); return {q.x + float(t[0]), q.y + float(t[1]), q.z + float(t[2])}; }
};
Pose mul(const Pose &a, const Pose &b) {
    Pose c;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            c.R[i * 3 + j] = 0;
            for (int k = 0; k < 3; k++) c.R[i * 3 + j] += a.R[i * 3 + k] * b.R[k * 3 + j];
        }
        c.t[i] = a.t[i];
        for (int k = 0; k < 3; k++) c.t[i] += a.R[i * 3 + k] * b.t[k];
    }
    return c;
}
Pose inv(const Pose &a) {
    Pose c;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) c.R[i * 3 + j] = a.R[j * 3 + i];
    for (int i = 0; i < 3; i++) {
        c.t[i] = 0;
        for (int k = 0; k < 3; k++) c.t[i] -= c.R[i * 3 + k] * a.t[k];
    }
    return c;
}
Pose expTwist(const double x[6]) {  // small rotation x[0..2], translation x[3..5]
    Pose p;
    double a = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    if (a > 1e-12) {
        double k[3] = {x[0] / a, x[1] / a, x[2] / a}, s = std::sin(a), c = std::cos(a), C = 1 - c;
        double R[9] = {c + k[0] * k[0] * C,        k[0] * k[1] * C - k[2] * s, k[0] * k[2] * C + k[1] * s,
                       k[1] * k[0] * C + k[2] * s, c + k[1] * k[1] * C,        k[1] * k[2] * C - k[0] * s,
                       k[2] * k[0] * C - k[1] * s, k[2] * k[1] * C + k[0] * s, c + k[2] * k[2] * C};
        std::copy(R, R + 9, p.R);
    }
    p.t[0] = x[3]; p.t[1] = x[4]; p.t[2] = x[5];
    return p;
}
// Keep rotations exact: tiny stretch in an input or from rounding compounds when frames are chained.
void orthonormalize(Pose &p) {
    double *R = p.R;
    auto norm = [](double *a) { double l = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); for (int i = 0; i < 3; i++) a[i] /= l; };
    norm(R);
    double d = R[0] * R[3] + R[1] * R[4] + R[2] * R[5];
    for (int i = 0; i < 3; i++) R[3 + i] -= d * R[i];
    norm(R + 3);
    R[6] = R[1] * R[5] - R[2] * R[4]; R[7] = R[2] * R[3] - R[0] * R[5]; R[8] = R[0] * R[4] - R[1] * R[3];
}
bool solve6(double A[6][7]) {
    for (int i = 0; i < 6; i++) {
        int p = i;
        for (int r = i + 1; r < 6; r++) if (std::fabs(A[r][i]) > std::fabs(A[p][i])) p = r;
        if (std::fabs(A[p][i]) < 1e-9) return false;
        if (p != i) for (int c = 0; c < 7; c++) std::swap(A[i][c], A[p][c]);
        for (int r = 0; r < 6; r++) {
            if (r == i) continue;
            double f = A[r][i] / A[i][i];
            for (int c = i; c < 7; c++) A[r][c] -= f * A[i][c];
        }
    }
    for (int i = 0; i < 6; i++) A[i][6] /= A[i][i];
    return true;
}

void parallel(int threads, int n, const std::function<void(int)> &fn) {
    std::atomic<int> next{0};
    auto run = [&] { for (int i; (i = next++) < n;) fn(i); };
    std::vector<std::thread> pool;
    for (int i = 1; i < std::min(threads, n); i++) pool.emplace_back(run);
    run();
    for (auto &t : pool) t.join();
}

// The part of face space that is kept.
constexpr V3 kLo{-112, -135, -125}, kHi{112, 140, 95};
constexpr float kDepthUnit = 0.05f;  // stored depth resolution, mm
// The neck twists separately from the head, so nothing below the chin is used to align.
constexpr float kAlignMinY = -85;

struct Frame {
    int w, h;
    float fx, fy, cx, cy;
    std::vector<uint16_t> depth;
    std::vector<uint8_t> rgb;
    bool tracked = false, used = false;
    Pose ar, pose;
    float rmse = 0, overlap = 0;
};

// Depth cleaned up for use: bad edges removed, plus a smoothed copy and view angle.
struct Prepared {
    std::vector<float> d, smooth, cosv;
    std::vector<V3> n;
};

V3 unproject(const Frame &f, float u, float v, float d) { return {(u - f.cx) / f.fx * d, (v - f.cy) / f.fy * d, d}; }

void prepare(const Frame &f, Prepared &o) {
    const int w = f.w, h = f.h;
    const size_t N = size_t(w) * h;
    o.d.assign(N, 0); o.smooth.assign(N, 0); o.cosv.assign(N, 0); o.n.assign(N, V3{});
    std::vector<uint8_t> bad(N, 0);
    auto raw = [&](int x, int y) { return f.depth[size_t(y) * w + x] * kDepthUnit; };
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float d = raw(x, y);
            if (d < 150 || d > 750) { bad[size_t(y) * w + x] = 1; continue; }
            const float jump = 6 * std::max(1.f, d / 300);
            if ((x + 1 < w && std::fabs(raw(x + 1, y) - d) > jump) || (y + 1 < h && std::fabs(raw(x, y + 1) - d) > jump) ||
                (x > 0 && std::fabs(raw(x - 1, y) - d) > jump) || (y > 0 && std::fabs(raw(x, y - 1) - d) > jump))
                bad[size_t(y) * w + x] = 2;
        }
    for (int y = 1; y < h - 1; y++)
        for (int x = 1; x < w - 1; x++) {
            size_t i = size_t(y) * w + x;
            if (bad[i] || bad[i - 1] == 2 || bad[i + 1] == 2 || bad[i - w] == 2 || bad[i + w] == 2) continue;
            o.d[i] = raw(x, y);
        }
    const int r = 3;
    for (int y = r; y < h - r; y++)
        for (int x = r; x < w - r; x++) {
            size_t i = size_t(y) * w + x;
            float c = o.d[i];
            if (c == 0) continue;
            float s = 0; int k = 0;
            // Symmetric pairs only, so a sloped surface isn't pulled to one side.
            for (int dy = 0; dy <= r; dy++)
                for (int dx = dy == 0 ? 1 : -r; dx <= r; dx++) {
                    float a = o.d[i + dy * w + dx], b = o.d[i - dy * w - dx];
                    if (a > 0 && b > 0 && std::fabs(a + b - 2 * c) < 6) { s += a + b; k += 2; }
                }
            o.smooth[i] = (s + c) / (k + 1);
        }
    for (int y = 2; y < h - 2; y++)
        for (int x = 2; x < w - 2; x++) {
            size_t i = size_t(y) * w + x;
            float l = o.smooth[i - 2], rr = o.smooth[i + 2], u = o.smooth[i - 2 * w], b = o.smooth[i + 2 * w];
            if (o.smooth[i] == 0 || l == 0 || rr == 0 || u == 0 || b == 0) { o.d[i] = 0; continue; }
            V3 n = unit(cross(unproject(f, x, y + 2, b) - unproject(f, x, y - 2, u),
                              unproject(f, x + 2, y, rr) - unproject(f, x - 2, y, l)));
            V3 view = unit(unproject(f, x, y, o.smooth[i]));
            float c = -dot(n, view);
            if (c < 0) { n = n * -1.f; c = -c; }
            if (c < 0.3f) { o.d[i] = 0; continue; }  // grazing readings are unreliable
            o.cosv[i] = c; o.n[i] = n;
        }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (x < 2 || y < 2 || x >= w - 2 || y >= h - 2) o.d[size_t(y) * w + x] = 0;
}

struct Volume {
    float vox, mu;
    int nx, ny, nz;
    std::vector<float> s, w;
    Volume(float voxel, float trunc) : vox(voxel), mu(trunc) {
        nx = int((kHi.x - kLo.x) / vox) + 1; ny = int((kHi.y - kLo.y) / vox) + 1; nz = int((kHi.z - kLo.z) / vox) + 1;
        s.assign(size_t(nx) * ny * nz, 0); w.assign(s.size(), 0);
    }
    size_t at(int x, int y, int z) const { return (size_t(z) * ny + y) * nx + x; }
    V3 pos(int x, int y, int z) const { return {kLo.x + x * vox, kLo.y + y * vox, kLo.z + z * vox}; }

    bool sample(V3 p, float &val, V3 *grad = nullptr, float minW = 0) const {
        float fx = (p.x - kLo.x) / vox, fy = (p.y - kLo.y) / vox, fz = (p.z - kLo.z) / vox;
        if (!(fx >= 0 && fy >= 0 && fz >= 0)) return false;
        int x = int(fx), y = int(fy), z = int(fz);
        if (x >= nx - 1 || y >= ny - 1 || z >= nz - 1) return false;
        fx -= x; fy -= y; fz -= z;
        float c[8];
        for (int i = 0; i < 8; i++) {
            size_t k = at(x + (i & 1), y + (i >> 1 & 1), z + (i >> 2));
            if (w[k] <= minW) return false;
            c[i] = s[k];
        }
        auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
        float a0 = mix(c[0], c[1], fx), a1 = mix(c[2], c[3], fx), a2 = mix(c[4], c[5], fx), a3 = mix(c[6], c[7], fx);
        val = mix(mix(a0, a1, fy), mix(a2, a3, fy), fz);
        if (grad) {
            grad->x = mix(mix(c[1] - c[0], c[3] - c[2], fy), mix(c[5] - c[4], c[7] - c[6], fy), fz) / vox;
            grad->y = mix(a1 - a0, a3 - a2, fz) / vox;
            grad->z = (mix(a2, a3, fy) - mix(a0, a1, fy)) / vox;
        }
        return true;
    }

    // prior: an earlier model; readings that disagree with it count for less.
    void integrate(const Frame &f, const Prepared &p, int threads, const Volume *prior = nullptr) {
        const Pose cam = inv(f.pose);
        constexpr int B = 8;
        const int bz = (nz + B - 1) / B;
        parallel(threads, bz, [&](int bk) {
            for (int bj = 0; bj < ny; bj += B)
                for (int bi = 0; bi < nx; bi += B) {
                    // Skip blocks that are nowhere near a reading.
                    V3 c = cam(pos(bi, bj, bk * B) + V3{B * vox / 2, B * vox / 2, B * vox / 2});
                    float rad = B * vox * 0.87f;
                    if (c.z - rad < 100) continue;
                    float r = rad / (c.z - rad) * f.fx + 2, u = c.x / c.z * f.fx + f.cx, v = c.y / c.z * f.fy + f.cy;
                    int u0 = std::max(0, int(u - r)), u1 = std::min(f.w - 1, int(u + r));
                    int v0 = std::max(0, int(v - r)), v1 = std::min(f.h - 1, int(v + r));
                    bool near = false;
                    float reach = rad + mu + 2;
                    for (int y = v0; y <= v1 && !near; y += 2)
                        for (int x = u0; x <= u1; x += 2) {
                            float d = p.d[size_t(y) * f.w + x];
                            if (d > 0 && std::fabs(d - c.z) < reach) { near = true; break; }
                        }
                    if (!near) continue;
                    for (int z = bk * B; z < std::min(nz, bk * B + B); z++)
                        for (int y = bj; y < std::min(ny, bj + B); y++)
                            for (int x = bi; x < std::min(nx, bi + B); x++) fuse(f, p, cam, x, y, z, prior);
                }
        });
    }
    void fuse(const Frame &f, const Prepared &p, const Pose &cam, int x, int y, int z, const Volume *prior) {
        V3 q = cam(pos(x, y, z));
        if (q.z < 100) return;
        float u = q.x / q.z * f.fx + f.cx, v = q.y / q.z * f.fy + f.cy;
        int iu = int(std::floor(u)), iv = int(std::floor(v));
        if (iu < 1 || iv < 1 || iu >= f.w - 2 || iv >= f.h - 2) return;
        size_t i = size_t(iv) * f.w + iu;
        float d0 = p.d[i], d1 = p.d[i + 1], d2 = p.d[i + f.w], d3 = p.d[i + f.w + 1];
        if (d0 == 0 || d1 == 0 || d2 == 0 || d3 == 0) return;
        float a = u - iu, b = v - iv;
        float d = (d0 * (1 - a) + d1 * a) * (1 - b) + (d2 * (1 - a) + d3 * a) * b;
        float c = p.cosv[i];
        // Distance along the ray, then turned into distance from the surface. The ray
        // distance is capped too: on steep areas a long ray would leave the head again.
        float ray = (d - q.z) * std::sqrt(1 + q.x * q.x / (q.z * q.z) + q.y * q.y / (q.z * q.z));
        if (ray > mu || ray < -mu) return;
        float dist = ray * c;
        float wt = c * c * std::min(1.5f, 90000 / (d * d));
        if (ray < 0) wt *= 1 + 0.9f * ray / mu;
        size_t k = at(x, y, z);
        if (prior && prior->w[k] > 0) { float e = (dist - prior->s[k]) / 1.2f; wt /= 1 + e * e; }
        s[k] = (s[k] * w[k] + dist * wt) / (w[k] + wt);
        w[k] += wt;
    }
};

struct Fit { Pose pose; float rmse = 1e9f, overlap = 0; };

struct Samples { std::vector<V3> p; std::vector<float> w; };
Samples pick(const Frame &f, const Prepared &p, int step) {
    Samples o;
    for (int y = 4; y < f.h - 4; y += step)
        for (int x = 4; x < f.w - 4; x += step) {
            size_t i = size_t(y) * f.w + x;
            if (p.d[i] > 0) { o.p.push_back(unproject(f, x, y, p.smooth[i])); o.w.push_back(p.cosv[i]); }
        }
    return o;
}

Fit measure(const Volume &vol, const Samples &s, const Pose &T, float huber, double *A = nullptr) {
    Fit r; r.pose = T;
    double e2 = 0, sw = 0; int in = 0, total = 0;
    for (size_t i = 0; i < s.p.size(); i++) {
        V3 q = T(s.p[i]);
        if (q.x < kLo.x || q.x > kHi.x || q.y < kAlignMinY || q.y > kHi.y || q.z < kLo.z || q.z > kHi.z) continue;
        total++;
        float d; V3 g;
        if (!vol.sample(q, d, A ? &g : nullptr)) continue;
        in++;
        float w = s.w[i] * (std::fabs(d) > huber ? huber / std::fabs(d) : 1.f);
        e2 += double(w) * d * d; sw += w;
        if (A) {
            V3 c = cross(q, g);
            double J[7] = {c.x, c.y, c.z, g.x, g.y, g.z, -d};
            for (int a = 0; a < 6; a++) for (int b = a; b < 7; b++) A[a * 7 + b] += w * J[a] * J[b];
        }
    }
    if (total > 400 && in > 300) { r.rmse = float(std::sqrt(e2 / sw)); r.overlap = float(in) / total; }
    return r;
}

Fit align(const Volume &vol, const Samples &s, std::vector<Pose> starts, float huber, int iters) {
    Fit best; float bestScore = 1e9f;
    auto score = [&](const Fit &f) { return f.overlap > 0 ? f.rmse + vol.mu * (1 - f.overlap) : 1e9f; };
    if (starts.size() > 1) {
        for (auto &p : starts) { Fit f = measure(vol, s, p, huber); if (score(f) < bestScore) { bestScore = score(f); best = f; } }
        if (bestScore > 1e8f) return best;
        starts = {best.pose};
    }
    Pose T = starts[0];
    for (int it = 0; it < iters; it++) {
        double H[42] = {0};
        Fit f = measure(vol, s, T, huber, H);
        if (f.overlap == 0) return f;
        double A[6][7];
        for (int a = 0; a < 6; a++) for (int b = 0; b < 7; b++) A[a][b] = b >= a ? H[a * 7 + b] : H[b * 7 + a];
        for (int a = 0; a < 6; a++) A[a][a] *= 1.0001;
        if (!solve6(A)) return f;
        double x[6]; for (int a = 0; a < 6; a++) x[a] = A[a][6];
        T = mul(expTwist(x), T); orthonormalize(T);
        double ang = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]), tr = std::sqrt(x[3] * x[3] + x[4] * x[4] + x[5] * x[5]);
        if (ang < 2e-5 && tr < 2e-3) break;
    }
    return measure(vol, s, T, huber);
}

float quantile(std::vector<float> v, float q) {
    if (v.empty()) return 0;
    size_t k = std::min(v.size() - 1, size_t(q * v.size()));
    std::nth_element(v.begin(), v.begin() + k, v.end());
    return v[k];
}

}  // namespace

struct FFScanner {
    std::vector<Frame> frames;
    std::vector<float> pos, nrm;
    std::vector<uint8_t> col;
    std::vector<uint32_t> idx;
    std::string log;

    void clearMesh() { pos.clear(); nrm.clear(); col.clear(); idx.clear(); }

    void extract(const Volume &v, float minW) {  // surface nets, then snap to the zero surface
        std::vector<int> cell(v.s.size(), -1);
        std::vector<V3> P; std::vector<uint32_t> I;
        static const int E[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (int z = 0; z < v.nz - 1; z++) for (int y = 0; y < v.ny - 1; y++) for (int x = 0; x < v.nx - 1; x++) {
            float c[8]; bool ok = true; int neg = 0;
            for (int i = 0; i < 8 && ok; i++) {
                size_t k = v.at(x + (i & 1), y + (i >> 1 & 1), z + (i >> 2));
                ok = v.w[k] > minW; c[i] = v.s[k]; neg += c[i] < 0;
            }
            if (!ok || neg == 0 || neg == 8) continue;
            V3 sum; int n = 0;
            for (auto &e : E) {
                float a = c[e[0]], b = c[e[1]];
                if ((a < 0) == (b < 0)) continue;
                float t = a / (a - b);
                V3 pa{float(e[0] & 1), float(e[0] >> 1 & 1), float(e[0] >> 2)}, pb{float(e[1] & 1), float(e[1] >> 1 & 1), float(e[1] >> 2)};
                sum = sum + pa + (pb - pa) * t; n++;
            }
            V3 q = v.pos(x, y, z) + sum * (v.vox / n);
            float d; V3 g;
            for (int k = 0; k < 2; k++)
                if (v.sample(q, d, &g, minW)) { float gg = dot(g, g); if (gg > 0.1f) { V3 m = g * (-d / gg); if (len(m) < v.vox * .5f) q = q + m; } }
            cell[v.at(x, y, z)] = int(P.size()); P.push_back(q);
        }
        auto quad = [&](int a, int b, int c, int d, bool flip) {
            if (a < 0 || b < 0 || c < 0 || d < 0) return;
            uint32_t q[4] = {uint32_t(a), uint32_t(b), uint32_t(c), uint32_t(d)};
            if (flip) std::swap(q[1], q[3]);
            if (len(P[q[0]] - P[q[2]]) <= len(P[q[1]] - P[q[3]])) I.insert(I.end(), {q[0], q[1], q[2], q[0], q[2], q[3]});
            else I.insert(I.end(), {q[0], q[1], q[3], q[1], q[2], q[3]});
        };
        for (int z = 1; z < v.nz - 1; z++) for (int y = 1; y < v.ny - 1; y++) for (int x = 1; x < v.nx - 1; x++) {
            size_t k = v.at(x, y, z);
            if (v.w[k] <= minW) continue;
            bool in = v.s[k] < 0;
            auto cross0 = [&](size_t o) { return v.w[o] > minW && (v.s[o] < 0) != in; };
            if (cross0(k + 1)) quad(cell[v.at(x, y - 1, z - 1)], cell[v.at(x, y, z - 1)], cell[v.at(x, y, z)], cell[v.at(x, y - 1, z)], !in);
            if (cross0(k + v.nx)) quad(cell[v.at(x - 1, y, z - 1)], cell[v.at(x - 1, y, z)], cell[v.at(x, y, z)], cell[v.at(x, y, z - 1)], !in);
            if (cross0(k + size_t(v.nx) * v.ny)) quad(cell[v.at(x - 1, y - 1, z)], cell[v.at(x, y - 1, z)], cell[v.at(x, y, z)], cell[v.at(x - 1, y, z)], !in);
        }
        // Keep only the biggest connected piece.
        std::vector<uint32_t> par(P.size()); std::iota(par.begin(), par.end(), 0u);
        auto find = [&](uint32_t a) { while (par[a] != a) a = par[a] = par[par[a]]; return a; };
        for (size_t i = 0; i < I.size(); i += 3) { par[find(I[i])] = find(I[i + 1]); par[find(I[i])] = find(I[i + 2]); }
        std::vector<int> cnt(P.size(), 0);
        for (uint32_t i : I) cnt[find(i)]++;
        if (P.empty()) return;
        uint32_t big = uint32_t(std::max_element(cnt.begin(), cnt.end()) - cnt.begin());
        std::vector<int> map(P.size(), -1);
        for (uint32_t i : I) {
            if (find(i) != big) continue;
            if (map[i] < 0) { map[i] = int(pos.size() / 3); pos.insert(pos.end(), {P[i].x, P[i].y, P[i].z}); }
            idx.push_back(uint32_t(map[i]));
        }
    }

    void normals() {
        std::vector<V3> n(pos.size() / 3);
        auto p = [&](uint32_t i) { return V3{pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]}; };
        for (size_t i = 0; i < idx.size(); i += 3) {
            V3 c = cross(p(idx[i + 1]) - p(idx[i]), p(idx[i + 2]) - p(idx[i]));
            for (int k = 0; k < 3; k++) n[idx[i + k]] = n[idx[i + k]] + c;
        }
        nrm.clear();
        for (auto &v : n) { V3 u = unit(v); nrm.insert(nrm.end(), {u.x, u.y, u.z}); }
    }

    FFResult run(FFParams prm, const std::function<void(float)> &tick) {
        FFResult res{}; res.frames_in = int(frames.size());
        clearMesh(); log.clear();
        auto fail = [&](const char *m) { std::snprintf(res.message, sizeof res.message, "%s", m); return res; };
        const int th = std::max(1, prm.threads), n = int(frames.size());
        // Reference: the tracked frame looking most directly at the camera.
        int ref = -1; double bestZ = -2;
        for (int i = 0; i < n; i++) {
            frames[i].used = false; frames[i].rmse = 0; frames[i].overlap = 0;
            if (!frames[i].tracked) continue;
            double facing = -frames[i].ar.R[8];  // camera forward . face forward
            if (facing > bestZ) { bestZ = facing; ref = i; }
        }
        if (ref < 0) return fail("No face was tracked. Check the light and distance, then scan again.");
        Prepared pp;
        // 1. Coarse pass: walk outwards from the reference frame, aligning as we go.
        {
            Volume vol(3, 14);
            frames[ref].pose = frames[ref].ar; frames[ref].used = true;
            prepare(frames[ref], pp); vol.integrate(frames[ref], pp, th);
            int done = 0;
            for (int dir : {1, -1}) {
                int prev = ref; Pose vel;  // vel: last frame-to-frame motion
                for (int i = ref + dir; i >= 0 && i < n; i += dir) {
                    Frame &f = frames[i], &q = frames[prev];
                    std::vector<Pose> st{q.pose, mul(q.pose, vel)};
                    if (f.tracked) {
                        st.push_back(f.ar);
                        if (q.tracked) st.push_back(mul(mul(q.pose, inv(q.ar)), f.ar));
                    }
                    prepare(f, pp);
                    Fit fit = align(vol, pick(f, pp, 5), st, 3, 20);
                    f.rmse = fit.rmse; f.overlap = fit.overlap;
                    if (fit.overlap > 0.55f && fit.rmse < 3) {
                        f.pose = fit.pose; f.used = true;
                        vel = std::abs(i - prev) == 1 ? mul(inv(q.pose), f.pose) : Pose();
                        vol.integrate(f, pp, th); prev = i;
                    }
                    tick(0.35f * ++done / n);
                }
            }
        }
        // 2. Refine: rebuild from all frames, then re-align every frame to that model.
        const float vox = std::min(3.f, std::max(0.6f, prm.voxel_mm)), mu = std::max(4.f, 4 * vox);
        const int passes = std::max(1, prm.refine_passes);
        Volume prior(vox, mu);
        for (int pass = 0; pass <= passes; pass++) {
            Volume vol(vox, mu);
            for (int i = 0; i < n; i++) if (frames[i].used) {
                prepare(frames[i], pp);
                vol.integrate(frames[i], pp, th, pass > 0 ? &prior : nullptr);
            }
            prior = std::move(vol);
            tick(0.35f + 0.45f * (pass + 0.5f) / (passes + 1));
            if (pass == passes) break;
            parallel(th, n, [&](int i) {
                Frame &f = frames[i]; if (!f.used) return;
                Prepared q; prepare(f, q);
                Fit fit = align(prior, pick(f, q, 4), {f.pose}, 1, 15);
                f.rmse = fit.rmse; f.overlap = fit.overlap;
                if (fit.overlap > 0) f.pose = fit.pose;
            });
            std::vector<float> e; for (auto &f : frames) if (f.used) e.push_back(f.rmse);
            float lim = std::max(0.35f, quantile(e, 0.5f) * 1.8f);
            for (auto &f : frames) if (f.used && (f.rmse > lim || f.overlap < 0.5f)) f.used = false;
            tick(0.35f + 0.45f * (pass + 1.f) / (passes + 1));
        }
        std::vector<float> e; for (auto &f : frames) if (f.used) { e.push_back(f.rmse); res.frames_used++; }
        res.align_rmse_mm = quantile(e, 0.5f);
        char line[96];
        for (int i = 0; i < n; i++) {
            std::snprintf(line, sizeof line, "%d, %d, %.3f, %.2f, %s\n", i, frames[i].used, frames[i].rmse > 1e6f ? -1.f : frames[i].rmse, frames[i].overlap, frames[i].tracked ? "tracked" : "lost");
            log += line;
        }
        if (res.frames_used < 5) return fail("Too few usable frames. Hold still, stay about 30 cm away and turn slowly.");
        extract(prior, std::min(1.f, 0.08f * res.frames_used * 0.5f));
        if (idx.empty()) return fail("No surface could be built from this scan.");
        normals();
        tick(0.85f);
        // 3. Split-half check: do two halves of the scan agree?
        {
            const size_t nv = pos.size() / 3;
            std::vector<float> a(nv, NAN), diff;
            for (int half = 0; half < 2; half++) {
                Volume v(vox, mu); int k = 0;
                for (auto &f : frames) if (f.used && (k++ / 4) % 2 == half) { prepare(f, pp); v.integrate(f, pp, th, &prior); }
                for (size_t i = 0; i < nv; i++) {
                    float d; bool ok = v.sample({pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]}, d);
                    if (half == 0) a[i] = ok ? d : NAN;
                    else if (ok && !std::isnan(a[i])) diff.push_back(std::fabs(d - a[i]));
                }
            }
            res.repeat_p50_mm = quantile(diff, 0.5f); res.repeat_p90_mm = quantile(diff, 0.9f);
        }
        tick(0.92f);
        colorize(th);
        tick(1);
        res.ok = 1; res.vertices = int(pos.size() / 3); res.triangles = int(idx.size() / 3);
        return res;
    }

    void colorize(int th) {
        const int nv = int(pos.size() / 3);
        std::vector<float> acc(size_t(nv) * 4, 0);
        for (auto &f : frames) {
            if (!f.used || f.rgb.empty()) continue;
            Pose cam = inv(f.pose);
            parallel(th, 16, [&](int part) {
                for (int i = int(int64_t(nv) * part / 16); i < int(int64_t(nv) * (part + 1) / 16); i++) {
                    V3 q = cam({pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]}), nn = cam.rot({nrm[i * 3], nrm[i * 3 + 1], nrm[i * 3 + 2]});
                    if (q.z < 100) continue;
                    float c = -dot(nn, unit(q));
                    if (c < 0.25f) continue;
                    float u = q.x / q.z * f.fx + f.cx, v = q.y / q.z * f.fy + f.cy;
                    int x = int(u), y = int(v);
                    if (u < 0 || v < 0 || x >= f.w - 1 || y >= f.h - 1) continue;
                    size_t k = size_t(y) * f.w + x;
                    if (std::fabs(f.depth[k] * kDepthUnit - q.z) > 5) continue;
                    float a = u - x, b = v - y, w = c * c; w *= w * w;  // strongly prefer head-on views
                    for (int ch = 0; ch < 3; ch++) {
                        float t = (f.rgb[k * 3 + ch] * (1 - a) + f.rgb[k * 3 + 3 + ch] * a) * (1 - b) +
                                  (f.rgb[(k + f.w) * 3 + ch] * (1 - a) + f.rgb[(k + f.w) * 3 + 3 + ch] * a) * b;
                        acc[size_t(i) * 4 + ch] += w * t;
                    }
                    acc[size_t(i) * 4 + 3] += w;
                }
            });
        }
        col.resize(size_t(nv) * 3);
        for (int i = 0; i < nv; i++) for (int ch = 0; ch < 3; ch++)
            col[size_t(i) * 3 + ch] = acc[size_t(i) * 4 + 3] > 0 ? uint8_t(std::min(255.f, acc[size_t(i) * 4 + ch] / acc[size_t(i) * 4 + 3] + .5f)) : 180;
    }
};

extern "C" {

FFParams ff_default_params(void) { return {1.0f, 3, std::max(2, int(std::thread::hardware_concurrency()))}; }
FFScanner *ff_create(void) { return new FFScanner; }
void ff_destroy(FFScanner *s) { delete s; }
void ff_clear(FFScanner *s) { std::vector<Frame>().swap(s->frames); s->clearMesh(); s->log.clear(); }
int ff_frame_count(const FFScanner *s) { return int(s->frames.size()); }

void ff_add_frame(FFScanner *s, const float *depth, int w, int h, int stride, float fx, float fy, float cx, float cy,
                  const uint8_t *Y, int yw, int yh, int ys, const uint8_t *C, int cs, const float *T) {
    Frame f; f.w = w; f.h = h; f.fx = fx; f.fy = fy; f.cx = cx; f.cy = cy;
    f.depth.resize(size_t(w) * h);
    for (int y = 0; y < h; y++) {
        const float *row = reinterpret_cast<const float *>(reinterpret_cast<const char *>(depth) + size_t(y) * stride);
        for (int x = 0; x < w; x++) {
            float mm = row[x] * 1000;
            f.depth[size_t(y) * w + x] = mm > 0 && mm < 3000 ? uint16_t(mm / kDepthUnit + .5f) : 0;  // NaN fails both tests
        }
    }
    if (Y && C) {
        f.rgb.resize(size_t(w) * h * 3);
        auto clip = [](float v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v + .5f); };
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int sx = std::min(yw - 1, int((x + .5f) * yw / w)), sy = std::min(yh - 1, int((y + .5f) * yh / h));
                const uint8_t *c = C + size_t(sy / 2) * cs + (sx / 2) * 2;
                float l = Y[size_t(sy) * ys + sx], cb = c[0] - 128.f, cr = c[1] - 128.f;
                uint8_t *o = &f.rgb[(size_t(y) * w + x) * 3];
                o[0] = clip(l + 1.402f * cr); o[1] = clip(l - 0.3441f * cb - 0.7141f * cr); o[2] = clip(l + 1.772f * cb);
            }
    }
    if (T) {
        f.tracked = true;
        for (int r = 0; r < 3; r++) { for (int c = 0; c < 3; c++) f.ar.R[r * 3 + c] = T[c * 4 + r]; f.ar.t[r] = T[12 + r] * 1000.0; }
        orthonormalize(f.ar);
    }
    s->frames.push_back(std::move(f));
}

FFResult ff_process(FFScanner *s, FFParams p, FFProgress cb, void *user) {
    return s->run(p, [&](float f) { if (cb) cb(f, user); });
}
void ff_mesh_size(const FFScanner *s, long *v, long *t) { *v = long(s->pos.size() / 3); *t = long(s->idx.size() / 3); }
const float *ff_positions(const FFScanner *s) { return s->pos.data(); }
const float *ff_normals(const FFScanner *s) { return s->nrm.data(); }
const uint8_t *ff_colors(const FFScanner *s) { return s->col.data(); }
const uint32_t *ff_indices(const FFScanner *s) { return s->idx.data(); }
const char *ff_log(const FFScanner *s) { return s->log.c_str(); }

int ff_write_ply(const FFScanner *s, const char *path) {
    FILE *f = std::fopen(path, "wb"); if (!f) return 0;
    size_t nv = s->pos.size() / 3, nt = s->idx.size() / 3;
    std::fprintf(f, "ply\nformat binary_little_endian 1.0\ncomment units mm\nelement vertex %zu\nproperty float x\nproperty float y\nproperty float z\n"
                    "property float nx\nproperty float ny\nproperty float nz\nproperty uchar red\nproperty uchar green\nproperty uchar blue\n"
                    "element face %zu\nproperty list uchar int vertex_indices\nend_header\n", nv, nt);
    for (size_t i = 0; i < nv; i++) { std::fwrite(&s->pos[i * 3], 4, 3, f); std::fwrite(&s->nrm[i * 3], 4, 3, f); std::fwrite(&s->col[i * 3], 1, 3, f); }
    for (size_t i = 0; i < nt; i++) { uint8_t k = 3; std::fwrite(&k, 1, 1, f); std::fwrite(&s->idx[i * 3], 4, 3, f); }
    bool bad = std::ferror(f); return std::fclose(f) == 0 && !bad;
}
int ff_write_obj(const FFScanner *s, const char *path) {
    FILE *f = std::fopen(path, "w"); if (!f) return 0;
    std::fprintf(f, "# units mm\n");
    for (size_t i = 0; i < s->pos.size(); i += 3)
        std::fprintf(f, "v %.4f %.4f %.4f %.4f %.4f %.4f\n", s->pos[i], s->pos[i + 1], s->pos[i + 2], s->col[i] / 255.f, s->col[i + 1] / 255.f, s->col[i + 2] / 255.f);
    for (size_t i = 0; i < s->idx.size(); i += 3) std::fprintf(f, "f %u %u %u\n", s->idx[i] + 1, s->idx[i + 1] + 1, s->idx[i + 2] + 1);
    bool bad = std::ferror(f); return std::fclose(f) == 0 && !bad;
}
int ff_write_stl(const FFScanner *s, const char *path) {
    FILE *f = std::fopen(path, "wb"); if (!f) return 0;
    char head[80] = "face scan, units mm"; std::fwrite(head, 1, 80, f);
    uint32_t nt = uint32_t(s->idx.size() / 3); std::fwrite(&nt, 4, 1, f);
    auto p = [&](uint32_t i) { return V3{s->pos[i * 3], s->pos[i * 3 + 1], s->pos[i * 3 + 2]}; };
    for (uint32_t i = 0; i < nt; i++) {
        V3 v[4] = {{}, p(s->idx[i * 3]), p(s->idx[i * 3 + 1]), p(s->idx[i * 3 + 2])};
        v[0] = unit(cross(v[2] - v[1], v[3] - v[1])); uint16_t z = 0;
        std::fwrite(v, 4, 12, f); std::fwrite(&z, 2, 1, f);
    }
    bool bad = std::ferror(f); return std::fclose(f) == 0 && !bad;
}
}
