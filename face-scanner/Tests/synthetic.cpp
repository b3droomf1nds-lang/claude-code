// Scans a made-up head whose exact shape is known, with sensor-like noise, and
// measures how far the rebuilt surface is from the truth.
#include "../Core/FaceFusion.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>
using std::vector;
struct P { double x, y, z; };
static double smin(double a, double b, double k) { double h = std::max(k - std::fabs(a - b), 0.0) / k; return std::min(a, b) - h * h * k / 4; }
static double ell(P p, P c, P r) {
    double x = (p.x - c.x) / r.x, y = (p.y - c.y) / r.y, z = (p.z - c.z) / r.z, k0 = std::sqrt(x * x + y * y + z * z);
    double a = x / r.x, b = y / r.y, c2 = z / r.z, k1 = std::sqrt(a * a + b * b + c2 * c2);
    return k1 < 1e-9 ? -r.z : k0 * (k0 - 1) / k1;
}
static double head(P p) {  // slightly asymmetric on purpose, so mirroring would show
    double d = ell(p, {0, 20, -40}, {76, 112, 95});
    d = smin(d, ell(p, {0, -62, 22}, {34, 26, 28}), 25);
    d = smin(d, ell(p, {1.5, -4, 58}, {11, 24, 20}), 12);
    d = smin(d, ell(p, {0, -14, 66}, {16, 9, 12}), 8);
    d = smin(d, ell(p, {0, -40, 48}, {25, 6, 9}), 6);
    d = smin(d, ell(p, {36, 0, 28}, {20, 14, 16}), 14);
    d = smin(d, ell(p, {-34, 0, 28}, {20, 14, 14}), 14);
    d = smin(d, ell(p, {80, 5, -45}, {7, 30, 17}), 5);
    d = smin(d, ell(p, {-80, 5, -45}, {7, 30, 17}), 5);
    return d;
}
static P grad(P p) { double e = 1e-3; return {(head({p.x + e, p.y, p.z}) - head({p.x - e, p.y, p.z})) / (2 * e), (head({p.x, p.y + e, p.z}) - head({p.x, p.y - e, p.z})) / (2 * e), (head({p.x, p.y, p.z + e}) - head({p.x, p.y, p.z - e})) / (2 * e)}; }
struct M { double r[9], t[3]; P operator()(P p) const { return {r[0]*p.x+r[1]*p.y+r[2]*p.z+t[0], r[3]*p.x+r[4]*p.y+r[5]*p.z+t[1], r[6]*p.x+r[7]*p.y+r[8]*p.z+t[2]}; } };
static M view(double yaw, double pitch, double dist, P off) {  // camera orbiting the head
    double cy = cos(yaw), sy = sin(yaw), cp = cos(pitch), sp = sin(pitch);
    P back{sy * cp, sp, cy * cp}, right{cy, 0, -sy}, up{back.y * right.z - back.z * right.y, back.z * right.x - back.x * right.z, back.x * right.y - back.y * right.x};
    return {{right.x, -up.x, -back.x, right.y, -up.y, -back.y, right.z, -up.z, -back.z}, {back.x * dist + off.x, back.y * dist + off.y, back.z * dist + off.z}};
}
static double med(vector<double> v, double q) { if (v.empty()) return 99; size_t k = std::min(v.size() - 1, size_t(q * v.size())); std::nth_element(v.begin(), v.begin() + k, v.end()); return v[k]; }

// Rigidly line the result up with the truth before measuring (the scan's own axes are arbitrary).
static void fitTruth(vector<P> &v) {
    for (int it = 0; it < 25; it++) {
        double A[6][7] = {{0}};
        for (size_t i = 0; i < v.size(); i += 7) {
            P p = v[i], g = grad(p); double d = head(p); if (std::fabs(d) > 5) continue;
            double J[7] = {p.y*g.z-p.z*g.y, p.z*g.x-p.x*g.z, p.x*g.y-p.y*g.x, g.x, g.y, g.z, -d};
            for (int a = 0; a < 6; a++) for (int b = 0; b < 7; b++) A[a][b] += J[a] * J[b];
        }
        for (int i = 0; i < 6; i++) { A[i][i] += 1e-6; for (int r = 0; r < 6; r++) if (r != i) { double f = A[r][i] / A[i][i]; for (int c = 0; c < 7; c++) A[r][c] -= f * A[i][c]; } }
        double x[6]; for (int i = 0; i < 6; i++) x[i] = A[i][6] / A[i][i];
        for (auto &p : v) p = {p.x + x[1]*p.z - x[2]*p.y + x[3], p.y + x[2]*p.x - x[0]*p.z + x[4], p.z + x[0]*p.y - x[1]*p.x + x[5]};
    }
}

int main(int argc, char **argv) {
    double noise = argc > 1 ? atof(argv[1]) : 1, voxel = argc > 2 ? atof(argv[2]) : 1;
    const int W = 640, H = 480; const double F = 590;
    vector<P> path;  // yaw, pitch, time: straight, left, right, up, down
    auto leg = [&](double y0, double p0, double y1, double p1, int n) { for (int i = 0; i < n; i++) path.push_back({y0 + (y1 - y0) * i / n, p0 + (p1 - p0) * i / n, 0}); };
    leg(0, 0, 0, 0, 6); leg(0, 0, 75, 0, 36); leg(75, 0, 0, 0, 24); leg(0, 0, -75, 0, 36); leg(-75, 0, 0, 0, 24); leg(0, 0, 0, 28, 14); leg(0, 28, 0, -28, 24);
    FFScanner *s = ff_create();
    vector<vector<float>> D(path.size()); vector<M> gt(path.size());
    auto truth = [&](size_t k) { return view(path[k].x * M_PI / 180, path[k].y * M_PI / 180, 320 + 12 * sin(k * .07), {6 * sin(k * .11), 5 * cos(k * .05), 0}); };
    std::atomic<int> nx{0};
    auto render = [&] { for (int k; (k = nx++) < int(path.size());) {
        std::mt19937 g(k + 1); std::normal_distribution<double> N(0, 1);
        gt[k] = truth(k);
        auto &d = D[k]; d.assign(W * H, NAN);
        const int G = 8, gw = W / G + 2; vector<double> low(gw * (H / G + 2)); for (auto &v : low) v = N(g);
        P o = {gt[k].t[0], gt[k].t[1], gt[k].t[2]};
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            P c{(x - W / 2.) / F, (y - H / 2.) / F, 1}, e = gt[k](c); P dir{e.x - o.x, e.y - o.y, e.z - o.z};
            double L = std::sqrt(c.x * c.x + c.y * c.y + 1), t = 180; bool hit = false;
            { P oc{o.x, o.y - 5, o.z + 20}; double A = L * L, B = oc.x * dir.x + oc.y * dir.y + oc.z * dir.z, Q = B * B - A * (oc.x * oc.x + oc.y * oc.y + oc.z * oc.z - 135. * 135.); if (Q < 0) continue; t = std::max(100., (-B - std::sqrt(Q)) / A); }
            for (int i = 0; i < 90 && t < 560; i++) { double h = head({o.x + dir.x * t, o.y + dir.y * t, o.z + dir.z * t}); if (h < 1e-3) { hit = true; break; } t += h / L * .9; }
            if (!hit) continue;
            double a = double(x % G) / G, b = double(y % G) / G; int i = (y / G) * gw + x / G;
            double corr = (low[i] * (1 - a) + low[i + 1] * a) * (1 - b) + (low[i + gw] * (1 - a) + low[i + gw + 1] * a) * b;
            t += noise * (0.35 * N(g) + 0.55 * corr) * (t * t / 90000);          // random + blotchy noise
            if (noise > 0) { double q = 0.35 * t * t / 90000; t = std::round(t / q) * q; }  // depth steps
            d[y * W + x] = float(t / 1000);
        }
    } };
    const char *cache = getenv("DEPTH_CACHE");
    FILE *cf = cache ? fopen(cache, "rb") : nullptr;
    { vector<std::thread> t; if (!cf) for (int i = 0; i < 4; i++) t.emplace_back(render); for (auto &q : t) q.join(); }
    for (size_t k = 0; k < path.size(); k++) if (cf) { D[k].resize(W * H); gt[k] = truth(k); if (fread(D[k].data(), 4, W * H, cf) != size_t(W * H)) return 2; }
    if (cf) fclose(cf); else if (cache && (cf = fopen(cache, "wb"))) { for (auto &d : D) fwrite(d.data(), 4, d.size(), cf); fclose(cf); }
    std::mt19937 g(99); std::normal_distribution<double> N(0, 1);
    vector<uint8_t> Y(W * H, 150), C(W * H / 2, 128);
    P bias{0, 0, 0};
    for (size_t k = 0; k < path.size(); k++) {
        bias = {bias.x * .9 + N(g) * .7, bias.y * .9 + N(g) * .7, bias.z * .9 + N(g) * .7};  // wandering tracker error
        double w[3] = {N(g) * .012, N(g) * .012, N(g) * .012}; const M &m = gt[k]; float T[16] = {0}; T[15] = 1;
        for (int c = 0; c < 3; c++) { double v[3] = {m.r[c], m.r[3 + c], m.r[6 + c]};
            T[c*4] = float(v[0] + w[1]*v[2] - w[2]*v[1]); T[c*4+1] = float(v[1] + w[2]*v[0] - w[0]*v[2]); T[c*4+2] = float(v[2] + w[0]*v[1] - w[1]*v[0]); }
        T[12] = float((m.t[0] + bias.x + w[1]*m.t[2] - w[2]*m.t[1]) / 1000); T[13] = float((m.t[1] + bias.y + w[2]*m.t[0] - w[0]*m.t[2]) / 1000); T[14] = float((m.t[2] + bias.z + w[0]*m.t[1] - w[1]*m.t[0]) / 1000);
        bool lost = std::fabs(path[k].x) > 48;  // face tracking drops out in profile
        ff_add_frame(s, D[k].data(), W, H, W * 4, F, F, W / 2., H / 2., Y.data(), W, H, W, C.data(), W, lost ? nullptr : T);
    }
    vector<double> one;  // what a single depth frame would give
    for (int y = 0; y < H; y += 3) for (int x = 0; x < W; x += 3) { float d = D[2][y * W + x]; if (d > 0) { double z = d * 1000; one.push_back(std::fabs(head(gt[2]({(x - W / 2.) / F * z, (y - H / 2.) / F * z, z})))); } }
    auto t0 = std::chrono::steady_clock::now();
    FFParams p = ff_default_params(); p.voxel_mm = float(voxel); p.threads = 4;
    FFResult r = ff_process(s, p, nullptr, nullptr);
    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    printf("ok=%d %s frames %d/%d verts %d tris %d  %.1fs\n", r.ok, r.message, r.frames_used, r.frames_in, r.vertices, r.triangles, sec);
    if (getenv("LOG")) puts(ff_log(s));
    if (!r.ok) return 1;
    vector<P> v; const float *q = ff_positions(s); for (int i = 0; i < r.vertices; i++) v.push_back({q[i*3], q[i*3+1], q[i*3+2]});
    // winding: normals must point out of the head
    const float *nn = ff_normals(s); int out = 0; for (int i = 0; i < r.vertices; i++) { P h = grad(v[i]); out += h.x*nn[i*3] + h.y*nn[i*3+1] + h.z*nn[i*3+2] > 0; }
    fitTruth(v);
    vector<double> e, face; double sg = 0, lo[3] = {1e9,1e9,1e9}, hi[3] = {-1e9,-1e9,-1e9};
    for (auto &a : v) { double d = head(a); e.push_back(std::fabs(d)); sg += d; if (std::fabs(a.x) < 55 && a.y > -75 && a.y < 70 && a.z > 10) face.push_back(std::fabs(d)); lo[0] = std::min(lo[0], a.x); hi[0] = std::max(hi[0], a.x); lo[2] = std::min(lo[2], a.z); }
    double sc = sg / v.size();
    printf("single frame  median %.3f  p95 %.3f mm\nwhole scan    median %.3f  p95 %.3f mm  bias %+.3f\nfront of face median %.3f  p95 %.3f mm\n", med(one,.5), med(one,.95), med(e,.5), med(e,.95), sc, med(face,.5), med(face,.95));
    printf("app reports   align %.3f  repeat p50 %.3f p90 %.3f\nwidth %.1f..%.1f back to z %.1f  outward normals %.1f%%\n", r.align_rmse_mm, r.repeat_p50_mm, r.repeat_p90_mm, lo[0], hi[0], lo[2], 100. * out / r.vertices);
    if (argc > 3) { std::string b = argv[3]; ff_write_ply(s, (b + ".ply").c_str()); ff_write_obj(s, (b + ".obj").c_str()); ff_write_stl(s, (b + ".stl").c_str()); }
    bool pass = r.frames_used > r.frames_in * .8 && med(face,.5) < .3 && med(face,.95) < .9 && med(e,.95) < 1.2 && out > r.vertices * .98;
    puts(pass ? "PASS" : "FAIL"); ff_destroy(s); return !pass;
}
