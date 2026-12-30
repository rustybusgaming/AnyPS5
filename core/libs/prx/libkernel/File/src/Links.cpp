#include "prx/libkernel/include/LibKernelSysProviders.hpp"
#include "prx/libkernel/File/include/GuestPathErrors.hpp"
#include "prx/libc/include/GuestFileName.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "prx/libkernel/File/include/WindowsSymbolicLink.hpp"
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

using GuestPathErrors::CopyPath;
using GuestPathErrors::GuestError;
using GuestPathErrors::HasLongComponent;
using GuestPathErrors::HasNonDirectoryPrefix;
using GuestPathErrors::HostLongPath;
using GuestPathErrors::ResolveDirectoryPath;

constexpr int GuestEnoent = 2;
constexpr int GuestEloop = 62;
constexpr int GuestEnametoolong = 63;
constexpr std::size_t GuestPathMax = 1024;
constexpr int GuestEperm = 1;
constexpr int GuestEexist = 17;
constexpr int GuestEinval = 22;
constexpr int GuestEnotdir = 20;
constexpr int GuestExdev = 18;
constexpr int GuestEfault = 14;
constexpr int GuestAtFdcwd = -100;
constexpr int GuestAtSymlinkFollow = 0x0400;

std::int64_t Fail(int error) {
    *__error_nid_no_patch() = error;
    return -1;
}

std::int64_t CopyLinkTarget(const std::string& target, char* buffer, std::size_t size) {
    const auto count = std::min(size, target.size());
    if (count != 0 && (buffer == nullptr || !GuestCopyOut_nid_no_patch(buffer, target.data(), count))) return Fail(GuestEfault);
    return static_cast<std::int64_t>(count);
}

bool IsSymbolicLink(const std::filesystem::path& native) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(native.wstring().c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    std::error_code error;
    return std::filesystem::is_symlink(std::filesystem::symlink_status(native, error));
#endif
}

bool ReadSymbolicLinkTarget(const std::filesystem::path& native, std::filesystem::path& target) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(native.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) return false;
    std::string text;
    if (!File::WindowsSymbolicLink::Read(native, text, "link")) return false;
    target = std::filesystem::path(reinterpret_cast<const char8_t*>(text.c_str()));
    return true;
#else
    std::error_code error;
    if (!std::filesystem::is_symlink(std::filesystem::symlink_status(native, error))) return false;
    target = std::filesystem::read_symlink(native, error);
    if (error) throw std::system_error(error, "link: read_symlink");
    return true;
#endif
}

int SymbolicLinkLimitError(const std::filesystem::path& native, bool followLast, std::filesystem::path* resolved = nullptr) {
    constexpr int MaxSymbolicLinks = 32;
    std::vector<std::filesystem::path> pending;
    const auto push = [&pending](const std::filesystem::path& path) {
        const std::vector<std::filesystem::path> parts(path.begin(), path.end());
        pending.insert(pending.end(), parts.rbegin(), parts.rend());
    };
    push(native.relative_path());
    std::filesystem::path current = native.root_path();
    int links = 0;
    while (!pending.empty()) {
        const auto part = pending.back();
        pending.pop_back();
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            std::error_code error;
            if (!std::filesystem::is_directory(current, error)) return 0;
            current = current.parent_path();
            continue;
        }
        const auto next = current / part;
        std::filesystem::path target;
        if ((followLast || !pending.empty()) && ReadSymbolicLinkTarget(next, target)) {
            if (++links > MaxSymbolicLinks) return GuestEloop;
            if (target.has_root_path()) current = target.root_path();
            push(target.relative_path());
            continue;
        }
        current = next;
    }
    if (resolved != nullptr) {
        const bool trailingSeparator = !native.has_filename();
        *resolved = current;
        if (trailingSeparator) *resolved /= "";
    }
    return 0;
}

std::int64_t ReadNativeLink(const std::filesystem::path& requested, char* buffer, std::size_t size) {
    auto resolved = requested;
    if (const int error = SymbolicLinkLimitError(requested, false, &resolved)) return Fail(error);
    const auto native = HostLongPath(requested);
    resolved = HostLongPath(resolved);
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(resolved.wstring().c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        std::string target;
        if (!File::WindowsSymbolicLink::Read(resolved, target, "readlink") && !File::WindowsSymbolicLink::ReadJunction(resolved, target, "readlink"))
            return Fail(GuestEinval);
        return CopyLinkTarget(GuestFileName::FromHost(target), buffer, size);
    }
#endif
    std::error_code error;
    const auto status = std::filesystem::symlink_status(resolved, error);
    if (error)
        return Fail(error == std::errc::no_such_file_or_directory && HasNonDirectoryPrefix(native) ? GuestEnotdir : GuestError(error));
    if (status.type() == std::filesystem::file_type::not_found)
        return Fail(HasNonDirectoryPrefix(native) ? GuestEnotdir : GuestEnoent);
    if (!std::filesystem::is_symlink(status)) return Fail(GuestEinval);
    const auto target = std::filesystem::read_symlink(resolved, error).generic_string();
    if (error) return Fail(GuestError(error));
    return CopyLinkTarget(target, buffer, size);
}

bool HostFollowsGuestTarget(const char* created, const char* target, const std::filesystem::path& native) {
    auto directory = native.parent_path();
    for (const auto& part : std::filesystem::path(GuestFileName::ToHost(target))) {
        if (part.empty() || part == ".") continue;
        if (part != "..") {
            directory /= part;
            continue;
        }
        std::error_code error;
        if (!std::filesystem::is_directory(directory, error) || IsSymbolicLink(directory)) return false;
        directory = directory.parent_path();
    }
    const std::string_view link(created);
    const auto separator = link.find_last_of("/\\");
    std::string guest = separator == std::string_view::npos ? std::string(".") : std::string(link.substr(0, separator == 0 ? 1 : separator));
    guest += '/';
    guest += target;
    std::filesystem::path resolved;
    if (ResolvePathError_nid_no_patch(guest.c_str(), resolved)) return false;
    const auto trimmed = [](std::filesystem::path path) {
        path = path.lexically_normal();
        if (!path.has_filename() && path.has_relative_path()) path = path.parent_path();
        return path;
    };
    return trimmed(resolved) == trimmed(directory);
}

#ifdef _WIN32
int FollowLinkPath(const std::filesystem::path& source, std::filesystem::path& target) {
    target = source;
    const DWORD attributes = GetFileAttributesW(source.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) return 0;
    const HANDLE handle = CreateFileW(source.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return GuestEnoent;
        if (code == ERROR_CANT_RESOLVE_FILENAME) return GuestEloop;
        throw std::system_error(static_cast<int>(code), std::system_category(), "link: CreateFileW");
    }
    std::wstring name(MAX_PATH, L'\0');
    DWORD length = GetFinalPathNameByHandleW(handle, name.data(), static_cast<DWORD>(name.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (length >= name.size()) {
        name.resize(length);
        length = GetFinalPathNameByHandleW(handle, name.data(), static_cast<DWORD>(name.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    }
    const DWORD code = GetLastError();
    CloseHandle(handle);
    if (length == 0 || length >= name.size())
        throw std::system_error(static_cast<int>(code), std::system_category(), "link: GetFinalPathNameByHandleW");
    name.resize(length);
    target = std::filesystem::path(name);
    return 0;
}
#endif

int LinkSourceError(const std::filesystem::path& source) {
    std::error_code error;
    const auto status = std::filesystem::status(source, error);
    if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory) return GuestError(error);
    if (!std::filesystem::exists(status)) {
#ifdef _WIN32
        std::filesystem::path target;
        if (const int followError = FollowLinkPath(source, target)) return followError;
#endif
        return HasNonDirectoryPrefix(source) ? GuestEnotdir : GuestEnoent;
    }
    return std::filesystem::is_directory(status) ? GuestEperm : 0;
}

int LinkDestinationError(const std::filesystem::path& destination) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(destination, error);
    if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory) return GuestError(error);
    if (std::filesystem::exists(status)) return GuestEexist;
    error.clear();
    const bool parentIsDirectory = std::filesystem::is_directory(destination.parent_path(), error);
    if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory) return GuestError(error);
    if (!parentIsDirectory) return HasNonDirectoryPrefix(destination) ? GuestEnotdir : GuestEnoent;
    return 0;
}

int LinkNative(const std::filesystem::path& source, const std::filesystem::path& destination) {
    if (const int destinationError = LinkDestinationError(destination)) return static_cast<int>(Fail(destinationError));
    std::error_code error;
#ifdef _WIN32
    std::filesystem::path target;
    if (const int followError = FollowLinkPath(source, target)) return static_cast<int>(Fail(followError));
    if (std::filesystem::is_directory(target, error)) return static_cast<int>(Fail(GuestEperm));
#else
    const auto target = std::filesystem::is_symlink(source, error) ? std::filesystem::canonical(source, error) : source;
#endif
    if (!error) std::filesystem::create_hard_link(target, destination, error);
    if (error == std::errc::cross_device_link) return static_cast<int>(Fail(GuestExdev));
    if (error) return static_cast<int>(Fail(GuestError(error)));
    RecordWrittenPath_nid_no_patch(destination);
    return 0;
}

int LinkSymbolicLinkItself(const std::filesystem::path& source, const std::filesystem::path& destination) {
    if (const int error = LinkDestinationError(destination)) return static_cast<int>(Fail(error));
#ifdef _WIN32
    if ((GetFileAttributesW(source.c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0)
        NotImplemented_nid_no_patch("linkat: a hard link to a directory symbolic link itself on Windows");
    if (!CreateHardLinkW(destination.c_str(), source.c_str(), nullptr)) {
        const DWORD error = GetLastError();
        if (error == ERROR_NOT_SAME_DEVICE) return static_cast<int>(Fail(GuestExdev));
        return static_cast<int>(Fail(GuestError({static_cast<int>(error), std::system_category()})));
    }
#else
    if (::linkat(AT_FDCWD, source.c_str(), AT_FDCWD, destination.c_str(), 0) != 0) {
        if (errno == EXDEV) return static_cast<int>(Fail(GuestExdev));
        return static_cast<int>(Fail(GuestError({errno, std::generic_category()})));
    }
#endif
    RecordWrittenPath_nid_no_patch(destination);
    return 0;
}

int ResolveAtPath(int fd, const char* path, std::filesystem::path& native) {
    if (fd == GuestAtFdcwd || *path == '/') return ResolvePathError_nid_no_patch(path, native);
    if (std::strlen(path) >= GuestPathMax || HasLongComponent(path)) return GuestEnametoolong;
    return ResolveDirectoryPath(fd, path, native);
}

int CreateSymlinkAt(const char* target, int dirfd, const char* created) {
    std::string targetCopy, createdCopy;
    if (const int error = CopyPath(target, targetCopy)) return static_cast<int>(Fail(error));
    if (const int error = CopyPath(created, createdCopy)) return static_cast<int>(Fail(error));
    if (const std::filesystem::path guestTarget(targetCopy); guestTarget.has_root_name() || guestTarget.has_root_directory()) {
        NotImplemented_nid_no_patch("symlink: absolute targets");
        return -1;
    }
    const std::filesystem::path contents(GuestFileName::ToHost(targetCopy));
    std::filesystem::path native;
    if (createdCopy.size() >= GuestPathMax || HasLongComponent(createdCopy.c_str())) return static_cast<int>(Fail(GuestEnametoolong));
    if (dirfd == GuestAtFdcwd || createdCopy.c_str()[0] == '/') {
        if (const int error = ResolvePathError_nid_no_patch(createdCopy.c_str(), native)) return static_cast<int>(Fail(error));
    } else {
        if (const int error = ResolveDirectoryPath(dirfd, createdCopy.c_str(), native)) return static_cast<int>(Fail(error));
    }
    std::error_code error;
#ifdef _WIN32
    if (GetFileAttributesW(native.wstring().c_str()) != INVALID_FILE_ATTRIBUTES) return static_cast<int>(Fail(GuestEexist));
#else
    if (std::filesystem::exists(std::filesystem::symlink_status(native, error))) return static_cast<int>(Fail(GuestEexist));
#endif
    if (!std::filesystem::is_directory(native.parent_path(), error)) return static_cast<int>(Fail(HasNonDirectoryPrefix(native) ? GuestEnotdir : GuestEnoent));
    if (std::any_of(contents.begin(), contents.end(), [](const std::filesystem::path& part) { return part == ".."; }) &&
        !HostFollowsGuestTarget(createdCopy.c_str(), targetCopy.c_str(), native)) {
        NotImplemented_nid_no_patch("symlink: a parent-directory target the host would not follow to the guest path it names");
        return -1;
    }
    const bool directory = std::filesystem::is_directory(native.parent_path() / contents, error);
#ifdef _WIN32
    DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    if (directory) flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
    if (!CreateSymbolicLinkW(native.wstring().c_str(), std::filesystem::path(contents).make_preferred().wstring().c_str(), flags)) {
        const DWORD code = GetLastError();
        if (code == ERROR_PRIVILEGE_NOT_HELD) return static_cast<int>(Fail(GuestEperm));
        if (code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS) return static_cast<int>(Fail(GuestEexist));
        if (code == ERROR_PATH_NOT_FOUND) return static_cast<int>(Fail(GuestEnoent));
        return static_cast<int>(Fail(GuestError(std::error_code(static_cast<int>(code), std::system_category()))));
    }
#else
    if (directory)
        std::filesystem::create_directory_symlink(contents, native, error);
    else
        std::filesystem::create_symlink(contents, native, error);
    if (error) return static_cast<int>(Fail(GuestError(error)));
#endif
    RecordWrittenPath_nid_no_patch(native);
    return 0;
}

}

extern "C" {

std::int64_t APS5_VABI readlink_nid_no_patch(const char* path, char* buffer, std::size_t size) {
    if (size > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) return Fail(GuestEinval);
    std::string copy;
    if (const int error = CopyPath(path, copy)) return Fail(error);
    std::filesystem::path native;
    if (const int error = ResolvePathError_nid_no_patch(path, native)) return Fail(error);
    return ReadNativeLink(native, buffer, size);
}

std::int64_t APS5_VABI readlinkat_nid_no_patch(int fd, const char* path, char* buffer, std::size_t size) {
    if (size > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) return Fail(GuestEinval);
    std::string copy;
    if (const int error = CopyPath(path, copy)) return Fail(error);
    if (fd == GuestAtFdcwd || copy[0] == '/') return readlink_nid_no_patch(copy.c_str(), buffer, size);
    std::filesystem::path native;
    if (const int error = ResolveDirectoryPath(fd, copy.c_str(), native)) return Fail(error);
    return ReadNativeLink(native, buffer, size);
}

int APS5_VABI link_nid_no_patch(const char* existing, const char* created) {
    std::string existingCopy, createdCopy;
    if (const int error = CopyPath(existing, existingCopy)) return static_cast<int>(Fail(error));
    std::filesystem::path source, destination;
    if (const int error = ResolvePathError_nid_no_patch(existing, source)) return static_cast<int>(Fail(error));
    if (const int error = SymbolicLinkLimitError(source, true, &source)) return static_cast<int>(Fail(error));
    if (const int error = LinkSourceError(source)) return static_cast<int>(Fail(error));
    if (const int error = CopyPath(created, createdCopy)) return static_cast<int>(Fail(error));
    if (const int error = ResolvePathError_nid_no_patch(created, destination)) return static_cast<int>(Fail(error));
    if (const int error = SymbolicLinkLimitError(destination, false, &destination)) return static_cast<int>(Fail(error));
    return LinkNative(source, destination);
}

int APS5_VABI linkat_nid_no_patch(int fd1, const char* path1, int fd2, const char* path2, int flag) {
    if (flag & ~GuestAtSymlinkFollow) return static_cast<int>(Fail(GuestEinval));
    std::string copy1, copy2;
    if (const int error = CopyPath(path1, copy1)) return static_cast<int>(Fail(error));
    std::filesystem::path source, destination;
    if (const int error = ResolveAtPath(fd1, copy1.c_str(), source)) return static_cast<int>(Fail(error));
    if (const int error = SymbolicLinkLimitError(source, flag != 0, &source)) return static_cast<int>(Fail(error));
    const bool linkItself = flag == 0 && IsSymbolicLink(source);
    if (!linkItself)
        if (const int error = LinkSourceError(source)) return static_cast<int>(Fail(error));
    if (const int error = CopyPath(path2, copy2)) return static_cast<int>(Fail(error));
    if (const int error = ResolveAtPath(fd2, copy2.c_str(), destination)) return static_cast<int>(Fail(error));
    if (const int error = SymbolicLinkLimitError(destination, false, &destination)) return static_cast<int>(Fail(error));
    if (linkItself) return LinkSymbolicLinkItself(source, destination);
    return LinkNative(source, destination);
}

int APS5_VABI symlink_nid_no_patch(const char* target, const char* created) {
    return CreateSymlinkAt(target, GuestAtFdcwd, created);
}

int APS5_VABI symlinkat_nid_no_patch(const char* target, int directory, const char* created) {
    return CreateSymlinkAt(target, directory, created);
}

}
