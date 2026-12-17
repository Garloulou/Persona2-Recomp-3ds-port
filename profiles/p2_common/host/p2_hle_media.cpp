#include "p2_hle.hpp"
#include "p2_binary_io.hpp"
#include "p2_display_schedule.hpp"
#include "p2_sdl_host.hpp"

#include "psprecomp/common.hpp"

#if defined(__3DS__) && defined(P2_3DS_PROFILE)
#include "p2_3ds_host.hpp"
#include <3ds.h>
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <map>
#include <vector>

namespace p2_psp {
namespace {

constexpr std::uint32_t kEdramBase = 0x04000000u;
constexpr std::uint32_t kEdramSize = 0x00200000u;
constexpr std::uint32_t kAudioSampleRate = 44'100u;

struct DisplayState {
    std::uint32_t mode{};
    std::uint32_t width{kPspWidth};
    std::uint32_t height{kPspHeight};
    std::uint32_t framebuffer{kEdramBase};
    std::uint32_t buffer_width{512u};
    std::uint32_t pixel_format{3u};
};

struct GeCallback {
    std::uint32_t signal_function{};
    std::uint32_t signal_argument{};
    std::uint32_t finish_function{};
    std::uint32_t finish_argument{};
};

struct GeList {
    std::uint32_t pc{};
    std::uint32_t stall{};
    std::int32_t callback{-1};
    bool done{};
};

struct AudioChannel {
    bool reserved{};
    std::uint32_t samples{};
    std::uint32_t format{};
    std::uint64_t queued_until_us{};
};

struct MediaState {
    DisplayState display;
    std::uint32_t ctrl_cycle{};
    std::uint32_t ctrl_mode{};
    std::uint64_t last_ctrl_vblank{UINT64_MAX};
    DisplayPollGuard vcount;
    DisplayPollGuard is_vblank;
    std::map<std::int32_t, GeCallback> ge_callbacks;
    std::int32_t next_ge_callback{1};
    std::map<std::uint32_t, GeList> ge_lists;
    std::uint32_t next_ge_list{1u};
    std::array<AudioChannel, 8> audio{};
};

MediaState &media() {
    static MediaState state;
    return state;
}

void trigger_ge_finish(const GeList &list) {
    if (list.callback < 0) return;
    const auto cb = media().ge_callbacks.find(list.callback);
    if (cb == media().ge_callbacks.end() || cb->second.finish_function == 0u) return;
    InterruptCall call{};
    call.function = cb->second.finish_function;
    call.arguments = {0u, cb->second.finish_argument, 0u, 0u};
    kernel().queue_interrupt(std::move(call));
}

void execute_ge_list(Runtime &rt, GeList &list) {
    if (list.done || list.pc == 0u) return;
#if defined(__3DS__) && defined(P2_3DS_PROFILE)
    const std::uint64_t ge_t0 = svcGetSystemTick();
#endif
    const std::uint32_t next_pc = sdl_host().gpu().ge().execute(rt.memory(), list.pc, list.stall, list.done);
#if defined(__3DS__) && defined(P2_3DS_PROFILE)
    ctr_host_add_ge_ticks(svcGetSystemTick() - ge_t0);
#endif
    list.pc = next_pc;
    if (list.done) trigger_ge_finish(list);
}

void block_vblank(Runtime &rt, AllegrexContext &ctx, bool check_callbacks) {
    if (check_callbacks) (void)kernel().deliver_callbacks();
    (void)sdl_host().poll_input();
    if (sdl_host().quit_requested()) rt.stop("window closed");
    WaitState wait{};
    wait.type = WaitType::VBlank;
    kernel().block(ctx, wait, 0u);
}

std::uint32_t write_ctrl_buffers(
    psprecomp::GuestMemory &memory, const PadSnapshot &pad, std::uint32_t address, std::uint32_t count) {
    const std::uint32_t clamped = std::min<std::uint32_t>(count, 64u);
    const auto ts = static_cast<std::uint32_t>(kernel().now_us());
    for (std::uint32_t i = 0; i < clamped; ++i) {
        const std::uint32_t base = address + i * 16u;
        memory.store32(base + 0u, ts);
        memory.store32(base + 4u, pad.buttons);
        memory.store8(base + 8u, pad.lx);
        memory.store8(base + 9u, pad.ly);
        memory.store32(base + 10u, 0u);
        memory.store16(base + 14u, 0u);
    }
    return clamped;
}

} // namespace

void register_media(HleRegistrar &hle) {
    media() = MediaState{};

    hle.try_add("sceDisplay", "sceDisplaySetMode", [](Runtime &, AllegrexContext &ctx) {
        media().display.mode = arg(ctx, 0);
        media().display.width = arg(ctx, 1);
        media().display.height = arg(ctx, 2);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("sceDisplay", "sceDisplaySetFrameBuf", [](Runtime &rt, AllegrexContext &ctx) {
        media().display.framebuffer = arg(ctx, 0);
        media().display.buffer_width = arg(ctx, 1);
        media().display.pixel_format = arg(ctx, 2);
        sdl_host().present_frame(rt.memory(), media().display.framebuffer, media().display.buffer_width,
            media().display.pixel_format, arg(ctx, 3));
        if (sdl_host().quit_requested()) rt.stop("window closed");
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceDisplay", 0x9C6EAAD7u, "sceDisplayGetVcount", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint64_t vb = kernel().vblank_count();
        if (media().vcount.should_yield(vb, kernel().current_uid(), ctx.gpr[31])) {
            (void)sdl_host().poll_input();
            if (sdl_host().quit_requested()) rt.stop("window closed");
            WaitState wait{};
            wait.type = WaitType::VBlank;
            kernel().block(ctx, wait, static_cast<std::uint32_t>(vb + 1u));
            return;
        }
        kernel().finish(ctx, static_cast<std::uint32_t>(vb));
    });
    hle.bind("sceDisplay", 0x984C27E7u, "sceDisplayWaitVblankStart",
        [](Runtime &rt, AllegrexContext &ctx) { block_vblank(rt, ctx, false); });
    hle.bind("sceDisplay", 0x46F186C3u, "sceDisplayWaitVblankStartCB",
        [](Runtime &rt, AllegrexContext &ctx) { block_vblank(rt, ctx, true); });
    hle.bind("sceDisplay", 0x36CDFADEu, "sceDisplayWaitVblank",
        [](Runtime &rt, AllegrexContext &ctx) { block_vblank(rt, ctx, false); });
    hle.bind("sceDisplay", 0x8EB9EC49u, "sceDisplayWaitVblankCB",
        [](Runtime &rt, AllegrexContext &ctx) { block_vblank(rt, ctx, true); });
    hle.bind("sceDisplay", 0x4D4E10ECu, "sceDisplayIsVblank", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint64_t vb = kernel().vblank_count();
        if (media().is_vblank.should_yield(vb, kernel().current_uid(), ctx.gpr[31])) {
            (void)sdl_host().poll_input();
            if (sdl_host().quit_requested()) rt.stop("window closed");
            WaitState wait{};
            wait.type = WaitType::VBlank;
            kernel().block(ctx, wait, 1u);
            return;
        }
        const std::uint64_t into_frame = kernel().now_us() % kVBlankPeriodUs;
        kernel().finish(ctx, into_frame >= kVBlankPeriodUs - 1300u ? 1u : 0u);
    });
    hle.bind("sceDisplay", 0x77ED8B3Au, "sceDisplayWaitVblankStartMultiCB", [](Runtime &rt, AllegrexContext &ctx) {
        (void)kernel().deliver_callbacks();
        (void)sdl_host().poll_input();
        if (sdl_host().quit_requested()) rt.stop("window closed");
        const std::uint32_t count = std::max<std::uint32_t>(arg(ctx, 0), 1u);
        kernel().delay_current(ctx, static_cast<std::uint64_t>(count) * kVBlankPeriodUs, 0u);
    });
    hle.bind("sceDisplay", 0xDBA6C4C4u, "sceDisplayGetFramePerSec", [](Runtime &, AllegrexContext &ctx) {
        ctx.fpr[0] = 59.94006f;
        kernel().finish(ctx, 0u);
    });

    hle.try_add("sceCtrl", "sceCtrlSetSamplingCycle", [](Runtime &, AllegrexContext &ctx) {
        media().ctrl_cycle = arg(ctx, 0);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("sceCtrl", "sceCtrlSetSamplingMode", [](Runtime &, AllegrexContext &ctx) {
        media().ctrl_mode = arg(ctx, 0);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceCtrl", 0xA7144800u, "sceCtrlSetIdleCancelThreshold",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); });
    hle.try_add("sceCtrl", "sceCtrlPeekBufferPositive", [](Runtime &rt, AllegrexContext &ctx) {
        const PadSnapshot pad = sdl_host().poll_input();
        if (pad.quit_requested) rt.stop("window closed");
        kernel().finish(ctx, write_ctrl_buffers(rt.memory(), pad, arg(ctx, 0), arg(ctx, 1)));
    });
    hle.try_add("sceCtrl", "sceCtrlReadBufferPositive", [](Runtime &rt, AllegrexContext &ctx) {
        const PadSnapshot pad = sdl_host().poll_input();
        if (pad.quit_requested) rt.stop("window closed");
        const std::uint32_t written = write_ctrl_buffers(rt.memory(), pad, arg(ctx, 0), arg(ctx, 1));
        const std::uint64_t vb = kernel().vblank_count();
        if (media().last_ctrl_vblank == vb) {
            media().last_ctrl_vblank = vb + 1u;
            WaitState wait{};
            wait.type = WaitType::VBlank;
            kernel().block(ctx, wait, written);
            return;
        }
        media().last_ctrl_vblank = vb;
        kernel().finish(ctx, written);
    });

    hle.try_add("sceGe_user", "sceGeEdramGetAddr",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, kEdramBase); });
    hle.try_add("sceGe_user", "sceGeEdramGetSize",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, kEdramSize); });
    hle.bind("sceGe_user", 0xA4FC06A4u, "sceGeSetCallback", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t param = arg(ctx, 0);
        GeCallback cb{};
        if (param != 0u) {
            cb.signal_function = rt.memory().load32(param + 0u);
            cb.signal_argument = rt.memory().load32(param + 4u);
            cb.finish_function = rt.memory().load32(param + 8u);
            cb.finish_argument = rt.memory().load32(param + 12u);
        }
        const std::int32_t id = media().next_ge_callback++;
        media().ge_callbacks.emplace(id, cb);
        kernel().finish(ctx, static_cast<std::uint32_t>(id));
    });
    hle.bind("sceGe_user", 0x05DB22CEu, "sceGeUnsetCallback", [](Runtime &, AllegrexContext &ctx) {
        media().ge_callbacks.erase(static_cast<std::int32_t>(arg(ctx, 0)));
        kernel().finish(ctx, 0u);
    });
    const auto enqueue_list = [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t id = media().next_ge_list++;
        GeList list{};
        list.pc = arg(ctx, 0);
        list.stall = arg(ctx, 1);
        list.callback = static_cast<std::int32_t>(arg(ctx, 2));
        list.done = false;
        execute_ge_list(rt, list);
        media().ge_lists[id] = list;
        kernel().finish(ctx, id);
    };
    hle.bind("sceGe_user", 0xAB49E76Au, "sceGeListEnQueue", enqueue_list);
    hle.bind("sceGe_user", 0x1C0D95A6u, "sceGeListEnQueueHead", enqueue_list);
    hle.bind("sceGe_user", 0xE0D68148u, "sceGeListUpdateStallAddr", [](Runtime &rt, AllegrexContext &ctx) {
        auto found = media().ge_lists.find(arg(ctx, 0));
        if (found != media().ge_lists.end()) {
            found->second.stall = arg(ctx, 1);
            execute_ge_list(rt, found->second);
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceGe_user", 0x03444EB4u, "sceGeListSync", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceGe_user", 0xB287BD61u, "sceGeDrawSync", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceGe_user", 0xB448EC0Du, "sceGeBreak", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceGe_user", 0x4C06E472u, "sceGeContinue", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, 0u);
    });

    hle.try_add("sceAudio", "sceAudioChReserve", [](Runtime &, AllegrexContext &ctx) {
        std::int32_t ch = static_cast<std::int32_t>(arg(ctx, 0));
        if (ch < 0) {
            for (std::int32_t i = 0; i < static_cast<std::int32_t>(media().audio.size()); ++i) {
                if (!media().audio[i].reserved) {
                    ch = i;
                    break;
                }
            }
        }
        if (ch < 0 || ch >= static_cast<std::int32_t>(media().audio.size())) {
            kernel().finish(ctx, 0x80260005u);
            return;
        }
        media().audio[ch] = AudioChannel{true, arg(ctx, 1), arg(ctx, 2), kernel().now_us()};
        kernel().finish(ctx, static_cast<std::uint32_t>(ch));
    });
    hle.try_add("sceAudio", "sceAudioChRelease", [](Runtime &, AllegrexContext &ctx) {
        const auto ch = static_cast<std::size_t>(arg(ctx, 0));
        if (ch < media().audio.size()) media().audio[ch].reserved = false;
        kernel().finish(ctx, 0u);
    });
    hle.try_add("sceAudio", "sceAudioChangeChannelVolume",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); });
    hle.try_add("sceAudio", "sceAudioChangeChannelConfig", [](Runtime &, AllegrexContext &ctx) {
        const auto ch = static_cast<std::size_t>(arg(ctx, 0));
        if (ch < media().audio.size()) media().audio[ch].format = arg(ctx, 1);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("sceAudio", "sceAudioSetChannelDataLen", [](Runtime &, AllegrexContext &ctx) {
        const auto ch = static_cast<std::size_t>(arg(ctx, 0));
        if (ch < media().audio.size()) media().audio[ch].samples = arg(ctx, 1);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("sceAudio", "sceAudioGetChannelRestLength", [](Runtime &, AllegrexContext &ctx) {
        const auto ch = static_cast<std::size_t>(arg(ctx, 0));
        if (ch >= media().audio.size()) {
            kernel().finish(ctx, 0u);
            return;
        }
        const std::uint64_t now = kernel().now_us();
        const std::uint64_t rem = media().audio[ch].queued_until_us > now ? media().audio[ch].queued_until_us - now : 0u;
        kernel().finish(ctx, static_cast<std::uint32_t>(rem * kAudioSampleRate / 1'000'000u));
    });

    const auto output_audio = [](Runtime &rt, AllegrexContext &ctx, bool blocking, bool panned) {
        const auto ch = static_cast<std::size_t>(arg(ctx, 0));
        if (ch >= media().audio.size() || !media().audio[ch].reserved) {
            kernel().finish(ctx, 0x80260001u);
            return;
        }
        AudioChannel &audio = media().audio[ch];
        const std::uint32_t samples = audio.samples != 0u ? audio.samples : 1024u;
        const std::uint32_t buf_addr = panned ? arg(ctx, 3) : arg(ctx, 2);
        const std::int32_t vol_l = std::min<std::int32_t>(static_cast<std::int32_t>(arg(ctx, 1)), 0x8000);
        const std::int32_t vol_r = panned ? std::min<std::int32_t>(static_cast<std::int32_t>(arg(ctx, 2)), 0x8000) : vol_l;
        if (static const bool trace_audio = std::getenv("P2_TRACE_AUDIO") != nullptr; trace_audio && buf_addr != 0u) {
            static std::array<std::uint64_t, 8> ch_calls{};
            static std::array<int, 8> ch_nonzero{};
            const bool mono = (audio.format == 0x10u);
            const std::size_t bytes_needed = static_cast<std::size_t>(samples) * (mono ? 2u : 4u);
            int peak = 0;
            if (const std::uint8_t *raw = rt.memory().raw_pointer(buf_addr, bytes_needed)) {
                for (std::uint32_t i = 0; i < samples; ++i) {
                    const std::int16_t s = static_cast<std::int16_t>(raw[i * (mono ? 2u : 4u)] | (raw[i * (mono ? 2u : 4u) + 1u] << 8u));
                    peak = std::max(peak, std::abs(static_cast<int>(s)));
                }
            }
            if (ch < 8u && ((peak > 0 && ++ch_nonzero[ch] <= 10) || ++ch_calls[ch] <= 2u)) {
                std::cout << "[audio] ch=" << ch << " calls=" << ch_calls[ch] << " nz=" << ch_nonzero[ch]
                          << " fmt=0x" << std::hex << audio.format << std::dec << " samples=" << samples
                          << " vol=(" << vol_l << "," << vol_r << ") peak=" << peak << "\n";
            }
        }
        if (buf_addr != 0u && sdl_host().active()) {
            const bool mono = (audio.format == 0x10u);
            thread_local std::vector<std::int16_t> pcm;
            pcm.resize(static_cast<std::size_t>(samples) * 2u);
            const std::size_t bytes_needed = static_cast<std::size_t>(samples) * (mono ? 2u : 4u);
            const std::uint8_t *raw = rt.memory().contains(buf_addr, bytes_needed)
                ? rt.memory().raw_pointer(buf_addr, bytes_needed)
                : nullptr;
            if (raw != nullptr) {
                for (std::uint32_t i = 0; i < samples; ++i) {
                    const std::int16_t sl = mono
                        ? static_cast<std::int16_t>(raw[i * 2u] | (raw[i * 2u + 1u] << 8u))
                        : static_cast<std::int16_t>(raw[i * 4u] | (raw[i * 4u + 1u] << 8u));
                    const std::int16_t sr = mono ? sl
                        : static_cast<std::int16_t>(raw[i * 4u + 2u] | (raw[i * 4u + 3u] << 8u));
                    pcm[i * 2u] = static_cast<std::int16_t>(std::clamp<std::int32_t>((sl * vol_l) >> 15, -32768, 32767));
                    pcm[i * 2u + 1u] = static_cast<std::int16_t>(std::clamp<std::int32_t>((sr * vol_r) >> 15, -32768, 32767));
                }
                sdl_host().queue_channel_audio(ch, pcm.data(), samples);
            }
        }
        const std::uint64_t duration_us = (static_cast<std::uint64_t>(samples) * 1'000'000u) / kAudioSampleRate;
        const std::uint64_t now = kernel().now_us();
        if (audio.queued_until_us < now) audio.queued_until_us = now;
        const std::uint64_t finish_us = audio.queued_until_us + duration_us;
        audio.queued_until_us = finish_us;
        // Buffer ~135ms ahead on large streams so GPU/disc frame hitches never starve the audio ring.
        const std::uint64_t max_ahead_us = (samples >= 1024u)
            ? std::min<std::uint64_t>(duration_us * 3u, 135'000u)
            : std::min<std::uint64_t>(duration_us * 2u, 45'000u);
        if (blocking && finish_us > now + max_ahead_us) {
            kernel().delay_current(ctx, finish_us - now - max_ahead_us, samples);
            return;
        }
        kernel().finish(ctx, samples);
    };
    hle.try_add("sceAudio", "sceAudioOutputPannedBlocking",
        [output_audio](Runtime &rt, AllegrexContext &ctx) { output_audio(rt, ctx, true, true); });
    hle.bind("sceAudio", 0x136CAF51u, "sceAudioOutputBlocking",
        [output_audio](Runtime &rt, AllegrexContext &ctx) { output_audio(rt, ctx, true, false); });
    hle.bind("sceAudio", 0xE2D56B2Du, "sceAudioOutputPanned",
        [output_audio](Runtime &rt, AllegrexContext &ctx) { output_audio(rt, ctx, false, true); });
}

void current_display_mode(std::uint32_t &fb_addr, std::uint32_t &stride, std::uint32_t &format) {
    fb_addr = media().display.framebuffer;
    stride = media().display.buffer_width;
    format = media().display.pixel_format;
}

void serialize_media_state(BinaryWriter &out) {
    const auto &m = media();
    out.write_pod(m.display);
    out.write_pod(m.ctrl_cycle);
    out.write_pod(m.ctrl_mode);
    out.write_pod(m.last_ctrl_vblank);
    // Preserve the original save layout. Consecutive poll detection restarts on load.
    out.write_pod(m.vcount.vblank);
    out.write_pod(m.vcount.total);
    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(m.ge_callbacks.size()));
    for (const auto &[id, cb] : m.ge_callbacks) {
        out.write_pod(id);
        out.write_pod(cb);
    }
    out.write_pod(m.next_ge_callback);
    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(m.ge_lists.size()));
    for (const auto &[id, lst] : m.ge_lists) {
        out.write_pod(id);
        out.write_pod(lst);
    }
    out.write_pod(m.next_ge_list);
    out.write_pod(m.audio);
}

bool deserialize_media_state(BinaryReader &in) {
    MediaState restored{};
    if (!in.read_pod(restored.display) || !in.read_pod(restored.ctrl_cycle) || !in.read_pod(restored.ctrl_mode) ||
        !in.read_pod(restored.last_ctrl_vblank) || !in.read_pod(restored.vcount.vblank) ||
        !in.read_pod(restored.vcount.total)) {
        return false;
    }
    std::uint32_t cb_count = 0u;
    if (!in.read_pod(cb_count) || cb_count > 1024u) return false;
    for (std::uint32_t i = 0; i < cb_count; ++i) {
        std::int32_t id = 0;
        GeCallback cb{};
        if (!in.read_pod(id) || !in.read_pod(cb)) return false;
        restored.ge_callbacks.emplace(id, cb);
    }
    if (!in.read_pod(restored.next_ge_callback)) return false;
    std::uint32_t lst_count = 0u;
    if (!in.read_pod(lst_count) || lst_count > 4096u) return false;
    for (std::uint32_t i = 0; i < lst_count; ++i) {
        std::uint32_t id = 0u;
        GeList lst{};
        if (!in.read_pod(id) || !in.read_pod(lst)) return false;
        restored.ge_lists.emplace(id, lst);
    }
    if (!in.read_pod(restored.next_ge_list) || !in.read_pod(restored.audio)) return false;
    media() = std::move(restored);
    return true;
}

} // namespace p2_psp
