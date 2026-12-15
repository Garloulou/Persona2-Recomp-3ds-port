#pragma once

#include "psprecomp/guest_memory.hpp"

#include <array>
#include <cstdint>

namespace p2_psp {
class BinaryWriter;
class BinaryReader;
} // namespace p2_psp

namespace p2_psp::audio {

inline constexpr std::uint32_t kSasMaxVoices = 32u;
inline constexpr std::int32_t kEnvelopeMax = 0x7FFF;

enum class EnvelopeStage { Off, Attack, Decay, Sustain, Release };

struct SasVoice {
    std::uint32_t address{};
    std::uint32_t size{};
    bool looping{};
    bool pcm{};
    std::uint32_t pitch{0x1000u};
    std::int32_t left{0x1000};
    std::int32_t right{0x1000};

    bool playing{};
    bool paused{};

    std::uint32_t block{};
    std::uint32_t loop_block{};
    std::int32_t index{28};
    std::uint32_t phase{};
    std::int32_t history1{};
    std::int32_t history2{};
    std::array<std::int16_t, 28> decoded{};
    std::int16_t prev2{};
    std::int16_t previous{};
    std::int16_t current{};
    std::int16_t next{};
    bool source_ended{};
    bool primed{};

    bool have_adsr{};
    std::uint32_t adsr1{};
    std::uint32_t adsr2{};
    EnvelopeStage stage{EnvelopeStage::Off};
    std::int32_t envelope{};
    std::int32_t envelope_counter{};
};

class SasCore {
public:
    void init(std::uint32_t grain, std::uint32_t max_voices, std::uint32_t output_mode);
    void set_grain(std::uint32_t grain);
    [[nodiscard]] std::uint32_t grain() const noexcept { return grain_; }
    void set_output_mode(std::uint32_t output_mode) noexcept { output_mode_ = output_mode; }
    [[nodiscard]] std::uint32_t output_mode() const noexcept { return output_mode_; }

    void set_voice(std::uint32_t voice, std::uint32_t address, std::uint32_t size, bool looping);
    void set_voice_pcm(std::uint32_t voice, std::uint32_t address, std::uint32_t size, std::int32_t loop);
    void set_pitch(std::uint32_t voice, std::uint32_t pitch);
    void set_volume(std::uint32_t voice, std::int32_t left, std::int32_t right);
    void set_simple_adsr(std::uint32_t voice, std::uint32_t adsr1, std::uint32_t adsr2);
    void set_sustain_level(std::uint32_t voice, std::uint32_t sl);
    void set_pause(std::uint32_t mask, bool paused);
    [[nodiscard]] std::uint32_t pause_flag() const noexcept;
    void key_on(std::uint32_t voice);
    void key_off(std::uint32_t voice);
    [[nodiscard]] std::uint32_t end_flag() const noexcept;
    [[nodiscard]] std::int32_t envelope_height(std::uint32_t voice) const noexcept;
    void render(const psprecomp::GuestMemory &memory, std::int16_t *output, std::size_t frames);

private:
    void advance_source(const psprecomp::GuestMemory &memory, SasVoice &voice);
    void decode_block(const psprecomp::GuestMemory &memory, SasVoice &voice);
    void step_envelope(SasVoice &voice);

    std::uint32_t grain_{256u};
    std::uint32_t max_voices_{kSasMaxVoices};
    std::uint32_t output_mode_{};
    std::array<SasVoice, kSasMaxVoices> voices_{};
};

[[nodiscard]] SasCore &sas_core(std::uint32_t handle);
void serialize_sas_state(BinaryWriter &out);
[[nodiscard]] bool deserialize_sas_state(BinaryReader &in);

} // namespace p2_psp::audio
