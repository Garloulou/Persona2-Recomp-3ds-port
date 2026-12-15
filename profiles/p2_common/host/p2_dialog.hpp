#pragma once

#include <cstdint>

namespace p2_psp {

namespace dialog_status {
inline constexpr std::uint32_t kNone = 0u;
inline constexpr std::uint32_t kInit = 1u;
inline constexpr std::uint32_t kVisible = 2u;
inline constexpr std::uint32_t kQuit = 3u;
inline constexpr std::uint32_t kFinished = 4u;
} // namespace dialog_status

namespace dialog_common {
inline constexpr std::uint32_t kSizeOffset = 0x00u;
inline constexpr std::uint32_t kResultOffset = 0x1Cu;
} // namespace dialog_common

inline constexpr std::uint32_t kErrorUtilityInvalidStatus = 0x80110001u;

class DialogLifecycle {
public:
    [[nodiscard]] bool active() const noexcept { return status_ != dialog_status::kNone; }
    [[nodiscard]] std::uint32_t status() const noexcept { return status_; }
    void set_status(std::uint32_t status) noexcept { status_ = status; }

    void start() noexcept { status_ = dialog_status::kInit; }

    std::uint32_t poll() noexcept {
        const std::uint32_t reported = status_;
        if (status_ == dialog_status::kInit)
            status_ = dialog_status::kVisible;
        else if (status_ == dialog_status::kVisible)
            status_ = dialog_status::kQuit;
        else if (status_ == dialog_status::kFinished)
            status_ = dialog_status::kNone;
        return reported;
    }

    bool shutdown() noexcept {
        const bool quit = status_ == dialog_status::kQuit;
        if (status_ != dialog_status::kNone) status_ = dialog_status::kFinished;
        return quit;
    }

private:
    std::uint32_t status_{dialog_status::kNone};
};

} // namespace p2_psp
