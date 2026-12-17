#include "p2_hle.hpp"
#include "p2_binary_io.hpp"
#include "p2_sas_core.hpp"

#include "psprecomp/common.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#if defined(P2_ANDROID_APP)
#include <SDL3/SDL_log.h>
#endif
#if defined(__3DS__)
#include "p2_3ds_gpu.hpp"
#include "p2_3ds_host.hpp"
#include <3ds.h>
#endif

#if defined(P2_HAS_FFMPEG)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
}
#endif

namespace p2_psp {
namespace {

namespace atrac_error {
constexpr std::uint32_t kNoAtracId = 0x80630003u;
constexpr std::uint32_t kBadAtracId = 0x80630005u;
constexpr std::uint32_t kNoData = 0x80630010u;
constexpr std::uint32_t kSizeTooSmall = 0x80630011u;
constexpr std::uint32_t kNoLoopInformation = 0x80630022u;
constexpr std::uint32_t kAllDataDecoded = 0x80630024u;
} // namespace atrac_error

namespace mpeg_error {
constexpr std::uint32_t kNoData = 0x80618001u;
constexpr std::uint32_t kInvalidValue = 0x806101FEu;
constexpr std::uint32_t kNoMemory = 0x80610022u;
} // namespace mpeg_error

constexpr std::uint32_t kPsmfMagic = 0x464D5350u; // "PSMF"
constexpr std::uint32_t kMpegMemorySize = 0x10000u;
constexpr std::uint32_t kMpegPackSize = 2048u;
constexpr std::uint32_t kRingbufferPacketOverhead = 104u;
constexpr std::uint32_t kMpegHandleOffset = 0x30u;
constexpr std::uint32_t kMpegAtracEsSize = 2112u;
constexpr std::uint32_t kMpegAtracOutputSize = 8192u;
constexpr std::uint32_t kMpegAtracSamples = 2048u;
constexpr std::int64_t kVideoFrameTicks = 3003; // 90 kHz / 29.97 fps

namespace mpeg_ring {
constexpr std::uint32_t kPackets = 0x00u;
constexpr std::uint32_t kRead = 0x04u;
constexpr std::uint32_t kWritten = 0x08u;
constexpr std::uint32_t kFilled = 0x0Cu;
constexpr std::uint32_t kPacketSize = 0x10u;
constexpr std::uint32_t kData = 0x14u;
constexpr std::uint32_t kCallback = 0x18u;
constexpr std::uint32_t kCallbackArgument = 0x1Cu;
constexpr std::uint32_t kDataEnd = 0x20u;
constexpr std::uint32_t kSemaphore = 0x24u;
constexpr std::uint32_t kMpeg = 0x28u;
} // namespace mpeg_ring

namespace mpeg_au {
constexpr std::uint32_t kPtsHigh = 0x00u;
constexpr std::uint32_t kPtsLow = 0x04u;
constexpr std::uint32_t kDtsHigh = 0x08u;
constexpr std::uint32_t kDtsLow = 0x0Cu;
constexpr std::uint32_t kEsBuffer = 0x10u;
constexpr std::uint32_t kSize = 0x14u;
} // namespace mpeg_au

struct MpegAccessUnit {
    std::int64_t pts{-1};
    std::int64_t dts{-1};
    std::uint32_t size{};
    std::uint16_t audio_params{};
    std::vector<std::uint8_t> payload;
};

// Lightweight MPEG-2 PS / PSP PSMF demultiplexer: advances SceMpegRingbuffer read
// pointers and extracts real AVC/ATRAC3plus access unit timing from 2048-byte packs.
class PsmfStreamDemuxer {
public:
    void reset() { *this = PsmfStreamDemuxer{}; }

    void push_pack(std::span<const std::uint8_t> pack) {
        if (pack.size() < 14u || pack[0] != 0u || pack[1] != 0u || pack[2] != 1u || pack[3] != 0xBAu) return;
        std::size_t offset = 14u + (pack[13] & 7u);
        bool got_video = false;
        bool got_audio = false;
        while (offset + 6u <= pack.size() && pack[offset] == 0u && pack[offset + 1u] == 0u && pack[offset + 2u] == 1u) {
            const std::uint8_t stream = pack[offset + 3u];
            const std::size_t length = (static_cast<std::size_t>(pack[offset + 4u]) << 8u) | pack[offset + 5u];
            const std::size_t body = offset + 6u;
            const std::size_t end = std::min(body + length, pack.size());
            offset = body + length;
            if ((stream != 0xE0u && stream != 0xBDu) || end < body + 3u) continue;
            const std::uint8_t flags = pack[body + 1u];
            const std::size_t header = body + 3u + pack[body + 2u];
            if (header > end) continue;
            std::int64_t pts = -1;
            std::int64_t dts = -1;
            if ((flags & 0x80u) != 0u && body + 8u <= end) pts = read_pes_ts(&pack[body + 3u]);
            if ((flags & 0x40u) != 0u && body + 13u <= end) dts = read_pes_ts(&pack[body + 8u]);
            const auto payload = pack.subspan(header, end - header);
            if (stream == 0xE0u) {
                if (pts >= 0) video_stamps_.push_back(Stamp{video_.size(), pts, dts >= 0 ? dts : pts});
                video_.insert(video_.end(), payload.begin(), payload.end());
                got_video = true;
            } else if (payload.size() > 4u && payload[0] == 0u) {
                if (pts >= 0) audio_stamps_.push_back(Stamp{audio_.size(), pts, pts});
                audio_.insert(audio_.end(), payload.begin() + 4, payload.end());
                got_audio = true;
            }
        }
        if (got_video) split_video();
        if (got_audio) split_audio();
    }

    void end_of_stream() {
        ended_ = true;
        split_video();
    }

    [[nodiscard]] bool video_ready() const noexcept { return !video_units_.empty(); }
    [[nodiscard]] bool audio_ready() const noexcept { return !audio_units_.empty(); }

    [[nodiscard]] std::optional<MpegAccessUnit> pop_video() {
        if (video_units_.empty()) return std::nullopt;
        MpegAccessUnit out = video_units_.front();
        video_units_.pop_front();
        return out;
    }

    [[nodiscard]] std::optional<MpegAccessUnit> pop_audio() {
        if (audio_units_.empty()) return std::nullopt;
        MpegAccessUnit out = audio_units_.front();
        audio_units_.pop_front();
        return out;
    }

private:
    struct Stamp {
        std::size_t offset{};
        std::int64_t pts{};
        std::int64_t dts{};
    };

    [[nodiscard]] static std::int64_t read_pes_ts(const std::uint8_t *b) noexcept {
        return (static_cast<std::int64_t>((b[0] >> 1u) & 7u) << 30u) | (static_cast<std::int64_t>(b[1]) << 22u) |
            (static_cast<std::int64_t>(b[2] >> 1u) << 15u) | (static_cast<std::int64_t>(b[3]) << 7u) |
            static_cast<std::int64_t>(b[4] >> 1u);
    }

    void split_video() {
        for (std::size_t i = video_scanned_; i + 3u < video_.size(); ++i) {
            if (video_[i] == 0u && video_[i + 1u] == 0u && video_[i + 2u] == 1u && (video_[i + 3u] & 0x1Fu) == 9u) {
                video_starts_.push_back(i > 0u && video_[i - 1u] == 0u ? i - 1u : i);
                i += 3u;
            }
        }
        video_scanned_ = video_.size() >= 3u ? video_.size() - 3u : 0u;

        std::size_t consumed = 0u;
        std::size_t index = 0u;
        while (index < video_starts_.size()) {
            const std::size_t start = video_starts_[index];
            std::size_t end{};
            if (index + 1u < video_starts_.size())
                end = video_starts_[index + 1u];
            else if (ended_)
                end = video_.size();
            else
                break;

            MpegAccessUnit unit{};
            unit.size = static_cast<std::uint32_t>(end - start);
            unit.payload.assign(
                video_.begin() + static_cast<std::ptrdiff_t>(start),
                video_.begin() + static_cast<std::ptrdiff_t>(end));
            std::optional<Stamp> stamp;
            while (!video_stamps_.empty() && video_stamps_.front().offset <= start) {
                stamp = video_stamps_.front();
                video_stamps_.pop_front();
            }
            if (stamp) {
                unit.pts = stamp->pts;
                unit.dts = stamp->dts;
            } else if (last_video_pts_ >= 0) {
                unit.pts = last_video_pts_ + kVideoFrameTicks;
                unit.dts = last_video_dts_ + kVideoFrameTicks;
            }
            last_video_pts_ = unit.pts;
            last_video_dts_ = unit.dts;
            video_units_.push_back(std::move(unit));
            consumed = end;
            ++index;
        }
        if (consumed == 0u) return;
        video_.erase(video_.begin(), video_.begin() + static_cast<std::ptrdiff_t>(consumed));
        video_starts_.erase(video_starts_.begin(), video_starts_.begin() + static_cast<std::ptrdiff_t>(index));
        for (std::size_t &start : video_starts_) start -= consumed;
        for (Stamp &stamp : video_stamps_) stamp.offset = stamp.offset > consumed ? stamp.offset - consumed : 0u;
        video_scanned_ = video_scanned_ > consumed ? video_scanned_ - consumed : 0u;
    }

    void split_audio() {
        std::size_t consumed = 0u;
        while (consumed + 8u <= audio_.size()) {
            const std::uint8_t *hdr = audio_.data() + consumed;
            if (hdr[0] != 0x0Fu || hdr[1] != 0xD0u) {
                ++consumed;
                continue;
            }
            const std::uint16_t params = static_cast<std::uint16_t>((hdr[2] << 8u) | hdr[3]);
            const std::size_t size = ((params & 0x3FFu) + 1u) * 8u + 8u;
            if (consumed + size > audio_.size()) break;

            MpegAccessUnit unit{};
            unit.size = static_cast<std::uint32_t>(size - 8u);
            unit.audio_params = params;
            unit.payload.assign(hdr + 8u, hdr + size);
            std::optional<Stamp> stamp;
            while (!audio_stamps_.empty() && audio_stamps_.front().offset <= consumed) {
                stamp = audio_stamps_.front();
                audio_stamps_.pop_front();
            }
            if (stamp)
                unit.pts = stamp->pts;
            else if (last_audio_pts_ >= 0)
                unit.pts = last_audio_pts_ + static_cast<std::int64_t>(kMpegAtracSamples) * 90000 / 44100;
            unit.dts = unit.pts;
            last_audio_pts_ = unit.pts;
            audio_units_.push_back(std::move(unit));
            consumed += size;
        }
        if (consumed == 0u) return;
        audio_.erase(audio_.begin(), audio_.begin() + static_cast<std::ptrdiff_t>(consumed));
        for (Stamp &stamp : audio_stamps_) stamp.offset = stamp.offset > consumed ? stamp.offset - consumed : 0u;
    }

    std::vector<std::uint8_t> video_;
    std::vector<std::uint8_t> audio_;
    std::deque<Stamp> video_stamps_;
    std::deque<Stamp> audio_stamps_;
    std::vector<std::size_t> video_starts_;
    std::size_t video_scanned_{};
    std::deque<MpegAccessUnit> video_units_;
    std::deque<MpegAccessUnit> audio_units_;
    std::int64_t last_video_pts_{-1};
    std::int64_t last_video_dts_{-1};
    std::int64_t last_audio_pts_{-1};
    bool ended_{};
};

struct MpegYuvFrame {
    int width{};
    int height{};
    int y_stride{};
    int uv_stride{};
    std::vector<std::uint8_t> y;
    std::vector<std::uint8_t> u;
    std::vector<std::uint8_t> v;
#if defined(__3DS__)
    std::vector<std::uint16_t> rgb565;
#endif
#if defined(P2_HAS_FFMPEG)
    std::shared_ptr<AVFrame> av_ref;
#endif
};

struct MpegState {
    std::uint32_t mpeg{};
    std::uint32_t work{};
    std::uint32_t ringbuffer{};
    std::uint32_t stream_packets{};
    std::uint32_t packets_demuxed{};
    std::map<std::uint32_t, std::uint32_t> streams;
    std::uint32_t next_stream{};
    PsmfStreamDemuxer demuxer;
    std::optional<MpegAccessUnit> video_unit;
    std::optional<MpegAccessUnit> audio_unit;
    std::uint64_t pictures{};
    std::map<std::uint32_t, MpegYuvFrame> ycbcr_buffers;
    MpegYuvFrame last_decoded_frame;
    std::uint32_t last_ycbcr_buf{};
#if defined(__3DS__)
    bool mvd_active{};
    bool mvd_failed{};
    std::uint8_t *mvd_in{};
    std::size_t mvd_in_cap{};
    std::uint16_t *mvd_out{};
    std::size_t mvd_out_cap{};
    int mvd_w{480};
    int mvd_h{272};
    MVDSTD_Config mvd_cfg{};
#endif
#if defined(P2_HAS_FFMPEG)
    AVCodecContext *avc_ctx{};
    AVPacket *avc_pkt{};
    AVFrame *avc_frame{};
    AVCodecContext *atrac_ctx{};
    AVPacket *atrac_pkt{};
    AVFrame *atrac_frame{};
    std::uint16_t atrac_params{};
#endif
    ~MpegState() {
#if defined(__3DS__)
        if (mvd_active) {
            mvdstdExit();
            mvd_active = false;
        }
        if (mvd_in != nullptr) {
            linearFree(mvd_in);
            mvd_in = nullptr;
        }
        if (mvd_out != nullptr) {
            linearFree(mvd_out);
            mvd_out = nullptr;
        }
#endif
#if defined(P2_HAS_FFMPEG)
        if (avc_frame != nullptr) av_frame_free(&avc_frame);
        if (avc_pkt != nullptr) av_packet_free(&avc_pkt);
        if (avc_ctx != nullptr) avcodec_free_context(&avc_ctx);
        if (atrac_frame != nullptr) av_frame_free(&atrac_frame);
        if (atrac_pkt != nullptr) av_packet_free(&atrac_pkt);
        if (atrac_ctx != nullptr) avcodec_free_context(&atrac_ctx);
#endif
    }
};

constexpr std::uint32_t kMaxAtracIds = 6u;
constexpr std::uint32_t kAtrac3SamplesPerFrame = 1024u;
constexpr std::uint32_t kAtrac3PlusSamplesPerFrame = 2048u;
constexpr std::int32_t kRemainAllDataInMemory = -1;

struct AtracTrack {
    std::uint16_t format{0x0270u};
    std::uint16_t channels{2u};
    std::uint32_t sample_rate{44100u};
    std::uint32_t block_align{384u};
    std::uint32_t data_offset{};
    std::uint32_t data_size{};
    std::int32_t end_sample{0x40000};
    std::int32_t loop_start{-1};
    std::int32_t loop_end{-1};
    std::uint32_t skip{};
    std::vector<std::uint8_t> extradata;
};

struct AtracSlot {
    AtracTrack track;
    std::uint32_t buffer{};
    std::uint32_t buffer_size{};
    std::int32_t loop_num{};
    std::int32_t position{};
    std::vector<std::uint8_t> stream_bytes;
    std::size_t stream_bytes_len{};
    std::uint32_t total_file_size{};
    std::uint32_t file_write_pos{};
    std::uint32_t packet_index{};
    bool all_in_memory{true};
#if defined(P2_HAS_FFMPEG)
    AVCodecContext *codec_ctx{};
    AVPacket *pkt{};
    AVFrame *frame{};
    ~AtracSlot() {
        if (frame != nullptr) av_frame_free(&frame);
        if (pkt != nullptr) av_packet_free(&pkt);
        if (codec_ctx != nullptr) avcodec_free_context(&codec_ctx);
    }
#endif
};

struct CodecState {
    std::array<std::unique_ptr<AtracSlot>, kMaxAtracIds> atrac{};
    std::map<std::uint32_t, std::unique_ptr<MpegState>> mpeg_instances{};
    std::uint32_t pending_mpeg_packets{};
};

CodecState &codecs() {
    static CodecState state;
    return state;
}

std::uint32_t read_be32(const psprecomp::GuestMemory &memory, std::uint32_t addr) {
    return (static_cast<std::uint32_t>(memory.load8(addr + 0u)) << 24u) |
        (static_cast<std::uint32_t>(memory.load8(addr + 1u)) << 16u) |
        (static_cast<std::uint32_t>(memory.load8(addr + 2u)) << 8u) |
        static_cast<std::uint32_t>(memory.load8(addr + 3u));
}

#if defined(__3DS__)
bool ctr_mvd_available() {
    static const bool ready = [] {
        bool is_new3ds = false;
        const u32 app_mem = osGetMemRegionSize(MEMREGION_APPLICATION);
        const Result ap_rc = APT_CheckNew3DS(&is_new3ds);
        if (app_mem <= 64u * 1024u * 1024u && (R_FAILED(ap_rc) || !is_new3ds)) {
            char msg[112];
            std::snprintf(msg, sizeof(msg), "[3ds-mvd] Old3DS mode (app=%luM rc=0x%08lX n3ds=%d)",
                static_cast<unsigned long>(app_mem / (1024u * 1024u)),
                static_cast<unsigned long>(ap_rc), is_new3ds ? 1 : 0);
            ctr_host_log(msg);
            return false;
        }
        bool mvd_registered = false;
        const Result reg_rc = srvIsServiceRegistered(&mvd_registered, "mvd:STD");
        if (R_FAILED(reg_rc) || !mvd_registered) {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "[3ds-mvd] mvd:STD not registered (app=%luM n3ds=%d rc=0x%08lX reg=%d)",
                static_cast<unsigned long>(app_mem / (1024u * 1024u)),
                is_new3ds ? 1 : 0, static_cast<unsigned long>(reg_rc), mvd_registered ? 1 : 0);
            ctr_host_log(msg);
            return false;
        }
        Handle h = 0;
        srvSetBlockingPolicy(true);
        const Result mvd_rc = srvGetServiceHandle(&h, "mvd:STD");
        srvSetBlockingPolicy(false);
        if (R_FAILED(mvd_rc)) {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "[3ds-mvd] mvd:STD unavailable app=%luM n3ds=%d rc=0x%08lX",
                static_cast<unsigned long>(app_mem / (1024u * 1024u)),
                is_new3ds ? 1 : 0, static_cast<unsigned long>(mvd_rc));
            ctr_host_log(msg);
            return false;
        }
        svcCloseHandle(h);
        {
            char msg[112];
            std::snprintf(msg, sizeof(msg), "[3ds-mvd] mvd:STD ready (app=%luM n3ds=%d), hardware H.264 enabled",
                static_cast<unsigned long>(app_mem / (1024u * 1024u)), is_new3ds ? 1 : 0);
            ctr_host_log(msg);
        }
        return true;
    }();
    return ready;
}
#endif

bool skip_movies() {
    static const bool enabled = [] {
        const char *env = std::getenv("P2_SKIP_MOVIES");
        if (env != nullptr) {
            return env[0] == '1';
        }
#if defined(__3DS__)
        if (ctr_mvd_available()) {
            return false;
        }
#if defined(P2_HAS_FFMPEG)
        ctr_host_log("[3ds-ffmpeg] using libavcodec SW H.264 + ATRAC3+ decoder");
        return false;
#else
        return true;
#endif
#elif defined(P2_HAS_FFMPEG)
        return false;
#else
        return true;
#endif
    }();
    return enabled;
}

MpegState *find_mpeg(std::uint32_t mpeg) {
    auto &instances = codecs().mpeg_instances;
    if (const auto found = instances.find(mpeg); found != instances.end()) return found->second.get();
    for (auto &[key, ptr] : instances) {
        if (ptr && ptr->work + kMpegHandleOffset == mpeg) return ptr.get();
    }
    return nullptr;
}

void store_timestamp(psprecomp::GuestMemory &memory, std::uint32_t hi_addr, std::uint32_t lo_addr, std::int64_t ts) {
    if (ts < 0) {
        memory.store32(hi_addr, 0xFFFFFFFFu);
        memory.store32(lo_addr, 0xFFFFFFFFu);
        return;
    }
    const auto u = static_cast<std::uint64_t>(ts);
    memory.store32(hi_addr, static_cast<std::uint32_t>(u >> 32u));
    memory.store32(lo_addr, static_cast<std::uint32_t>(u & 0xFFFFFFFFu));
}

void write_mpeg_au(psprecomp::GuestMemory &memory, std::uint32_t au_addr, const MpegAccessUnit &unit) {
    if (au_addr == 0u) return;
    store_timestamp(memory, au_addr + mpeg_au::kPtsHigh, au_addr + mpeg_au::kPtsLow, unit.pts);
    store_timestamp(memory, au_addr + mpeg_au::kDtsHigh, au_addr + mpeg_au::kDtsLow, unit.dts);
    memory.store32(au_addr + mpeg_au::kSize, unit.size);
}

template <typename Ready> bool demux_packs_until(psprecomp::GuestMemory &memory, MpegState &state, Ready ready) {
    const std::uint32_t buffer = state.ringbuffer;
    if (buffer == 0u) return ready();
    const std::uint32_t packets = memory.load32(buffer + mpeg_ring::kPackets);
    const std::uint32_t data = memory.load32(buffer + mpeg_ring::kData);
    std::array<std::uint8_t, kMpegPackSize> pack{};
    while (!ready()) {
        const std::uint32_t filled = memory.load32(buffer + mpeg_ring::kFilled);
        if (filled == 0u || packets == 0u || data == 0u) {
            if (state.stream_packets != 0u && state.packets_demuxed >= state.stream_packets) {
                state.demuxer.end_of_stream();
                return ready();
            }
            return false;
        }
        const std::uint32_t read = memory.load32(buffer + mpeg_ring::kRead) % packets;
        memory.copy_out(data + read * kMpegPackSize, pack);
        state.demuxer.push_pack(pack);
        ++state.packets_demuxed;
        memory.store32(buffer + mpeg_ring::kRead, (read + 1u) % packets);
        memory.store32(buffer + mpeg_ring::kFilled, filled - 1u);
        if (state.stream_packets != 0u && state.packets_demuxed >= state.stream_packets) {
            state.demuxer.end_of_stream();
        }
    }
    return true;
}

void ringbuffer_put_step(AllegrexContext &ctx, std::uint32_t buffer, std::uint32_t requested, std::uint32_t total) {
    if (buffer == 0u || skip_movies()) {
        kernel().finish(ctx, total);
        return;
    }
    auto &memory = kernel().runtime().memory();
    const std::uint32_t packets = memory.load32(buffer + mpeg_ring::kPackets);
    const std::uint32_t filled = memory.load32(buffer + mpeg_ring::kFilled);
    const std::uint32_t room = packets > filled ? packets - filled : 0u;
    requested = std::min(requested, room);
    const std::uint32_t data = memory.load32(buffer + mpeg_ring::kData);
    const std::uint32_t callback = memory.load32(buffer + mpeg_ring::kCallback);
    if (requested == 0u || packets == 0u || data == 0u || callback == 0u) {
        kernel().finish(ctx, total);
        return;
    }
    const std::uint32_t written = memory.load32(buffer + mpeg_ring::kWritten) % packets;
    const std::uint32_t chunk = std::min(requested, packets - written);
    const std::uint32_t argument = memory.load32(buffer + mpeg_ring::kCallbackArgument);
    const std::uint32_t target = data + written * kMpegPackSize;
    kernel().call_guest(ctx, callback, {target, chunk, argument, 0u},
        [buffer, requested, chunk, total](AllegrexContext &cb_ctx, std::uint32_t result) {
            const auto read = static_cast<std::int32_t>(result);
            if (read < 0) {
                kernel().finish(cb_ctx, result);
                return;
            }
            auto &mem = kernel().runtime().memory();
            const std::uint32_t count = std::min(static_cast<std::uint32_t>(read), chunk);
            const std::uint32_t rb_packets = mem.load32(buffer + mpeg_ring::kPackets);
            const std::uint32_t rb_written = mem.load32(buffer + mpeg_ring::kWritten);
            if (rb_packets != 0u) mem.store32(buffer + mpeg_ring::kWritten, (rb_written + count) % rb_packets);
            mem.store32(buffer + mpeg_ring::kFilled, mem.load32(buffer + mpeg_ring::kFilled) + count);
            if (count == chunk && requested > chunk) {
                ringbuffer_put_step(cb_ctx, buffer, requested - chunk, total + count);
                return;
            }
            kernel().finish(cb_ctx, total + count);
        });
}

AtracSlot *find_atrac(std::uint32_t id) {
    return id < kMaxAtracIds ? codecs().atrac[id].get() : nullptr;
}

bool trace_atrac() {
    static const bool enabled = std::getenv("P2_TRACE_ATRAC") != nullptr;
    return enabled;
}

std::uint32_t atrac_missing_error(std::uint32_t id) {
    return id < kMaxAtracIds ? atrac_error::kNoData : atrac_error::kBadAtracId;
}

std::uint32_t read_le32(const std::vector<std::uint8_t> &b, std::size_t o) {
    return static_cast<std::uint32_t>(b[o]) | (static_cast<std::uint32_t>(b[o + 1]) << 8u) |
        (static_cast<std::uint32_t>(b[o + 2]) << 16u) | (static_cast<std::uint32_t>(b[o + 3]) << 24u);
}

std::uint16_t read_le16(const std::vector<std::uint8_t> &b, std::size_t o) {
    return static_cast<std::uint16_t>(b[o] | (b[o + 1] << 8u));
}

bool parse_riff_atrac(const psprecomp::GuestMemory &memory, std::uint32_t buf, std::uint32_t buf_size, AtracTrack &out) {
    if (buf == 0u || buf_size < 12u) return false;
    const std::uint32_t scan = std::min<std::uint32_t>(buf_size, 0x1000u);
    std::vector<std::uint8_t> hdr(scan);
    for (std::uint32_t i = 0; i < scan; ++i) hdr[i] = memory.load8(buf + i);
    if (hdr[0] != 'R' || hdr[1] != 'I' || hdr[2] != 'F' || hdr[3] != 'F') return false;
    if (hdr[8] != 'W' || hdr[9] != 'A' || hdr[10] != 'V' || hdr[11] != 'E') return false;

    std::size_t pos = 12u;
    std::int32_t fact_samples = -1;
    std::uint32_t fact_skip = 0u;
    while (pos + 8u <= hdr.size()) {
        const std::uint32_t id = read_le32(hdr, pos);
        const std::uint32_t chunk_sz = read_le32(hdr, pos + 4u);
        const std::size_t payload = pos + 8u;
        if (id == 0x20746D66u && payload + 16u <= hdr.size()) { // "fmt "
            out.format = read_le16(hdr, payload + 0u);
            out.channels = read_le16(hdr, payload + 2u);
            out.sample_rate = read_le32(hdr, payload + 4u);
            out.block_align = read_le16(hdr, payload + 12u);
            out.extradata.clear();
            if (out.format == 0xFFFEu && chunk_sz >= 52u && payload + chunk_sz <= hdr.size()) {
                out.extradata.assign(hdr.begin() + static_cast<std::ptrdiff_t>(payload + 40u),
                    hdr.begin() + static_cast<std::ptrdiff_t>(payload + 52u));
            } else if (out.format == 0x0270u && chunk_sz > 18u && payload + chunk_sz <= hdr.size()) {
                out.extradata.assign(hdr.begin() + static_cast<std::ptrdiff_t>(payload + 18u),
                    hdr.begin() + static_cast<std::ptrdiff_t>(payload + chunk_sz));
            }
        } else if (id == 0x74636166u && payload + 4u <= hdr.size()) { // "fact"
            fact_samples = static_cast<std::int32_t>(read_le32(hdr, payload + 0u));
            if (payload + 8u <= hdr.size() && chunk_sz >= 8u) fact_skip = read_le32(hdr, payload + 4u);
        } else if (id == 0x6C706D73u && payload + 36u <= hdr.size()) { // "smpl"
            const std::uint32_t num_loops = read_le32(hdr, payload + 28u);
            const std::size_t loop_off = payload + 36u;
            if (num_loops > 0u && loop_off + 16u <= hdr.size()) {
                out.loop_start = static_cast<std::int32_t>(read_le32(hdr, loop_off + 8u));
                out.loop_end = static_cast<std::int32_t>(read_le32(hdr, loop_off + 12u));
            }
        } else if (id == 0x61746164u) { // "data"
            out.data_offset = static_cast<std::uint32_t>(payload);
            out.data_size = chunk_sz;
            break;
        }
        pos = payload + ((chunk_sz + 1u) & ~1u);
    }
    const std::uint32_t spf = out.format == 0xFFFEu ? kAtrac3PlusSamplesPerFrame : kAtrac3SamplesPerFrame;
    out.skip = fact_skip != 0u ? fact_skip : (out.format == 0xFFFEu ? 368u : 69u);
    if (fact_samples > 0) {
        out.end_sample = fact_samples;
    } else if (out.block_align != 0u && out.data_size != 0u) {
        out.end_sample = static_cast<std::int32_t>((out.data_size / out.block_align) * spf);
    }
    if (out.loop_start >= 0 && out.loop_start >= static_cast<std::int32_t>(out.skip))
        out.loop_start -= static_cast<std::int32_t>(out.skip);
    if (out.loop_end >= 0 && out.loop_end >= static_cast<std::int32_t>(out.skip))
        out.loop_end -= static_cast<std::int32_t>(out.skip);
    return true;
}

void sas_render(Runtime &rt, std::uint32_t core, std::uint32_t output, bool mix, std::uint32_t left_vol,
    std::uint32_t right_vol) {
    audio::SasCore &sas = audio::sas_core(core);
    const std::size_t frames = sas.grain();
    static std::vector<std::int16_t> staging;
    staging.resize(frames * 2u);
    sas.render(rt.memory(), staging.data(), frames);
    if (output == 0u) return;
    std::uint8_t *dst = rt.memory().raw_pointer(output, frames * 4u);
    if (dst == nullptr) return;
    for (std::size_t i = 0; i < frames * 2u; ++i) {
        std::int32_t val = staging[i];
        if (mix) {
            const std::uint32_t gain = (i & 1u) == 0u ? left_vol : right_vol;
            val = (val * static_cast<std::int32_t>(std::min<std::uint32_t>(gain, 0x1000u))) >> 12;
            val += static_cast<std::int16_t>(dst[i * 2u] | (dst[i * 2u + 1u] << 8));
            val = std::clamp<std::int32_t>(val, -32768, 32767);
        }
        dst[i * 2u] = static_cast<std::uint8_t>(val);
        dst[i * 2u + 1u] = static_cast<std::uint8_t>(static_cast<std::uint32_t>(val) >> 8u);
    }
}

void register_sas_core(HleRegistrar &hle) {
    hle.bind("sceSasCore", 0x42778A9Fu, "__sceSasInit", [](Runtime &, AllegrexContext &ctx) {
        audio::sas_core(arg(ctx, 0)).init(arg(ctx, 1), arg(ctx, 2), arg(ctx, 3));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0x99944089u, "__sceSasSetVoice", [](Runtime &, AllegrexContext &ctx) {
        if (std::getenv("P2_TRACE_AUDIO") != nullptr) {
            static int b = 10;
            if (b-- > 0) std::cerr << "[sas] SetVoice v=" << arg(ctx, 1) << " addr=0x" << std::hex << arg(ctx, 2) << " sz=" << std::dec << arg(ctx, 3) << " loop=" << arg(ctx, 4) << "\n";
        }
        audio::sas_core(arg(ctx, 0)).set_voice(arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4) != 0u);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0xE1CD9561u, "__sceSasSetVoicePCM", [](Runtime &, AllegrexContext &ctx) {
        if (std::getenv("P2_TRACE_AUDIO") != nullptr) {
            static int b = 10;
            if (b-- > 0) std::cerr << "[sas] SetVoicePCM v=" << arg(ctx, 1) << " addr=0x" << std::hex << arg(ctx, 2) << " sz=" << std::dec << arg(ctx, 3) << "\n";
        }
        audio::sas_core(arg(ctx, 0))
            .set_voice_pcm(arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), static_cast<std::int32_t>(arg(ctx, 4)));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0xAD84D37Fu, "__sceSasSetPitch", [](Runtime &, AllegrexContext &ctx) {
        audio::sas_core(arg(ctx, 0)).set_pitch(arg(ctx, 1), arg(ctx, 2));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0x440CA7D8u, "__sceSasSetVolume", [](Runtime &, AllegrexContext &ctx) {
        audio::sas_core(arg(ctx, 0))
            .set_volume(arg(ctx, 1), static_cast<std::int32_t>(arg(ctx, 2)), static_cast<std::int32_t>(arg(ctx, 3)));
        kernel().finish(ctx, 0u);
    });
    const auto set_adsr = [](Runtime &, AllegrexContext &ctx) {
        audio::sas_core(arg(ctx, 0)).set_simple_adsr(arg(ctx, 1), arg(ctx, 2), arg(ctx, 3));
        kernel().finish(ctx, 0u);
    };
    hle.bind("sceSasCore", 0xCBCD4F79u, "__sceSasSetSimpleADSR", set_adsr);
    hle.bind("sceSasCore", 0x019B25EBu, "__sceSasSetADSR", set_adsr);
    hle.bind("sceSasCore", 0x5F9529F6u, "__sceSasSetSL", [](Runtime &, AllegrexContext &ctx) {
        audio::sas_core(arg(ctx, 0)).set_sustain_level(arg(ctx, 1), arg(ctx, 2));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0x76F01ACAu, "__sceSasSetKeyOn", [](Runtime &, AllegrexContext &ctx) {
        if (std::getenv("P2_TRACE_AUDIO") != nullptr) {
            static int b = 15;
            if (b-- > 0) std::cerr << "[sas] KeyOn v=" << arg(ctx, 1) << "\n";
        }
        audio::sas_core(arg(ctx, 0)).key_on(arg(ctx, 1));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0xA0CF2FA4u, "__sceSasSetKeyOff", [](Runtime &, AllegrexContext &ctx) {
        audio::sas_core(arg(ctx, 0)).key_off(arg(ctx, 1));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0x787D04D5u, "__sceSasSetPause", [](Runtime &, AllegrexContext &ctx) {
        audio::sas_core(arg(ctx, 0)).set_pause(arg(ctx, 1), arg(ctx, 2) != 0u);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0x2C8E6AB3u, "__sceSasGetPauseFlag",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, audio::sas_core(arg(ctx, 0)).pause_flag()); });
    hle.bind("sceSasCore", 0x74AE582Au, "__sceSasGetEnvelopeHeight", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, static_cast<std::uint32_t>(audio::sas_core(arg(ctx, 0)).envelope_height(arg(ctx, 1))));
    });
    hle.bind("sceSasCore", 0x07F58C24u, "__sceSasGetAllEnvelopeHeights", [](Runtime &rt, AllegrexContext &ctx) {
        const auto &sas = audio::sas_core(arg(ctx, 0));
        const std::uint32_t dst = arg(ctx, 1);
        if (dst != 0u) {
            for (std::uint32_t v = 0; v < audio::kSasMaxVoices; ++v)
                rt.memory().store32(dst + v * 4u, static_cast<std::uint32_t>(sas.envelope_height(v)));
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0xBD11B7C2u, "__sceSasGetGrain",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, audio::sas_core(arg(ctx, 0)).grain()); });
    hle.bind("sceSasCore", 0xD1E0A01Eu, "__sceSasSetGrain", [](Runtime &, AllegrexContext &ctx) {
        audio::sas_core(arg(ctx, 0)).set_grain(arg(ctx, 1));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0xE175EF66u, "__sceSasGetOutputmode",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, audio::sas_core(arg(ctx, 0)).output_mode()); });
    hle.bind("sceSasCore", 0xE855BF76u, "__sceSasSetOutputmode", [](Runtime &, AllegrexContext &ctx) {
        audio::sas_core(arg(ctx, 0)).set_output_mode(arg(ctx, 1));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0x68A46B95u, "__sceSasGetEndFlag",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, audio::sas_core(arg(ctx, 0)).end_flag()); });
    hle.bind("sceSasCore", 0xA3589D81u, "__sceSasCore", [](Runtime &rt, AllegrexContext &ctx) {
        sas_render(rt, arg(ctx, 0), arg(ctx, 1), false, 0u, 0u);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceSasCore", 0x50A14DFCu, "__sceSasCoreWithMix", [](Runtime &rt, AllegrexContext &ctx) {
        sas_render(rt, arg(ctx, 0), arg(ctx, 1), true, arg(ctx, 2), arg(ctx, 3));
        kernel().finish(ctx, 0u);
    });

    const auto ok = [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); };
    hle.bind("sceSasCore", 0x267A6DD2u, "__sceSasRevParam", ok);
    hle.bind("sceSasCore", 0x33D4AB37u, "__sceSasRevType", ok);
    hle.bind("sceSasCore", 0xD5A229C9u, "__sceSasRevEVOL", ok);
    hle.bind("sceSasCore", 0xF983B186u, "__sceSasRevVON", ok);
    hle.bind("sceSasCore", 0x9EC3676Au, "__sceSasSetADSRmode", ok);
    hle.bind("sceSasCore", 0xB7660A23u, "__sceSasSetNoise", ok);
}

#if defined(P2_HAS_FFMPEG)
void init_atrac_decoder(AtracSlot &slot) {
    const AVCodecID codec_id = slot.track.format == 0xFFFEu ? AV_CODEC_ID_ATRAC3P : AV_CODEC_ID_ATRAC3;
    const AVCodec *codec = avcodec_find_decoder(codec_id);
    if (codec == nullptr) return;
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (ctx == nullptr) return;
    ctx->sample_rate = slot.track.sample_rate != 0u ? static_cast<int>(slot.track.sample_rate) : 44100;
    ctx->block_align = static_cast<int>(slot.track.block_align);
    av_channel_layout_default(&ctx->ch_layout, slot.track.channels != 0u ? slot.track.channels : 2);
    if (!slot.track.extradata.empty()) {
        ctx->extradata_size = static_cast<int>(slot.track.extradata.size());
        ctx->extradata = static_cast<std::uint8_t *>(
            av_mallocz(slot.track.extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        if (ctx->extradata != nullptr) {
            std::memcpy(ctx->extradata, slot.track.extradata.data(), slot.track.extradata.size());
        } else {
            ctx->extradata_size = 0;
        }
    }
    if (avcodec_open2(ctx, codec, nullptr) < 0) {
        avcodec_free_context(&ctx);
        return;
    }
    slot.codec_ctx = ctx;
    slot.pkt = av_packet_alloc();
    slot.frame = av_frame_alloc();
}

bool copy_avframe_to_stereo_i16(const AVFrame *frame, std::int16_t *out_stereo, std::uint32_t expected_samples) {
    if (frame == nullptr || out_stereo == nullptr) return false;
    const int n = std::min<int>(frame->nb_samples, static_cast<int>(expected_samples));
    const int ch = std::max(1, frame->ch_layout.nb_channels);
    const auto to_i16 = [](float s) noexcept -> std::int16_t {
        const float clamped = std::clamp(s, -1.0f, 1.0f);
        return static_cast<std::int16_t>(std::clamp(static_cast<int>(clamped * 32767.0f), -32768, 32767));
    };
    if (frame->format == AV_SAMPLE_FMT_FLTP) {
        const auto *l = reinterpret_cast<const float *>(frame->data[0]);
        const auto *r = ch > 1 ? reinterpret_cast<const float *>(frame->data[1]) : l;
        for (int i = 0; i < n; ++i) {
            out_stereo[i * 2 + 0] = to_i16(l[i]);
            out_stereo[i * 2 + 1] = to_i16(r[i]);
        }
    } else if (frame->format == AV_SAMPLE_FMT_S16P) {
        const auto *l = reinterpret_cast<const std::int16_t *>(frame->data[0]);
        const auto *r = ch > 1 ? reinterpret_cast<const std::int16_t *>(frame->data[1]) : l;
        for (int i = 0; i < n; ++i) {
            out_stereo[i * 2 + 0] = l[i];
            out_stereo[i * 2 + 1] = r[i];
        }
    } else if (frame->format == AV_SAMPLE_FMT_S16) {
        const auto *src = reinterpret_cast<const std::int16_t *>(frame->data[0]);
        for (int i = 0; i < n; ++i) {
            out_stereo[i * 2 + 0] = src[i * ch + 0];
            out_stereo[i * 2 + 1] = ch > 1 ? src[i * ch + 1] : src[i * ch + 0];
        }
    } else {
        std::fill_n(out_stereo, static_cast<std::size_t>(expected_samples) * 2u, static_cast<std::int16_t>(0));
        return false;
    }
    if (static_cast<std::uint32_t>(n) < expected_samples) {
        std::fill_n(out_stereo + static_cast<std::size_t>(n) * 2u,
            (expected_samples - static_cast<std::uint32_t>(n)) * 2u, static_cast<std::int16_t>(0));
    }
    return true;
}

bool decode_atrac_packet(AtracSlot &slot, std::span<const std::uint8_t> packet, std::int16_t *out_stereo,
    std::uint32_t expected_samples) {
    if (slot.codec_ctx == nullptr || slot.pkt == nullptr || slot.frame == nullptr || out_stereo == nullptr) return false;
    av_packet_unref(slot.pkt);
    if (av_new_packet(slot.pkt, static_cast<int>(packet.size())) < 0) return false;
    std::memcpy(slot.pkt->data, packet.data(), packet.size());
    if (avcodec_send_packet(slot.codec_ctx, slot.pkt) < 0) return false;
    if (avcodec_receive_frame(slot.codec_ctx, slot.frame) < 0) return false;
    const bool decoded = copy_avframe_to_stereo_i16(slot.frame, out_stereo, expected_samples);
#if defined(P2_ANDROID_APP)
    static bool logged = false;
    if (decoded && !logged) {
        SDL_Log("Persona 2 ATRAC: decoded %d samples", slot.frame->nb_samples);
        logged = true;
    }
#endif
    return decoded;
}

bool decode_mpeg_video_frame(MpegState &state, std::span<const std::uint8_t> annexb, MpegYuvFrame &out) {
    if (annexb.empty()) return false;
    if (state.avc_ctx == nullptr) {
        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
        if (codec == nullptr) return false;
        AVCodecContext *ctx = avcodec_alloc_context3(codec);
        if (ctx == nullptr) return false;
#if defined(__3DS__)
        ctx->thread_count = 1;
        ctx->skip_loop_filter = AVDISCARD_ALL;
        ctx->flags2 |= AV_CODEC_FLAG2_FAST;
#else
        ctx->thread_count = 2;
#endif
        if (avcodec_open2(ctx, codec, nullptr) < 0) {
            avcodec_free_context(&ctx);
            return false;
        }
        state.avc_ctx = ctx;
        state.avc_pkt = av_packet_alloc();
        state.avc_frame = av_frame_alloc();
    }
    if (state.avc_pkt == nullptr || state.avc_frame == nullptr) return false;

    av_packet_unref(state.avc_pkt);
    if (av_new_packet(state.avc_pkt, static_cast<int>(annexb.size())) < 0) return false;
    std::memcpy(state.avc_pkt->data, annexb.data(), annexb.size());
    if (avcodec_send_packet(state.avc_ctx, state.avc_pkt) < 0) return false;

    bool got = false;
    while (avcodec_receive_frame(state.avc_ctx, state.avc_frame) >= 0) {
        const int w = state.avc_frame->width;
        const int h = state.avc_frame->height;
        if (w <= 0 || h <= 0 || state.avc_frame->data[0] == nullptr ||
            state.avc_frame->data[1] == nullptr || state.avc_frame->data[2] == nullptr) {
            continue;
        }
        out.width = w;
        out.height = h;
#if defined(__3DS__)
        if (!out.av_ref || out.av_ref.use_count() > 1) {
            out.av_ref = std::shared_ptr<AVFrame>(av_frame_alloc(), [](AVFrame *f) {
                if (f != nullptr) av_frame_free(&f);
            });
        } else {
            av_frame_unref(out.av_ref.get());
        }
        if (out.av_ref && av_frame_ref(out.av_ref.get(), state.avc_frame) >= 0) {
            out.y_stride = state.avc_frame->linesize[0];
            out.uv_stride = state.avc_frame->linesize[1];
            got = true;
            continue;
        }
#endif
        out.y_stride = w;
        out.uv_stride = (w + 1) / 2;
        out.y.resize(static_cast<std::size_t>(out.y_stride) * static_cast<std::size_t>(h));
        const int uv_h = (h + 1) / 2;
        out.u.resize(static_cast<std::size_t>(out.uv_stride) * static_cast<std::size_t>(uv_h));
        out.v.resize(static_cast<std::size_t>(out.uv_stride) * static_cast<std::size_t>(uv_h));
        for (int row = 0; row < h; ++row) {
            std::memcpy(out.y.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(out.y_stride),
                state.avc_frame->data[0] + row * state.avc_frame->linesize[0], static_cast<std::size_t>(w));
        }
        for (int row = 0; row < uv_h; ++row) {
            std::memcpy(out.u.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(out.uv_stride),
                state.avc_frame->data[1] + row * state.avc_frame->linesize[1], static_cast<std::size_t>(out.uv_stride));
            std::memcpy(out.v.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(out.uv_stride),
                state.avc_frame->data[2] + row * state.avc_frame->linesize[2], static_cast<std::size_t>(out.uv_stride));
        }
        got = true;
    }
    if (got) {
#if defined(P2_ANDROID_APP)
        static bool logged = false;
        if (!logged) {
            SDL_Log("Persona 2 cinematic: H.264 frame decoded (%dx%d)", out.width, out.height);
            logged = true;
        }
#elif defined(__3DS__)
        static bool logged = false;
        if (!logged) {
            char msg[96];
            std::snprintf(msg, sizeof(msg), "[3ds-ffmpeg] decoded first H.264 frame %dx%d", out.width, out.height);
            ctr_host_log(msg);
            logged = true;
        }
#endif
    }
    return got;
}

bool decode_mpeg_atrac_frame(MpegState &state, const MpegAccessUnit &au, std::int16_t *out_stereo) {
    if (au.payload.empty() || out_stereo == nullptr) return false;
    if (state.atrac_ctx == nullptr || state.atrac_params != au.audio_params) {
        if (state.atrac_ctx != nullptr) avcodec_free_context(&state.atrac_ctx);
        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_ATRAC3P);
        if (codec == nullptr) return false;
        AVCodecContext *ctx = avcodec_alloc_context3(codec);
        if (ctx == nullptr) return false;
        ctx->sample_rate = 44100;
        ctx->block_align = static_cast<int>(au.payload.size());
        av_channel_layout_default(&ctx->ch_layout, 2);
        // 14-byte RIFF ATRAC3+ WAVEFORMATEXTENSIBLE subformat config expected by FFmpeg's atrac3plus decoder.
        std::array<std::uint8_t, 12> cfg{};
        cfg[0] = 0x01u;
        cfg[1] = 0x00u;
        cfg[2] = static_cast<std::uint8_t>((au.audio_params >> 8u) & 0xFFu);
        cfg[3] = static_cast<std::uint8_t>(au.audio_params & 0xFFu);
        cfg[8] = 0x01u;
        ctx->extradata_size = static_cast<int>(cfg.size());
        ctx->extradata = static_cast<std::uint8_t *>(av_mallocz(cfg.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        if (ctx->extradata != nullptr) std::memcpy(ctx->extradata, cfg.data(), cfg.size());
        if (avcodec_open2(ctx, codec, nullptr) < 0) {
            avcodec_free_context(&ctx);
            return false;
        }
        state.atrac_ctx = ctx;
        state.atrac_params = au.audio_params;
        if (state.atrac_pkt == nullptr) state.atrac_pkt = av_packet_alloc();
        if (state.atrac_frame == nullptr) state.atrac_frame = av_frame_alloc();
    }
    if (state.atrac_pkt == nullptr || state.atrac_frame == nullptr) return false;

    av_packet_unref(state.atrac_pkt);
    if (av_new_packet(state.atrac_pkt, static_cast<int>(au.payload.size())) < 0) return false;
    std::memcpy(state.atrac_pkt->data, au.payload.data(), au.payload.size());
    if (avcodec_send_packet(state.atrac_ctx, state.atrac_pkt) < 0) return false;
    if (avcodec_receive_frame(state.atrac_ctx, state.atrac_frame) < 0) return false;
    const bool decoded = copy_avframe_to_stereo_i16(state.atrac_frame, out_stereo, kMpegAtracSamples);
#if defined(P2_ANDROID_APP)
    static bool logged = false;
    if (decoded && !logged) {
        SDL_Log("Persona 2 cinematic: ATRAC audio decoded");
        logged = true;
    }
#endif
    return decoded;
}
#endif

#if defined(__3DS__)
bool ensure_mvd_3ds(MpegState &state, int width, int height) {
    if (state.mvd_active) return true;
    if (state.mvd_failed) return false;

    const int w = width > 0 ? width : 480;
    const int h = height > 0 ? height : 272;
    u32 work_size = MVD_DEFAULT_WORKBUF_SIZE;
    MVDSTD_CalculateWorkBufSizeConfig calc{};
    calc.level.enable = 1;
    calc.level.flag = MVD_CALC_WITH_LEVEL_FLAG_ENABLE_CALC | MVD_CALC_WITH_LEVEL_FLAG_ENABLE_EXTRA_OP;
    calc.level.level = MVD_H264_LEVEL_3_0;
    calc.width = static_cast<u32>(w);
    calc.height = static_cast<u32>(h);
    u32 calc_size = 0;
    if (R_SUCCEEDED(mvdstdCalculateBufferSize(&calc, &calc_size)) && calc_size > 0u) {
        work_size = calc_size;
    }
    if (linearSpaceFree() < work_size + 512u * 1024u) {
        work_size = std::min<u32>(work_size, MVD_DEFAULT_WORKBUF_SIZE);
    }

    const Result init_rc = mvdstdInit(MVDMODE_VIDEOPROCESSING, MVD_INPUT_H264, MVD_OUTPUT_BGR565, work_size, nullptr);
    if (R_FAILED(init_rc)) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "[3ds-mvd] mvdstdInit failed rc=0x%08lX (work=%luK lin=%luK)",
            static_cast<unsigned long>(init_rc), static_cast<unsigned long>(work_size / 1024u),
            static_cast<unsigned long>(linearSpaceFree() / 1024u));
        ctr_host_log(msg);
        state.mvd_failed = true;
        return false;
    }

    state.mvd_in_cap = 256u * 1024u;
    state.mvd_in = static_cast<std::uint8_t *>(linearMemAlign(state.mvd_in_cap, 0x40u));
    state.mvd_out_cap = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * sizeof(std::uint16_t);
    state.mvd_out = static_cast<std::uint16_t *>(linearMemAlign(state.mvd_out_cap, 0x40u));
    if (state.mvd_in == nullptr || state.mvd_out == nullptr) {
        ctr_host_log("[3ds-mvd] linearMemAlign failed for I/O buffers");
        mvdstdExit();
        if (state.mvd_in != nullptr) { linearFree(state.mvd_in); state.mvd_in = nullptr; }
        if (state.mvd_out != nullptr) { linearFree(state.mvd_out); state.mvd_out = nullptr; }
        state.mvd_failed = true;
        return false;
    }
    state.mvd_w = w;
    state.mvd_h = h;
    mvdstdGenerateDefaultConfig(&state.mvd_cfg, static_cast<u32>(w), static_cast<u32>(h),
        static_cast<u32>(w), static_cast<u32>(h), nullptr,
        reinterpret_cast<u32 *>(state.mvd_out), reinterpret_cast<u32 *>(state.mvd_out));
    state.mvd_active = true;
    ctr_host_log("[3ds-mvd] hardware H.264 decoder initialized");
    return true;
}

bool decode_mpeg_video_frame_3ds(MpegState &state, std::span<const std::uint8_t> annexb, MpegYuvFrame &out) {
    if (annexb.empty()) return false;
    const int req_w = out.width > 0 ? out.width : 480;
    const int req_h = out.height > 0 ? out.height : 272;
    if (!ensure_mvd_3ds(state, req_w, req_h)) return false;

    const auto find_start = [&](std::size_t from) noexcept -> std::size_t {
        for (std::size_t i = from; i + 3u < annexb.size(); ++i) {
            if (annexb[i] == 0u && annexb[i + 1u] == 0u && annexb[i + 2u] == 1u) return i;
        }
        return annexb.size();
    };

    bool got = false;
    std::size_t cur = find_start(0u);
    while (cur < annexb.size()) {
        std::size_t next = find_start(cur + 3u);
        std::size_t nal_end = next;
        if (next < annexb.size() && next > cur + 3u && annexb[next - 1u] == 0u) {
            nal_end = next - 1u;
        }
        const std::size_t nal_size = nal_end - cur;
        const std::uint8_t nal_type = (cur + 3u < annexb.size()) ? (annexb[cur + 3u] & 0x1Fu) : 0u;
        if (nal_size >= 4u && nal_type != 9u) {
            if (nal_size > state.mvd_in_cap) {
                std::uint8_t *bigger = static_cast<std::uint8_t *>(linearMemAlign(nal_size, 0x40u));
                if (bigger != nullptr) {
                    linearFree(state.mvd_in);
                    state.mvd_in = bigger;
                    state.mvd_in_cap = nal_size;
                }
            }
            if (nal_size <= state.mvd_in_cap) {
                std::memcpy(state.mvd_in, annexb.data() + cur, nal_size);
                GSPGPU_FlushDataCache(state.mvd_in, static_cast<u32>(nal_size));
                MVDSTD_ProcessNALUnitOut tmpout{};
                const Result prc = mvdstdProcessVideoFrame(state.mvd_in, nal_size, 0u, &tmpout);
                if (!MVD_CHECKNALUPROC_SUCCESS(prc)) {
                    static bool logged_err = false;
                    if (!logged_err) {
                        logged_err = true;
                        char msg[128];
                        std::snprintf(msg, sizeof(msg), "[3ds-mvd] ProcessVideoFrame type=%u sz=%zu rc=0x%08lX",
                            static_cast<unsigned>(nal_type), nal_size, static_cast<unsigned long>(prc));
                        ctr_host_log(msg);
                    }
                } else if ((nal_type == 1u || nal_type == 5u) &&
                           prc != MVD_STATUS_PARAMSET && prc != MVD_STATUS_INCOMPLETEPROCESSING) {
                    const Result rrc = mvdstdRenderVideoFrame(&state.mvd_cfg, true);
                    if (rrc == MVD_STATUS_OK) {
                        const std::size_t px_count =
                            static_cast<std::size_t>(state.mvd_w) * static_cast<std::size_t>(state.mvd_h);
                        GSPGPU_InvalidateDataCache(state.mvd_out, static_cast<u32>(px_count * sizeof(std::uint16_t)));
                        out.width = state.mvd_w;
                        out.height = state.mvd_h;
                        out.rgb565.assign(state.mvd_out, state.mvd_out + px_count);
                        got = true;
                    } else {
                        static bool logged_rerr = false;
                        if (!logged_rerr) {
                            logged_rerr = true;
                            char msg[96];
                            std::snprintf(msg, sizeof(msg), "[3ds-mvd] RenderVideoFrame rc=0x%08lX",
                                static_cast<unsigned long>(rrc));
                            ctr_host_log(msg);
                        }
                    }
                }
            }
        }
        cur = next;
    }
    if (got) {
        static bool logged_first = false;
        if (!logged_first) {
            logged_first = true;
            char msg[96];
            std::snprintf(msg, sizeof(msg), "[3ds-mvd] decoded first H.264 frame %dx%d", out.width, out.height);
            ctr_host_log(msg);
        }
        state.last_decoded_frame = out;
    }
    return got;
}
#endif

std::int32_t atrac_remain_frames(const AtracSlot &slot) {
    if (slot.all_in_memory || slot.file_write_pos >= slot.total_file_size) return kRemainAllDataInMemory;
    const std::uint32_t blk = std::max<std::uint32_t>(slot.track.block_align, 1u);
    const std::size_t consumed = static_cast<std::size_t>(slot.track.data_offset) +
        static_cast<std::size_t>(slot.packet_index) * blk;
    const std::size_t buffered = slot.stream_bytes_len > consumed ? slot.stream_bytes_len - consumed : 0u;
    return static_cast<std::int32_t>(buffered / blk);
}

void register_atrac(HleRegistrar &hle) {
    hle.bind("sceAtrac3plus", 0x7A20E7AFu, "sceAtracSetDataAndGetID", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t buf = arg(ctx, 0);
        const std::uint32_t size = arg(ctx, 1);
        if (size < 12u) {
            kernel().finish(ctx, atrac_error::kSizeTooSmall);
            return;
        }
        AtracTrack track;
        const bool ok_parse = parse_riff_atrac(rt.memory(), buf, size, track);
        for (std::uint32_t id = 0; id < kMaxAtracIds; ++id) {
            if (codecs().atrac[id]) continue;
            auto slot = std::make_unique<AtracSlot>();
            slot->track = track;
            slot->buffer = buf;
            slot->buffer_size = size;
            slot->total_file_size = track.data_offset + track.data_size;
            slot->file_write_pos = size;
            slot->all_in_memory = (slot->total_file_size != 0u && size >= slot->total_file_size);
            slot->stream_bytes_len = size;
#if defined(P2_HAS_FFMPEG)
            slot->stream_bytes.resize(size);
            if (const std::uint8_t *raw = rt.memory().raw_pointer(buf, size)) {
                std::memcpy(slot->stream_bytes.data(), raw, size);
            } else {
                for (std::uint32_t i = 0; i < size; ++i) slot->stream_bytes[i] = rt.memory().load8(buf + i);
            }
            init_atrac_decoder(*slot);
#endif
            if (trace_atrac()) {
                std::cerr << "[atrac] SetDataAndGetID buf=0x" << std::hex << buf << " size=" << std::dec << size
                          << " parsed=" << ok_parse << " fmt=0x" << std::hex << track.format << std::dec
                          << " sr=" << track.sample_rate << " ch=" << track.channels << " blk=" << track.block_align
                          << " total=" << slot->total_file_size << " extra=" << track.extradata.size()
                          << " end=" << track.end_sample << " loop=(" << track.loop_start << "," << track.loop_end
                          << ") -> id=" << id << "\n";
            }
            codecs().atrac[id] = std::move(slot);
            kernel().finish(ctx, id);
            return;
        }
        kernel().finish(ctx, atrac_error::kNoAtracId);
    });
    hle.bind("sceAtrac3plus", 0x61EB33F5u, "sceAtracReleaseAtracID", [](Runtime &, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) {
            std::cerr << "[atrac] ReleaseAtracID id=" << id << "\n";
        }
        if (!find_atrac(id)) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        codecs().atrac[id].reset();
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0x83E85EA0u, "sceAtracGetSecondBufferInfo", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) std::cerr << "[atrac] GetSecondBufferInfo id=" << id << "\n";
        if (!find_atrac(id)) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), 0u);
        if (arg(ctx, 2) != 0u) rt.memory().store32(arg(ctx, 2), 0u);
        kernel().finish(ctx, atrac_error::kNoLoopInformation);
    });
    hle.bind("sceAtrac3plus", 0x83BF7AFDu, "sceAtracSetSecondBuffer", [](Runtime &, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) std::cerr << "[atrac] SetSecondBuffer id=" << id << "\n";
        kernel().finish(ctx, find_atrac(id) ? 0u : atrac_missing_error(id));
    });
    hle.bind("sceAtrac3plus", 0x7DB31251u, "sceAtracAddStreamData", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        const std::uint32_t bytes = arg(ctx, 1);
        if (trace_atrac()) std::cerr << "[atrac] AddStreamData id=" << id << " bytes=" << bytes << "\n";
        AtracSlot *slot = find_atrac(id);
        if (!slot) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        if (bytes > 0u && slot->buffer != 0u) {
            const std::uint32_t copy_bytes = std::min(bytes, slot->buffer_size);
#if defined(P2_HAS_FFMPEG)
            const std::size_t old_size = slot->stream_bytes.size();
            slot->stream_bytes.resize(old_size + copy_bytes);
            if (const std::uint8_t *raw = rt.memory().raw_pointer(slot->buffer, copy_bytes)) {
                std::memcpy(slot->stream_bytes.data() + old_size, raw, copy_bytes);
            } else {
                for (std::uint32_t i = 0; i < copy_bytes; ++i) {
                    slot->stream_bytes[old_size + i] = rt.memory().load8(slot->buffer + i);
                }
            }
#endif
            slot->stream_bytes_len += copy_bytes;
            slot->file_write_pos += copy_bytes;
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0x868120B5u, "sceAtracSetLoopNum", [](Runtime &, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) std::cerr << "[atrac] SetLoopNum id=" << id << " loop=" << static_cast<std::int32_t>(arg(ctx, 1)) << "\n";
        AtracSlot *slot = find_atrac(id);
        if (!slot) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        slot->loop_num = static_cast<std::int32_t>(arg(ctx, 1));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0xA2BBA8BEu, "sceAtracGetSoundSample", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) std::cerr << "[atrac] GetSoundSample id=" << id << "\n";
        AtracSlot *slot = find_atrac(id);
        if (!slot) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), static_cast<std::uint32_t>(slot->track.end_sample));
        if (arg(ctx, 2) != 0u) rt.memory().store32(arg(ctx, 2), static_cast<std::uint32_t>(slot->track.loop_start));
        if (arg(ctx, 3) != 0u) rt.memory().store32(arg(ctx, 3), static_cast<std::uint32_t>(slot->track.loop_end));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0x9AE849A7u, "sceAtracGetRemainFrame", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) std::cerr << "[atrac] GetRemainFrame id=" << id << "\n";
        AtracSlot *slot = find_atrac(id);
        if (!slot) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), static_cast<std::uint32_t>(atrac_remain_frames(*slot)));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0xE23E3A35u, "sceAtracGetNextDecodePosition", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) std::cerr << "[atrac] GetNextDecodePosition id=" << id << "\n";
        AtracSlot *slot = find_atrac(id);
        if (!slot) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        if (slot->position >= slot->track.end_sample) {
            kernel().finish(ctx, atrac_error::kAllDataDecoded);
            return;
        }
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), static_cast<std::uint32_t>(slot->position));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0x644E5607u, "sceAtracResetPlayPosition", [](Runtime &, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) std::cerr << "[atrac] ResetPlayPosition id=" << id << "\n";
        AtracSlot *slot = find_atrac(id);
        if (!slot) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        slot->position = static_cast<std::int32_t>(arg(ctx, 1));
        const std::uint32_t spf =
            slot->track.format == 0xFFFEu ? kAtrac3PlusSamplesPerFrame : kAtrac3SamplesPerFrame;
        slot->packet_index = (static_cast<std::uint32_t>(std::max<std::int32_t>(0, slot->position)) + slot->track.skip) / spf;
#if defined(P2_HAS_FFMPEG)
        if (slot->codec_ctx != nullptr) avcodec_flush_buffers(slot->codec_ctx);
#endif
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0x2DD3E298u, "sceAtracGetBufferInfoForResetting", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) std::cerr << "[atrac] GetBufferInfoForResetting id=" << id << "\n";
        AtracSlot *slot = find_atrac(id);
        if (!slot) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        const std::uint32_t info = arg(ctx, 2);
        if (info != 0u) {
            rt.memory().store32(info + 0u, slot->buffer);
            rt.memory().store32(info + 4u, slot->buffer_size);
            rt.memory().store32(info + 8u, 0u);
            rt.memory().store32(info + 12u, 0u);
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0x5D268707u, "sceAtracGetStreamDataInfo", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        if (trace_atrac()) std::cerr << "[atrac] GetStreamDataInfo id=" << id << "\n";
        AtracSlot *slot = find_atrac(id);
        if (!slot) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        const std::uint32_t rem_file =
            slot->total_file_size > slot->file_write_pos ? slot->total_file_size - slot->file_write_pos : 0u;
        const std::uint32_t avail = rem_file != 0u ? std::min<std::uint32_t>(slot->buffer_size, rem_file) : 0u;
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), avail != 0u ? slot->buffer : 0u);
        if (arg(ctx, 2) != 0u) rt.memory().store32(arg(ctx, 2), avail);
        if (arg(ctx, 3) != 0u) rt.memory().store32(arg(ctx, 3), avail != 0u ? slot->file_write_pos : 0u);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0x6A8C3CD5u, "sceAtracDecodeData", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t id = arg(ctx, 0);
        AtracSlot *slot = find_atrac(id);
        if (trace_atrac()) {
            static int dec_budget = 10;
            if (dec_budget-- > 0) {
                std::cerr << "[atrac] DecodeData id=" << id << " pos=" << (slot ? slot->position : -1) << "\n";
            }
        }
        if (!slot) {
            kernel().finish(ctx, atrac_missing_error(id));
            return;
        }
        const std::uint32_t out_addr = arg(ctx, 1);
        const std::uint32_t out_samples_ptr = arg(ctx, 2);
        const std::uint32_t out_end_ptr = arg(ctx, 3);
        const std::uint32_t out_remain_ptr = arg(ctx, 4);
        if (slot->position >= slot->track.end_sample) {
            if (out_samples_ptr != 0u) rt.memory().store32(out_samples_ptr, 0u);
            if (out_end_ptr != 0u) rt.memory().store32(out_end_ptr, 1u);
            if (out_remain_ptr != 0u) rt.memory().store32(out_remain_ptr, 0u);
            kernel().finish(ctx, atrac_error::kAllDataDecoded);
            return;
        }
        const std::uint32_t spf =
            slot->track.format == 0xFFFEu ? kAtrac3PlusSamplesPerFrame : kAtrac3SamplesPerFrame;
        const std::int32_t remaining = slot->track.end_sample - slot->position;
        const std::uint32_t samples = std::min<std::uint32_t>(spf, static_cast<std::uint32_t>(remaining));
        bool decoded_ok = false;
#if defined(P2_HAS_FFMPEG)
        static std::vector<std::int16_t> pcm_scratch;
        pcm_scratch.resize(static_cast<std::size_t>(samples) * 2u);
        const std::uint32_t blk = slot->track.block_align;
        const std::size_t pkt_off = static_cast<std::size_t>(slot->track.data_offset) +
            static_cast<std::size_t>(slot->packet_index) * blk;
        if (blk != 0u && pkt_off + blk <= slot->stream_bytes.size()) {
            decoded_ok = decode_atrac_packet(*slot, std::span<const std::uint8_t>(slot->stream_bytes).subspan(pkt_off, blk),
                pcm_scratch.data(), samples);
        }
#endif
        if (out_addr != 0u) {
            if (decoded_ok) {
#if defined(P2_HAS_FFMPEG)
                if (std::uint8_t *dst = rt.memory().raw_pointer(out_addr, samples * 4u)) {
                    std::memcpy(dst, pcm_scratch.data(), samples * 4u);
                } else {
                    const auto *bytes = reinterpret_cast<const std::uint8_t *>(pcm_scratch.data());
                    for (std::uint32_t i = 0; i < samples * 4u; ++i) rt.memory().store8(out_addr + i, bytes[i]);
                }
#endif
            } else {
                rt.memory().zero(out_addr, samples * 4u);
            }
        }
        ++slot->packet_index;
        slot->position += static_cast<std::int32_t>(samples);
        bool ended = slot->position >= slot->track.end_sample;
        if ((ended || (slot->track.loop_end > 0 && slot->position >= slot->track.loop_end)) &&
            slot->track.loop_start >= 0 && slot->loop_num != 0) {
            if (slot->loop_num > 0) --slot->loop_num;
            slot->position = slot->track.loop_start;
            slot->packet_index = (static_cast<std::uint32_t>(slot->track.loop_start) + slot->track.skip) / spf;
#if defined(P2_HAS_FFMPEG)
            if (slot->codec_ctx != nullptr) avcodec_flush_buffers(slot->codec_ctx);
#endif
            ended = false;
        }
        if (out_samples_ptr != 0u) rt.memory().store32(out_samples_ptr, samples);
        if (out_end_ptr != 0u) rt.memory().store32(out_end_ptr, ended ? 1u : 0u);
        if (out_remain_ptr != 0u) rt.memory().store32(out_remain_ptr, static_cast<std::uint32_t>(atrac_remain_frames(*slot)));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceAtrac3plus", 0xE88F759Bu, "sceAtracGetInternalErrorInfo", [](Runtime &rt, AllegrexContext &ctx) {
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), 0u);
        kernel().finish(ctx, 0u);
    });
}

void register_mpeg(HleRegistrar &hle) {
    const auto ok = [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); };
    hle.bind("sceMpeg", 0x682A619Bu, "sceMpegInit", ok);
    hle.bind("sceMpeg", 0x874624D6u, "sceMpegFinish", ok);
    hle.bind("sceMpeg", 0xD7A29F46u, "sceMpegRingbufferQueryMemSize", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, arg(ctx, 0) * (kMpegPackSize + kRingbufferPacketOverhead));
    });
    hle.bind("sceMpeg", 0xC132E22Fu, "sceMpegQueryMemSize",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, kMpegMemorySize); });
    // sceMpegRingbufferConstruct(ring, packets, data, size, callback, cbArg)
    hle.bind("sceMpeg", 0x37295ED8u, "sceMpegRingbufferConstruct", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t buffer = arg(ctx, 0);
        const std::uint32_t packets = arg(ctx, 1);
        const std::uint32_t data = arg(ctx, 2);
        if (buffer != 0u) {
            auto &memory = rt.memory();
            memory.store32(buffer + mpeg_ring::kPackets, packets);
            memory.store32(buffer + mpeg_ring::kRead, 0u);
            memory.store32(buffer + mpeg_ring::kWritten, 0u);
            memory.store32(buffer + mpeg_ring::kFilled, 0u);
            memory.store32(buffer + mpeg_ring::kPacketSize, kMpegPackSize);
            memory.store32(buffer + mpeg_ring::kData, data);
            memory.store32(buffer + mpeg_ring::kCallback, arg(ctx, 4));
            memory.store32(buffer + mpeg_ring::kCallbackArgument, arg(ctx, 5));
            memory.store32(buffer + mpeg_ring::kDataEnd, data + packets * kMpegPackSize);
            memory.store32(buffer + mpeg_ring::kSemaphore, 0u);
            memory.store32(buffer + mpeg_ring::kMpeg, 0u);
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x13407F13u, "sceMpegRingbufferDestruct", ok);
    hle.bind("sceMpeg", 0xB5F6DC87u, "sceMpegRingbufferAvailableSize", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t buffer = arg(ctx, 0);
        if (buffer == 0u) {
            kernel().finish(ctx, mpeg_error::kInvalidValue);
            return;
        }
        const std::uint32_t packets = rt.memory().load32(buffer + mpeg_ring::kPackets);
        const std::uint32_t filled = rt.memory().load32(buffer + mpeg_ring::kFilled);
        kernel().finish(ctx, packets > filled ? packets - filled : 0u);
    });
    hle.bind("sceMpeg", 0xB240A59Eu, "sceMpegRingbufferPut", [](Runtime &, AllegrexContext &ctx) {
        ringbuffer_put_step(ctx, arg(ctx, 0), arg(ctx, 1), 0u);
    });
    // sceMpegCreate(mpeg, work, size, ring, width, mode, ddrTop)
    hle.bind("sceMpeg", 0xD8C5F121u, "sceMpegCreate", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t mpeg = arg(ctx, 0);
        const std::uint32_t work = arg(ctx, 1);
        const std::uint32_t size = arg(ctx, 2);
        const std::uint32_t ring = arg(ctx, 3);
        if (std::getenv("P2_TRACE_AUDIO_SYNC") != nullptr) {
            std::cout << "[mpeg-trace] sceMpegCreate vblank=" << kernel().vblank_count()
                      << " virt_ms=" << (kernel().now_us() / 1000u) << "\n";
        }
        if (size < kMpegMemorySize) {
            kernel().finish(ctx, mpeg_error::kNoMemory);
            return;
        }
        auto state = std::make_unique<MpegState>();
        state->mpeg = mpeg;
        state->work = work;
        state->ringbuffer = ring;
        state->stream_packets = codecs().pending_mpeg_packets;
        if (mpeg != 0u) rt.memory().store32(mpeg, work + kMpegHandleOffset);
        if (ring != 0u) rt.memory().store32(ring + mpeg_ring::kMpeg, mpeg);
        codecs().mpeg_instances[mpeg] = std::move(state);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x606A4649u, "sceMpegDelete", [](Runtime &, AllegrexContext &ctx) {
        if (MpegState *state = find_mpeg(arg(ctx, 0))) {
            codecs().mpeg_instances.erase(state->mpeg);
        }
#if defined(__3DS__)
        ctr_gpu_clear_mpeg_tex();
#endif
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x21FF80E4u, "sceMpegQueryStreamOffset", [](Runtime &rt, AllegrexContext &ctx) {
        auto &memory = rt.memory();
        const std::uint32_t header = arg(ctx, 1);
        const std::uint32_t out_offset = arg(ctx, 2);
        if (header == 0u || memory.load32(header) != kPsmfMagic) {
            if (out_offset != 0u) memory.store32(out_offset, 0u);
            kernel().finish(ctx, mpeg_error::kInvalidValue);
            return;
        }
        const std::uint32_t offset = read_be32(memory, header + 8u);
        const std::uint32_t packets = read_be32(memory, header + 12u) / kMpegPackSize;
        codecs().pending_mpeg_packets = packets;
        if (MpegState *state = find_mpeg(arg(ctx, 0))) state->stream_packets = packets;
        if (out_offset != 0u) memory.store32(out_offset, offset);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x611E9E11u, "sceMpegQueryStreamSize", [](Runtime &rt, AllegrexContext &ctx) {
        auto &memory = rt.memory();
        const std::uint32_t header = arg(ctx, 0);
        const std::uint32_t out_size = arg(ctx, 1);
        if (header == 0u || memory.load32(header) != kPsmfMagic) {
            if (out_size != 0u) memory.store32(out_size, 0u);
            kernel().finish(ctx, mpeg_error::kInvalidValue);
            return;
        }
        const std::uint32_t size = read_be32(memory, header + 12u);
        if ((size & (kMpegPackSize - 1u)) != 0u) {
            kernel().finish(ctx, mpeg_error::kInvalidValue);
            return;
        }
        if (skip_movies()) {
            log_once("mpeg-skip",
                "[mpeg] No H.264 decoder built; skipping PSMF movie streams (set P2_SKIP_MOVIES=0 to run ringbuffer demux)");
            if (std::getenv("P2_TRACE_AUDIO_SYNC") != nullptr) {
                std::cout << "[mpeg-trace] QueryStreamSize skip orig=" << size
                          << " vblank=" << kernel().vblank_count()
                          << " virt_ms=" << (kernel().now_us() / 1000u) << "\n";
            }
            if (out_size != 0u) memory.store32(out_size, 0u);
        } else {
            if (out_size != 0u) memory.store32(out_size, size);
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x42560F23u, "sceMpegRegistStream", [](Runtime &, AllegrexContext &ctx) {
        MpegState *state = find_mpeg(arg(ctx, 0));
        if (state == nullptr) {
            kernel().finish(ctx, 0u);
            return;
        }
        const std::uint32_t handle = state->work + 0x100u + 0x10u * state->next_stream++;
        state->streams[handle] = arg(ctx, 1);
        kernel().finish(ctx, handle);
    });
    hle.bind("sceMpeg", 0x591A4AA2u, "sceMpegUnRegistStream", [](Runtime &, AllegrexContext &ctx) {
        if (MpegState *state = find_mpeg(arg(ctx, 0))) state->streams.erase(arg(ctx, 1));
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x211A057Cu, "sceMpegAvcQueryYCbCrSize", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t width = arg(ctx, 2);
        const std::uint32_t height = arg(ctx, 3);
        const std::uint32_t out_size = arg(ctx, 4);
        if (out_size != 0u) rt.memory().store32(out_size, (width / 2u) * (height / 2u) * 6u + 128u);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x67179B1Bu, "sceMpegAvcInitYCbCr", [](Runtime &, AllegrexContext &ctx) {
        if (MpegState *state = find_mpeg(arg(ctx, 0))) {
            MpegYuvFrame &slot = state->ycbcr_buffers[arg(ctx, 4)];
            slot.width = static_cast<int>(arg(ctx, 2));
            slot.height = static_cast<int>(arg(ctx, 3));
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0xF8DCB679u, "sceMpegQueryAtracEsSize", [](Runtime &rt, AllegrexContext &ctx) {
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), kMpegAtracEsSize);
        if (arg(ctx, 2) != 0u) rt.memory().store32(arg(ctx, 2), kMpegAtracOutputSize);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0xA780CF7Eu, "sceMpegMallocAvcEsBuf",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 1u); });
    hle.bind("sceMpeg", 0xCEB870B1u, "sceMpegFreeAvcEsBuf", ok);
    hle.bind("sceMpeg", 0x167AFD9Eu, "sceMpegInitAu", [](Runtime &rt, AllegrexContext &ctx) {
        auto &memory = rt.memory();
        const std::uint32_t unit = arg(ctx, 2);
        if (unit != 0u) {
            store_timestamp(memory, unit + mpeg_au::kPtsHigh, unit + mpeg_au::kPtsLow, -1);
            store_timestamp(memory, unit + mpeg_au::kDtsHigh, unit + mpeg_au::kDtsLow, -1);
            memory.store32(unit + mpeg_au::kEsBuffer, arg(ctx, 1));
            memory.store32(unit + mpeg_au::kSize, 0u);
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x707B7629u, "sceMpegFlushAllStream", [](Runtime &, AllegrexContext &ctx) {
        if (MpegState *state = find_mpeg(arg(ctx, 0))) {
            state->demuxer.reset();
            state->video_unit.reset();
            state->audio_unit.reset();
            state->last_decoded_frame = MpegYuvFrame{};
#if defined(P2_HAS_FFMPEG)
            if (state->avc_ctx != nullptr) avcodec_flush_buffers(state->avc_ctx);
            if (state->atrac_ctx != nullptr) avcodec_flush_buffers(state->atrac_ctx);
#endif
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x4571CC64u, "sceMpegAvcDecodeFlush", [](Runtime &, AllegrexContext &ctx) {
#if defined(P2_HAS_FFMPEG)
        if (MpegState *state = find_mpeg(arg(ctx, 0)); state != nullptr && state->avc_ctx != nullptr) {
            avcodec_flush_buffers(state->avc_ctx);
        }
#endif
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0xF2930C9Cu, "sceMpegAvcDecodeStopYCbCr", [](Runtime &rt, AllegrexContext &ctx) {
        if (arg(ctx, 2) != 0u) rt.memory().store32(arg(ctx, 2), 0u);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0xF0EB1125u, "sceMpegAvcDecodeYCbCr", [](Runtime &rt, AllegrexContext &ctx) {
        MpegState *state = find_mpeg(arg(ctx, 0));
        if (state == nullptr) {
            kernel().finish(ctx, mpeg_error::kInvalidValue);
            return;
        }
        const bool had_unit = state->video_unit.has_value();
        std::uint32_t target_buf = arg(ctx, 2);
        if (target_buf != 0u && state->ycbcr_buffers.find(target_buf) == state->ycbcr_buffers.end() &&
            rt.memory().contains(target_buf, 4u)) {
            const std::uint32_t deref = rt.memory().load32(target_buf);
            if (state->ycbcr_buffers.find(deref) != state->ycbcr_buffers.end()) target_buf = deref;
        }
        if (had_unit) {
#if defined(P2_HAS_FFMPEG) || defined(__3DS__)
            MpegYuvFrame &slot = state->ycbcr_buffers[target_buf];
            bool decoded_frame = false;
#if defined(__3DS__)
            if (ctr_mvd_available()) {
                decoded_frame = decode_mpeg_video_frame_3ds(*state, state->video_unit->payload, slot);
            }
#endif
#if defined(P2_HAS_FFMPEG)
            if (!decoded_frame) {
                decoded_frame = decode_mpeg_video_frame(*state, state->video_unit->payload, slot);
            }
#endif
            if (decoded_frame) {
                state->last_ycbcr_buf = target_buf;
            } else {
                auto prev = (state->last_ycbcr_buf != 0u && state->last_ycbcr_buf != target_buf)
                    ? state->ycbcr_buffers.find(state->last_ycbcr_buf)
                    : state->ycbcr_buffers.end();
                const MpegYuvFrame *fallback =
                    (prev != state->ycbcr_buffers.end()) ? &prev->second : &state->last_decoded_frame;
#if defined(__3DS__)
                if (slot.rgb565.empty() && !fallback->rgb565.empty()) {
                    slot = *fallback;
                } else
#endif
                if (slot.y.empty() && !fallback->y.empty()) {
                    slot = *fallback;
                }
#if defined(P2_HAS_FFMPEG)
                else if (!slot.av_ref && fallback->av_ref) {
                    slot = *fallback;
                }
#endif
            }
#endif
            ++state->pictures;
            state->video_unit.reset();
        }
        if (arg(ctx, 3) != 0u) rt.memory().store32(arg(ctx, 3), had_unit ? 1u : 0u);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x31BD0272u, "sceMpegAvcCsc", [](Runtime &rt, AllegrexContext &ctx) {
        MpegState *state = find_mpeg(arg(ctx, 0));
        if (state == nullptr) {
            kernel().finish(ctx, mpeg_error::kInvalidValue);
            return;
        }
        std::uint32_t src_addr = arg(ctx, 1);
        auto it = state->ycbcr_buffers.find(src_addr);
        if (it == state->ycbcr_buffers.end() && src_addr != 0u && rt.memory().contains(src_addr, 4u)) {
            it = state->ycbcr_buffers.find(rt.memory().load32(src_addr));
        }
        const auto has_frame_pixels = [](const MpegYuvFrame &f) noexcept -> bool {
#if defined(__3DS__) && defined(P2_HAS_FFMPEG)
            return !f.y.empty() || !f.rgb565.empty() || static_cast<bool>(f.av_ref);
#elif defined(__3DS__)
            return !f.y.empty() || !f.rgb565.empty();
#elif defined(P2_HAS_FFMPEG)
            return !f.y.empty() || static_cast<bool>(f.av_ref);
#else
            return !f.y.empty();
#endif
        };
        const MpegYuvFrame *yuv = nullptr;
        if (it != state->ycbcr_buffers.end() && has_frame_pixels(it->second)) {
            yuv = &it->second;
        } else if (state->last_ycbcr_buf != 0u) {
            auto prev = state->ycbcr_buffers.find(state->last_ycbcr_buf);
            if (prev != state->ycbcr_buffers.end() && has_frame_pixels(prev->second)) {
                yuv = &prev->second;
            }
        }
        if (yuv == nullptr && has_frame_pixels(state->last_decoded_frame)) {
            yuv = &state->last_decoded_frame;
        }

        const std::uint32_t range_ptr = arg(ctx, 2);
        const std::uint32_t dst_stride = arg(ctx, 3);
        const std::uint32_t dst_addr = arg(ctx, 4);
        if (yuv != nullptr && range_ptr != 0u && dst_stride > 0u && dst_addr != 0u) {
            const int rx = static_cast<int>(rt.memory().load32(range_ptr + 0u));
            const int ry = static_cast<int>(rt.memory().load32(range_ptr + 4u));
            const int rw = std::min(static_cast<int>(rt.memory().load32(range_ptr + 8u)), std::max(0, yuv->width - rx));
            const int rh = std::min(static_cast<int>(rt.memory().load32(range_ptr + 12u)), std::max(0, yuv->height - ry));
#if defined(__3DS__) && defined(P2_HAS_FFMPEG)
            if (rx == 0 && ry == 0) {
                const AVFrame *af = yuv->av_ref.get();
                const std::uint8_t *yp = af != nullptr ? af->data[0] : (!yuv->y.empty() ? yuv->y.data() : nullptr);
                const std::uint8_t *up = af != nullptr ? af->data[1] : (!yuv->u.empty() ? yuv->u.data() : nullptr);
                const std::uint8_t *vp = af != nullptr ? af->data[2] : (!yuv->v.empty() ? yuv->v.data() : nullptr);
                const int ys = af != nullptr ? af->linesize[0] : yuv->y_stride;
                const int uvs = af != nullptr ? af->linesize[1] : yuv->uv_stride;
                if (yp != nullptr && up != nullptr && vp != nullptr &&
                    ctr_gpu_upload_mpeg_yuv(dst_addr, rw, rh, yp, ys, up, vp, uvs)) {
                    kernel().finish(ctx, 0u);
                    return;
                }
            }
#endif
            const std::size_t dst_bytes = static_cast<std::size_t>(dst_stride) * static_cast<std::size_t>(ry + rh) * 4u;
            if (rw > 0 && rh > 0) {
                if (std::uint8_t *dst_ptr = rt.memory().raw_pointer(dst_addr, dst_bytes)) {
#if defined(__3DS__)
                    if (!yuv->rgb565.empty()) {
                        for (int row = 0; row < rh; ++row) {
                            const std::uint16_t *src_row =
                                yuv->rgb565.data() + static_cast<std::size_t>(ry + row) * yuv->width + rx;
                            std::uint32_t *out_row = reinterpret_cast<std::uint32_t *>(
                                dst_ptr + static_cast<std::size_t>(row) * dst_stride * 4u);
                            for (int col = 0; col < rw; ++col) {
                                const std::uint16_t p = src_row[col];
                                const std::uint32_t r5 = (p >> 11u) & 0x1Fu;
                                const std::uint32_t g6 = (p >> 5u) & 0x3Fu;
                                const std::uint32_t b5 = p & 0x1Fu;
                                const std::uint32_t r = (r5 << 3u) | (r5 >> 2u);
                                const std::uint32_t g = (g6 << 2u) | (g6 >> 4u);
                                const std::uint32_t b = (b5 << 3u) | (b5 >> 2u);
                                out_row[col] = r | (g << 8u) | (b << 16u) | 0xFF000000u;
                            }
                        }
                    } else
#endif
                    {
                        static constexpr auto kYuvClipLut = []() constexpr noexcept {
                            std::array<std::uint8_t, 1024u> lut{};
                            for (int i = 0; i < 1024; ++i) {
                                const int v = i - 384;
                                lut[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
                            }
                            return lut;
                        }();
                        static constexpr auto kYTab = []() constexpr noexcept {
                            std::array<int, 256u> t{};
                            for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = 298 * (i - 16);
                            return t;
                        }();
                        static constexpr auto kCrTab = []() constexpr noexcept {
                            std::array<int, 256u> t{};
                            for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = 409 * (i - 128) + 128;
                            return t;
                        }();
                        static constexpr auto kCgUTab = []() constexpr noexcept {
                            std::array<int, 256u> t{};
                            for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = -100 * (i - 128) + 128;
                            return t;
                        }();
                        static constexpr auto kCgVTab = []() constexpr noexcept {
                            std::array<int, 256u> t{};
                            for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = -208 * (i - 128);
                            return t;
                        }();
                        static constexpr auto kCbTab = []() constexpr noexcept {
                            std::array<int, 256u> t{};
                            for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = 516 * (i - 128) + 128;
                            return t;
                        }();
                        const auto clamp_u8 = [](int v) noexcept -> std::uint32_t {
                            return static_cast<std::uint32_t>(kYuvClipLut[std::clamp(v + 384, 0, 1023)]);
                        };
                        for (int row = 0; row < rh; ++row) {
                            const int sy = ry + row;
                            const int cy = sy >> 1;
#if defined(P2_HAS_FFMPEG)
                            const AVFrame *af = yuv->av_ref.get();
                            const std::uint8_t *yp = af != nullptr ? af->data[0] : yuv->y.data();
                            const std::uint8_t *up = af != nullptr ? af->data[1] : yuv->u.data();
                            const std::uint8_t *vp = af != nullptr ? af->data[2] : yuv->v.data();
                            const int ys = af != nullptr ? af->linesize[0] : yuv->y_stride;
                            const int uvs = af != nullptr ? af->linesize[1] : yuv->uv_stride;
#else
                            const std::uint8_t *yp = yuv->y.data();
                            const std::uint8_t *up = yuv->u.data();
                            const std::uint8_t *vp = yuv->v.data();
                            const int ys = yuv->y_stride;
                            const int uvs = yuv->uv_stride;
#endif
                            const std::uint8_t *y_row = yp + static_cast<std::size_t>(sy) * ys;
                            const std::uint8_t *u_row = up + static_cast<std::size_t>(cy) * uvs;
                            const std::uint8_t *v_row = vp + static_cast<std::size_t>(cy) * uvs;
                            std::uint32_t *out_row = reinterpret_cast<std::uint32_t *>(
                                dst_ptr + static_cast<std::size_t>(row) * dst_stride * 4u);
                            int col = 0;
                            if ((rx & 1) == 0) {
                                for (; col + 1 < rw; col += 2) {
                                    const int sx = rx + col;
                                    const int cx = sx >> 1;
                                    const std::uint8_t u8 = u_row[cx];
                                    const std::uint8_t v8 = v_row[cx];
                                    const int r_chr = kCrTab[v8];
                                    const int g_chr = kCgUTab[u8] + kCgVTab[v8];
                                    const int b_chr = kCbTab[u8];
                                    const int c0 = kYTab[y_row[sx]];
                                    const int c1 = kYTab[y_row[sx + 1]];
                                    out_row[col] = static_cast<std::uint32_t>(kYuvClipLut[((c0 + r_chr) >> 8) + 384]) |
                                        (static_cast<std::uint32_t>(kYuvClipLut[((c0 + g_chr) >> 8) + 384]) << 8u) |
                                        (static_cast<std::uint32_t>(kYuvClipLut[((c0 + b_chr) >> 8) + 384]) << 16u) |
                                        0xFF000000u;
                                    out_row[col + 1] = static_cast<std::uint32_t>(kYuvClipLut[((c1 + r_chr) >> 8) + 384]) |
                                        (static_cast<std::uint32_t>(kYuvClipLut[((c1 + g_chr) >> 8) + 384]) << 8u) |
                                        (static_cast<std::uint32_t>(kYuvClipLut[((c1 + b_chr) >> 8) + 384]) << 16u) |
                                        0xFF000000u;
                                }
                            }
                            for (; col < rw; ++col) {
                                const int sx = rx + col;
                                const int cx = sx >> 1;
                                const int c = 298 * (static_cast<int>(y_row[sx]) - 16) + 128;
                                const int d = static_cast<int>(u_row[cx]) - 128;
                                const int e = static_cast<int>(v_row[cx]) - 128;
                                const std::uint32_t r = clamp_u8((c + 409 * e) >> 8);
                                const std::uint32_t g = clamp_u8((c - 100 * d - 208 * e) >> 8);
                                const std::uint32_t b = clamp_u8((c + 516 * d) >> 8);
                                out_row[col] = r | (g << 8u) | (b << 16u) | 0xFF000000u;
                            }
                        }
                    }
                }
            }
        }
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0x800C44DFu, "sceMpegAtracDecode", [](Runtime &rt, AllegrexContext &ctx) {
        MpegState *state = find_mpeg(arg(ctx, 0));
        if (state == nullptr) {
            kernel().finish(ctx, mpeg_error::kInvalidValue);
            return;
        }
        const std::uint32_t out_buf = arg(ctx, 2);
        bool decoded = false;
#if defined(P2_HAS_FFMPEG)
        static std::array<std::int16_t, kMpegAtracSamples * 2u> pcm_scratch{};
        if (state->audio_unit.has_value() && out_buf != 0u) {
            decoded = decode_mpeg_atrac_frame(*state, *state->audio_unit, pcm_scratch.data());
            if (decoded) {
                if (std::uint8_t *dst = rt.memory().raw_pointer(out_buf, kMpegAtracSamples * 4u)) {
                    std::memcpy(dst, pcm_scratch.data(), kMpegAtracSamples * 4u);
                } else {
                    const auto *bytes = reinterpret_cast<const std::uint8_t *>(pcm_scratch.data());
                    for (std::uint32_t i = 0; i < kMpegAtracSamples * 4u; ++i) rt.memory().store8(out_buf + i, bytes[i]);
                }
            }
        }
#endif
        state->audio_unit.reset();
        if (!decoded && out_buf != 0u) rt.memory().zero(out_buf, kMpegAtracSamples * 4u);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0xFE246728u, "sceMpegGetAvcAu", [](Runtime &rt, AllegrexContext &ctx) {
        MpegState *state = find_mpeg(arg(ctx, 0));
        if (state == nullptr) {
            kernel().finish(ctx, mpeg_error::kInvalidValue);
            return;
        }
        auto &memory = rt.memory();
        if (!demux_packs_until(memory, *state, [state] { return state->demuxer.video_ready(); })) {
            kernel().finish(ctx, mpeg_error::kNoData);
            return;
        }
        state->video_unit = state->demuxer.pop_video();
        write_mpeg_au(memory, arg(ctx, 2), *state->video_unit);
        if (arg(ctx, 3) != 0u) memory.store32(arg(ctx, 3), 1u);
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceMpeg", 0xE1CE83A7u, "sceMpegGetAtracAu", [](Runtime &rt, AllegrexContext &ctx) {
        MpegState *state = find_mpeg(arg(ctx, 0));
        if (state == nullptr) {
            kernel().finish(ctx, mpeg_error::kInvalidValue);
            return;
        }
        auto &memory = rt.memory();
        if (!demux_packs_until(memory, *state, [state] { return state->demuxer.audio_ready(); })) {
            kernel().finish(ctx, mpeg_error::kNoData);
            return;
        }
        state->audio_unit = state->demuxer.pop_audio();
        write_mpeg_au(memory, arg(ctx, 2), *state->audio_unit);
        if (arg(ctx, 3) != 0u) memory.store32(arg(ctx, 3), 0u);
        kernel().finish(ctx, 0u);
    });
}

} // namespace

void register_audio_codecs(HleRegistrar &hle) {
    register_sas_core(hle);
    register_atrac(hle);
    register_mpeg(hle);
#if defined(__3DS__)
    if (std::FILE *t = std::fopen("sdmc:/3ds/p2is/verify_on", "rb")) {
        std::fclose(t);
        (void)skip_movies();
    }
#endif
}

bool audio_codecs_snapshot_safe() {
    return codecs().mpeg_instances.empty();
}

void serialize_audio_codecs_state(BinaryWriter &out) {
    const auto &c = codecs();
    out.write_pod(c.pending_mpeg_packets);
    for (std::size_t i = 0; i < kMaxAtracIds; ++i) {
        const bool active = (c.atrac[i] != nullptr);
        out.write_bool(active);
        if (!active) continue;
        const AtracSlot &s = *c.atrac[i];
        out.write_pod(s.track.format);
        out.write_pod(s.track.channels);
        out.write_pod(s.track.sample_rate);
        out.write_pod(s.track.block_align);
        out.write_pod(s.track.data_offset);
        out.write_pod(s.track.data_size);
        out.write_pod(s.track.end_sample);
        out.write_pod(s.track.loop_start);
        out.write_pod(s.track.loop_end);
        out.write_pod(s.track.skip);
        out.write_blob(s.track.extradata);
        out.write_pod(s.buffer);
        out.write_pod(s.buffer_size);
        out.write_pod(s.loop_num);
        out.write_pod(s.position);
        out.write_blob(s.stream_bytes);
        out.write_pod(s.total_file_size);
        out.write_pod(s.file_write_pos);
        out.write_pod(s.packet_index);
        out.write_bool(s.all_in_memory);
    }
}

bool deserialize_audio_codecs_state(BinaryReader &in) {
    std::uint32_t pending = 0u;
    if (!in.read_pod(pending)) return false;
    std::array<std::unique_ptr<AtracSlot>, kMaxAtracIds> restored{};
    for (std::size_t i = 0; i < kMaxAtracIds; ++i) {
        bool active = false;
        if (!in.read_bool(active)) return false;
        if (!active) continue;
        auto s = std::make_unique<AtracSlot>();
        if (!in.read_pod(s->track.format) || !in.read_pod(s->track.channels) ||
            !in.read_pod(s->track.sample_rate) || !in.read_pod(s->track.block_align) ||
            !in.read_pod(s->track.data_offset) || !in.read_pod(s->track.data_size) ||
            !in.read_pod(s->track.end_sample) || !in.read_pod(s->track.loop_start) ||
            !in.read_pod(s->track.loop_end) || !in.read_pod(s->track.skip) ||
            !in.read_blob(s->track.extradata, 64u * 1024u) ||
            !in.read_pod(s->buffer) || !in.read_pod(s->buffer_size) ||
            !in.read_pod(s->loop_num) || !in.read_pod(s->position) ||
            !in.read_blob(s->stream_bytes, 64u * 1024u * 1024u) ||
            !in.read_pod(s->total_file_size) || !in.read_pod(s->file_write_pos) ||
            !in.read_pod(s->packet_index) || !in.read_bool(s->all_in_memory)) {
            return false;
        }
        s->stream_bytes_len = s->stream_bytes.size();
#if defined(P2_HAS_FFMPEG)
        init_atrac_decoder(*s);
#else
        std::vector<std::uint8_t>().swap(s->stream_bytes);
#endif
        restored[i] = std::move(s);
    }
    codecs().mpeg_instances.clear();
    codecs().pending_mpeg_packets = pending;
    codecs().atrac = std::move(restored);
    return true;
}

} // namespace p2_psp
