#include "p2_postprocess.hpp"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>

namespace p2_psp {
namespace {

constexpr int kBlockSize = 16;
constexpr int kSearchRadius = 8;

[[nodiscard]] inline int px_luma(std::uint32_t abgr) noexcept {
    const int r = static_cast<int>(abgr & 0xFFu);
    const int g = static_cast<int>((abgr >> 8u) & 0xFFu);
    const int b = static_cast<int>((abgr >> 16u) & 0xFFu);
    return (r + (g << 1) + b) >> 2;
}

[[nodiscard]] inline int px_sad(std::uint32_t a, std::uint32_t b) noexcept {
    const int dr = std::abs(static_cast<int>(a & 0xFFu) - static_cast<int>(b & 0xFFu));
    const int dg = std::abs(static_cast<int>((a >> 8u) & 0xFFu) - static_cast<int>((b >> 8u) & 0xFFu));
    const int db = std::abs(static_cast<int>((a >> 16u) & 0xFFu) - static_cast<int>((b >> 16u) & 0xFFu));
    return dr + dg + db;
}

[[nodiscard]] inline std::uint32_t sample_bilinear_clamped(
    const std::uint32_t *img, int w, int h, float fx, float fy) noexcept {
    const float cx = std::clamp(fx, 0.0f, static_cast<float>(w - 1));
    const float cy = std::clamp(fy, 0.0f, static_cast<float>(h - 1));
    const int x0 = static_cast<int>(cx);
    const int y0 = static_cast<int>(cy);
    const int x1 = std::min(x0 + 1, w - 1);
    const int y1 = std::min(y0 + 1, h - 1);
    const int tx = static_cast<int>((cx - static_cast<float>(x0)) * 256.0f);
    const int ty = static_cast<int>((cy - static_cast<float>(y0)) * 256.0f);

    const std::uint32_t p00 = img[y0 * w + x0];
    const std::uint32_t p10 = img[y0 * w + x1];
    const std::uint32_t p01 = img[y1 * w + x0];
    const std::uint32_t p11 = img[y1 * w + x1];

    const auto interp_ch = [&](int shift) -> std::uint32_t {
        const int c00 = static_cast<int>((p00 >> shift) & 0xFFu);
        const int c10 = static_cast<int>((p10 >> shift) & 0xFFu);
        const int c01 = static_cast<int>((p01 >> shift) & 0xFFu);
        const int c11 = static_cast<int>((p11 >> shift) & 0xFFu);
        const int top = c00 + (((c10 - c00) * tx) >> 8);
        const int bot = c01 + (((c11 - c01) * tx) >> 8);
        return static_cast<std::uint32_t>(std::clamp(top + (((bot - top) * ty) >> 8), 0, 255));
    };
    return interp_ch(0) | (interp_ch(8) << 8u) | (interp_ch(16) << 16u) | 0xFF000000u;
}

[[nodiscard]] inline std::uint32_t lerp_rgba(std::uint32_t a, std::uint32_t b, int w_b_256) noexcept {
    const int w_a = 256 - w_b_256;
    const std::uint32_t r = ((a & 0xFFu) * w_a + (b & 0xFFu) * w_b_256) >> 8u;
    const std::uint32_t g = (((a >> 8u) & 0xFFu) * w_a + ((b >> 8u) & 0xFFu) * w_b_256) >> 8u;
    const std::uint32_t bl = (((a >> 16u) & 0xFFu) * w_a + ((b >> 16u) & 0xFFu) * w_b_256) >> 8u;
    return r | (g << 8u) | (bl << 16u) | 0xFF000000u;
}

[[nodiscard]] inline int block_sad(
    const std::uint32_t *prev, const std::uint32_t *curr, int w, int h, int bx, int by, int dx, int dy) noexcept {
    int sad = 0;
    for (int y = 0; y < kBlockSize; y += 2) {
        const int cy = by + y;
        const int py = std::clamp(cy - dy, 0, h - 1);
        for (int x = 0; x < kBlockSize; x += 2) {
            const int cx = bx + x;
            const int px = std::clamp(cx - dx, 0, w - 1);
            sad += px_sad(curr[cy * w + cx], prev[py * w + px]);
        }
    }
    return sad;
}

inline void easu_tap(
    float &ar, float &ag, float &ab, float &aw, float fx, float fy, float dir_x, float dir_y, float len_x, float len_y,
    float clp, const std::uint32_t px) noexcept {
    // Rotate sample offset into edge-aligned coordinate frame and scale by anisotropic kernel extent.
    const float rx = fx * dir_x + fy * dir_y;
    const float ry = fx * (-dir_y) + fy * dir_x;
    const float sx = rx * len_x;
    const float sy = ry * len_y;
    const float d2 = std::min(sx * sx + sy * sy, clp);
    // AMD FidelityFX FSR 1.0 Lanczos2-like fast polynomial approximation (lob = -0.5, clp = 4.0).
    const float w_b = 0.4f * d2 - 1.0f;
    const float w_a = (-0.5f) * d2 - 1.0f;
    const float w = (1.5625f * w_b * w_b - 0.5625f) * (w_a * w_a);
    ar += static_cast<float>(px & 0xFFu) * w;
    ag += static_cast<float>((px >> 8u) & 0xFFu) * w;
    ab += static_cast<float>((px >> 16u) & 0xFFu) * w;
    aw += w;
}

[[nodiscard]] inline float fast_rsqrt(float x) noexcept {
    float half = 0.5f * x;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &x, sizeof(bits));
    bits = 0x5f3759dfu - (bits >> 1u);
    std::memcpy(&x, &bits, sizeof(x));
    return x * (1.5f - half * x * x);
}

} // namespace

void FrameInterpolator::prepare_motion(const std::uint32_t *prev, const std::uint32_t *curr, int width, int height) {
    width_ = width;
    height_ = height;
    blocks_x_ = (width + kBlockSize - 1) / kBlockSize;
    blocks_y_ = (height + kBlockSize - 1) / kBlockSize;
    mvs_.assign(static_cast<std::size_t>(blocks_x_ * blocks_y_), BlockMv{});
    scene_cut_ = false;
    if (prev == nullptr || curr == nullptr) return;

    int high_diff_blocks = 0;
    for (int by_i = 0; by_i < blocks_y_; ++by_i) {
        const int by = by_i * kBlockSize;
        for (int bx_i = 0; bx_i < blocks_x_; ++bx_i) {
            const int bx = bx_i * kBlockSize;
            const int sad0 = block_sad(prev, curr, width, height, bx, by, 0, 0);
            // Guard static UI/text and tiny sub-pixel shimmer from false motion vectors.
            if (sad0 <= 64 * 12) continue;

            int best_sad = sad0;
            int best_dx = 0;
            int best_dy = 0;
            for (int step = 4; step >= 1; step >>= 1) {
                const int cx = best_dx;
                const int cy = best_dy;
                for (int oy = -step; oy <= step; oy += step) {
                    for (int ox = -step; ox <= step; ox += step) {
                        if (ox == 0 && oy == 0) continue;
                        const int nx = cx + ox;
                        const int ny = cy + oy;
                        if (std::abs(nx) > kSearchRadius || std::abs(ny) > kSearchRadius) continue;
                        const int s = block_sad(prev, curr, width, height, bx, by, nx, ny);
                        if (s < best_sad) {
                            best_sad = s;
                            best_dx = nx;
                            best_dy = ny;
                        }
                    }
                }
            }

            if (best_sad > 64 * 90) ++high_diff_blocks;
            // Only accept motion vector if it beats static block meaningfully.
            if (best_sad * 5 < sad0 * 4) {
                mvs_[static_cast<std::size_t>(by_i * blocks_x_ + bx_i)] = {
                    static_cast<std::int8_t>(best_dx), static_cast<std::int8_t>(best_dy)};
            }
        }
    }
    scene_cut_ = (high_diff_blocks * 100) > (blocks_x_ * blocks_y_ * 65);
}

void FrameInterpolator::synthesize(const std::uint32_t *prev, const std::uint32_t *curr, int width, int height,
    float t, std::vector<std::uint32_t> &out) const {
    const std::size_t total = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    out.resize(total);
    if (prev == nullptr || curr == nullptr) return;
    if (scene_cut_) {
        std::copy(t < 0.5f ? prev : curr, (t < 0.5f ? prev : curr) + total, out.data());
        return;
    }

    const int w_t = std::clamp(static_cast<int>(t * 256.0f + 0.5f), 0, 256);
    for (int y = 0; y < height; ++y) {
        const int by_i = std::min(y / kBlockSize, blocks_y_ - 1);
        for (int x = 0; x < width; ++x) {
            const int bx_i = std::min(x / kBlockSize, blocks_x_ - 1);
            const BlockMv mv = mvs_[static_cast<std::size_t>(by_i * blocks_x_ + bx_i)];
            if (mv.dx == 0 && mv.dy == 0) {
                out[static_cast<std::size_t>(y) * width + x] =
                    lerp_rgba(prev[static_cast<std::size_t>(y) * width + x],
                        curr[static_cast<std::size_t>(y) * width + x], w_t);
            } else {
                const float fx0 = static_cast<float>(x) - static_cast<float>(mv.dx) * t;
                const float fy0 = static_cast<float>(y) - static_cast<float>(mv.dy) * t;
                const float fx1 = static_cast<float>(x) + static_cast<float>(mv.dx) * (1.0f - t);
                const float fy1 = static_cast<float>(y) + static_cast<float>(mv.dy) * (1.0f - t);
                const std::uint32_t p0 = sample_bilinear_clamped(prev, width, height, fx0, fy0);
                const std::uint32_t p1 = sample_bilinear_clamped(curr, width, height, fx1, fy1);
                out[static_cast<std::size_t>(y) * width + x] = lerp_rgba(p0, p1, w_t);
            }
        }
    }
}

struct Fsr1Upscaler::Impl {
    struct CoordMap {
        int idx{0};
        float frac{0.0f};
    };

    std::vector<std::thread> workers;
    std::mutex mutex;
    std::condition_variable cv_start;
    std::condition_variable cv_done;
    std::function<void(int, int)> task_fn;
    int total_workers{1};
    int generation{0};
    int pending{0};
    bool stop{false};

    int cached_src_w{0};
    int cached_src_h{0};
    int cached_dst_w{0};
    int cached_dst_h{0};
    std::vector<CoordMap> x_map;
    std::vector<CoordMap> y_map;
    std::vector<std::int16_t> luma_buf;

    void ensure_tables(int src_w, int src_h, int dst_w, int dst_h) {
        luma_buf.resize(static_cast<std::size_t>(src_w) * static_cast<std::size_t>(src_h));
        if (cached_src_w == src_w && cached_src_h == src_h && cached_dst_w == dst_w && cached_dst_h == dst_h) return;
        cached_src_w = src_w;
        cached_src_h = src_h;
        cached_dst_w = dst_w;
        cached_dst_h = dst_h;
        x_map.resize(static_cast<std::size_t>(dst_w));
        y_map.resize(static_cast<std::size_t>(dst_h));
        const float sx_scale = static_cast<float>(src_w) / static_cast<float>(dst_w);
        const float sy_scale = static_cast<float>(src_h) / static_cast<float>(dst_h);
        for (int dx = 0; dx < dst_w; ++dx) {
            const float sx = (static_cast<float>(dx) + 0.5f) * sx_scale - 0.5f;
            const int ix = static_cast<int>(std::floor(sx));
            x_map[static_cast<std::size_t>(dx)] = {ix, sx - static_cast<float>(ix)};
        }
        for (int dy = 0; dy < dst_h; ++dy) {
            const float sy = (static_cast<float>(dy) + 0.5f) * sy_scale - 0.5f;
            const int iy = static_cast<int>(std::floor(sy));
            y_map[static_cast<std::size_t>(dy)] = {iy, sy - static_cast<float>(iy)};
        }
    }

    Impl() {
        const unsigned hw = std::thread::hardware_concurrency();
        total_workers = static_cast<int>(std::clamp(hw != 0u ? hw : 4u, 2u, 8u));
        for (int id = 1; id < total_workers; ++id) {
            workers.emplace_back([this, id] {
                int local_gen = 0;
                for (;;) {
                    std::function<void(int, int)> fn;
                    {
                        std::unique_lock<std::mutex> lock(mutex);
                        cv_start.wait(lock, [&] { return stop || generation != local_gen; });
                        if (stop) return;
                        local_gen = generation;
                        fn = task_fn;
                    }
                    fn(id, total_workers);
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        if (--pending == 0) cv_done.notify_one();
                    }
                }
            });
        }
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
            ++generation;
        }
        cv_start.notify_all();
        for (auto &t : workers) {
            if (t.joinable()) t.join();
        }
    }

    void parallel_for_rows(int rows, const std::function<void(int, int)> &range_fn) {
        if (total_workers <= 1 || rows < 32) {
            range_fn(0, rows);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            task_fn = [&](int wid, int nworkers) {
                const int r0 = (rows * wid) / nworkers;
                const int r1 = (rows * (wid + 1)) / nworkers;
                range_fn(r0, r1);
            };
            pending = total_workers - 1;
            ++generation;
        }
        cv_start.notify_all();
        range_fn(0, rows / total_workers);
        std::unique_lock<std::mutex> lock(mutex);
        cv_done.wait(lock, [&] { return pending == 0; });
    }
};

Fsr1Upscaler::Fsr1Upscaler() : impl_(new Impl()) {}
Fsr1Upscaler::~Fsr1Upscaler() { delete impl_; }

void Fsr1Upscaler::upscale(const std::uint32_t *src, int src_w, int src_h, std::vector<std::uint32_t> &out,
    int dst_w, int dst_h, float sharpness) {
    if (src == nullptr || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;
    impl_->ensure_tables(src_w, src_h, dst_w, dst_h);

    const std::size_t dst_count = static_cast<std::size_t>(dst_w) * static_cast<std::size_t>(dst_h);
    out.resize(dst_count);
    const bool apply_rcas = sharpness > 0.01f;
    if (apply_rcas) easu_buf_.resize(dst_count);
    std::uint32_t *easu_dst = apply_rcas ? easu_buf_.data() : out.data();
    std::int16_t *luma = impl_->luma_buf.data();

    // Pass 0: Precompute packed luma buffer once per source frame (fits in L2 cache).
    impl_->parallel_for_rows(src_h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const std::uint32_t *srow = src + static_cast<std::size_t>(y) * src_w;
            std::int16_t *lrow = luma + static_cast<std::size_t>(y) * src_w;
            for (int x = 0; x < src_w; ++x) {
                lrow[x] = static_cast<std::int16_t>(px_luma(srow[x]));
            }
        }
    });

    const auto *xm = impl_->x_map.data();
    const auto *ym = impl_->y_map.data();

    // Pass 1: FSR 1.0 EASU (Edge-Adaptive Spatial Upscaling).
    impl_->parallel_for_rows(dst_h, [&](int y0, int y1) {
        for (int dy = y0; dy < y1; ++dy) {
            const int iy = ym[dy].idx;
            const float fy = ym[dy].frac;
            const int ym1 = std::clamp(iy - 1, 0, src_h - 1);
            const int yr0 = std::clamp(iy, 0, src_h - 1);
            const int yr1 = std::clamp(iy + 1, 0, src_h - 1);
            const int yp2 = std::clamp(iy + 2, 0, src_h - 1);

            const std::uint32_t *sm1 = src + static_cast<std::size_t>(ym1) * src_w;
            const std::uint32_t *sr0 = src + static_cast<std::size_t>(yr0) * src_w;
            const std::uint32_t *sr1 = src + static_cast<std::size_t>(yr1) * src_w;
            const std::uint32_t *sp2 = src + static_cast<std::size_t>(yp2) * src_w;

            const std::int16_t *lm1 = luma + static_cast<std::size_t>(ym1) * src_w;
            const std::int16_t *lr0 = luma + static_cast<std::size_t>(yr0) * src_w;
            const std::int16_t *lr1 = luma + static_cast<std::size_t>(yr1) * src_w;
            const std::int16_t *lp2 = luma + static_cast<std::size_t>(yp2) * src_w;

            std::uint32_t *dst_row = easu_dst + static_cast<std::size_t>(dy) * dst_w;

            for (int dx = 0; dx < dst_w; ++dx) {
                const int ix = xm[dx].idx;
                const float fx = xm[dx].frac;

                std::uint32_t b, c, f, g, j, k, e, h, i_p, l, n, o;
                int lb, lc, lf, lg, lj, lk, le, lh, li, ll, ln, lo;
                if (ix >= 1 && ix <= src_w - 3) {
                    b = sr0[ix];     c = sr0[ix + 1];
                    f = sr1[ix];     g = sr1[ix + 1];
                    j = sm1[ix];     k = sm1[ix + 1];
                    e = sr0[ix - 1]; h = sr0[ix + 2];
                    i_p = sr1[ix - 1]; l = sr1[ix + 2];
                    n = sp2[ix];     o = sp2[ix + 1];

                    lb = lr0[ix];     lc = lr0[ix + 1];
                    lf = lr1[ix];     lg = lr1[ix + 1];
                    lj = lm1[ix];     lk = lm1[ix + 1];
                    le = lr0[ix - 1]; lh = lr0[ix + 2];
                    li = lr1[ix - 1]; ll = lr1[ix + 2];
                    ln = lp2[ix];     lo = lp2[ix + 1];
                } else {
                    const int xm1 = std::clamp(ix - 1, 0, src_w - 1);
                    const int xr0 = std::clamp(ix, 0, src_w - 1);
                    const int xr1 = std::clamp(ix + 1, 0, src_w - 1);
                    const int xp2 = std::clamp(ix + 2, 0, src_w - 1);

                    b = sr0[xr0]; c = sr0[xr1]; f = sr1[xr0]; g = sr1[xr1];
                    j = sm1[xr0]; k = sm1[xr1]; e = sr0[xm1]; h = sr0[xp2];
                    i_p = sr1[xm1]; l = sr1[xp2]; n = sp2[xr0]; o = sp2[xr1];

                    lb = lr0[xr0]; lc = lr0[xr1]; lf = lr1[xr0]; lg = lr1[xr1];
                    lj = lm1[xr0]; lk = lm1[xr1]; le = lr0[xm1]; lh = lr0[xp2];
                    li = lr1[xm1]; ll = lr1[xp2]; ln = lp2[xr0]; lo = lp2[xr1];
                }

                const float gx0 = static_cast<float>(lc - le) * (1.0f - fx) + static_cast<float>(lh - lb) * fx;
                const float gy0 = static_cast<float>(lf - lj) * (1.0f - fy) + static_cast<float>(ln - lb) * fy;
                const float gx1 = static_cast<float>(lg - lb) * (1.0f - fx) + static_cast<float>(ll - lc) * fx;
                const float gy1 = static_cast<float>(lb - lk) * (1.0f - fy) + static_cast<float>(lo - lc) * fy;
                const float gx = (gx0 + gx1) * 0.5f;
                const float gy = (gy0 + gy1) * 0.5f;

                const float len_sq = gx * gx + gy * gy;
                float dir_x = 1.0f;
                float dir_y = 0.0f;
                float stretch_x = 1.0f;
                float stretch_y = 1.0f;
                if (len_sq > 16.0f) {
                    const float inv_len = fast_rsqrt(len_sq);
                    dir_x = gx * inv_len;
                    dir_y = gy * inv_len;
                    const float len = len_sq * inv_len;
                    const float z = std::min(1.0f, len * (1.0f / 255.0f));
                    const float lob_stretch = 1.0f + z;
                    stretch_x = 1.0f / lob_stretch;
                    stretch_y = lob_stretch;
                }

                constexpr float kClp = 4.0f;
                float ar = 0.0f, ag = 0.0f, ab = 0.0f, aw = 0.0f;
                easu_tap(ar, ag, ab, aw, 0.0f - fx, 0.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, b);
                easu_tap(ar, ag, ab, aw, 1.0f - fx, 0.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, c);
                easu_tap(ar, ag, ab, aw, 0.0f - fx, 1.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, f);
                easu_tap(ar, ag, ab, aw, 1.0f - fx, 1.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, g);
                easu_tap(ar, ag, ab, aw, 0.0f - fx, -1.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, j);
                easu_tap(ar, ag, ab, aw, 1.0f - fx, -1.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, k);
                easu_tap(ar, ag, ab, aw, -1.0f - fx, 0.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, e);
                easu_tap(ar, ag, ab, aw, 2.0f - fx, 0.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, h);
                easu_tap(ar, ag, ab, aw, -1.0f - fx, 1.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, i_p);
                easu_tap(ar, ag, ab, aw, 2.0f - fx, 1.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, l);
                easu_tap(ar, ag, ab, aw, 0.0f - fx, 2.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, n);
                easu_tap(ar, ag, ab, aw, 1.0f - fx, 2.0f - fy, dir_x, dir_y, stretch_x, stretch_y, kClp, o);

                const float inv_w = aw > 1e-4f ? (1.0f / aw) : 1.0f;
                const auto clamp_2x2 = [&](int shift, float val) -> std::uint32_t {
                    const int v0 = static_cast<int>((b >> shift) & 0xFFu);
                    const int v1 = static_cast<int>((c >> shift) & 0xFFu);
                    const int v2 = static_cast<int>((f >> shift) & 0xFFu);
                    const int v3 = static_cast<int>((g >> shift) & 0xFFu);
                    const int lo_c = std::min(std::min(v0, v1), std::min(v2, v3));
                    const int hi_c = std::max(std::max(v0, v1), std::max(v2, v3));
                    return static_cast<std::uint32_t>(std::clamp(static_cast<int>(val + 0.5f), lo_c, hi_c));
                };
                const std::uint32_t r = clamp_2x2(0, ar * inv_w);
                const std::uint32_t g_c = clamp_2x2(8, ag * inv_w);
                const std::uint32_t bl = clamp_2x2(16, ab * inv_w);
                dst_row[dx] = r | (g_c << 8u) | (bl << 16u) | 0xFF000000u;
            }
        }
    });

    if (!apply_rcas) return;

    // Pass 2: FSR 1.0 RCAS (Robust Contrast-Adaptive Sharpening).
    const float peak = 0.20f * std::clamp(sharpness, 0.0f, 1.0f);
    impl_->parallel_for_rows(dst_h, [&](int y0, int y1) {
        for (int dy = y0; dy < y1; ++dy) {
            const int ym_idx = std::max(0, dy - 1);
            const int yp_idx = std::min(dst_h - 1, dy + 1);
            const std::uint32_t *row_t = easu_dst + static_cast<std::size_t>(ym_idx) * dst_w;
            const std::uint32_t *row_m = easu_dst + static_cast<std::size_t>(dy) * dst_w;
            const std::uint32_t *row_b = easu_dst + static_cast<std::size_t>(yp_idx) * dst_w;
            std::uint32_t *dst_row = out.data() + static_cast<std::size_t>(dy) * dst_w;

            for (int dx = 0; dx < dst_w; ++dx) {
                const int xm_idx = std::max(0, dx - 1);
                const int xp_idx = std::min(dst_w - 1, dx + 1);
                const std::uint32_t c_m = row_m[dx];
                const std::uint32_t c_n = row_t[dx];
                const std::uint32_t c_s = row_b[dx];
                const std::uint32_t c_w = row_m[xm_idx];
                const std::uint32_t c_e = row_m[xp_idx];

                const int ln = px_luma(c_n), ls = px_luma(c_s), lw = px_luma(c_w), le = px_luma(c_e), lm = px_luma(c_m);
                const int mn = std::min(std::min(ln, ls), std::min(lw, le));
                const int mx = std::max(std::max(ln, ls), std::max(lw, le));
                const int mn_m = std::min(mn, lm);
                const int mx_m = std::max(mx, lm);
                const float hit_min = static_cast<float>(mn_m) / static_cast<float>(std::max(1, 4 * mx));
                const float hit_max = static_cast<float>(255 - mx_m) / static_cast<float>(std::max(1, 4 * (255 - mn)));
                const float lobe = std::max(-peak, -std::max(hit_min, hit_max) * 0.25f);
                const float w_norm = 1.0f / (1.0f + 4.0f * lobe);

                const int rm = static_cast<int>(c_m & 0xFFu);
                const int gm = static_cast<int>((c_m >> 8u) & 0xFFu);
                const int bm = static_cast<int>((c_m >> 16u) & 0xFFu);
                const int rr = static_cast<int>((c_n & 0xFFu) + (c_s & 0xFFu) + (c_w & 0xFFu) + (c_e & 0xFFu));
                const int rg = static_cast<int>(((c_n >> 8u) & 0xFFu) + ((c_s >> 8u) & 0xFFu) +
                    ((c_w >> 8u) & 0xFFu) + ((c_e >> 8u) & 0xFFu));
                const int rb = static_cast<int>(((c_n >> 16u) & 0xFFu) + ((c_s >> 16u) & 0xFFu) +
                    ((c_w >> 16u) & 0xFFu) + ((c_e >> 16u) & 0xFFu));

                const std::uint32_t rc = static_cast<std::uint32_t>(std::clamp(
                    static_cast<int>((static_cast<float>(rm) + static_cast<float>(rr) * lobe) * w_norm + 0.5f), 0, 255));
                const std::uint32_t gc = static_cast<std::uint32_t>(std::clamp(
                    static_cast<int>((static_cast<float>(gm) + static_cast<float>(rg) * lobe) * w_norm + 0.5f), 0, 255));
                const std::uint32_t bc = static_cast<std::uint32_t>(std::clamp(
                    static_cast<int>((static_cast<float>(bm) + static_cast<float>(rb) * lobe) * w_norm + 0.5f), 0, 255));
                dst_row[dx] = rc | (gc << 8u) | (bc << 16u) | 0xFF000000u;
            }
        }
    });
}

} // namespace p2_psp
