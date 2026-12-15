#pragma once

#include "p2_input.hpp"

#include <cstddef>
#include <cstdint>

namespace p2_psp {

void ctr_host_init_early();
void ctr_host_log(const char *msg);
void ctr_host_log_mem();
void ctr_host_init_audio();
void ctr_host_shutdown();
void ctr_host_wait_exit();
void ctr_host_poll_input(PadSnapshot &snap, bool &quit_requested);
void ctr_host_present_rgba(const std::uint32_t *src_rgba, int src_w, int src_h);
void ctr_host_note_hw_frame();
void ctr_host_queue_audio(std::size_t channel, const std::int16_t *pcm_stereo, std::size_t frames);

} // namespace p2_psp
