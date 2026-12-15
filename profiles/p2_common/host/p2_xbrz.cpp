#include "p2_xbrz.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace p2_psp::gpu {
namespace {

constexpr float kLuminanceWeight = 1.0f;
constexpr float kEqualColorTol = 16.0f;
constexpr float kDominantDirThreshold = 2.6f;
constexpr float kSteepDirThreshold = 2.0f;

enum BlendDir : std::uint8_t {
    kBlendNone = 0,
    kBlendNormal = 1,
    kBlendDominant = 2,
};

[[nodiscard]] inline std::uint8_t get_r(std::uint32_t c) noexcept { return static_cast<std::uint8_t>(c & 0xFFu); }
[[nodiscard]] inline std::uint8_t get_g(std::uint32_t c) noexcept { return static_cast<std::uint8_t>((c >> 8u) & 0xFFu); }
[[nodiscard]] inline std::uint8_t get_b(std::uint32_t c) noexcept { return static_cast<std::uint8_t>((c >> 16u) & 0xFFu); }
[[nodiscard]] inline std::uint8_t get_a(std::uint32_t c) noexcept { return static_cast<std::uint8_t>((c >> 24u) & 0xFFu); }

// Perceptual YCbCr color distance with alpha sensitivity so sprite cutouts stay sharp.
[[nodiscard]] float color_dist_ycbcr(std::uint32_t p1, std::uint32_t p2) noexcept {
    if (p1 == p2) return 0.0f;
    const float a1 = static_cast<float>(get_a(p1));
    const float a2 = static_cast<float>(get_a(p2));
    const float da = a1 - a2;
    if (a1 == 0.0f && a2 == 0.0f) return 0.0f;

    const float dr = static_cast<float>(get_r(p1)) - static_cast<float>(get_r(p2));
    const float dg = static_cast<float>(get_g(p1)) - static_cast<float>(get_g(p2));
    const float db = static_cast<float>(get_b(p1)) - static_cast<float>(get_b(p2));

    const float y = 0.299f * dr + 0.587f * dg + 0.114f * db;
    const float cb = -0.168736f * dr - 0.331264f * dg + 0.5f * db;
    const float cr = 0.5f * dr - 0.418688f * dg - 0.081312f * db;

    const float c_dist = std::sqrt((kLuminanceWeight * y) * (kLuminanceWeight * y) + cb * cb + cr * cr);
    const float avg_a = 0.5f * (a1 + a2) / 255.0f;
    return c_dist * avg_a + std::abs(da) * 1.6f;
}

[[nodiscard]] inline bool eq_color(std::uint32_t c1, std::uint32_t c2) noexcept {
    return color_dist_ycbcr(c1, c2) < kEqualColorTol;
}

template <int N, int M>
inline void alpha_blend_px(std::uint32_t &dst, std::uint32_t src) noexcept {
    const std::uint32_t sa = get_a(src);
    const std::uint32_t da = get_a(dst);
    const std::uint32_t w_src = sa * static_cast<std::uint32_t>(N);
    const std::uint32_t w_dst = da * static_cast<std::uint32_t>(M - N);
    const std::uint32_t total = w_src + w_dst;
    if (total == 0u) {
        dst = 0u;
        return;
    }
    const std::uint32_t out_a = (sa * static_cast<std::uint32_t>(N) + da * static_cast<std::uint32_t>(M - N) + M / 2u) / static_cast<std::uint32_t>(M);
    const std::uint32_t r = (get_r(src) * w_src + get_r(dst) * w_dst + total / 2u) / total;
    const std::uint32_t g = (get_g(src) * w_src + get_g(dst) * w_dst + total / 2u) / total;
    const std::uint32_t b = (get_b(src) * w_src + get_b(dst) * w_dst + total / 2u) / total;
    dst = r | (g << 8u) | (b << 16u) | (out_a << 24u);
}

// 3x3 pixel kernel neighborhood (rotated per corner):
//   A B C
//   D E F
//   G H I
struct Kernel3x3 {
    std::uint32_t a, b, c;
    std::uint32_t d, e, f;
    std::uint32_t g, h, i;
};

struct Kernel4x4 {
    std::uint32_t a, b, c, d;
    std::uint32_t e, f, g, h;
    std::uint32_t i, j, k, l;
    std::uint32_t m, n, o, p;
};

// Rotated corner detector evaluating blending style for one quadrant of pixel E.
[[nodiscard]] std::uint8_t detect_blend_corner(const Kernel4x4 &ker) noexcept {
    // ker mapped so bottom-right is the E-F-H-I corner:
    //   e f g h
    //   i j k l   where e/f/g/h etc correspond to extended 4x4 around F/G/E/J/K:
    // Let's keep indices explicit: a..p row-major, E = f, F = g, H = j, I = k, D = e, B = b, C = c, G = i,
    // F2 = h, H2 = n, J/K outer neighbors = l, o, p.
    const std::uint32_t B = ker.b;
    const std::uint32_t C = ker.c;
    const std::uint32_t D = ker.e;
    const std::uint32_t E = ker.f;
    const std::uint32_t F = ker.g;
    const std::uint32_t F2 = ker.h;
    const std::uint32_t G = ker.i;
    const std::uint32_t H = ker.j;
    const std::uint32_t I = ker.k;
    const std::uint32_t H2 = ker.n;

    if ((eq_color(E, F) && eq_color(H, I)) || (eq_color(E, H) && eq_color(F, I))) {
        return kBlendNone;
    }

    const float jg = color_dist_ycbcr(B, G) + color_dist_ycbcr(G, H2) + color_dist_ycbcr(C, I) +
                     color_dist_ycbcr(I, F2) + 4.0f * color_dist_ycbcr(E, H);
    const float kf = color_dist_ycbcr(D, C) + color_dist_ycbcr(C, F2) + color_dist_ycbcr(H, F) +
                     color_dist_ycbcr(F, ker.l) + 4.0f * color_dist_ycbcr(F, I);
    (void)kf;

    const float d_grad1 = color_dist_ycbcr(E, C) + color_dist_ycbcr(E, G) +
                          color_dist_ycbcr(I, F2) + color_dist_ycbcr(I, H2) + 4.0f * color_dist_ycbcr(F, H);
    const float d_grad2 = color_dist_ycbcr(F, B) + color_dist_ycbcr(F, I) +
                          color_dist_ycbcr(H, D) + color_dist_ycbcr(H, I) + 4.0f * color_dist_ycbcr(E, I);
    (void)jg;

    if (d_grad1 < d_grad2) {
        if (d_grad1 * kDominantDirThreshold < d_grad2) {
            return kBlendDominant;
        }
        return kBlendNormal;
    }
    return kBlendNone;
}

template <int Scale>
struct OutPatch {
    std::uint32_t *base;
    int stride;

    inline void set(int x, int y, std::uint32_t val) const noexcept {
        base[y * stride + x] = val;
    }
    inline std::uint32_t &at(int x, int y) const noexcept {
        return base[y * stride + x];
    }
};

// Rotated coordinate mapper for the 4 corners (0=BR, 1=BL, 2=TL, 3=TR).
template <int Scale, int Rot>
struct RotPatch {
    OutPatch<Scale> p;

    inline std::uint32_t &ref(int x, int y) const noexcept {
        if constexpr (Rot == 0) return p.at(x, y);
        else if constexpr (Rot == 1) return p.at(y, Scale - 1 - x);
        else if constexpr (Rot == 2) return p.at(Scale - 1 - x, Scale - 1 - y);
        else return p.at(Scale - 1 - y, x);
    }
};

template <int Scale, int Rot>
inline void blend_corner(RotPatch<Scale, Rot> out, std::uint8_t blend_type, const Kernel3x3 &k) noexcept {
    if (blend_type == kBlendNone) return;

    const bool eq_fg = eq_color(k.f, k.b) && eq_color(k.h, k.d);
    const std::uint32_t px = (color_dist_ycbcr(k.e, k.f) <= color_dist_ycbcr(k.e, k.h)) ? k.f : k.h;

    const bool do_steep = (kSteepDirThreshold * color_dist_ycbcr(k.f, k.c) <= color_dist_ycbcr(k.h, k.g)) &&
                          !eq_color(k.e, k.c) && !eq_color(k.b, k.c);
    const bool do_shallow = (kSteepDirThreshold * color_dist_ycbcr(k.h, k.g) <= color_dist_ycbcr(k.f, k.c)) &&
                            !eq_color(k.e, k.g) && !eq_color(k.d, k.g);

    if constexpr (Scale == 2) {
        if (blend_type == kBlendDominant || eq_fg) {
            if (do_shallow) {
                alpha_blend_px<3, 4>(out.ref(1, 1), px);
                alpha_blend_px<1, 4>(out.ref(0, 1), px);
            } else if (do_steep) {
                alpha_blend_px<3, 4>(out.ref(1, 1), px);
                alpha_blend_px<1, 4>(out.ref(1, 0), px);
            } else {
                alpha_blend_px<1, 2>(out.ref(1, 1), px);
            }
        } else {
            alpha_blend_px<1, 2>(out.ref(1, 1), px);
        }
    } else if constexpr (Scale == 3) {
        if (blend_type == kBlendDominant || eq_fg) {
            if (do_shallow) {
                alpha_blend_px<1, 4>(out.ref(0, 2), px);
                alpha_blend_px<3, 4>(out.ref(1, 2), px);
                out.ref(2, 2) = px;
                alpha_blend_px<1, 4>(out.ref(2, 1), px);
            } else if (do_steep) {
                alpha_blend_px<1, 4>(out.ref(2, 0), px);
                alpha_blend_px<3, 4>(out.ref(2, 1), px);
                out.ref(2, 2) = px;
                alpha_blend_px<1, 4>(out.ref(1, 2), px);
            } else {
                alpha_blend_px<1, 8>(out.ref(2, 1), px);
                alpha_blend_px<1, 8>(out.ref(1, 2), px);
                alpha_blend_px<7, 8>(out.ref(2, 2), px);
            }
        } else {
            alpha_blend_px<1, 2>(out.ref(2, 2), px);
        }
    } else if constexpr (Scale == 4) {
        if (blend_type == kBlendDominant || eq_fg) {
            if (do_shallow) {
                alpha_blend_px<1, 4>(out.ref(0, 3), px);
                alpha_blend_px<3, 4>(out.ref(1, 3), px);
                out.ref(2, 3) = px;
                out.ref(3, 3) = px;
                alpha_blend_px<1, 4>(out.ref(2, 2), px);
                alpha_blend_px<3, 4>(out.ref(3, 2), px);
            } else if (do_steep) {
                alpha_blend_px<1, 4>(out.ref(3, 0), px);
                alpha_blend_px<3, 4>(out.ref(3, 1), px);
                out.ref(3, 2) = px;
                out.ref(3, 3) = px;
                alpha_blend_px<1, 4>(out.ref(2, 2), px);
                alpha_blend_px<3, 4>(out.ref(2, 3), px);
            } else {
                alpha_blend_px<1, 2>(out.ref(3, 2), px);
                alpha_blend_px<1, 2>(out.ref(2, 3), px);
                out.ref(3, 3) = px;
            }
        } else {
            alpha_blend_px<1, 4>(out.ref(3, 2), px);
            alpha_blend_px<1, 4>(out.ref(2, 3), px);
            alpha_blend_px<3, 4>(out.ref(3, 3), px);
        }
    }
}

template <int Scale>
void run_xbrz(const std::uint32_t *src, int w, int h, std::uint32_t *dst) {
    const auto sample = [&](int x, int y) noexcept -> std::uint32_t {
        x = std::clamp(x, 0, w - 1);
        y = std::clamp(y, 0, h - 1);
        return src[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
    };

    const int out_w = w * Scale;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::uint32_t e = sample(x, y);

            // Fill base solid block first.
            OutPatch<Scale> patch{
                dst + (static_cast<std::size_t>(y * Scale) * static_cast<std::size_t>(out_w) + static_cast<std::size_t>(x * Scale)),
                out_w};
            for (int py = 0; py < Scale; ++py) {
                for (int px = 0; px < Scale; ++px) {
                    patch.set(px, py, e);
                }
            }

            // Sample 5x5 neighborhood centered at (x, y).
            const std::uint32_t a1 = sample(x - 1, y - 2);
            const std::uint32_t b1 = sample(x,     y - 2);
            const std::uint32_t c1 = sample(x + 1, y - 2);

            const std::uint32_t a0 = sample(x - 2, y - 1);
            const std::uint32_t a  = sample(x - 1, y - 1);
            const std::uint32_t b  = sample(x,     y - 1);
            const std::uint32_t c  = sample(x + 1, y - 1);
            const std::uint32_t c4 = sample(x + 2, y - 1);

            const std::uint32_t d0 = sample(x - 2, y);
            const std::uint32_t d  = sample(x - 1, y);
            const std::uint32_t f  = sample(x + 1, y);
            const std::uint32_t f4 = sample(x + 2, y);

            const std::uint32_t g0 = sample(x - 2, y + 1);
            const std::uint32_t g  = sample(x - 1, y + 1);
            const std::uint32_t h  = sample(x,     y + 1);
            const std::uint32_t i  = sample(x + 1, y + 1);
            const std::uint32_t i4 = sample(x + 2, y + 1);

            const std::uint32_t g5 = sample(x - 1, y + 2);
            const std::uint32_t h5 = sample(x,     y + 2);
            const std::uint32_t i5 = sample(x + 1, y + 2);

            // Corner 0: bottom-right (F, H, I)
            {
                const Kernel4x4 k4{a, b, c, c4, d, e, f, f4, g, h, i, i4, g5, h5, i5, 0u};
                const Kernel3x3 k3{a, b, c, d, e, f, g, h, i};
                blend_corner<Scale, 0>({patch}, detect_blend_corner(k4), k3);
            }
            // Corner 1: bottom-left (rotated 90 deg CCW -> right becomes down: H, D, G)
            {
                const Kernel4x4 k4{c, f, i, i5, b, e, h, h5, a, d, g, g5, a0, d0, g0, 0u};
                const Kernel3x3 k3{c, f, i, b, e, h, a, d, g};
                blend_corner<Scale, 1>({patch}, detect_blend_corner(k4), k3);
            }
            // Corner 2: top-left (rotated 180 deg: D, B, A)
            {
                const Kernel4x4 k4{i, h, g, g0, f, e, d, d0, c, b, a, a0, c1, b1, a1, 0u};
                const Kernel3x3 k3{i, h, g, f, e, d, c, b, a};
                blend_corner<Scale, 2>({patch}, detect_blend_corner(k4), k3);
            }
            // Corner 3: top-right (rotated 270 deg CCW: B, F, C)
            {
                const Kernel4x4 k4{g, d, a, a1, h, e, b, b1, i, f, c, c1, i4, f4, c4, 0u};
                const Kernel3x3 k3{g, d, a, h, e, b, i, f, c};
                blend_corner<Scale, 3>({patch}, detect_blend_corner(k4), k3);
            }
        }
    }
}

} // namespace

void upscale_xbrz(const std::uint32_t *src, int width, int height, int scale, std::vector<std::uint32_t> &dst) {
    if (src == nullptr || width <= 0 || height <= 0) {
        dst.clear();
        return;
    }
    const int clamped_scale = std::clamp(scale, 2, 4);
    dst.resize(static_cast<std::size_t>(width * clamped_scale) * static_cast<std::size_t>(height * clamped_scale));
    switch (clamped_scale) {
    case 2:
        run_xbrz<2>(src, width, height, dst.data());
        break;
    case 3:
        run_xbrz<3>(src, width, height, dst.data());
        break;
    case 4:
    default:
        run_xbrz<4>(src, width, height, dst.data());
        break;
    }
}

namespace {

[[nodiscard]] std::uint32_t mmpx_luma(std::uint32_t c) noexcept {
    const std::uint32_t r = c & 0xFFu;
    const std::uint32_t g = (c >> 8u) & 0xFFu;
    const std::uint32_t b = (c >> 16u) & 0xFFu;
    const std::uint32_t a = (c >> 24u) & 0xFFu;
    return (r + g + b + 1u) * (256u - a);
}

[[nodiscard]] bool mmpx_same(std::uint32_t a, std::uint32_t b) noexcept {
    return color_dist_ycbcr(a, b) < 12.0f;
}

[[nodiscard]] std::uint32_t blend_two(std::uint32_t a, std::uint32_t b) noexcept {
    std::uint32_t res = a;
    alpha_blend_px<1, 2>(res, b);
    return res;
}

} // namespace

void upscale_mmpx_2x(const std::uint32_t *src, int width, int height, std::vector<std::uint32_t> &dst) {
    if (src == nullptr || width <= 0 || height <= 0) {
        dst.clear();
        return;
    }
    const int out_w = width * 2;
    dst.resize(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(height * 2));
    const auto at = [&](int x, int y) noexcept -> std::uint32_t {
        x = std::clamp(x, 0, width - 1);
        y = std::clamp(y, 0, height - 1);
        return src[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)];
    };

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::uint32_t A = at(x - 1, y - 1), B = at(x, y - 1), C = at(x + 1, y - 1);
            const std::uint32_t D = at(x - 1, y),     E = at(x, y),     F = at(x + 1, y);
            const std::uint32_t G = at(x - 1, y + 1), H = at(x, y + 1), I = at(x + 1, y + 1);
            const std::uint32_t P = at(x, y - 2), Q = at(x - 2, y), R = at(x + 2, y), S = at(x, y + 2);

            std::uint32_t J = E, K = E, L = E, M = E;
            if (!(mmpx_same(A, E) && mmpx_same(B, E) && mmpx_same(C, E) && mmpx_same(D, E) &&
                  mmpx_same(F, E) && mmpx_same(G, E) && mmpx_same(H, E) && mmpx_same(I, E))) {
                const std::uint32_t Bl = mmpx_luma(B), Dl = mmpx_luma(D), El = mmpx_luma(E);
                const std::uint32_t Fl = mmpx_luma(F), Hl = mmpx_luma(H);
                if (mmpx_same(D, B) && !mmpx_same(D, H) && !mmpx_same(B, F)) {
                    if ((El >= Dl || !mmpx_same(E, A)) && (!mmpx_same(D, Q) || !mmpx_same(B, P))) {
                        J = (mmpx_same(A, E) && (mmpx_same(C, E) || mmpx_same(G, E))) ? blend_two(D, E) : D;
                    }
                }
                if (mmpx_same(B, F) && !mmpx_same(B, D) && !mmpx_same(F, H)) {
                    if ((El >= Fl || !mmpx_same(E, C)) && (!mmpx_same(B, P) || !mmpx_same(F, R))) {
                        K = (mmpx_same(C, E) && (mmpx_same(A, E) || mmpx_same(I, E))) ? blend_two(F, E) : F;
                    }
                }
                if (mmpx_same(H, D) && !mmpx_same(H, F) && !mmpx_same(D, B)) {
                    if ((El >= Dl || !mmpx_same(E, G)) && (!mmpx_same(H, S) || !mmpx_same(D, Q))) {
                        L = (mmpx_same(G, E) && (mmpx_same(A, E) || mmpx_same(I, E))) ? blend_two(D, E) : D;
                    }
                }
                if (mmpx_same(F, H) && !mmpx_same(F, B) && !mmpx_same(H, D)) {
                    if ((El >= Hl || !mmpx_same(E, I)) && (!mmpx_same(F, R) || !mmpx_same(H, S))) {
                        M = (mmpx_same(I, E) && (mmpx_same(C, E) || mmpx_same(G, E))) ? blend_two(F, E) : F;
                    }
                }
                (void)Bl;
            }
            const std::size_t r0 = static_cast<std::size_t>(y * 2) * static_cast<std::size_t>(out_w) + static_cast<std::size_t>(x * 2);
            const std::size_t r1 = r0 + static_cast<std::size_t>(out_w);
            dst[r0] = J;
            dst[r0 + 1u] = K;
            dst[r1] = L;
            dst[r1 + 1u] = M;
        }
    }
}

void upscale_eagle_2x(const std::uint32_t *src, int width, int height, std::vector<std::uint32_t> &dst) {
    if (src == nullptr || width <= 0 || height <= 0) {
        dst.clear();
        return;
    }
    const int out_w = width * 2;
    dst.resize(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(height * 2));
    const auto at = [&](int x, int y) noexcept -> std::uint32_t {
        x = std::clamp(x, 0, width - 1);
        y = std::clamp(y, 0, height - 1);
        return src[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)];
    };

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::uint32_t S = at(x - 1, y - 1), T = at(x, y - 1), U = at(x + 1, y - 1);
            const std::uint32_t V = at(x - 1, y),     C = at(x, y),     W = at(x + 1, y);
            const std::uint32_t X = at(x - 1, y + 1), Y = at(x, y + 1), Z = at(x + 1, y + 1);
            const std::uint32_t p00 = (mmpx_same(V, S) && mmpx_same(S, T)) ? blend_two(C, S) : C;
            const std::uint32_t p10 = (mmpx_same(T, U) && mmpx_same(U, W)) ? blend_two(C, U) : C;
            const std::uint32_t p01 = (mmpx_same(V, X) && mmpx_same(X, Y)) ? blend_two(C, X) : C;
            const std::uint32_t p11 = (mmpx_same(W, Z) && mmpx_same(Z, Y)) ? blend_two(C, Z) : C;

            const std::size_t r0 = static_cast<std::size_t>(y * 2) * static_cast<std::size_t>(out_w) + static_cast<std::size_t>(x * 2);
            const std::size_t r1 = r0 + static_cast<std::size_t>(out_w);
            dst[r0] = p00;
            dst[r0 + 1u] = p10;
            dst[r1] = p01;
            dst[r1 + 1u] = p11;
        }
    }
}

void upscale_hd_detail_2x(const std::uint32_t *src, int width, int height, std::vector<std::uint32_t> &dst) {
    if (src == nullptr || width <= 0 || height <= 0) {
        dst.clear();
        return;
    }
    const int out_w = width * 2;
    const int out_h = height * 2;
    dst.resize(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h));

    // Exact separable 2x Catmull-Rom weights at offsets -0.25 and +0.25: [-3, 29, 111, -9] / 128.
    thread_local std::vector<std::int16_t> h_pass;
    h_pass.resize(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(height) * 4u);

    for (int y = 0; y < height; ++y) {
        const std::uint32_t *row = src + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        std::int16_t *h_row = h_pass.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out_w) * 4u;
        for (int x = 0; x < width; ++x) {
            const std::uint32_t pm2 = row[std::max(0, x - 2)];
            const std::uint32_t pm1 = row[std::max(0, x - 1)];
            const std::uint32_t p0  = row[x];
            const std::uint32_t pp1 = row[std::min(width - 1, x + 1)];
            const std::uint32_t pp2 = row[std::min(width - 1, x + 2)];

            std::int16_t *even_out = h_row + static_cast<std::size_t>(x * 2) * 4u;
            std::int16_t *odd_out = even_out + 4u;
            for (int c = 0; c < 4; ++c) {
                const int sh = c * 8;
                const int vm2 = static_cast<int>((pm2 >> sh) & 0xFFu);
                const int vm1 = static_cast<int>((pm1 >> sh) & 0xFFu);
                const int v0  = static_cast<int>((p0 >> sh) & 0xFFu);
                const int vp1 = static_cast<int>((pp1 >> sh) & 0xFFu);
                const int vp2 = static_cast<int>((pp2 >> sh) & 0xFFu);
                even_out[c] = static_cast<std::int16_t>((-3 * vm2 + 29 * vm1 + 111 * v0 - 9 * vp1 + 64) >> 7);
                odd_out[c]  = static_cast<std::int16_t>((-9 * vm1 + 111 * v0 + 29 * vp1 - 3 * vp2 + 64) >> 7);
            }
        }
    }

    thread_local std::vector<std::uint32_t> tmp;
    tmp.resize(dst.size());
    for (int y = 0; y < height; ++y) {
        const std::int16_t *rm2 = h_pass.data() + static_cast<std::size_t>(std::max(0, y - 2)) * static_cast<std::size_t>(out_w) * 4u;
        const std::int16_t *rm1 = h_pass.data() + static_cast<std::size_t>(std::max(0, y - 1)) * static_cast<std::size_t>(out_w) * 4u;
        const std::int16_t *r0  = h_pass.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out_w) * 4u;
        const std::int16_t *rp1 = h_pass.data() + static_cast<std::size_t>(std::min(height - 1, y + 1)) * static_cast<std::size_t>(out_w) * 4u;
        const std::int16_t *rp2 = h_pass.data() + static_cast<std::size_t>(std::min(height - 1, y + 2)) * static_cast<std::size_t>(out_w) * 4u;

        std::uint32_t *dst_even = tmp.data() + static_cast<std::size_t>(y * 2) * static_cast<std::size_t>(out_w);
        std::uint32_t *dst_odd = dst_even + out_w;
        for (int dx = 0; dx < out_w; ++dx) {
            const int o = dx * 4;
            std::uint32_t pe = 0u, po = 0u;
            for (int c = 0; c < 4; ++c) {
                const int k = o + c;
                const int ev = std::clamp((-3 * rm2[k] + 29 * rm1[k] + 111 * r0[k] - 9 * rp1[k] + 64) >> 7, 0, 255);
                const int od = std::clamp((-9 * rm1[k] + 111 * r0[k] + 29 * rp1[k] - 3 * rp2[k] + 64) >> 7, 0, 255);
                pe |= static_cast<std::uint32_t>(ev) << (c * 8);
                po |= static_cast<std::uint32_t>(od) << (c * 8);
            }
            dst_even[dx] = pe;
            dst_odd[dx] = po;
        }
    }

    // Edge-clamped CAS micro-sharpen (preserves crisp edges without haloing).
    std::memcpy(dst.data(), tmp.data(), static_cast<std::size_t>(out_w) * sizeof(std::uint32_t));
    if (out_h > 1) {
        std::memcpy(dst.data() + static_cast<std::size_t>(out_h - 1) * static_cast<std::size_t>(out_w),
            tmp.data() + static_cast<std::size_t>(out_h - 1) * static_cast<std::size_t>(out_w),
            static_cast<std::size_t>(out_w) * sizeof(std::uint32_t));
    }
    for (int y = 1; y < out_h - 1; ++y) {
        const std::size_t row_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(out_w);
        dst[row_off] = tmp[row_off];
        dst[row_off + static_cast<std::size_t>(out_w - 1)] = tmp[row_off + static_cast<std::size_t>(out_w - 1)];
        for (int x = 1; x < out_w - 1; ++x) {
            const std::size_t idx = row_off + static_cast<std::size_t>(x);
            const std::uint32_t c = tmp[idx];
            const std::uint32_t n = tmp[idx - static_cast<std::size_t>(out_w)];
            const std::uint32_t s = tmp[idx + static_cast<std::size_t>(out_w)];
            const std::uint32_t w = tmp[idx - 1u];
            const std::uint32_t e = tmp[idx + 1u];
            const auto sharp_chan = [](int vc, int vn, int vs, int vw, int ve) noexcept -> std::uint32_t {
                const int lo = std::min({vc, vn, vs, vw, ve});
                const int hi = std::max({vc, vn, vs, vw, ve});
                const int avg = (vn + vs + vw + ve) >> 2;
                const int out = vc + (((vc - avg) * 3) >> 2);
                return static_cast<std::uint32_t>(std::clamp(out, lo, hi));
            };
            const std::uint32_t r = sharp_chan(c & 0xFFu, n & 0xFFu, s & 0xFFu, w & 0xFFu, e & 0xFFu);
            const std::uint32_t g = sharp_chan((c >> 8u) & 0xFFu, (n >> 8u) & 0xFFu, (s >> 8u) & 0xFFu, (w >> 8u) & 0xFFu, (e >> 8u) & 0xFFu);
            const std::uint32_t b = sharp_chan((c >> 16u) & 0xFFu, (n >> 16u) & 0xFFu, (s >> 16u) & 0xFFu, (w >> 16u) & 0xFFu, (e >> 16u) & 0xFFu);
            dst[idx] = r | (g << 8u) | (b << 16u) | (c & 0xFF000000u);
        }
    }
}

void upscale_texture_2d(const std::uint32_t *src, int width, int height, int mode,
    std::vector<std::uint32_t> &dst, int &out_width, int &out_height) {
    if (src == nullptr || width <= 0 || height <= 0 || mode <= 0) {
        dst.clear();
        out_width = width;
        out_height = height;
        return;
    }
    switch (static_cast<TextureScalerMode>(mode)) {
    case TextureScalerMode::Xbrz2x:
        upscale_xbrz(src, width, height, 2, dst);
        out_width = width * 2;
        out_height = height * 2;
        break;
    case TextureScalerMode::Xbrz3x:
        upscale_xbrz(src, width, height, 3, dst);
        out_width = width * 3;
        out_height = height * 3;
        break;
    case TextureScalerMode::Xbrz4x:
        upscale_xbrz(src, width, height, 4, dst);
        out_width = width * 4;
        out_height = height * 4;
        break;
    case TextureScalerMode::Mmpx2x:
        upscale_mmpx_2x(src, width, height, dst);
        out_width = width * 2;
        out_height = height * 2;
        break;
    case TextureScalerMode::Eagle2x:
        upscale_eagle_2x(src, width, height, dst);
        out_width = width * 2;
        out_height = height * 2;
        break;
    case TextureScalerMode::Off:
    default:
        dst.clear();
        out_width = width;
        out_height = height;
        break;
    }
}

} // namespace p2_psp::gpu
