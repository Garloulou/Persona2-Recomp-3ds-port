#include "p2_sas_core.hpp"
#include "p2_binary_io.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>

namespace p2_psp::audio {
namespace {

constexpr std::int32_t kPredictorA[5] = {0, 60, 115, 98, 122};
constexpr std::int32_t kPredictorB[5] = {0, 0, -52, -55, -60};

constexpr std::uint32_t kPitchUnity = 0x1000u;
constexpr std::uint32_t kPitchMax = 0x4000u;
constexpr std::int32_t kVolumeUnity = 0x1000;

[[nodiscard]] std::int32_t clamp16(std::int32_t value) noexcept {
    return std::clamp<std::int32_t>(value, -32768, 32767);
}

struct EnvelopeRate {
    std::int32_t step{};
    std::int32_t period{1};
};

[[nodiscard]] EnvelopeRate decode_rate(
    std::uint32_t rate, bool increase, bool exponential, std::int32_t level) noexcept {
    const std::int32_t shift = static_cast<std::int32_t>((rate >> 2) & 0x1Fu);
    const auto step_index = static_cast<std::int32_t>(rate & 3u);
    EnvelopeRate result{};
    result.step = increase ? (7 - step_index) : (-8 + step_index);
    if (shift > 11)
        result.period = 1 << (shift - 11);
    else
        result.step <<= (11 - shift);
    if (exponential) {
        if (increase && level > 0x6000)
            result.period *= 4;
        else if (!increase)
            result.step = static_cast<std::int32_t>(static_cast<std::int64_t>(result.step) * level / 0x8000);
    }
    if (result.step == 0) result.step = increase ? 1 : -1;
    return result;
}

[[nodiscard]] bool envelopes_disabled() {
    static const bool disabled = std::getenv("P2_SAS_NO_ENV") != nullptr;
    return disabled;
}

} // namespace

void SasCore::init(std::uint32_t grain, std::uint32_t max_voices, std::uint32_t output_mode) {
    set_grain(grain);
    max_voices_ = std::clamp<std::uint32_t>(max_voices, 1u, kSasMaxVoices);
    output_mode_ = output_mode;
    voices_ = {};
}

void SasCore::set_grain(std::uint32_t grain) {
    grain_ = (grain != 0u && grain <= 2048u) ? grain : 256u;
}

void SasCore::set_voice(std::uint32_t voice, std::uint32_t address, std::uint32_t size, bool looping) {
    if (voice >= kSasMaxVoices) return;
    SasVoice &v = voices_[voice];
    v.address = address;
    v.size = size & ~0xFu;
    v.looping = looping;
    v.pcm = false;
    v.loop_block = 0u;
    v.source_ended = address == 0u || v.size < 16u;
}

void SasCore::set_voice_pcm(std::uint32_t voice, std::uint32_t address, std::uint32_t size, std::int32_t loop) {
    if (voice >= kSasMaxVoices) return;
    SasVoice &v = voices_[voice];
    v.address = address;
    v.size = size;
    v.looping = loop >= 0;
    v.pcm = true;
    v.loop_block = 0u;
    v.source_ended = address == 0u || size < 2u;
}

void SasCore::set_pitch(std::uint32_t voice, std::uint32_t pitch) {
    if (voice >= kSasMaxVoices) return;
    voices_[voice].pitch = std::min(pitch, kPitchMax);
}

void SasCore::set_volume(std::uint32_t voice, std::int32_t left, std::int32_t right) {
    if (voice >= kSasMaxVoices) return;
    voices_[voice].left = std::clamp(left, -kVolumeUnity, kVolumeUnity);
    voices_[voice].right = std::clamp(right, -kVolumeUnity, kVolumeUnity);
}

void SasCore::set_simple_adsr(std::uint32_t voice, std::uint32_t adsr1, std::uint32_t adsr2) {
    if (voice >= kSasMaxVoices) return;
    voices_[voice].adsr1 = adsr1 & 0xFFFFu;
    voices_[voice].adsr2 = adsr2 & 0xFFFFu;
    voices_[voice].have_adsr = true;
}

void SasCore::set_sustain_level(std::uint32_t voice, std::uint32_t sl) {
    if (voice >= kSasMaxVoices) return;
    voices_[voice].adsr1 = (voices_[voice].adsr1 & ~0x0Fu) | (sl & 0x0Fu);
    voices_[voice].have_adsr = true;
}

void SasCore::set_pause(std::uint32_t mask, bool paused) {
    for (std::uint32_t voice = 0; voice < kSasMaxVoices; ++voice)
        if ((mask & (1u << voice)) != 0u) voices_[voice].paused = paused;
}

std::uint32_t SasCore::pause_flag() const noexcept {
    std::uint32_t flags = 0u;
    for (std::uint32_t voice = 0; voice < kSasMaxVoices; ++voice)
        if (voices_[voice].paused) flags |= 1u << voice;
    return flags;
}

void SasCore::key_on(std::uint32_t voice) {
    if (voice >= kSasMaxVoices) return;
    SasVoice &v = voices_[voice];
    v.block = 0u;
    v.loop_block = 0u;
    v.index = 28;
    v.phase = 0u;
    v.history1 = 0;
    v.history2 = 0;
    v.prev2 = 0;
    v.previous = 0;
    v.current = 0;
    v.next = 0;
    v.decoded = {};
    v.source_ended = v.address == 0u || v.size < (v.pcm ? 2u : 16u);
    v.primed = false;
    v.paused = false;
    v.playing = !v.source_ended;
    v.envelope_counter = 0;
    if (v.have_adsr && !envelopes_disabled()) {
        v.stage = EnvelopeStage::Attack;
        v.envelope = 0;
    } else {
        v.stage = EnvelopeStage::Sustain;
        v.envelope = kEnvelopeMax;
    }
}

void SasCore::key_off(std::uint32_t voice) {
    if (voice >= kSasMaxVoices) return;
    SasVoice &v = voices_[voice];
    if (!v.playing) return;
    if (v.have_adsr && !envelopes_disabled()) {
        v.stage = EnvelopeStage::Release;
        v.envelope_counter = 0;
    } else {
        v.playing = false;
        v.stage = EnvelopeStage::Off;
        v.envelope = 0;
    }
}

std::uint32_t SasCore::end_flag() const noexcept {
    std::uint32_t flags = 0u;
    for (std::uint32_t voice = 0; voice < kSasMaxVoices; ++voice)
        if (!voices_[voice].playing) flags |= 1u << voice;
    return flags;
}

std::int32_t SasCore::envelope_height(std::uint32_t voice) const noexcept {
    if (voice >= kSasMaxVoices) return 0;
    return voices_[voice].envelope << 15;
}

void SasCore::decode_block(const psprecomp::GuestMemory &memory, SasVoice &voice) {
    if (voice.block + 16u > voice.size) {
        voice.source_ended = true;
        return;
    }
    const std::uint8_t *block = memory.raw_pointer(voice.address + voice.block, 16u);
    if (block == nullptr) {
        voice.source_ended = true;
        return;
    }
    const std::uint32_t flags = block[1];
    if (flags == 7u) {
        voice.source_ended = true;
        return;
    }
    if ((flags & 4u) != 0u) voice.loop_block = voice.block;

    std::int32_t shift = block[0] & 0x0F;
    std::int32_t predictor = block[0] >> 4;
    if (predictor > 4) predictor = 0;
    if (shift > 12) shift = 9;
    for (std::int32_t sample = 0; sample < 28; ++sample) {
        const std::uint8_t byte = block[2 + sample / 2];
        const std::int32_t nibble = (sample & 1) != 0 ? (byte >> 4) : (byte & 0x0F);
        std::int32_t value = static_cast<std::int16_t>(nibble << 12) >> shift;
        value += (voice.history1 * kPredictorA[predictor] + voice.history2 * kPredictorB[predictor]) >> 6;
        value = clamp16(value);
        voice.decoded[static_cast<std::size_t>(sample)] = static_cast<std::int16_t>(value);
        voice.history2 = voice.history1;
        voice.history1 = value;
    }
    voice.index = 0;

    if ((flags & 1u) != 0u) {
        voice.block = (flags & 2u) != 0u ? voice.loop_block : voice.size;
    } else {
        voice.block += 16u;
        if (voice.block + 16u > voice.size && voice.looping) voice.block = voice.loop_block;
    }
}

void SasCore::advance_source(const psprecomp::GuestMemory &memory, SasVoice &voice) {
    voice.prev2 = voice.previous;
    voice.previous = voice.current;
    voice.current = voice.next;
    if (voice.pcm) {
        const std::uint32_t offset = voice.block;
        if (offset + 2u > voice.size) {
            if (voice.looping) {
                voice.block = 0u;
            } else {
                voice.source_ended = true;
                voice.next = 0;
                return;
            }
        }
        const std::uint8_t *sample = memory.raw_pointer(voice.address + voice.block, 2u);
        voice.next =
            sample != nullptr ? static_cast<std::int16_t>(sample[0] | (sample[1] << 8)) : static_cast<std::int16_t>(0);
        voice.block += 2u;
        return;
    }
    if (voice.index >= 28) {
        decode_block(memory, voice);
        if (voice.source_ended) {
            voice.next = 0;
            return;
        }
    }
    voice.next = voice.decoded[static_cast<std::size_t>(voice.index++)];
}

void SasCore::step_envelope(SasVoice &voice) {
    if (voice.stage == EnvelopeStage::Off) return;
    if (!voice.have_adsr || envelopes_disabled()) return;
    if (--voice.envelope_counter > 0) return;

    const std::uint32_t adsr1 = voice.adsr1;
    const std::uint32_t adsr2 = voice.adsr2;
    EnvelopeRate rate{};
    switch (voice.stage) {
    case EnvelopeStage::Attack:
        rate = decode_rate((adsr1 >> 8) & 0x7Fu, true, (adsr1 & 0x8000u) != 0u, voice.envelope);
        break;
    case EnvelopeStage::Decay:
        rate = decode_rate(((adsr1 >> 4) & 0x0Fu) << 2u, false, true, voice.envelope);
        break;
    case EnvelopeStage::Sustain:
        rate = decode_rate((adsr2 >> 6) & 0x7Fu, (adsr2 & 0x4000u) == 0u, (adsr2 & 0x8000u) != 0u, voice.envelope);
        break;
    case EnvelopeStage::Release:
        rate = decode_rate((adsr2 & 0x1Fu) << 2u, false, (adsr2 & 0x20u) != 0u, voice.envelope);
        break;
    case EnvelopeStage::Off:
        return;
    }
    voice.envelope_counter = rate.period;
    voice.envelope = std::clamp<std::int32_t>(voice.envelope + rate.step, 0, kEnvelopeMax);

    switch (voice.stage) {
    case EnvelopeStage::Attack:
        if (voice.envelope >= kEnvelopeMax) {
            voice.envelope = kEnvelopeMax;
            voice.stage = EnvelopeStage::Decay;
            voice.envelope_counter = 0;
        }
        break;
    case EnvelopeStage::Decay: {
        const std::int32_t sustain =
            std::min<std::int32_t>((static_cast<std::int32_t>(adsr1 & 0x0Fu) + 1) * 0x800, kEnvelopeMax);
        if (voice.envelope <= sustain) {
            voice.envelope = sustain;
            voice.stage = EnvelopeStage::Sustain;
            voice.envelope_counter = 0;
        }
        break;
    }
    case EnvelopeStage::Release:
        if (voice.envelope <= 0) {
            voice.envelope = 0;
            voice.stage = EnvelopeStage::Off;
            voice.playing = false;
        }
        break;
    default:
        break;
    }
}

void SasCore::render(const psprecomp::GuestMemory &memory, std::int16_t *output, std::size_t frames) {
#if defined(__3DS__)
    static std::vector<float> accum;
#else
    thread_local std::vector<float> accum;
#endif
    accum.assign(frames * 2u, 0.0f);

    for (std::uint32_t index = 0; index < max_voices_; ++index) {
        SasVoice &voice = voices_[index];
        if (!voice.playing || voice.paused) continue;
        if (!voice.primed) {
            voice.primed = true;
            advance_source(memory, voice);
            advance_source(memory, voice);
            advance_source(memory, voice);
        }
        const float pan_l = static_cast<float>(voice.left) / static_cast<float>(kVolumeUnity);
        const float pan_r = static_cast<float>(voice.right) / static_cast<float>(kVolumeUnity);

        for (std::size_t frame = 0; frame < frames; ++frame) {
#if defined(__3DS__)
            const float t = static_cast<float>(voice.phase) * (1.0f / static_cast<float>(kPitchUnity));
            const float y1 = static_cast<float>(voice.previous);
            const float y2 = static_cast<float>(voice.current);
            const float sample = y1 + (y2 - y1) * t;
#else
            // Smooth overshoot-guarded cubic interpolation preserves crisp SFX without ringing.
            const float t = static_cast<float>(voice.phase) / static_cast<float>(kPitchUnity);
            const float y0 = static_cast<float>(voice.prev2);
            const float y1 = static_cast<float>(voice.previous);
            const float y2 = static_cast<float>(voice.current);
            const float y3 = static_cast<float>(voice.next);
            const float c0 = y1;
            const float c1 = 0.5f * (y2 - y0);
            const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
            const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
            const float cubic = ((c3 * t + c2) * t + c1) * t + c0;
            const float lo = std::min(y1, y2);
            const float hi = std::max(y1, y2);
            const float margin = 0.15f * (hi - lo);
            const float sample = std::clamp(cubic, lo - margin, hi + margin);
#endif

            step_envelope(voice);
            const float env = static_cast<float>(voice.envelope) / 32768.0f;
            const float scaled = sample * env;
            const std::size_t slot = frame * 2u;
            accum[slot] += scaled * pan_l;
            accum[slot + 1u] += scaled * pan_r;

            voice.phase += voice.pitch;
            while (voice.phase >= kPitchUnity) {
                voice.phase -= kPitchUnity;
                advance_source(memory, voice);
            }
            if (voice.source_ended) {
                voice.playing = false;
                voice.stage = EnvelopeStage::Off;
                voice.envelope = 0;
                break;
            }
            if (!voice.playing) break;
        }
    }

    // Soft-knee saturation prevents harsh clipping distortion on dense battle SFX mixes.
    for (std::size_t i = 0; i < frames * 2u; ++i) {
        const float s = accum[i];
#if defined(__3DS__)
        int v = static_cast<int>(s);
        if (v > 26000) v = 26000 + ((v - 26000) * 6767) / (6767 + (v - 26000));
        else if (v < -26000) v = -26000 - ((-v - 26000) * 6767) / (6767 + (-v - 26000));
        output[i] = static_cast<std::int16_t>(std::clamp(v, -32768, 32767));
#else
        float out_f = s;
        if (std::abs(s) > 26000.0f) {
            const float norm = s / 32767.0f;
            out_f = std::tanh(norm * 0.90f) / std::tanh(0.90f) * 32767.0f;
        }
        output[i] = static_cast<std::int16_t>(std::clamp(static_cast<int>(std::lrintf(out_f)), -32768, 32767));
#endif
    }
}

namespace {

std::map<std::uint32_t, SasCore> &sas_cores_map() {
    static std::map<std::uint32_t, SasCore> cores;
    return cores;
}

} // namespace

SasCore &sas_core(std::uint32_t handle) {
    return sas_cores_map()[handle];
}

void serialize_sas_state(BinaryWriter &out) {
    const auto &cores = sas_cores_map();
    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(cores.size()));
    for (const auto &[handle, core] : cores) {
        out.write_pod(handle);
        out.write_pod(core);
    }
}

bool deserialize_sas_state(BinaryReader &in) {
    std::uint32_t count = 0u;
    if (!in.read_pod(count) || count > 1024u) return false;
    std::map<std::uint32_t, SasCore> restored;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t handle = 0u;
        SasCore core{};
        if (!in.read_pod(handle) || !in.read_pod(core)) return false;
        restored.emplace(handle, core);
    }
    sas_cores_map() = std::move(restored);
    return true;
}

} // namespace p2_psp::audio
