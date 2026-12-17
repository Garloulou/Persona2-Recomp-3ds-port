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
constexpr std::size_t kAudioChannels = 8u;
constexpr std::size_t kAudioBufFrames = 2048u;
constexpr std::size_t kAudioBufCount = 4u;
constexpr std::size_t kCsndRingFrames = 32768u;
constexpr std::size_t kCsndRingMask = kCsndRingFrames - 1u;
constexpr u32 kCsndSampleRate = 44100u;
constexpr u32 kCsndTimerDiv = 0x3FEC3FCu / kCsndSampleRate;
constexpr u64 kCsndTicksPerSample = 4ULL * static_cast<u64>(kCsndTimerDiv);

struct CtrAudioChannel {
    std::array<ndspWaveBuf, kAudioBufCount> wave_bufs{};
    std::array<std::int16_t *, kAudioBufCount> wave_pcm{};
    std::size_t next_wave_buf{};
};

struct CtrState {
    bool gfx_ready{};
    bool romfs_ready{};
    bool audio_ready{};
    bool csnd_ready{};
    bool csnd_started{};
    int csnd_ch_l{8};
    int csnd_ch_r{9};
    std::int16_t *csnd_ring_l{};
    std::int16_t *csnd_ring_r{};
    u64 csnd_start_tick{};
    u64 csnd_cleared_sample{};
    std::array<u64, kAudioChannels> csnd_ch_cursor{};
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

#if defined(P2_3DS_PROFILE)
namespace {
std::uint64_t g_ge_ticks = 0u;
}

void ctr_host_add_ge_ticks(std::uint64_t ticks) {
    g_ge_ticks += ticks;
}
#endif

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
    if (s.audio_ready || s.csnd_ready) return;
    const Result rc = ndspInit();
    if (R_SUCCEEDED(rc)) {
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
        ndspSetMasterVol(1.0f);
        float mix[12]{};
        mix[0] = 1.0f;
        mix[1] = 1.0f;
        const std::size_t buf_bytes = kAudioBufFrames * 2u * sizeof(std::int16_t);
        for (int ch = 0; ch < static_cast<int>(kAudioChannels); ++ch) {
            ndspChnReset(ch);
            ndspChnSetInterp(ch, NDSP_INTERP_LINEAR);
            ndspChnSetRate(ch, 44100.0f);
            ndspChnSetFormat(ch, NDSP_FORMAT_STEREO_PCM16);
            ndspChnSetMix(ch, mix);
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
        ctr_host_log("[3ds-audio] NDSP stereo audio ready (8 ch)");
        return;
    }

    const Result csnd_rc = csndInit();
    if (R_FAILED(csnd_rc)) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "[3ds-audio] ndsp=0x%08lX csnd=0x%08lX failed",
            static_cast<unsigned long>(rc), static_cast<unsigned long>(csnd_rc));
        ctr_host_log(msg);
        return;
    }

    int picked[2]{8, 9};
    int found = 0;
    for (int c = 8; c < 32 && found < 2; ++c) {
        if ((csndChannels & (1u << c)) != 0u) {
            picked[found++] = c;
        }
    }
    s.csnd_ch_l = picked[0];
    s.csnd_ch_r = picked[1];
    const std::size_t ring_bytes = kCsndRingFrames * sizeof(std::int16_t);
    s.csnd_ring_l = static_cast<std::int16_t *>(linearAlloc(ring_bytes));
    s.csnd_ring_r = static_cast<std::int16_t *>(linearAlloc(ring_bytes));
    if (s.csnd_ring_l == nullptr || s.csnd_ring_r == nullptr) {
        if (s.csnd_ring_l != nullptr) { linearFree(s.csnd_ring_l); s.csnd_ring_l = nullptr; }
        if (s.csnd_ring_r != nullptr) { linearFree(s.csnd_ring_r); s.csnd_ring_r = nullptr; }
        csndExit();
        ctr_host_log("[3ds-audio] CSND linearAlloc failed");
        return;
    }
    std::memset(s.csnd_ring_l, 0, ring_bytes);
    std::memset(s.csnd_ring_r, 0, ring_bytes);
    s.csnd_ready = true;
    {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "[3ds-audio] CSND fallback ready (ndsp=0x%08lX ch=%d/%d)",
            static_cast<unsigned long>(rc), s.csnd_ch_l, s.csnd_ch_r);
        ctr_host_log(msg);
    }
}

u64 csnd_advance_and_clear(CtrState &s) {
    if (!s.csnd_started) return 0u;
    const u64 now_sample = (svcGetSystemTick() - s.csnd_start_tick) / kCsndTicksPerSample;
    if (now_sample > s.csnd_cleared_sample) {
        const u64 span = std::min<u64>(now_sample - s.csnd_cleared_sample, kCsndRingFrames);
        const std::size_t start = static_cast<std::size_t>(
            (now_sample - span) & static_cast<u64>(kCsndRingMask));
        const std::size_t first = std::min<std::size_t>(static_cast<std::size_t>(span), kCsndRingFrames - start);
        std::memset(s.csnd_ring_l + start, 0, first * sizeof(std::int16_t));
        std::memset(s.csnd_ring_r + start, 0, first * sizeof(std::int16_t));
        GSPGPU_FlushDataCache(s.csnd_ring_l + start, static_cast<u32>(first * sizeof(std::int16_t)));
        GSPGPU_FlushDataCache(s.csnd_ring_r + start, static_cast<u32>(first * sizeof(std::int16_t)));
        const std::size_t second = static_cast<std::size_t>(span) - first;
        if (second > 0u) {
            std::memset(s.csnd_ring_l, 0, second * sizeof(std::int16_t));
            std::memset(s.csnd_ring_r, 0, second * sizeof(std::int16_t));
            GSPGPU_FlushDataCache(s.csnd_ring_l, static_cast<u32>(second * sizeof(std::int16_t)));
            GSPGPU_FlushDataCache(s.csnd_ring_r, static_cast<u32>(second * sizeof(std::int16_t)));
        }
        s.csnd_cleared_sample = now_sample;
    }
    return now_sample;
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
    if (s.csnd_ready) {
        if (s.csnd_started) {
            CSND_SetPlayState(static_cast<u32>(s.csnd_ch_l), 0);
            CSND_SetPlayState(static_cast<u32>(s.csnd_ch_r), 0);
            csndExecCmds(false);
            s.csnd_started = false;
        }
        csndExit();
        if (s.csnd_ring_l != nullptr) { linearFree(s.csnd_ring_l); s.csnd_ring_l = nullptr; }
        if (s.csnd_ring_r != nullptr) { linearFree(s.csnd_ring_r); s.csnd_ring_r = nullptr; }
        s.csnd_ready = false;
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
    if (ctr().csnd_ready && ctr().csnd_started) {
        (void)csnd_advance_and_clear(ctr());
    }
    static std::uint32_t s_hw_frames = 0u;
    static u64 s_hw_prev = osGetTime();
    static std::uint64_t s_insn_prev = 0u;
    ++s_hw_frames;
#if defined(P2_3DS_PROFILE)
    // Profiling builds keep logging past the boot sequence so gameplay can be measured.
    constexpr std::uint32_t kPerfLogFrames = UINT32_MAX;
#else
    constexpr std::uint32_t kPerfLogFrames = 1800u;
#endif
    if ((s_hw_frames % 60u) == 0u && s_hw_frames <= kPerfLogFrames) {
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
#if defined(P2_3DS_PROFILE)
            constexpr double kTicksPerMs = 268111.856; // SYSCLOCK_ARM11 / 1000
            std::snprintf(buf, sizeof(buf), "[3ds-ge] f=%lu ge_ms=%.1f (of %llu)",
                static_cast<unsigned long>(s_hw_frames), static_cast<double>(g_ge_ticks) / kTicksPerMs,
                static_cast<unsigned long long>(delta_ms));
            ctr_host_log(buf);
            g_ge_ticks = 0u;
            // Every 10 s: the guest entry points that cost the most interpreted instructions since the last
            // report. These are the functions worth adding to the hot-AOT unit list.
            if ((s_hw_frames % 600u) == 0u) {
                const auto entries = psprecomp::interpreter_entry_profile();
                const std::size_t shown = std::min<std::size_t>(entries.size(), 16u);
                for (std::size_t i = 0; i < shown && entries[i].second != 0u; ++i) {
                    std::snprintf(buf, sizeof(buf), "[3ds-hot] f=%lu pc=0x%08lX insn=%llu",
                        static_cast<unsigned long>(s_hw_frames), static_cast<unsigned long>(entries[i].first),
                        static_cast<unsigned long long>(entries[i].second));
                    ctr_host_log(buf);
                }
                psprecomp::reset_interpreter_stats();
                s_insn_prev = 0u;
            }
#endif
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
    if (pcm_stereo == nullptr || frames == 0u) return;

    if (s.csnd_ready) {
        if (!s.csnd_started) {
            const u32 ring_bytes = static_cast<u32>(kCsndRingFrames * sizeof(std::int16_t));
            std::memset(s.csnd_ring_l, 0, ring_bytes);
            std::memset(s.csnd_ring_r, 0, ring_bytes);
            GSPGPU_FlushDataCache(s.csnd_ring_l, ring_bytes);
            GSPGPU_FlushDataCache(s.csnd_ring_r, ring_bytes);
            csndPlaySound(s.csnd_ch_l, SOUND_REPEAT | SOUND_FORMAT_16BIT, kCsndSampleRate, 1.0f, -1.0f,
                s.csnd_ring_l, s.csnd_ring_l, ring_bytes);
            csndPlaySound(s.csnd_ch_r, SOUND_REPEAT | SOUND_FORMAT_16BIT, kCsndSampleRate, 1.0f, 1.0f,
                s.csnd_ring_r, s.csnd_ring_r, ring_bytes);
            csndExecCmds(true);
            s.csnd_start_tick = svcGetSystemTick();
            s.csnd_cleared_sample = 0u;
            s.csnd_ch_cursor.fill(2048u);
            s.csnd_started = true;
        }
        const u64 now_sample = csnd_advance_and_clear(s);
        const std::size_t ch = channel < kAudioChannels ? channel : 0u;
        u64 &cursor = s.csnd_ch_cursor[ch];
        if (cursor < now_sample + 1024u) {
            cursor = now_sample + 2048u;
        }
        if (cursor >= now_sample + kCsndRingFrames - 1024u) return;
        const std::size_t writable = std::min<std::size_t>(
            frames, static_cast<std::size_t>(now_sample + kCsndRingFrames - 1024u - cursor));
        for (std::size_t i = 0u; i < writable; ++i) {
            const std::size_t idx = static_cast<std::size_t>((cursor + i) & static_cast<u64>(kCsndRingMask));
            const std::int32_t sl = static_cast<std::int32_t>(s.csnd_ring_l[idx]) + pcm_stereo[i * 2u];
            const std::int32_t sr = static_cast<std::int32_t>(s.csnd_ring_r[idx]) + pcm_stereo[i * 2u + 1u];
            s.csnd_ring_l[idx] = static_cast<std::int16_t>(std::clamp<std::int32_t>(sl, -32768, 32767));
            s.csnd_ring_r[idx] = static_cast<std::int16_t>(std::clamp<std::int32_t>(sr, -32768, 32767));
        }
        const std::size_t start = static_cast<std::size_t>(cursor & static_cast<u64>(kCsndRingMask));
        const std::size_t first = std::min<std::size_t>(writable, kCsndRingFrames - start);
        GSPGPU_FlushDataCache(s.csnd_ring_l + start, static_cast<u32>(first * sizeof(std::int16_t)));
        GSPGPU_FlushDataCache(s.csnd_ring_r + start, static_cast<u32>(first * sizeof(std::int16_t)));
        const std::size_t second = writable - first;
        if (second > 0u) {
            GSPGPU_FlushDataCache(s.csnd_ring_l, static_cast<u32>(second * sizeof(std::int16_t)));
            GSPGPU_FlushDataCache(s.csnd_ring_r, static_cast<u32>(second * sizeof(std::int16_t)));
        }
        cursor += writable;
        return;
    }

    if (!s.audio_ready) return;

    const std::size_t ch = channel < kAudioChannels ? channel : 0u;
    auto &achan = s.channels[ch];
    std::size_t offset = 0u;
    while (offset < frames) {
        const std::size_t count = std::min<std::size_t>(frames - offset, kAudioBufFrames);
        bool queued = false;
        for (std::size_t attempt = 0; attempt < kAudioBufCount; ++attempt) {
            const std::size_t idx = (achan.next_wave_buf + attempt) % kAudioBufCount;
            ndspWaveBuf &buf = achan.wave_bufs[idx];
            if (achan.wave_pcm[idx] == nullptr ||
                (buf.status != NDSP_WBUF_DONE && buf.status != NDSP_WBUF_FREE)) {
                continue;
            }
            std::memcpy(achan.wave_pcm[idx], pcm_stereo + offset * 2u, count * 2u * sizeof(std::int16_t));
            buf.nsamples = static_cast<std::uint32_t>(count);
            DSP_FlushDataCache(achan.wave_pcm[idx], static_cast<u32>(count * 2u * sizeof(std::int16_t)));
            ndspChnWaveBufAdd(static_cast<int>(ch), &buf);
            achan.next_wave_buf = (idx + 1u) % kAudioBufCount;
            queued = true;
            break;
        }
        if (!queued) break;
        offset += count;
    }
}

} // namespace p2_psp

#endif // defined(__3DS__)
