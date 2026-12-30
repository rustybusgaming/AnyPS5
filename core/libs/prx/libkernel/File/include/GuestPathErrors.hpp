#pragma once

#include "prx/libc/include/FilesystemError.hpp"
#include "prx/libc/include/General.hpp"
#include "prx/libc/include/WindowsVerbatimPath.hpp"
#include "prx/libkernel/File/include/DirectoryDescriptor.hpp"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace GuestPathErrors {

namespace Detail {

inline constexpr int GuestEnoent = 2;
inline constexpr int GuestEagain = 35;
inline constexpr int GuestEdeadlk = 11;
inline constexpr int GuestEloop = 62;
inline constexpr int GuestEnametoolong = 63;
inline constexpr int GuestEnotempty = 66;
inline constexpr int GuestEoverflow = 84;
inline constexpr int GuestEio = 5;
inline constexpr std::size_t GuestNameMax = 255;

}

inline int CopyPath(const char*& path, std::string& copy) {
    if (const int error = CopyGuestPath_nid_no_patch(path, copy)) return error;
    path = copy.c_str();
    return copy.empty() ? Detail::GuestEnoent : 0;
}

inline int GuestError(const std::error_code& error) {
    const auto condition = error.default_error_condition();
    if (condition == std::errc::resource_unavailable_try_again) return Detail::GuestEagain;
    if (condition == std::errc::resource_deadlock_would_occur) return Detail::GuestEdeadlk;
    if (condition == std::errc::too_many_symbolic_link_levels) return Detail::GuestEloop;
    if (condition == std::errc::filename_too_long) return Detail::GuestEnametoolong;
    if (condition == std::errc::directory_not_empty) return Detail::GuestEnotempty;
    if (condition == std::errc::value_too_large) return Detail::GuestEoverflow;
    const int value = condition.value();
    return value > 0 && value <= 34 ? value : Detail::GuestEio;
}

inline std::filesystem::path HostLongPath(const std::filesystem::path& native) {
    std::error_code error;
    auto verbatim = NativeVerbatimPath_nid_no_patch(native, error);
    if (error || !verbatim.native().starts_with(std::filesystem::path(R"(\\?\)").native())) return native;
    return verbatim;
}

inline bool HasNonDirectoryPrefix(const std::filesystem::path& native) {
    std::error_code error;
    for (auto prefix = native.parent_path(); prefix.has_relative_path(); prefix = prefix.parent_path()) {
        const auto link = LinkPrefixState_nid_no_patch(prefix);
        if (link != LinkPrefix_nid_no_patch::Resolves) return link == LinkPrefix_nid_no_patch::BlockedByFile;
        const auto status = std::filesystem::status(prefix, error);
        if (std::filesystem::exists(status)) return !std::filesystem::is_directory(status);
    }
    return false;
}

inline bool HasLongComponent(std::string_view path) {
    for (std::size_t start = 0; start < path.size();) {
        const auto end = std::min(path.find('/', start), path.size());
        if (end - start > Detail::GuestNameMax) {
            if (start == 0) return true;
            std::filesystem::path prefix;
            if (ResolvePathError_nid_no_patch(std::string(path.substr(0, start)).c_str(), prefix)) return false;
            std::error_code error;
            return std::filesystem::is_directory(prefix, error);
        }
        start = end + 1;
    }
    return false;
}

inline int ResolveDirectoryPath(int fd, const char* path, std::filesystem::path& native) {
    int error = 0;
    const char* base = GetDirectoryDescriptorPath_nid_no_patch(fd, &error);
    if (base == nullptr) return error;
    return ResolvePathInDirectory_nid_no_patch(std::filesystem::path(reinterpret_cast<const char8_t*>(base)), path, native);
}

}
