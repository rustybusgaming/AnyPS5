#include "prx/libkernel/include/Api.hpp"
#include "prx/libc/include/Api.hpp"
#include "prx/libc/include/ApplicationHeap.hpp"
#include "prx/libc/include/GuestDirectory.hpp"
#include "prx/libScePosixForWebKit/include/Api.hpp"
#include "prx/libc/include/General.hpp"
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr int GlobAppend = 0x0001;
constexpr int GlobDooffs = 0x0002;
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
constexpr int GlobNomatch = -3;
constexpr int GlobAborted = -2;
constexpr int GlobNospace = -1;
constexpr int GuestE2big = 7;
constexpr int GuestEacces = 13;
constexpr int GuestEnametoolong = 63;

struct TestGlob {
    std::size_t pathc;
    std::size_t matchc;
    std::size_t offs;
    int flags;
    char** pathv;
    void* errfunc;
    void (APS5_VABI *closedir)(void*);
    GuestDirectoryEntry* (APS5_VABI *readdir)(void*);
    void* (APS5_VABI *opendir)(const char*);
    int (APS5_VABI *lstat)(const char*, FileStat*);
    int (APS5_VABI *stat)(const char*, FileStat*);
};
static_assert(sizeof(TestGlob) == 88);

void Require(bool condition, std::source_location location = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "glob check failed at line %u (guest errno %d)\n", location.line(), *__error_nid_postfix());
        std::abort();
    }
}

std::vector<std::string> Paths(const TestGlob& glob) {
    std::vector<std::string> paths;
    for (std::size_t index = glob.offs; index < glob.offs + glob.pathc; ++index) paths.emplace_back(glob.pathv[index]);
    return paths;
}

void Create(const std::filesystem::path& path) {
    std::ofstream output(path);
    output << "x";
}

void TestWildcardAndSort(const std::filesystem::path& root) {
    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test/*.txt", 0, nullptr, &glob) == 0);
    const std::vector<std::string> expected = {"/anyps5-glob-test/a1.txt", "/anyps5-glob-test/a2.txt"};
    Require(Paths(glob) == expected);
    Require(glob.pathc == 2 && glob.matchc == 2);
    globfree_nid_postfix(&glob);
    Require(glob.pathc == 0 && glob.pathv == nullptr);
    Require(std::filesystem::exists(root / "a1.txt"));
}

void TestHiddenFilesNeedExplicitDot(const std::filesystem::path&) {
    TestGlob star{};
    Require(glob_nid_postfix("/anyps5-glob-test/*", 0, nullptr, &star) == 0);
    for (const std::string& path : Paths(star)) Require(path.find("/.") == std::string::npos);
    globfree_nid_postfix(&star);

    TestGlob hidden{};
    Require(glob_nid_postfix("/anyps5-glob-test/.h*", 0, nullptr, &hidden) == 0);
    const std::vector<std::string> paths = Paths(hidden);
    Require(std::find(paths.begin(), paths.end(), std::string("/anyps5-glob-test/.hidden")) != paths.end());
    globfree_nid_postfix(&hidden);
}

void TestNestedComponents(const std::filesystem::path&) {
    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test/*/x.txt", 0, nullptr, &glob) == 0);
    const std::vector<std::string> expected = {"/anyps5-glob-test/dir1/x.txt"};
    Require(Paths(glob) == expected);
    globfree_nid_postfix(&glob);
}

void TestMarkAddsSlashToDirectories(const std::filesystem::path&) {
    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test/dir*", GlobMark, nullptr, &glob) == 0);
    const std::vector<std::string> expected = {"/anyps5-glob-test/dir1/"};
    Require(Paths(glob) == expected);
    globfree_nid_postfix(&glob);
}

void TestTrailingSlashKeepsSlash(const std::filesystem::path&) {
    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test/dir*/", 0, nullptr, &glob) == 0);
    const std::vector<std::string> expected = {"/anyps5-glob-test/dir1/"};
    Require(Paths(glob) == expected);
    globfree_nid_postfix(&glob);
}

void TestRepeatedSeparatorsAreKept(const std::filesystem::path&) {
    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test//dir*/x.txt", 0, nullptr, &glob) == 0);
    const std::vector<std::string> expected = {"/anyps5-glob-test//dir1/x.txt"};
    Require(Paths(glob) == expected);
    globfree_nid_postfix(&glob);
}

void TestTrailingSlashMatchesDirectoriesOnly(const std::filesystem::path&) {
    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test/a*/", 0, nullptr, &glob) == GlobNomatch);
    Require(glob.pathc == 0);
    globfree_nid_postfix(&glob);
}

void TestNoMatchAndNocheck() {
    TestGlob none{};
    Require(glob_nid_postfix("/anyps5-glob-test/*.none", 0, nullptr, &none) == GlobNomatch);
    Require(none.pathc == 0);
    globfree_nid_postfix(&none);

    TestGlob check{};
    Require(glob_nid_postfix("/anyps5-glob-test/*.none", GlobNocheck, nullptr, &check) == 0);
    const std::vector<std::string> expected = {"/anyps5-glob-test/*.none"};
    Require(Paths(check) == expected);
    Require(check.pathc == 1 && check.matchc == 0);
    globfree_nid_postfix(&check);
}

std::vector<std::string> Expand(const char* pattern, int flags) {
    TestGlob glob{};
    const int result = glob_nid_postfix(pattern, flags, nullptr, &glob);
    Require(result == 0 || result == GlobNomatch);
    const std::vector<std::string> paths = Paths(glob);
    Require(paths.empty() == (result == GlobNomatch));
    globfree_nid_postfix(&glob);
    return paths;
}

void TestBraces() {
    using Expected = std::vector<std::string>;
    const std::string root = "/anyps5-glob-test/";
    const Expected all = {root + "a1.txt", root + "a2.txt", root + "b.log"};
    Require(Expand("/anyps5-glob-test/{b,a}*.{log,txt}", GlobBrace) == all);
    const Expected written = {root + "a2.txt", root + "a1.txt", root + "b.log"};
    Require(Expand("/anyps5-glob-test/{a{2,1}.txt,b.log}", GlobBrace | GlobNosort) == written);
    const Expected log = {root + "b.log"};
    Require(Expand("/anyps5-glob-test/{,missing/}b.log", GlobBrace) == log);
    Require(Expand("/anyps5-glob-test/{[,}b],missing}.log", GlobBrace) == log);
    Require(Expand("/anyps5-glob-test/\\{b,a1}.log", GlobBrace).empty());
    Require(Expand("/anyps5-glob-test/{b,a1}.log", 0).empty());
    Require(Expand("/anyps5-glob-test/{b.log", GlobBrace).empty());
    const Expected unexpanded = {root + "{x,y}*"};
    Require(Expand("/anyps5-glob-test/{x,y}*", GlobBrace | GlobNocheck) == unexpanded);
    const Expected empty = {"{}"};
    Require(Expand("{}", GlobBrace | GlobNocheck) == empty);
}

void TestTilde() {
    using Expected = std::vector<std::string>;
    const Expected file = {"/anyps5-glob-test/a1.txt"};
    Require(setenv_nid_postfix("HOME", "/anyps5-glob-test", 1) == 0);
    Require(Expand("~/a1.*", GlobTilde) == file);
    Require(Expand("{~,missing}/a1.txt", GlobTilde | GlobBrace) == file);
    Require(Expand("~", GlobTilde) == Expected{"/anyps5-glob-test"});
    Require(Expand("~/a1.txt", 0).empty());
    Require(Expand("\\~/a1.txt", GlobTilde).empty());
    Require(Expand("~anyps5-no-such-user/a1.txt", GlobTilde).empty());
    Require(Expand("~root", GlobTilde) == Expected{"/"});

    Require(setenv_nid_postfix("HOME", "/anyps5-glob-test/d*", 1) == 0);
    TestGlob literal{};
    Require(glob_nid_postfix("~/x.txt", GlobTilde, nullptr, &literal) == GlobNomatch);
    Require((literal.flags & GlobMagchar) == 0);
    globfree_nid_postfix(&literal);

    Require(setenv_nid_postfix("HOME", std::string(1024, 'h').c_str(), 1) == 0);
    TestGlob tooLong{};
    Require(glob_nid_postfix("~", GlobTilde, nullptr, &tooLong) == GlobNospace);
    Require(*__error_nid_postfix() == GuestE2big && tooLong.pathc == 0);
    globfree_nid_postfix(&tooLong);

    Require(unsetenv_nid_postfix("HOME") == 0);
    Require(Expand("~", GlobTilde) == Expected{"/"});
}

void TestLimit() {
    TestGlob glob{};
    glob.matchc = 2;
    Require(glob_nid_postfix("/anyps5-glob-test/*.txt", GlobLimit, nullptr, &glob) == 0);
    Require(glob.pathc == 2);
    globfree_nid_postfix(&glob);

    glob.matchc = 1;
    Require(glob_nid_postfix("/anyps5-glob-test/*.txt", GlobLimit, nullptr, &glob) == GlobNospace);
    Require(*__error_nid_postfix() == GuestE2big && glob.pathc == 1 && glob.matchc == 2 && glob.pathv[1] == nullptr);
    globfree_nid_postfix(&glob);

    std::string braces = "/anyps5-glob-test/b.log";
    for (int index = 0; index < 128; ++index) braces += "{}";
    glob.matchc = 0;
    Require(glob_nid_postfix(braces.c_str(), GlobBrace | GlobLimit, nullptr, &glob) == 0);
    globfree_nid_postfix(&glob);
    braces += "{}";
    glob.matchc = 0;
    Require(glob_nid_postfix(braces.c_str(), GlobBrace | GlobLimit, nullptr, &glob) == GlobNospace);
    Require(*__error_nid_postfix() == GuestE2big);
    globfree_nid_postfix(&glob);
    Require(glob_nid_postfix(braces.c_str(), GlobBrace, nullptr, &glob) == 0);
    globfree_nid_postfix(&glob);
}

std::vector<std::string> alternateCalls;
std::vector<std::string> alternateNames;
std::size_t alternatePosition = 0;
int alternateOpenError = 0;

void APS5_VABI AlternateClose(void*) {
    alternateCalls.emplace_back("close");
}

GuestDirectoryEntry* APS5_VABI AlternateRead(void*) {
    static GuestDirectoryEntry entry;
    if (alternatePosition == alternateNames.size()) return nullptr;
    entry = GuestDirectoryEntry{};
    const std::string& name = alternateNames[alternatePosition++];
    std::memcpy(entry.name, name.c_str(), std::min(name.size() + 1, sizeof(entry.name)));
    return &entry;
}

void* APS5_VABI AlternateOpen(const char* path) {
    alternateCalls.push_back(std::string("open ") + path);
    alternatePosition = 0;
    *__error_nid_postfix() = alternateOpenError;
    return alternateOpenError == 0 ? &alternatePosition : nullptr;
}

int APS5_VABI AlternateLstat(const char* path, FileStat* status) {
    alternateCalls.push_back(std::string("lstat ") + path);
    *status = FileStat{};
    status->st_mode = std::strstr(path, "link") != nullptr ? 0120777 : 0100644;
    return 0;
}

int APS5_VABI AlternateStat(const char* path, FileStat* status) {
    alternateCalls.push_back(std::string("stat ") + path);
    *status = FileStat{};
    status->st_mode = 0040755;
    return 0;
}

int APS5_VABI AlternateError(const char* path, int error) {
    alternateCalls.push_back(std::string("error <") + path + "> " + std::to_string(error));
    return error == GuestEacces;
}

TestGlob AlternateGlob() {
    TestGlob glob{};
    glob.closedir = AlternateClose;
    glob.readdir = AlternateRead;
    glob.opendir = AlternateOpen;
    glob.lstat = AlternateLstat;
    glob.stat = AlternateStat;
    return glob;
}

void TestAlternateDirectoryFunctions() {
    using Expected = std::vector<std::string>;
    alternateNames = {"link", ".skipped", "file", "other"};
    TestGlob glob = AlternateGlob();
    Require(glob_nid_postfix("/virtual/*i*", GlobAltdirfunc | GlobMark, nullptr, &glob) == 0);
    const Expected paths = {"/virtual/file", "/virtual/link/"};
    const Expected calls = {"open /virtual/", "lstat /virtual/link", "stat /virtual/link", "lstat /virtual/file", "close"};
    Require(Paths(glob) == paths && alternateCalls == calls);
    Require(glob.opendir == AlternateOpen && glob.stat == AlternateStat);
    globfree_nid_postfix(&glob);

    alternateCalls.clear();
    alternateNames = {std::string(200, 'n')};
    glob = AlternateGlob();
    const std::string deep = "/" + std::string(1000, 'd') + "/";
    Require(glob_nid_postfix((deep + "n*").c_str(), GlobAltdirfunc, AlternateError, &glob) == GlobNomatch);
    const Expected tooLong = {"open " + deep, "error <" + deep + "> " + std::to_string(GuestEnametoolong), "close"};
    Require(alternateCalls == tooLong);
    globfree_nid_postfix(&glob);

    alternateCalls.clear();
    alternateOpenError = GuestEacces;
    glob = AlternateGlob();
    Require(glob_nid_postfix("*", GlobAltdirfunc, AlternateError, &glob) == GlobAborted);
    alternateOpenError = 0;
    const Expected denied = {"open .", "error <> 13"};
    Require(alternateCalls == denied);
    globfree_nid_postfix(&glob);

    alternateNames.assign(16384, "file");
    glob = AlternateGlob();
    Require(glob_nid_postfix("/virtual/x*", GlobAltdirfunc | GlobLimit, nullptr, &glob) == GlobNomatch);
    globfree_nid_postfix(&glob);
    alternateNames.emplace_back("file");
    glob = AlternateGlob();
    Require(glob_nid_postfix("/virtual/x*", GlobAltdirfunc | GlobLimit, nullptr, &glob) == GlobNospace);
    Require(*__error_nid_postfix() == GuestE2big);
    globfree_nid_postfix(&glob);
    alternateNames.assign(1025, "file");
    glob = AlternateGlob();
    Require(glob_nid_postfix("/virtual/*", GlobAltdirfunc | GlobLimit, nullptr, &glob) == GlobNospace);
    Require(glob.pathc == 1024);
    globfree_nid_postfix(&glob);

    glob = AlternateGlob();
    glob.opendir = nullptr;
    bool thrown = false;
    try {
        glob_nid_postfix("/virtual/*", GlobAltdirfunc, nullptr, &glob);
    } catch (const std::exception&) {
        thrown = true;
    }
    Require(thrown);
}

void TestBracketsAndMagic() {
    using Expected = std::vector<std::string>;
    const Expected caret = {"/anyps5-glob-test/a1.txt", "/anyps5-glob-test/a2.txt"};
    Require(Expand("/anyps5-glob-test/[^a]*.txt", 0) == caret);
    Require(Expand("/anyps5-glob-test/[!a]*.txt", 0).empty());

    TestGlob unclosed{};
    Require(glob_nid_postfix("/anyps5-glob-test/[a", GlobNomagic, nullptr, &unclosed) == 0);
    Require(Paths(unclosed) == Expected{"/anyps5-glob-test/[a"} && (unclosed.flags & GlobMagchar) == 0);
    globfree_nid_postfix(&unclosed);

    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test/b*", GlobQuote, nullptr, &glob) == 0);
    Require(glob.flags == (GlobQuote | GlobMagchar));
    Require(glob_nid_postfix("/anyps5-glob-test/a1.txt", glob.flags | GlobAppend, nullptr, &glob) == 0);
    Require(glob.pathc == 2 && glob.flags == (GlobQuote | GlobAppend));
    globfree_nid_postfix(&glob);
}

void TestErrnoIsKept() {
    *__error_nid_postfix() = 55;
    Require(Expand("/anyps5-glob-test/*.txt", 0).size() == 2);
    Require(*__error_nid_postfix() == 55);
}

void TestAppendAndDooffs() {
    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test/a*.txt", 0, nullptr, &glob) == 0);
    Require(glob_nid_postfix("/anyps5-glob-test/b*.log", GlobAppend, nullptr, &glob) == 0);
    const std::vector<std::string> expected = {"/anyps5-glob-test/a1.txt", "/anyps5-glob-test/a2.txt", "/anyps5-glob-test/b.log"};
    Require(Paths(glob) == expected);
    globfree_nid_postfix(&glob);

    TestGlob offset{};
    offset.offs = 2;
    Require(glob_nid_postfix("/anyps5-glob-test/a1.txt", GlobDooffs, nullptr, &offset) == 0);
    Require(offset.pathv[0] == nullptr && offset.pathv[1] == nullptr);
    Require(std::strcmp(offset.pathv[2], "/anyps5-glob-test/a1.txt") == 0);
    globfree_nid_postfix(&offset);

    TestGlob appendOffset{};
    appendOffset.offs = 2;
    Require(glob_nid_postfix("/anyps5-glob-test/a*.txt", GlobDooffs, nullptr, &appendOffset) == 0);
    Require(glob_nid_postfix("/anyps5-glob-test/b*.log", GlobAppend, nullptr, &appendOffset) == 0);
    Require(appendOffset.offs == 2 && appendOffset.pathc == 3);
    Require(appendOffset.pathv[0] == nullptr && appendOffset.pathv[1] == nullptr);
    const std::vector<std::string> appendOffsetExpected = {"/anyps5-glob-test/a1.txt", "/anyps5-glob-test/a2.txt", "/anyps5-glob-test/b.log"};
    Require(Paths(appendOffset) == appendOffsetExpected);
    globfree_nid_postfix(&appendOffset);
}

void TestFailedPublishKeepsPreviousResults() {
#ifdef _WIN32
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const std::size_t pageSize = info.dwPageSize;
    auto* page = static_cast<char*>(VirtualAlloc(nullptr, pageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
#else
    const std::size_t pageSize = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    void* mapped = mmap(nullptr, pageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    auto* page = mapped == MAP_FAILED ? nullptr : static_cast<char*>(mapped);
#endif
    Require(page != nullptr);
    auto* glob = reinterpret_cast<TestGlob*>(page);
    *glob = TestGlob{};
    Require(glob_nid_postfix("/anyps5-glob-test/a*.txt", 0, nullptr, glob) == 0);
    const std::vector<std::string> before = Paths(*glob);
    const std::size_t count = glob->pathc;
    char** array = glob->pathv;
#ifdef _WIN32
    DWORD previousProtection = 0;
    Require(VirtualProtect(page, pageSize, PAGE_READONLY, &previousProtection) != 0);
#else
    Require(mprotect(page, pageSize, PROT_READ) == 0);
#endif
    Require(glob_nid_postfix("/anyps5-glob-test/b*.log", GlobAppend, nullptr, glob) == GlobAborted);
    Require(glob->pathc == count && glob->pathv == array && Paths(*glob) == before);
#ifdef _WIN32
    Require(VirtualProtect(page, pageSize, PAGE_READWRITE, &previousProtection) != 0);
#else
    Require(mprotect(page, pageSize, PROT_READ | PROT_WRITE) == 0);
#endif
    globfree_nid_postfix(glob);
#ifdef _WIN32
    VirtualFree(page, 0, MEM_RELEASE);
#else
    munmap(page, pageSize);
#endif
}

void TestNosortKeepsAllMatches() {
    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test/*.txt", GlobNosort, nullptr, &glob) == 0);
    Require(glob.pathc == 2);
    globfree_nid_postfix(&glob);
}

void RequireBrace(const std::string& pattern, int flags, const std::vector<std::string>& names, std::source_location location = std::source_location::current()) {
    const std::string root = "/anyps5-glob-test/";
    std::vector<std::string> expected;
    for (const std::string& name : names) expected.push_back(root + name);
    TestGlob glob{};
    Require(glob_nid_postfix((root + pattern).c_str(), GlobBrace | flags, nullptr, &glob) == (names.empty() ? GlobNomatch : 0), location);
    const bool unmatched = (flags & (GlobNocheck | GlobNomagic)) != 0 && names == std::vector<std::string>{pattern};
    Require(Paths(glob) == expected && glob.matchc == (unmatched ? 0 : names.size()), location);
    globfree_nid_postfix(&glob);
}

void TestBraceChoices() {
    RequireBrace("{a1,a2}.txt", 0, {"a1.txt", "a2.txt"});
    RequireBrace("{a1}.txt", 0, {"a1.txt"});
    RequireBrace("a{1,2}.{txt,log}", 0, {"a1.txt", "a2.txt"});
    RequireBrace("{b.log,a{1,2}.txt}", 0, {"a1.txt", "a2.txt", "b.log"});
    RequireBrace("{dir1/x,a1}.txt", 0, {"a1.txt", "dir1/x.txt"});
    RequireBrace("{b*,a?.txt}", 0, {"a1.txt", "a2.txt", "b.log"});
    RequireBrace("a1.txt{,.bak}", 0, {"a1.txt"});
    RequireBrace("{a1.txt,dir1/}", 0, {"a1.txt", "dir1/"});
    RequireBrace("a1.txt", 0, {"a1.txt"});
}

void TestBraceOrder() {
    RequireBrace("{b.log,a2.txt,a1.txt}", 0, {"a1.txt", "a2.txt", "b.log"});
    RequireBrace("{b.log,a2.txt,a1.txt}", GlobNosort, {"b.log", "a2.txt", "a1.txt"});
    RequireBrace("{a1,a1}.txt", 0, {"a1.txt", "a1.txt"});
}

void TestBraceLiterals() {
    RequireBrace("\\{a1,a2\\}.md", 0, {"{a1,a2}.md"});
    RequireBrace("{a1\\,a2,b}.log", 0, {"b.log"});
    RequireBrace("{a1,a2.txt", 0, {});
    RequireBrace("{open", 0, {"{open"});
    RequireBrace("a}b", GlobNocheck, {"a}b"});
    RequireBrace("x,y}", GlobNocheck, {"x,y}"});
    RequireBrace("{a[1,2].txt,b.log}", 0, {"a1.txt", "a2.txt", "b.log"});
    RequireBrace("{a1\\,b}.txt", GlobNoescape, {});

    TestGlob empty{};
    Require(glob_nid_postfix("{}", GlobBrace | GlobNocheck, nullptr, &empty) == 0);
    Require(Paths(empty) == std::vector<std::string>{"{}"});
    globfree_nid_postfix(&empty);
}

void TestBraceNoMatch() {
    RequireBrace("{x,y}.none", 0, {});
    RequireBrace("{x,y}.none", GlobNocheck, {"{x,y}.none"});
    RequireBrace("{x,a1}.txt", GlobNocheck, {"a1.txt"});
    RequireBrace("{x,y}.none", GlobNomagic, {"{x,y}.none"});
    RequireBrace("{x*,y}.none", GlobNomagic, {});
    RequireBrace("{missing[,other}.none", GlobNomagic, {"{missing[,other}.none"});
    RequireBrace("{missing[1],other}.none", GlobNomagic, {});
}

void TestBraceAppend() {
    TestGlob glob{};
    Require(glob_nid_postfix("/anyps5-glob-test/b.log", 0, nullptr, &glob) == 0);
    Require(glob_nid_postfix("/anyps5-glob-test/{a2,a1}.txt", GlobBrace | GlobAppend, nullptr, &glob) == 0);
    const std::vector<std::string> expected = {"/anyps5-glob-test/b.log", "/anyps5-glob-test/a1.txt", "/anyps5-glob-test/a2.txt"};
    Require(Paths(glob) == expected && glob.matchc == 2);
    globfree_nid_postfix(&glob);
}

void TestQuote() {
    TestGlob glob{};
    const char* pattern = "/anyps5-glob-test/a\\1.txt";
    Require(glob_nid_postfix(pattern, GlobQuote, nullptr, &glob) == 0);
    Require(Paths(glob) == std::vector<std::string>{"/anyps5-glob-test/a1.txt"});
    Require((glob.flags & GlobQuote) != 0);
    globfree_nid_postfix(&glob);

    Require(glob_nid_postfix("/anyps5-glob-test/a\\*.txt", GlobQuote, nullptr, &glob) == GlobNomatch);
    globfree_nid_postfix(&glob);
    Require(glob_nid_postfix(pattern, GlobQuote | GlobNoescape, nullptr, &glob) == GlobNomatch);
    globfree_nid_postfix(&glob);
}

void TestUnknownBitsAreIgnored() {
    TestGlob glob{};
    constexpr int unknown = 0x7fffc000;
    Require(glob_nid_postfix("/anyps5-glob-test/a*.txt", unknown, nullptr, &glob) == 0);
    Require(glob.pathc == 2 && glob.flags == (unknown | GlobMagchar));
    globfree_nid_postfix(&glob);
}

}

int main() {
    ApplicationHeapInitialize_nid_no_patch(ApplicationEmptyProcessParameters_nid_no_patch());
    std::random_device random;
    const auto root = std::filesystem::temp_directory_path() /
        ("anyps5-glob-test-" + std::to_string(random()) + "-" + std::to_string(random()));
    Require(std::filesystem::create_directory(root));
    Create(root / "a1.txt");
    Create(root / "a2.txt");
    Create(root / "b.log");
    Create(root / ".hidden");
    Create(root / "{a1,a2}.md");
    Create(root / "{open");
    Require(std::filesystem::create_directory(root / "dir1"));
    Create(root / "dir1" / "x.txt");
    AddPathAlias_nid_no_patch("/anyps5-glob-test", root.string().c_str());

    TestWildcardAndSort(root);
    TestHiddenFilesNeedExplicitDot(root);
    TestNestedComponents(root);
    TestMarkAddsSlashToDirectories(root);
    TestTrailingSlashKeepsSlash(root);
    TestRepeatedSeparatorsAreKept(root);
    TestTrailingSlashMatchesDirectoriesOnly(root);
    TestNoMatchAndNocheck();
    TestBraces();
    TestTilde();
    TestLimit();
    TestAlternateDirectoryFunctions();
    TestBracketsAndMagic();
    TestErrnoIsKept();
    TestAppendAndDooffs();
    TestFailedPublishKeepsPreviousResults();
    TestNosortKeepsAllMatches();
    TestBraceChoices();
    TestBraceOrder();
    TestBraceLiterals();
    TestBraceNoMatch();
    TestBraceAppend();
    TestQuote();
    TestUnknownBitsAreIgnored();

    RemovePathAlias_nid_no_patch("/anyps5-glob-test");
    Require(std::filesystem::remove_all(root) > 0);
    return 0;
}
