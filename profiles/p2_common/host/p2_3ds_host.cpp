#include "p2_3ds_host.hpp"
#include "psprecomp/interpreter.hpp"

#if defined(__3DS__)

#include <3ds.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <malloc.h>

// Reserve 3.125 MiB on Old 3DS (64 MiB), or 13.5 MiB on New 3DS / Azahar (96+ MiB) for MVD hardware H.264.
extern "C" {
u32 __stacksize__ = 256u * 1024u;
u32 __ctru_linear_heap_size = 3200u * 1024u;
void __real___system_allocateHeaps(void);
void __wrap___system_allocateHeaps(void) {
    if (osGetMemRegionSize(MEMREGION_APPLICATION) > 64u * 1024u * 1024u) {
        __ctru_linear_heap_size = 13824u * 1024u;
    } else {
        __ctru_linear_heap_size = 3200u * 1024u;
    }
    __real___system_allocateHeaps();
}
}

namespace p2_psp {
namespace {

constexpr int kTopWidth = 400;
constexpr int kTopHeight = 240;
constexpr std::size_t kAudioChannels = 6u;
constexpr std::size_t kAudioBufFrames = 1024u;
constexpr std::size_t kAudioBufCount = 2u;

struct CtrAudioChannel {
    std::array<ndspWaveBuf, kAudioBufCount> wave_bufs{};
    std::array<std::int16_t *, kAudioBufCount> wave_pcm{};
    std::size_t next_wave_buf{};
};

struct CtrState {
    bool gfx_ready{};
    bool romfs_ready{};
    bool audio_ready{};
    std::array<CtrAudioChannel, kAudioChannels> channels{};
};

CtrState &ctr() {
    static CtrState state;
    return state;
}

std::uint8_t map_circle_axis(std::int16_t raw, bool invert) noexcept {
    const int clamped = std::clamp<int>(raw, -156, 156);
    const int centered = invert ? (128 - (clamped * 127) / 156) : (128 + (clamped * 127) / 156);
    return static_cast<std::uint8_t>(std::clamp<int>(centered, 0, 255));
}

} // namespace

void ctr_host_init_early() {
    auto &s = ctr();
    if (!s.gfx_ready) {
        bool is_new3ds = false;
        if (R_SUCCEEDED(APT_CheckNew3DS(&is_new3ds)) && is_new3ds) {
            osSetSpeedupEnable(true);
        }
        gfxInit(GSP_RGB565_OES, GSP_RGB565_OES, false);
        gfxSetDoubleBuffering(GFX_TOP, true);
        consoleInit(GFX_BOTTOM, nullptr);
        s.gfx_ready = true;
    }
    if (!s.romfs_ready) {
        s.romfs_ready = R_SUCCEEDED(romfsInit());
    }
}

void ctr_host_log(const char *msg) {
    if (msg == nullptr) return;
    svcOutputDebugString(msg, static_cast<s32>(std::strlen(msg)));
    static const bool s_diag = []() {
        if (std::FILE *t = std::fopen("sdmc:/3ds/p2is/verify_on", "rb")) {
            std::fclose(t);
            return true;
        }
        return false;
    }();
    if (s_diag) {
        if (std::FILE *f = std::fopen("sdmc:/3ds/p2is/boot.log", "a")) {
            std::fprintf(f, "%s\n", msg);
            std::fclose(f);
        }
    }
    if (ctr().gfx_ready) {
        std::printf("%s\n", msg);
        std::fflush(stdout);
    }
}

void ctr_host_log_mem() {
    char buf[160];
    const u32 app_size = osGetMemRegionSize(MEMREGION_APPLICATION);
    const u32 app_free = osGetMemRegionFree(MEMREGION_APPLICATION);
    const u32 lin_space = linearSpaceFree();
    const struct mallinfo mi = mallinfo();
    const unsigned long heap_used_mib = static_cast<unsigned long>(mi.uordblks / (1024 * 1024));
    const unsigned long heap_free_mib = static_cast<unsigned long>(mi.fordblks / (1024 * 1024));
    std::snprintf(buf, sizeof(buf),
        "[3ds-mem] app=%luM free=%luM heap_used=%luM heap_free=%luM lin_free=%luK",
        static_cast<unsigned long>(app_size / (1024u * 1024u)),
        static_cast<unsigned long>(app_free / (1024u * 1024u)),
        heap_used_mib,
        heap_free_mib,
        static_cast<unsigned long>(lin_space / 1024u));
    ctr_host_log(buf);
}

void ctr_host_init_audio() {
    auto &s = ctr();
    if (s.audio_ready) return;
    if (R_FAILED(ndspInit())) return;

    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    const std::size_t buf_bytes = kAudioBufFrames * 2u * sizeof(std::int16_t);
    for (int ch = 0; ch < static_cast<int>(kAudioChannels); ++ch) {
        ndspChnReset(ch);
        ndspChnSetInterp(ch, NDSP_INTERP_LINEAR);
        ndspChnSetRate(ch, 44100.0f);
        ndspChnSetFormat(ch, NDSP_FORMAT_STEREO_PCM16);
        auto &achan = s.channels[static_cast<std::size_t>(ch)];
        for (std::size_t i = 0; i < kAudioBufCount; ++i) {
            achan.wave_pcm[i] = static_cast<std::int16_t *>(linearAlloc(buf_bytes));
            std::memset(&achan.wave_bufs[i], 0, sizeof(ndspWaveBuf));
            if (achan.wave_pcm[i] != nullptr) {
                std::memset(achan.wave_pcm[i], 0, buf_bytes);
                achan.wave_bufs[i].data_vaddr = achan.wave_pcm[i];
                achan.wave_bufs[i].nsamples = kAudioBufFrames;
                achan.wave_bufs[i].status = NDSP_WBUF_DONE;
            }
        }
    }
    s.audio_ready = true;
}

void ctr_host_shutdown() {
    auto &s = ctr();
    if (s.audio_ready) {
        for (int ch = 0; ch < static_cast<int>(kAudioChannels); ++ch) {
            ndspChnWaveBufClear(ch);
        }
        ndspExit();
        for (auto &achan : s.channels) {
            for (std::size_t i = 0; i < kAudioBufCount; ++i) {
                if (achan.wave_pcm[i] != nullptr) {
                    linearFree(achan.wave_pcm[i]);
                    achan.wave_pcm[i] = nullptr;
                }
            }
        }
        s.audio_ready = false;
    }
    if (s.romfs_ready) {
        romfsExit();
        s.romfs_ready = false;
    }
    if (s.gfx_ready) {
        gfxExit();
        s.gfx_ready = false;
    }
}

void ctr_host_wait_exit() {
    if (!ctr().gfx_ready) return;
    std::printf("\nPress START to exit...\n");
    std::fflush(stdout);
    while (aptMainLoop()) {
        hidScanInput();
        if ((hidKeysDown() & KEY_START) != 0u) break;
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
}

void ctr_host_poll_input(PadSnapshot &snap, bool &quit_requested) {
    if (!aptMainLoop()) {
        quit_requested = true;
        snap.quit_requested = true;
        return;
    }
    hidScanInput();
    const std::uint32_t held = hidKeysHeld();

    std::uint32_t buttons = 0u;
    if ((held & KEY_SELECT) != 0u) buttons |= psp_button::kSelect;
    if ((held & KEY_START) != 0u) buttons |= psp_button::kStart;
    if ((held & KEY_DUP) != 0u) buttons |= psp_button::kUp;
    if ((held & KEY_DRIGHT) != 0u) buttons |= psp_button::kRight;
    if ((held & KEY_DDOWN) != 0u) buttons |= psp_button::kDown;
    if ((held & KEY_DLEFT) != 0u) buttons |= psp_button::kLeft;
    if ((held & KEY_L) != 0u) buttons |= psp_button::kLTrigger;
    if ((held & KEY_R) != 0u) buttons |= psp_button::kRTrigger;
    if ((held & KEY_X) != 0u) buttons |= psp_button::kTriangle;
    if ((held & KEY_A) != 0u) buttons |= psp_button::kCircle;
    if ((held & KEY_B) != 0u) buttons |= psp_button::kCross;
    if ((held & KEY_Y) != 0u) buttons |= psp_button::kSquare;

    circlePosition pos{};
    hidCircleRead(&pos);
    snap.buttons = buttons;
    snap.lx = map_circle_axis(pos.dx, false);
    snap.ly = map_circle_axis(pos.dy, true);
}

void ctr_host_present_rgba(const std::uint32_t *src_rgba, int src_w, int src_h) {
    if (!ctr().gfx_ready || src_rgba == nullptr || src_w <= 0 || src_h <= 0) return;
    static std::uint32_t s_frames = 0u;
    static u64 s_t_start = osGetTime();
    ++s_frames;
    const u64 t_blit0 = osGetTime();

    std::uint8_t *fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, nullptr, nullptr);
    if (fb == nullptr) return;

    static int cached_w = 0;
    static int cached_h = 0;
    static std::array<int, kTopWidth> sx_lut{};
    static std::array<int, kTopHeight> sy_lut{};
    if (cached_w != src_w || cached_h != src_h) {
        cached_w = src_w;
        cached_h = src_h;
        for (int x = 0; x < kTopWidth; ++x) sx_lut[static_cast<std::size_t>(x)] = (x * src_w) / kTopWidth;
        for (int y = 0; y < kTopHeight; ++y) {
            const int src_y = ((kTopHeight - 1 - y) * src_h) / kTopHeight;
            sy_lut[static_cast<std::size_t>(y)] = src_y * src_w;
        }
    }

    // 3DS top framebuffer is column-major (x: 0..399, bottom-to-top y: 239..0) in RGB565.
    auto *fb16 = reinterpret_cast<std::uint16_t *>(fb);
    for (int x = 0; x < kTopWidth; ++x) {
        const std::uint32_t *col_src = src_rgba + sx_lut[static_cast<std::size_t>(x)];
        std::uint16_t *col = fb16 + x * kTopHeight;
        for (int y = 0; y < kTopHeight; ++y) {
            const std::uint32_t px = col_src[sy_lut[static_cast<std::size_t>(y)]];
            const std::uint16_t r5 = static_cast<std::uint16_t>((px >> 3u) & 0x1Fu);
            const std::uint16_t g6 = static_cast<std::uint16_t>((px >> 10u) & 0x3Fu);
            const std::uint16_t b5 = static_cast<std::uint16_t>((px >> 19u) & 0x1Fu);
            col[y] = static_cast<std::uint16_t>((r5 << 11u) | (g6 << 5u) | b5);
        }
    }

    gfxFlushBuffers();
    gfxSwapBuffers();
    (void)t_blit0;
    (void)s_frames;
    (void)s_t_start;
}

void ctr_host_note_hw_frame() {
    static std::uint32_t s_hw_frames = 0u;
    static u64 s_hw_prev = osGetTime();
    static std::uint64_t s_insn_prev = 0u;
    ++s_hw_frames;
    if ((s_hw_frames % 60u) == 0u && s_hw_frames <= 1800u) {
        static const bool s_diag = []() {
            if (std::FILE *t = std::fopen("sdmc:/3ds/p2is/verify_on", "rb")) { std::fclose(t); return true; }
            return false;
        }();
        if (s_diag) {
            const u64 now = osGetTime();
            const u64 delta_ms = now - s_hw_prev;
            s_hw_prev = now;
            const auto stats = psprecomp::interpreter_stats();
            const std::uint64_t delta_insn = stats.instructions - s_insn_prev;
            s_insn_prev = stats.instructions;
            char buf[160];
            std::snprintf(buf, sizeof(buf), "[3ds-perf] f=%lu dt_ms=%llu fps=%.1f d_insn=%llu",
                static_cast<unsigned long>(s_hw_frames),
                static_cast<unsigned long long>(delta_ms),
                delta_ms > 0u ? (60000.0 / static_cast<double>(delta_ms)) : 0.0,
                static_cast<unsigned long long>(delta_insn));
            ctr_host_log(buf);
        }
    }
    if (s_hw_frames == 300u || s_hw_frames == 900u || s_hw_frames == 1050u || s_hw_frames == 1140u ||
        s_hw_frames == 1260u || s_hw_frames == 1440u || s_hw_frames == 1620u || s_hw_frames == 1800u ||
        s_hw_frames == 2000u || s_hw_frames == 2200u) {
        if (std::FILE *chk = std::fopen("sdmc:/3ds/p2is/verify_on", "rb")) {
            std::fclose(chk);
            gspWaitForVBlank();
            const std::uint8_t *fb_raw = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, nullptr, nullptr);
            if (fb_raw != nullptr) {
                char ppm_path[64];
                std::snprintf(ppm_path, sizeof(ppm_path), "sdmc:/3ds/p2is/hw_frame%lu.ppm", static_cast<unsigned long>(s_hw_frames));
                if (std::FILE *img = std::fopen(ppm_path, "wb")) {
                    std::fprintf(img, "P6\n%d %d\n255\n", kTopWidth, kTopHeight);
                    const auto *fb16 = reinterpret_cast<const std::uint16_t *>(fb_raw);
                    for (int y = 0; y < kTopHeight; ++y) {
                        const int col_y = kTopHeight - 1 - y;
                        for (int x = 0; x < kTopWidth; ++x) {
                            const std::uint16_t p = fb16[x * kTopHeight + col_y];
                            const unsigned char rgb[3] = {
                                static_cast<unsigned char>(((p >> 11u) & 0x1Fu) * 255u / 31u),
                                static_cast<unsigned char>(((p >> 5u) & 0x3Fu) * 255u / 63u),
                                static_cast<unsigned char>((p & 0x1Fu) * 255u / 31u),
                            };
                            std::fwrite(rgb, 1, 3, img);
                        }
                    }
                    std::fclose(img);
                }
            }
        }
    }
}

void ctr_host_queue_audio(std::size_t channel, const std::int16_t *pcm_stereo, std::size_t frames) {
    auto &s = ctr();
    if (!s.audio_ready || pcm_stereo == nullptr || frames == 0u) return;

    const std::size_t ch = channel < kAudioChannels ? channel : 0u;
    auto &achan = s.channels[ch];
    const std::size_t count = std::min<std::size_t>(frames, kAudioBufFrames);
    for (std::size_t attempt = 0; attempt < kAudioBufCount; ++attempt) {
        const std::size_t idx = (achan.next_wave_buf + attempt) % kAudioBufCount;
        ndspWaveBuf &buf = achan.wave_bufs[idx];
        if (achan.wave_pcm[idx] == nullptr || buf.status != NDSP_WBUF_DONE) continue;
        std::memcpy(achan.wave_pcm[idx], pcm_stereo, count * 2u * sizeof(std::int16_t));
        buf.nsamples = static_cast<std::uint32_t>(count);
        DSP_FlushDataCache(achan.wave_pcm[idx], count * 2u * sizeof(std::int16_t));
        ndspChnWaveBufAdd(static_cast<int>(ch), &buf);
        achan.next_wave_buf = (idx + 1u) % kAudioBufCount;
        return;
    }
}

} // namespace p2_psp

#endif // defined(__3DS__)
