#include "p2_hle.hpp"
#include "p2_binary_io.hpp"
#include "p2_iso.hpp"
#include "p2_sdl_host.hpp"

#include "psprecomp/common.hpp"

#if defined(P2_ANDROID_APP)
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace p2_psp {
namespace {

namespace io_error {
constexpr std::uint32_t kFileNotFound = 0x80010002u;
constexpr std::uint32_t kBadFileDescriptor = 0x80010009u;
constexpr std::uint32_t kDeviceNotFound = 0x80010013u;
constexpr std::uint32_t kInvalidArgument = 0x80010016u;
constexpr std::uint32_t kReadOnly = 0x8001001Eu;
} // namespace io_error

constexpr std::uint32_t kOpenWrite = 0x0002u;
constexpr std::uint32_t kOpenAppend = 0x0100u;
constexpr std::uint32_t kOpenCreate = 0x0200u;
constexpr std::uint32_t kOpenTruncate = 0x0400u;

enum class Device { Disc, MemoryStick, Unknown };

struct OpenFile {
    enum class Kind { Disc, Host, Directory } kind{};
    std::string path;
    std::filesystem::path host_fs_path;
    std::uint32_t open_flags{};
    std::uint64_t disc_offset{};
    std::uint64_t size{};
    std::uint64_t position{};
    std::uint64_t async_result{};
    std::unique_ptr<std::fstream> host;
};

struct IoState {
    std::unique_ptr<IsoImage> disc;
    std::filesystem::path game_dir;
    std::filesystem::path memory_stick;
    std::filesystem::path opening_movie;
    std::uint64_t opening_movie_size{};
    std::optional<IsoImage::Entry> original_opening;
    std::map<std::uint32_t, OpenFile> files;
    std::uint32_t next_fd{3u};
};

IoState &io() {
    static IoState state;
    return state;
}

struct SplitPath {
    Device device{Device::Unknown};
    std::string path;
};

SplitPath split_path(const std::string &full) {
    SplitPath result;
    const auto colon = full.find(':');
    std::string device = colon == std::string::npos ? "disc0" : full.substr(0, colon);
    std::transform(device.begin(), device.end(), device.begin(), [](unsigned char c) { return std::tolower(c); });
    if (device == "disc0" || device == "umd0" || device == "umd1" || device == "isofs0")
        result.device = Device::Disc;
    else if (device == "ms0" || device == "fatms0")
        result.device = Device::MemoryStick;

    std::string rest = colon == std::string::npos ? full : full.substr(colon + 1u);
    std::replace(rest.begin(), rest.end(), '\\', '/');
    std::vector<std::string> parts;
    std::size_t start = 0u;
    while (start <= rest.size()) {
        const auto end = rest.find('/', start);
        std::string part = rest.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        if (end == std::string::npos) break;
        start = end + 1u;
    }
    for (std::size_t i = 0; i < parts.size(); ++i) result.path += (i == 0 ? "" : "/") + parts[i];
    return result;
}

std::optional<std::pair<std::uint64_t, std::uint64_t>> parse_lbn_path(const std::string &path) {
    std::string lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    const auto lbn = lower.find("sce_lbn");
    const auto size = lower.find("_size");
    if (lbn != 0u || size == std::string::npos) return std::nullopt;
    const auto parse = [](const std::string &text) -> std::optional<std::uint64_t> {
        std::string digits = text;
        int base = 10;
        if (digits.starts_with("0x")) {
            digits = digits.substr(2);
            base = 16;
        }
        std::uint64_t value{};
        const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), value, base);
        if (ec != std::errc{} || ptr != digits.data() + digits.size()) return std::nullopt;
        return value;
    };
    const auto lba = parse(lower.substr(7, size - 7));
    const auto length = parse(lower.substr(size + 5));
    if (!lba || !length) return std::nullopt;
    return std::make_pair(*lba, *length);
}

std::filesystem::path host_path(const std::string &path) {
    return io().memory_stick / path;
}

bool trace_io() {
    static const bool enabled = std::getenv("P2_TRACE_IO") != nullptr;
    return enabled;
}

bool is_opening_movie(const std::string &path) {
    constexpr std::string_view opening = "psp_game/usrdir/pack/movie/f0141.pmf";
    return path.size() == opening.size() && std::equal(path.begin(), path.end(), opening.begin(),
        [](unsigned char a, char b) { return std::tolower(a) == b; });
}

std::int64_t open_file(const std::string &full_path, std::uint32_t flags) {
    const SplitPath split = split_path(full_path);
    OpenFile file;
    file.path = full_path;
    file.open_flags = flags;
    if (split.device == Device::Disc) {
        if ((flags & kOpenWrite) != 0u) return static_cast<std::int32_t>(io_error::kReadOnly);
        const auto lbn = parse_lbn_path(split.path);
        const auto &original = io().original_opening;
        const bool opening = !io().opening_movie.empty() && (is_opening_movie(split.path) ||
            (lbn && original && lbn->first == original->lba &&
                (lbn->second == original->size || lbn->second == io().opening_movie_size)));
        if (opening) {
            file.host = std::make_unique<std::fstream>(io().opening_movie, std::ios::binary | std::ios::in);
            if (*file.host) {
                file.host_fs_path = io().opening_movie;
                file.size = io().opening_movie_size;
                file.kind = OpenFile::Kind::Host;
                if (trace_io()) std::cout << "[io] Using the optional HD opening\n";
            }
        }
        if (file.kind != OpenFile::Kind::Host && io().disc) {
            if (lbn) {
                file.kind = OpenFile::Kind::Disc;
                file.disc_offset = lbn->first * IsoImage::kSectorSize;
                file.size = lbn->second;
            } else if (split.path.empty()) {
                file.kind = OpenFile::Kind::Disc;
                file.size = io().disc->size_bytes();
            } else if (const auto entry = io().disc->find(split.path)) {
                file.kind = entry->directory ? OpenFile::Kind::Directory : OpenFile::Kind::Disc;
                file.disc_offset = static_cast<std::uint64_t>(entry->lba) * IsoImage::kSectorSize;
                file.size = entry->size;
            } else {
                return static_cast<std::int32_t>(io_error::kFileNotFound);
            }
        } else if (file.kind != OpenFile::Kind::Host) {
            const auto extracted = io().game_dir / split.path;
            std::error_code ec;
            if (!std::filesystem::exists(extracted, ec)) return static_cast<std::int32_t>(io_error::kFileNotFound);
            if (std::filesystem::is_directory(extracted, ec)) {
                file.kind = OpenFile::Kind::Directory;
            } else {
                file.kind = OpenFile::Kind::Host;
                file.host_fs_path = extracted;
                file.host = std::make_unique<std::fstream>(extracted, std::ios::binary | std::ios::in);
                if (!*file.host) return static_cast<std::int32_t>(io_error::kFileNotFound);
                file.size = std::filesystem::file_size(extracted, ec);
            }
        }
    } else if (split.device == Device::MemoryStick) {
        const auto path = host_path(split.path);
        std::error_code ec;
        const bool exists = std::filesystem::exists(path, ec);
        if (!exists && (flags & kOpenCreate) == 0u) return static_cast<std::int32_t>(io_error::kFileNotFound);
        std::ios::openmode mode = std::ios::binary | std::ios::in;
        if ((flags & kOpenWrite) != 0u) {
            std::filesystem::create_directories(path.parent_path(), ec);
            mode |= std::ios::out;
            if (!exists || (flags & kOpenTruncate) != 0u) mode |= std::ios::trunc;
            if ((flags & kOpenAppend) != 0u) mode |= std::ios::app;
        }
        file.kind = OpenFile::Kind::Host;
        file.host_fs_path = path;
        file.host = std::make_unique<std::fstream>(path, mode);
        if (!*file.host) return static_cast<std::int32_t>(io_error::kFileNotFound);
        file.size = std::filesystem::exists(path, ec) ? std::filesystem::file_size(path, ec) : 0u;
    } else {
        return static_cast<std::int32_t>(io_error::kDeviceNotFound);
    }
    const std::uint32_t fd = io().next_fd++;
    io().files.emplace(fd, std::move(file));
    return fd;
}

void write_date_time(psprecomp::GuestMemory &memory, std::uint32_t address, std::time_t time) {
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &time);
#else
    localtime_r(&time, &tm);
#endif
    memory.store16(address, static_cast<std::uint16_t>(tm.tm_year + 1900));
    memory.store16(address + 2u, static_cast<std::uint16_t>(tm.tm_mon + 1));
    memory.store16(address + 4u, static_cast<std::uint16_t>(tm.tm_mday));
    memory.store16(address + 6u, static_cast<std::uint16_t>(tm.tm_hour));
    memory.store16(address + 8u, static_cast<std::uint16_t>(tm.tm_min));
    memory.store16(address + 10u, static_cast<std::uint16_t>(tm.tm_sec));
    memory.store32(address + 12u, 0u);
}

void write_stat(
    psprecomp::GuestMemory &memory, std::uint32_t address, bool directory, std::uint64_t size, std::uint32_t lba) {
    for (std::uint32_t i = 0; i < 88u; ++i) memory.store8(address + i, 0u);
    memory.store32(address, (directory ? 0x1000u : 0x2000u) | 0x1FFu);
    memory.store32(address + 4u, (directory ? 0x10u : 0x20u) | 0x7u);
    store64(memory, address + 8u, size);
    const std::time_t now = std::time(nullptr);
    write_date_time(memory, address + 16u, now);
    write_date_time(memory, address + 32u, now);
    write_date_time(memory, address + 48u, now);
    memory.store32(address + 64u, lba);
}

} // namespace

std::size_t read_open_file(std::uint32_t fd, std::uint64_t offset, std::uint8_t *output, std::size_t size) {
    const auto found = io().files.find(fd);
    if (found == io().files.end()) return 0u;
    OpenFile &file = found->second;
    const std::span<std::uint8_t> out(output, size);
    if (file.kind == OpenFile::Kind::Disc) {
        if (!io().disc || offset >= file.size) return 0u;
        return io().disc->read(file.disc_offset + offset, out.first(std::min<std::uint64_t>(size, file.size - offset)));
    }
    if (file.kind == OpenFile::Kind::Host) {
        file.host->clear();
        file.host->seekg(static_cast<std::streamoff>(offset));
        file.host->read(reinterpret_cast<char *>(output), static_cast<std::streamsize>(size));
        const auto count = static_cast<std::size_t>(file.host->gcount());
        file.host->clear();
        return count;
    }
    return 0u;
}

void register_io(HleRegistrar &hle, const std::filesystem::path &game_dir, const std::filesystem::path &disc_image,
    const std::filesystem::path &memory_stick) {
    io().files.clear();
    io().next_fd = 3u;
    io().game_dir = game_dir;
    io().opening_movie.clear();
    io().opening_movie_size = 0u;
    io().original_opening.reset();
    io().memory_stick = memory_stick;
    if (!disc_image.empty() && std::filesystem::exists(disc_image)) {
        io().disc = std::make_unique<IsoImage>(disc_image);
        const auto opening = game_dir / "mods" / "420385" / "F0141.pmf";
        std::error_code ec;
        const auto size = std::filesystem::file_size(opening, ec);
        if (!ec && size != 0u) {
            io().original_opening = io().disc->find("PSP_GAME/USRDIR/pack/movie/F0141.pmf");
            if (io().original_opening) {
                io().opening_movie = opening;
                io().opening_movie_size = size;
#if defined(P2_ANDROID_APP)
                SDL_Log("Persona 2: HD opening replacement found");
#endif
            }
        }
    } else {
        io().disc.reset();
    }

    hle.add("IoFileMgrForUser", "sceIoOpen", [](Runtime &rt, AllegrexContext &ctx) {
        const std::string path = read_cstring(rt.memory(), arg(ctx, 0), 256u);
        const std::int64_t fd = open_file(path, arg(ctx, 1));
        if (trace_io() || fd < 0)
            std::cerr << "[io] open " << path << " flags=" << psprecomp::hex32(arg(ctx, 1)) << " -> "
                      << psprecomp::hex32(static_cast<std::uint32_t>(fd)) << "\n";
        kernel().finish(ctx, static_cast<std::uint32_t>(fd));
    });
    hle.add("IoFileMgrForUser", "sceIoClose", [](Runtime &, AllegrexContext &ctx) {
        const std::uint32_t fd = arg(ctx, 0);
        const std::uint32_t res = io().files.erase(fd) != 0u ? 0u : io_error::kBadFileDescriptor;
        if (trace_io()) std::cerr << "[io] close fd=" << fd << " -> " << psprecomp::hex32(res) << "\n";
        kernel().finish(ctx, res);
    });
    const auto do_read = [](Runtime &rt, std::uint32_t fd, std::uint32_t address, std::uint32_t requested) -> std::int64_t {
        auto found = io().files.find(fd);
        if (found == io().files.end() || found->second.kind == OpenFile::Kind::Directory) {
            return static_cast<std::int32_t>(io_error::kBadFileDescriptor);
        }
        OpenFile &file = found->second;
        std::size_t actual_read = 0u;
        if (file.kind == OpenFile::Kind::Disc) {
            const std::uint64_t available = file.position < file.size ? file.size - file.position : 0u;
            requested = static_cast<std::uint32_t>(std::min<std::uint64_t>(requested, available));
            if (std::uint8_t *direct = rt.memory().raw_pointer(address, requested)) {
                actual_read = io().disc->read(file.disc_offset + file.position, std::span<std::uint8_t>(direct, requested));
            } else {
                std::vector<std::uint8_t> buffer(requested);
                actual_read = io().disc->read(file.disc_offset + file.position, buffer);
                if (actual_read > 0u) {
                    rt.memory().copy_in(address, std::span<const std::uint8_t>(buffer.data(), actual_read));
                }
            }
        } else {
            if (std::uint8_t *direct = rt.memory().raw_pointer(address, requested)) {
                file.host->clear();
                file.host->seekg(static_cast<std::streamoff>(file.position));
                file.host->read(reinterpret_cast<char *>(direct), requested);
                actual_read = static_cast<std::size_t>(file.host->gcount());
            } else {
                std::vector<std::uint8_t> buffer(requested);
                file.host->clear();
                file.host->seekg(static_cast<std::streamoff>(file.position));
                file.host->read(reinterpret_cast<char *>(buffer.data()), requested);
                actual_read = static_cast<std::size_t>(file.host->gcount());
                if (actual_read > 0u) {
                    rt.memory().copy_in(address, std::span<const std::uint8_t>(buffer.data(), actual_read));
                }
            }
        }
        if (trace_io())
            std::cerr << "[io] read fd=" << fd << " " << file.path << " offset=" << file.position
                      << " size=" << actual_read << " -> " << psprecomp::hex32(address) << "\n";
        file.position += actual_read;
        file.async_result = actual_read;
        return static_cast<std::int64_t>(actual_read);
    };
    hle.add("IoFileMgrForUser", "sceIoRead", [do_read](Runtime &rt, AllegrexContext &ctx) {
        kernel().finish(ctx, static_cast<std::uint32_t>(do_read(rt, arg(ctx, 0), arg(ctx, 1), arg(ctx, 2))));
    });
    hle.bind("IoFileMgrForUser", 0x89AA9906u, "sceIoOpenAsync", [](Runtime &rt, AllegrexContext &ctx) {
        const std::string path = read_cstring(rt.memory(), arg(ctx, 0), 256u);
        const std::int64_t fd = open_file(path, arg(ctx, 1));
        if (fd >= 0) io().files[static_cast<std::uint32_t>(fd)].async_result = static_cast<std::uint64_t>(fd);
        if (trace_io() || fd < 0)
            std::cerr << "[io] openAsync " << path << " flags=" << psprecomp::hex32(arg(ctx, 1)) << " -> "
                      << psprecomp::hex32(static_cast<std::uint32_t>(fd)) << "\n";
        kernel().finish(ctx, static_cast<std::uint32_t>(fd));
    });
    hle.bind("IoFileMgrForUser", 0xA0B5A7C2u, "sceIoReadAsync", [do_read](Runtime &rt, AllegrexContext &ctx) {
        const std::int64_t res = do_read(rt, arg(ctx, 0), arg(ctx, 1), arg(ctx, 2));
        kernel().finish(ctx, res < 0 ? static_cast<std::uint32_t>(res) : 0u);
    });
    const auto poll_async = [](Runtime &rt, AllegrexContext &ctx, bool cb) {
        if (cb) (void)kernel().deliver_callbacks();
        auto found = io().files.find(arg(ctx, 0));
        if (found == io().files.end()) {
            kernel().finish(ctx, io_error::kBadFileDescriptor);
            return;
        }
        if (arg(ctx, 1) != 0u) store64(rt.memory(), arg(ctx, 1), found->second.async_result);
        kernel().finish(ctx, 0u);
    };
    hle.bind("IoFileMgrForUser", 0x3251EA56u, "sceIoPollAsync",
        [poll_async](Runtime &rt, AllegrexContext &ctx) { poll_async(rt, ctx, false); });
    hle.bind("IoFileMgrForUser", 0x35DBD746u, "sceIoWaitAsyncCB",
        [poll_async](Runtime &rt, AllegrexContext &ctx) { poll_async(rt, ctx, true); });
    hle.bind("IoFileMgrForUser", 0x63632449u, "sceIoIoctl", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, 0u);
    });
    hle.add("IoFileMgrForUser", "sceIoWrite", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t fd = arg(ctx, 0);
        const std::uint32_t address = arg(ctx, 1);
        const std::uint32_t size = arg(ctx, 2);
        if (fd == 1u || fd == 2u) {
            std::string text(size, '\0');
            for (std::uint32_t i = 0; i < size; ++i) text[i] = static_cast<char>(rt.memory().load8(address + i));
            std::cerr << "[guest] " << text;
            kernel().finish(ctx, size);
            return;
        }
        auto found = io().files.find(fd);
        if (found == io().files.end() || found->second.kind != OpenFile::Kind::Host) {
            kernel().finish(ctx, io_error::kBadFileDescriptor);
            return;
        }
        std::vector<char> data(size);
        for (std::uint32_t i = 0; i < size; ++i) data[i] = static_cast<char>(rt.memory().load8(address + i));
        OpenFile &file = found->second;
        file.host->clear();
        file.host->seekp(static_cast<std::streamoff>(file.position));
        file.host->write(data.data(), size);
        file.host->flush();
        file.position += size;
        file.size = std::max(file.size, file.position);
        kernel().finish(ctx, size);
    });
    const auto do_lseek = [](std::uint32_t fd, std::int64_t offset, std::uint32_t whence) -> std::int64_t {
        auto found = io().files.find(fd);
        if (found == io().files.end()) {
            return static_cast<std::int64_t>(static_cast<std::int32_t>(io_error::kBadFileDescriptor));
        }
        OpenFile &file = found->second;
        std::int64_t base = 0;
        switch (whence) {
        case 0u:
            base = 0;
            break;
        case 1u:
            base = static_cast<std::int64_t>(file.position);
            break;
        case 2u:
            base = static_cast<std::int64_t>(file.size);
            break;
        default:
            return static_cast<std::int64_t>(static_cast<std::int32_t>(io_error::kInvalidArgument));
        }
        const std::int64_t target = base + offset;
        if (target < 0) {
            return static_cast<std::int64_t>(static_cast<std::int32_t>(io_error::kInvalidArgument));
        }
        file.position = static_cast<std::uint64_t>(target);
        file.async_result = file.position;
        if (trace_io())
            std::cerr << "[io] lseek fd=" << fd << " " << file.path << " -> " << file.position << "\n";
        return static_cast<std::int64_t>(file.position);
    };
    hle.add("IoFileMgrForUser", "sceIoLseek", [do_lseek](Runtime &, AllegrexContext &ctx) {
        kernel().finish64(ctx, static_cast<std::uint64_t>(do_lseek(arg(ctx, 0), static_cast<std::int64_t>(arg64(ctx, 2)), arg(ctx, 4))));
    });
    hle.bind("IoFileMgrForUser", 0x71B19E77u, "sceIoLseekAsync", [do_lseek](Runtime &, AllegrexContext &ctx) {
        const std::int64_t res = do_lseek(arg(ctx, 0), static_cast<std::int64_t>(arg64(ctx, 2)), arg(ctx, 4));
        kernel().finish(ctx, res < 0 ? static_cast<std::uint32_t>(static_cast<std::int32_t>(res)) : 0u);
    });
    hle.add("IoFileMgrForUser", "sceIoGetstat", [](Runtime &rt, AllegrexContext &ctx) {
        const std::string path = read_cstring(rt.memory(), arg(ctx, 0), 256u);
        const SplitPath split = split_path(path);
        std::uint32_t result = io_error::kFileNotFound;
        if (split.device == Device::Disc && io().disc) {
            if (const auto entry = io().disc->find(split.path)) {
                const auto size = !io().opening_movie.empty() && is_opening_movie(split.path)
                    ? io().opening_movie_size : entry->size;
                write_stat(rt.memory(), arg(ctx, 1), entry->directory, size, entry->lba);
                result = 0u;
            }
        } else if (split.device == Device::Disc) {
            std::error_code ec;
            const auto host = io().game_dir / split.path;
            if (std::filesystem::exists(host, ec)) {
                const bool directory = std::filesystem::is_directory(host, ec);
                write_stat(
                    rt.memory(), arg(ctx, 1), directory, directory ? 0u : std::filesystem::file_size(host, ec), 0u);
                result = 0u;
            }
        } else if (split.device == Device::MemoryStick) {
            std::error_code ec;
            const auto host = host_path(split.path);
            if (std::filesystem::exists(host, ec)) {
                const bool directory = std::filesystem::is_directory(host, ec);
                write_stat(
                    rt.memory(), arg(ctx, 1), directory, directory ? 0u : std::filesystem::file_size(host, ec), 0u);
                result = 0u;
            }
        }
        if (trace_io() || result != 0u)
            std::cerr << "[io] getstat " << path << " -> " << psprecomp::hex32(result) << "\n";
        kernel().finish(ctx, result);
    });
    hle.add("IoFileMgrForUser", "sceIoDopen", [](Runtime &rt, AllegrexContext &ctx) {
        const std::string path = read_cstring(rt.memory(), arg(ctx, 0), 256u);
        const SplitPath split = split_path(path);
        bool exists = false;
        if (split.device == Device::Disc && io().disc) {
            const auto entry = io().disc->find(split.path);
            exists = split.path.empty() || (entry && entry->directory);
        } else if (split.device == Device::Disc) {
            std::error_code ec;
            exists = std::filesystem::is_directory(io().game_dir / split.path, ec);
        } else if (split.device == Device::MemoryStick) {
            std::error_code ec;
            exists = std::filesystem::is_directory(host_path(split.path), ec);
        }
        if (!exists) {
            std::cerr << "[io] dopen " << path << " -> not found\n";
            kernel().finish(ctx, io_error::kFileNotFound);
            return;
        }
        OpenFile file;
        file.kind = OpenFile::Kind::Directory;
        file.path = path;
        const std::uint32_t fd = io().next_fd++;
        io().files.emplace(fd, std::move(file));
        kernel().finish(ctx, fd);
    });
    hle.add("IoFileMgrForUser", "sceIoDclose", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, io().files.erase(arg(ctx, 0)) != 0u ? 0u : io_error::kBadFileDescriptor);
    });
    hle.add("IoFileMgrForUser", "sceIoRename", [](Runtime &rt, AllegrexContext &ctx) {
        const SplitPath from = split_path(read_cstring(rt.memory(), arg(ctx, 0), 256u));
        const SplitPath to = split_path(read_cstring(rt.memory(), arg(ctx, 1), 256u));
        if (from.device != Device::MemoryStick || to.device != Device::MemoryStick) {
            kernel().finish(ctx, io_error::kReadOnly);
            return;
        }
        std::error_code ec;
        std::filesystem::rename(host_path(from.path), host_path(to.path), ec);
        kernel().finish(ctx, ec ? io_error::kFileNotFound : 0u);
    });
    hle.add("IoFileMgrForUser", "sceIoDevctl", [](Runtime &rt, AllegrexContext &ctx) {
        const std::string device = read_cstring(rt.memory(), arg(ctx, 0), 64u);
        const std::uint32_t command = arg(ctx, 1);
        const std::uint32_t input = arg(ctx, 2);
        const std::uint32_t output = arg(ctx, 4);
        const std::uint32_t output_length = arg(ctx, 5);
        auto &memory = rt.memory();
        switch (command) {
        case 0x02015804u:
        case 0x02415821u: {
            const std::uint32_t callback = input != 0u ? memory.load32(input) : 0u;
            if (callback != 0u) kernel().notify_callback(static_cast<SceUID>(callback), 1u);
            break;
        }
        case 0x02015805u:
        case 0x02415822u:
            break;
        case 0x02025801u:
        case 0x02025806u:
            if (output != 0u && output_length >= 4u) memory.store32(output, command == 0x02025801u ? 4u : 1u);
            break;
        case 0x02425823u:
            if (output != 0u && output_length >= 4u) memory.store32(output, 1u);
            break;
        case 0x02425818u: {
            const std::uint32_t info = input != 0u ? memory.load32(input) : 0u;
            if (info != 0u) {
                constexpr std::uint32_t kSectorSize = 0x200u;
                constexpr std::uint32_t kSectorsPerCluster = 0x20u;
                constexpr std::uint32_t kFreeClusters = 0x100000u / 0x10u;
                memory.store32(info, kFreeClusters * 2u);
                memory.store32(info + 4u, kFreeClusters);
                memory.store32(info + 8u, kFreeClusters);
                memory.store32(info + 12u, kSectorSize);
                memory.store32(info + 16u, kSectorsPerCluster);
            }
            break;
        }
        default:
            log_once("devctl:" + device + psprecomp::hex32(command),
                "[io] devctl " + device + " cmd=" + psprecomp::hex32(command) + " (unhandled, returning 0)");
            break;
        }
        kernel().finish(ctx, 0u);
    });

    hle.add("sceUmdUser", "sceUmdCheckMedium", [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 1u); });
    hle.add("sceUmdUser", "sceUmdActivate", [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); });
    hle.add("sceUmdUser", "sceUmdGetDriveStat", [](Runtime &, AllegrexContext &ctx) {
        constexpr std::uint32_t kPresent = 0x02u;
        constexpr std::uint32_t kReady = 0x10u;
        constexpr std::uint32_t kReadable = 0x20u;
        kernel().finish(ctx, (io().disc || std::filesystem::exists(io().game_dir / "PSP_GAME")) ? (kPresent | kReady | kReadable) : 0x01u);
    });
    hle.add("sceUmdUser", "sceUmdWaitDriveStat", [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); });
    hle.bind("sceUmdUser", 0x4A9E5E29u, "sceUmdWaitDriveStatCB", [](Runtime &, AllegrexContext &ctx) {
        (void)kernel().deliver_callbacks();
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceUmdUser", 0x6AF9B50Au, "sceUmdCancelWaitDriveStat",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); });
    hle.try_add("sceUmdUser", "sceUmdRegisterUMDCallBack", [](Runtime &, AllegrexContext &ctx) {
        constexpr std::uint32_t kPresent = 0x02u;
        constexpr std::uint32_t kReady = 0x10u;
        constexpr std::uint32_t kReadable = 0x20u;
        kernel().notify_callback(static_cast<SceUID>(arg(ctx, 0)), kPresent | kReady | kReadable);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("sceUmdUser", "sceUmdUnRegisterUMDCallBack",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); });
}

void serialize_io_state(BinaryWriter &out) {
    out.write_pod(io().next_fd);
    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(io().files.size()));
    for (const auto &[fd, f] : io().files) {
        out.write_pod(fd);
        out.write_pod(f.kind);
        out.write_string(f.path);
        out.write_string(f.host_fs_path.generic_string());
        out.write_pod(f.open_flags);
        out.write_pod(f.disc_offset);
        out.write_pod(f.size);
        out.write_pod(f.position);
        out.write_pod(f.async_result);
    }
}

bool deserialize_io_state(BinaryReader &in) {
    std::uint32_t next_fd = 3u;
    std::uint32_t count = 0u;
    if (!in.read_pod(next_fd) || !in.read_pod(count) || count > 4096u) return false;
    std::map<std::uint32_t, OpenFile> restored;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t fd = 0u;
        OpenFile f{};
        std::string fs_path_str;
        if (!in.read_pod(fd) || !in.read_pod(f.kind) || !in.read_string(f.path) ||
            !in.read_string(fs_path_str) || !in.read_pod(f.open_flags) || !in.read_pod(f.disc_offset) ||
            !in.read_pod(f.size) || !in.read_pod(f.position) || !in.read_pod(f.async_result)) {
            return false;
        }
        if (f.kind == OpenFile::Kind::Host && !fs_path_str.empty()) {
            f.host_fs_path = std::filesystem::path(fs_path_str);
            std::ios::openmode mode = std::ios::binary | std::ios::in;
            if ((f.open_flags & kOpenWrite) != 0u) mode |= std::ios::out;
            f.host = std::make_unique<std::fstream>(f.host_fs_path, mode);
            if (*f.host && f.position <= f.size) {
                f.host->seekg(static_cast<std::streamoff>(f.position));
            }
        }
        restored.emplace(fd, std::move(f));
    }
    io().next_fd = next_fd;
    io().files = std::move(restored);
    return true;
}

} // namespace p2_psp
