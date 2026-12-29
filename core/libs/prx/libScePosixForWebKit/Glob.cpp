/* Adapted from FreeBSD release/11.4.0 lib/libc/gen/glob.c: https://github.com/freebsd/freebsd-src/blob/8c639945a44588f6cfdddfb057bb5aad88735da0/lib/libc/gen/glob.c */
/*
 * Copyright (c) 1989, 1993
 *	The Regents of the University of California.  All rights reserved.
 *
 * This code is derived from software contributed to Berkeley by
 * Guido van Rossum.
 *
 * Copyright (c) 2011 The FreeBSD Foundation
 * All rights reserved.
 * Portions of this software were developed by David Chisnall
 * under sponsorship from the FreeBSD Foundation.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 4. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include "prx/libkernel/include/Api.hpp"
#include "prx/libkernel/File/include/FileFlags.hpp"
#include "prx/libc/include/Api.hpp"
#include "prx/libc/include/GuestDirectory.hpp"
#include "prx/libScePosixForWebKit/include/Api.hpp"
#include "prx/libc/include/General.hpp"
#include "prx/libc/include/general/VabiMacros.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr int GlobAppend = 0x0001;
constexpr int GlobDooffs = 0x0002;
constexpr int GlobErr = 0x0004;
constexpr int GlobMark = 0x0008;
constexpr int GlobNocheck = 0x0010;
constexpr int GlobNosort = 0x0020;
constexpr int GlobAltdirfunc = 0x0040;
constexpr int GlobBrace = 0x0080;
constexpr int GlobMagchar = 0x0100;
constexpr int GlobNomagic = 0x0200;
constexpr int GlobQuote = 0x0400;
constexpr int GlobTilde = 0x0800;
constexpr int GlobLimit = 0x1000;
constexpr int GlobNoescape = 0x2000;
constexpr int GlobNospace = -1;
constexpr int GlobAborted = -2;
constexpr int GlobNomatch = -3;
constexpr int GlobSupported = GlobAppend | GlobDooffs | GlobErr | GlobMark | GlobNocheck | GlobNosort | GlobAltdirfunc | GlobBrace |
    GlobMagchar | GlobNomagic | GlobQuote | GlobTilde | GlobLimit | GlobNoescape;

constexpr std::size_t LimitBrace = 128;
constexpr std::size_t LimitPath = 65536;
constexpr std::size_t LimitReaddir = 16384;
constexpr std::size_t LimitStat = 1024;
constexpr std::size_t LimitString = 262144;

constexpr int GuestEnoent = 2;
constexpr int GuestE2big = 7;
constexpr int GuestEnotdir = 20;
constexpr int GuestEnametoolong = 63;
constexpr std::size_t MaximumPath = 1023;

constexpr char16_t Protected = 0x4000;
constexpr char16_t Meta = 0x8000;
constexpr char16_t MetaAll = Meta | u'*';
constexpr char16_t MetaOne = Meta | u'?';
constexpr char16_t MetaSet = Meta | u'[';
constexpr char16_t MetaNot = Meta | u'!';
constexpr char16_t MetaRange = Meta | u'-';
constexpr char16_t MetaEnd = Meta | u']';

using ErrorFunction = int (APS5_VABI *)(const char*, int);
using CloseFunction = void (APS5_VABI *)(void*);
using ReadFunction = GuestDirectoryEntry* (APS5_VABI *)(void*);
using OpenFunction = void* (APS5_VABI *)(const char*);
using StatusFunction = int (APS5_VABI *)(const char*, FileStat*);

struct GuestGlob {
    std::size_t pathc;
    std::size_t matchc;
    std::size_t offs;
    int flags;
    char** pathv;
    ErrorFunction errfunc;
    CloseFunction closedir;
    ReadFunction readdir;
    OpenFunction opendir;
    StatusFunction lstat;
    StatusFunction stat;
};
static_assert(sizeof(GuestGlob) == 88 && offsetof(GuestGlob, pathv) == 32 && offsetof(GuestGlob, errfunc) == 40);
static_assert(offsetof(GuestGlob, closedir) == 48 && offsetof(GuestGlob, opendir) == 64 && offsetof(GuestGlob, stat) == 80);

int GuestErrno() {
    return *__error_nid_postfix();
}

void SetGuestErrno(int error) {
    *__error_nid_postfix() = error;
}

int LimitReached() {
    SetGuestErrno(GuestE2big);
    return GlobNospace;
}

bool IsDirectory(const FileStat& status) {
    return (status.st_mode & 0170000) == 0040000;
}

bool IsSymbolicLink(const FileStat& status) {
    return (status.st_mode & 0170000) == 0120000;
}

char16_t Character(char16_t value) {
    return value & 0x00ff;
}

bool IsSeparator(char16_t value) {
    return (value & ~Protected) == u'/';
}

bool Contains(const char16_t* text, char16_t value) {
    for (; *text != 0; ++text) {
        if (*text == value) return true;
    }
    return false;
}

std::size_t SkipSet(const char16_t* text, std::size_t open) {
    std::size_t end = open + 1;
    while (text[end] != u']' && text[end] != 0) ++end;
    return text[end] == 0 ? open : end;
}

bool Protect(const std::string& pattern, bool noescape, std::u16string& output) {
    for (std::size_t index = 0; index < pattern.size(); ++index) {
        char16_t protection = 0;
        if (!noescape && pattern[index] == '\\' && index + 1 < pattern.size()) {
            ++index;
            protection = Protected;
        }
        if (output.size() == MaximumPath) return false;
        output += static_cast<char16_t>(static_cast<unsigned char>(pattern[index]) | protection);
    }
    return true;
}

bool Matches(const char* name, const char16_t* pattern, const char16_t* end) {
    while (pattern < end) {
        const char16_t current = *pattern++;
        switch (current) {
        case MetaAll:
            if (pattern == end) return true;
            do {
                if (Matches(name, pattern, end)) return true;
            } while (*name++ != '\0');
            return false;
        case MetaOne:
            if (*name++ == '\0') return false;
            break;
        case MetaSet: {
            const auto character = static_cast<unsigned char>(*name++);
            if (character == 0) return false;
            const bool negated = *pattern == MetaNot;
            if (negated) ++pattern;
            bool found = false;
            for (char16_t first = *pattern++; first != MetaEnd; first = *pattern++) {
                if (*pattern == MetaRange) {
                    if (first <= character && character <= pattern[1]) found = true;
                    pattern += 2;
                } else if (first == character) found = true;
            }
            if (found == negated) return false;
            break;
        }
        default:
            if (static_cast<unsigned char>(*name++) != current) return false;
            break;
        }
    }
    return *name == '\0';
}

class Walk {
public:
    Walk(int flags, const GuestGlob& guest, ErrorFunction errorFunction)
        : flags(flags), guest(guest), errorFunction(errorFunction), pathLimit(guest.matchc == 0 ? LimitPath : guest.matchc) {}

    int Run(const std::string& original) {
        std::u16string pattern;
        if (!Protect(original, has(GlobNoescape), pattern)) return noMatch(original);
        const int status = has(GlobBrace) && pattern != u"{}" ? expandBraces(pattern) : expandPattern(pattern);
        if (status != 0) return status;
        if (matches.empty()) return noMatch(original);
        if (!has(GlobNosort)) std::sort(matches.begin(), matches.end());
        return 0;
    }

    const std::vector<std::string>& Paths() const { return matches; }
    std::size_t MatchCount() const { return matchCount; }
    bool Magic() const { return magic; }

private:
    int flags;
    const GuestGlob& guest;
    ErrorFunction errorFunction;
    std::size_t pathLimit;
    std::size_t braceCount = 0;
    std::size_t readCount = 0;
    std::size_t statCount = 0;
    std::size_t stringBytes = 0;
    std::size_t matchCount = 0;
    std::vector<std::string> matches;
    bool magic = false;

    bool has(int flag) const { return (flags & flag) != 0; }

    int noMatch(const std::string& original) {
        if (has(GlobNocheck) || (has(GlobNomagic) && !magic)) return append(original);
        return GlobNomatch;
    }

    int append(const std::string& path) {
        if (has(GlobLimit) && matchCount > pathLimit) return LimitReached();
        stringBytes += path.size() + 1;
        if (has(GlobLimit) && stringBytes >= LimitString) return LimitReached();
        matches.push_back(path);
        return 0;
    }

    int report(const std::string& path, int error) const {
        const bool stop = errorFunction != nullptr && errorFunction(path.c_str(), error) != 0;
        return stop || has(GlobErr) ? GlobAborted : 0;
    }

    int linkStatus(const std::string& path, FileStat& status) const {
        if (!has(GlobAltdirfunc)) return lstat_nid_postfix(path.c_str(), &status);
        if (guest.lstat == nullptr) GuestFault_nid_no_patch("glob");
        return guest.lstat(path.c_str(), &status);
    }

    int targetStatus(const std::string& path, FileStat& status) const {
        if (!has(GlobAltdirfunc)) return stat_nid_postfix(path.c_str(), &status);
        if (guest.stat == nullptr) GuestFault_nid_no_patch("glob");
        return guest.stat(path.c_str(), &status);
    }

    void* openDirectory(const std::string& path) const {
        const char* const name = path.empty() ? "." : path.c_str();
        if (!has(GlobAltdirfunc)) return OpenDirectory_nid_no_patch(name);
        if (guest.opendir == nullptr) GuestFault_nid_no_patch("glob");
        return guest.opendir(name);
    }

    GuestDirectoryEntry* readDirectory(void* directory) const {
        if (!has(GlobAltdirfunc)) return ReadDirectory_nid_no_patch(directory);
        if (guest.readdir == nullptr) GuestFault_nid_no_patch("glob");
        return guest.readdir(directory);
    }

    void closeDirectory(void* directory) const {
        if (!has(GlobAltdirfunc)) {
            CloseDirectory_nid_no_patch(directory);
            return;
        }
        if (guest.closedir == nullptr) GuestFault_nid_no_patch("glob");
        guest.closedir(directory);
    }

    int expandBraces(const std::u16string& pattern) {
        const std::size_t open = pattern.find(u'{');
        if (open == std::u16string::npos) return expandPattern(pattern);
        if (has(GlobLimit) && braceCount++ >= LimitBrace) return LimitReached();

        const char16_t* const text = pattern.c_str();
        std::size_t depth = 0;
        std::size_t close = open + 1;
        for (; text[close] != 0; ++close) {
            if (text[close] == u'[') close = SkipSet(text, close);
            else if (text[close] == u'{') ++depth;
            else if (text[close] == u'}') {
                if (depth == 0) break;
                --depth;
            }
        }
        if (text[close] == 0) return expandPattern(pattern);

        std::size_t start = open + 1;
        for (std::size_t index = start; index <= close; ++index) {
            const char16_t current = text[index];
            if (current == u'[') index = SkipSet(text, index);
            else if (current == u'{') ++depth;
            else if (current == u'}' && depth != 0) --depth;
            else if (current == u'}' || (current == u',' && depth == 0)) {
                const int status = expandBraces(pattern.substr(0, open) + pattern.substr(start, index - start) + pattern.substr(close + 1));
                if (status != 0) return status;
                start = index + 1;
            }
        }
        return 0;
    }

    bool expandTilde(std::u16string& pattern) const {
        if (!has(GlobTilde) || pattern.empty() || pattern[0] != u'~') return true;
        std::size_t end = 1;
        std::string user;
        for (; end < pattern.size() && !IsSeparator(pattern[end]); ++end) user += static_cast<char>(Character(pattern[end]));

        const char* home = user.empty() && issetugid_nid_postfix() == 0 ? getenv_nid_postfix("HOME") : nullptr;
        if (home == nullptr) {
            const PosixForWebKitPasswd* account = nullptr;
            if (!user.empty()) account = getpwnam_nid_postfix(user.c_str());
            else {
                if (const char* const login = getlogin_nid_postfix()) account = getpwnam_nid_postfix(login);
                if (account == nullptr) account = getpwuid_nid_postfix(static_cast<std::uint32_t>(getuid_nid_postfix()));
            }
            if (account == nullptr) return true;
            home = account->pw_dir;
        }

        std::string directory;
        if (CopyGuestString_nid_no_patch(home, MaximumPath + 1, directory) != 0) return false;
        std::u16string expanded;
        for (const char character : directory) expanded += static_cast<char16_t>(static_cast<unsigned char>(character) | Protected);
        expanded.append(pattern, end);
        if (expanded.size() > MaximumPath) return false;
        pattern = std::move(expanded);
        return true;
    }

    std::u16string compile(const std::u16string& pattern) {
        std::u16string compiled;
        const char16_t* next = pattern.c_str();
        while (const char16_t current = *next++) {
            if (current == u'[') {
                const bool negated = *next == u'!';
                const char16_t* member = negated ? next + 1 : next;
                if (*member == 0 || !Contains(member + 1, u']')) {
                    compiled += current;
                    continue;
                }
                compiled += MetaSet;
                if (negated) compiled += MetaNot;
                char16_t first = *member++;
                do {
                    compiled += Character(first);
                    if (*member == u'-' && member[1] != u']') {
                        compiled += MetaRange;
                        compiled += Character(member[1]);
                        member += 2;
                    }
                } while ((first = *member++) != u']');
                compiled += MetaEnd;
                next = member;
                magic = true;
            } else if (current == u'?') {
                compiled += MetaOne;
                magic = true;
            } else if (current == u'*') {
                if (compiled.empty() || compiled.back() != MetaAll) compiled += MetaAll;
                magic = true;
            } else compiled += Character(current);
        }
        return compiled;
    }

    int expandPattern(std::u16string pattern) {
        if (!expandTilde(pattern)) return LimitReached();
        const std::u16string compiled = compile(pattern);
        return compiled.empty() ? 0 : walkSegments(std::string(), compiled.c_str());
    }

    int walkSegments(std::string path, const char16_t* pattern) {
        while (*pattern != 0) {
            bool expansion = false;
            std::string next = path;
            const char16_t* end = pattern;
            for (; *end != 0 && *end != u'/'; ++end) {
                if ((*end & Meta) != 0) expansion = true;
                if (next.size() == MaximumPath) return LimitReached();
                next += static_cast<char>(*end);
            }
            if (expansion) return searchDirectory(path, pattern, end);
            for (; *end == u'/'; ++end) {
                if (next.size() == MaximumPath) return LimitReached();
                next += '/';
            }
            path = std::move(next);
            pattern = end;
        }
        return addExisting(std::move(path));
    }

    int addExisting(std::string path) {
        FileStat status{};
        if (linkStatus(path, status) != 0) return 0;
        if (has(GlobLimit) && statCount++ >= LimitStat) return LimitReached();
        if (has(GlobMark) && path.back() != '/' &&
            (IsDirectory(status) || (IsSymbolicLink(status) && targetStatus(path, status) == 0 && IsDirectory(status)))) {
            if (path.size() == MaximumPath) return LimitReached();
            path += '/';
        }
        ++matchCount;
        return append(path);
    }

    bool readName(const GuestDirectoryEntry* entry, std::size_t maximum, std::string& name) const {
        if (!has(GlobAltdirfunc)) {
            name.assign(entry->name, entry->nameLength);
            return name.size() <= maximum;
        }
        const int error = CopyGuestString_nid_no_patch(entry->name, maximum + 1, name);
        if (error == 0) return true;
        name.resize(1);
        if (error != GuestEnametoolong || !GuestCopyIn_nid_no_patch(name.data(), entry->name, 1)) GuestFault_nid_no_patch("glob");
        return false;
    }

    int searchDirectory(const std::string& path, const char16_t* pattern, const char16_t* rest) {
        const int savedErrno = GuestErrno();
        SetGuestErrno(0);
        void* const directory = openDirectory(path);
        if (directory == nullptr) {
            const int error = GuestErrno();
            if (error == GuestEnoent || error == GuestEnotdir) return 0;
            const int status = report(path, error);
            if (GuestErrno() == 0) SetGuestErrno(savedErrno);
            return status;
        }

        int status = 0;
        SetGuestErrno(0);
        while (const GuestDirectoryEntry* const entry = readDirectory(directory)) {
            if (has(GlobLimit) && readCount++ >= LimitReaddir) {
                status = LimitReached();
                break;
            }
            std::string name;
            const bool fits = readName(entry, MaximumPath - path.size(), name);
            if (!name.empty() && name[0] == '.' && *pattern != u'.') {
                SetGuestErrno(0);
                continue;
            }
            if (!fits) {
                status = report(path, GuestEnametoolong);
                if (status != 0) {
                    SetGuestErrno(GuestEnametoolong);
                    break;
                }
            }
            if (!fits || !Matches(name.c_str(), pattern, rest)) {
                SetGuestErrno(0);
                continue;
            }
            if (GuestErrno() == 0) SetGuestErrno(savedErrno);
            status = walkSegments(path + name, rest);
            if (status != 0) break;
            SetGuestErrno(0);
        }

        const int readError = GuestErrno();
        closeDirectory(directory);
        SetGuestErrno(readError);
        if (status != 0) return status;
        if (readError != 0) status = report(path, readError);
        if (status == 0 && GuestErrno() == 0) SetGuestErrno(savedErrno);
        return status;
    }
};

int Publish(GuestGlob& guest, void* pglob, const std::vector<std::string>& matches, std::size_t matchCount, bool append, std::size_t offs, int flags, bool magic, int (APS5_VABI *errfunc)(const char*, int)) {
    std::vector<char*> texts;
    const auto release = [&texts] {
        for (char* text : texts) free_nid_postfix(text);
    };
    for (const std::string& match : matches) {
        char* text = static_cast<char*>(malloc_nid_postfix(match.size() + 1));
        if (text == nullptr) {
            release();
            return GlobNospace;
        }
        std::memcpy(text, match.data(), match.size());
        text[match.size()] = '\0';
        texts.push_back(text);
    }
    constexpr std::size_t MaximumSlots = std::numeric_limits<std::size_t>::max() / sizeof(char*);
    const std::size_t oldCount = append ? guest.pathc : 0;
    if (oldCount > MaximumSlots || matches.size() > MaximumSlots - oldCount) {
        release();
        return GlobNospace;
    }
    char** previous = append ? guest.pathv : nullptr;
    const std::size_t newCount = oldCount + matches.size();
    const bool replace = !matches.empty() || (previous == nullptr && offs != 0);
    char** array = previous;
    if (replace) {
        if (offs > MaximumSlots - 1 || newCount > MaximumSlots - 1 - offs) {
            release();
            return GlobNospace;
        }
        const std::size_t slots = offs + newCount + 1;
        char** storage = static_cast<char**>(malloc_nid_postfix(slots * sizeof(char*)));
        if (storage == nullptr) {
            release();
            return GlobNospace;
        }
        for (std::size_t index = 0; index < offs; ++index) storage[index] = nullptr;
        for (std::size_t index = 0; index < oldCount; ++index) storage[offs + index] = previous[offs + index];
        for (std::size_t index = 0; index < texts.size(); ++index) storage[offs + oldCount + index] = texts[index];
        storage[offs + newCount] = nullptr;
        array = storage;
    }
    GuestGlob updated = guest;
    updated.pathc = newCount;
    updated.matchc = matchCount;
    updated.offs = offs;
    updated.pathv = array;
    updated.flags = (flags & ~GlobMagchar) | (magic ? GlobMagchar : 0);
    updated.errfunc = errfunc;
    if (!GuestCopyOut_nid_no_patch(pglob, &updated, sizeof(updated))) {
        if (replace) {
            release();
            free_nid_postfix(array);
        }
        return GlobAborted;
    }
    if (replace && previous != nullptr) free_nid_postfix(previous);
    guest = updated;
    return 0;
}

}

extern "C" int APS5_VABI glob_nid_postfix(const char* pattern, int flags, int (APS5_VABI *errfunc)(const char*, int), void* pglob) {
    if (pattern == nullptr || pglob == nullptr) throw std::invalid_argument("glob: null pattern or output");
    if (flags & ~GlobSupported) NotImplemented_nid_no_patch(__func__);
    GuestGlob guest{};
    if (!GuestCopyIn_nid_no_patch(&guest, pglob, sizeof(guest))) return GlobAborted;
    std::string copy;
    if (CopyGuestString_nid_no_patch(pattern, std::numeric_limits<std::size_t>::max(), copy) != 0) return GlobAborted;

    Walk walk(flags, guest, errfunc);
    const int status = walk.Run(copy);
    const bool append = (flags & GlobAppend) != 0;
    const std::size_t offs = (append || (flags & GlobDooffs)) ? guest.offs : 0;
    const int savedErrno = GuestErrno();
    const int published = Publish(guest, pglob, walk.Paths(), walk.MatchCount(), append, offs, flags, walk.Magic(), errfunc);
    if (published != 0) return published;
    SetGuestErrno(savedErrno);
    return status;
}

extern "C" void APS5_VABI globfree_nid_postfix(void* pglob) {
    if (pglob == nullptr) throw std::invalid_argument("globfree: null glob");
    GuestGlob guest{};
    if (!GuestCopyIn_nid_no_patch(&guest, pglob, sizeof(guest))) return;
    if (guest.pathv != nullptr) {
        for (std::size_t index = guest.offs; index < guest.offs + guest.pathc; ++index) free_nid_postfix(guest.pathv[index]);
        free_nid_postfix(guest.pathv);
    }
    guest.pathc = 0;
    guest.pathv = nullptr;
    GuestCopyOut_nid_no_patch(pglob, &guest, sizeof(guest));
}
