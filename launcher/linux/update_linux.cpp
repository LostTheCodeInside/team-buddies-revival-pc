// update_linux.cpp - the launcher's updates from GitHub releases on Linux, as update.cpp does them on Windows:
// the signed SHA256SUMS.txt first (ECDSA P-256 over its SHA-256, the public key compiled in), then
// TeamBuddies-<version>-linux-x86_64.tar.gz, hashed as it arrives and installed only when its hash is the signed
// one, it holds only the files a release has (tools/package_linux.sh) and its CHANGELOG.md is the version the
// tag names. HTTPS comes from the system's libcurl and the signature check from its libcrypto (OpenSSL 3 or
// 1.1), both opened when needed: a system without them still runs the launcher, it just can't update. Files
// are swapped inside the game folder: the old file is kept as <name>.old (a hard link, or a copy on FAT) and the new one is renamed
// over it, so no file is ever missing; a step that fails puts every file back. The .old files and the update folder go at the next start.
// macOS: the same, with TeamBuddies-<version>-macos-arm64.tar.gz (tools/package_mac.sh), the system's libcurl
// (/usr/lib/libcurl.4.dylib) and, instead of libcrypto, CommonCrypto for SHA-256 and Security.framework for the
// signature (both always there).
#include "../update.h"
#include "../update_impl.h"
#include "../plat.h"
#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mutex>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#ifdef __APPLE__
#define __ASSERT_MACROS_DEFINE_VERSIONS_WITHOUT_UNDERSCORES 0 // no check()/verify() macros from Security.h
#include <CommonCrypto/CommonDigest.h>
#include <Security/Security.h>
#endif

extern char** environ;

#include "../release_key.inc"
#include "../editor_key.inc"

namespace {
using namespace upd;
using plat::from_utf8;
using plat::to_utf8;

// the package of this system in a release, TeamBuddies-<version>-<kPackage>.tar.gz
#ifdef __APPLE__
const char* const kPackage = "macos-arm64";
const wchar_t* const kNoPackage = L"the release has no macOS package";
#else
const char* const kPackage = "linux-x86_64";
const wchar_t* const kNoPackage = L"the release has no Linux package";
#endif

// ---------------------------------------------------------------- libcurl (only what is used; values from curl.h)
typedef void CURL;
struct curl_slist;
enum {
    CURLOPT_WRITEDATA = 10001, CURLOPT_URL = 10002, CURLOPT_USERAGENT = 10018, CURLOPT_HTTPHEADER = 10023,
    CURLOPT_PROTOCOLS_STR = 10318, CURLOPT_REDIR_PROTOCOLS_STR = 10319, CURLOPT_XFERINFODATA = 10057,
    CURLOPT_TIMEOUT = 13, CURLOPT_LOW_SPEED_LIMIT = 19, CURLOPT_LOW_SPEED_TIME = 20, CURLOPT_NOPROGRESS = 43,
    CURLOPT_FOLLOWLOCATION = 52, CURLOPT_MAXREDIRS = 68, CURLOPT_CONNECTTIMEOUT = 78, CURLOPT_NOSIGNAL = 99,
    CURLOPT_PROTOCOLS = 181, CURLOPT_REDIR_PROTOCOLS = 182,
    CURLOPT_WRITEFUNCTION = 20011, CURLOPT_XFERINFOFUNCTION = 20219,
    CURLINFO_RESPONSE_CODE = 0x200002,
    CURLPROTO_HTTP = 1, CURLPROTO_HTTPS = 2, CURL_GLOBAL_DEFAULT = 3,
};
struct Curl {
    bool ok = false;
    int (*global_init)(long);
    CURL* (*easy_init)();
    int (*easy_setopt)(CURL*, int, ...);
    int (*easy_perform)(CURL*);
    int (*easy_getinfo)(CURL*, int, ...);
    void (*easy_cleanup)(CURL*);
    curl_slist* (*slist_append)(curl_slist*, const char*);
    void (*slist_free_all)(curl_slist*);
} s_curl;

#ifndef __APPLE__ // macOS: CommonCrypto and Security.framework instead
// ---------------------------------------------------------------- libcrypto
typedef void EVP_PKEY;
typedef void EVP_MD_CTX;
typedef void EVP_MD;
struct Crypto {
    bool ok = false;
    EVP_PKEY* (*d2i_PUBKEY)(EVP_PKEY**, const unsigned char**, long);
    void (*EVP_PKEY_free)(EVP_PKEY*);
    EVP_MD_CTX* (*EVP_MD_CTX_new)();
    void (*EVP_MD_CTX_free)(EVP_MD_CTX*);
    const EVP_MD* (*EVP_sha256)();
    int (*EVP_DigestInit_ex)(EVP_MD_CTX*, const EVP_MD*, void*);
    int (*EVP_DigestUpdate)(EVP_MD_CTX*, const void*, size_t);
    int (*EVP_DigestFinal_ex)(EVP_MD_CTX*, unsigned char*, unsigned int*);
    int (*EVP_DigestVerifyInit)(EVP_MD_CTX*, void**, const EVP_MD*, void*, EVP_PKEY*);
    int (*EVP_DigestVerifyFinal)(EVP_MD_CTX*, const unsigned char*, size_t);
} s_crypto;
#endif

std::once_flag s_libs_once;
template <class T> bool sym(void* lib, const char* name, T& out) {
    out = lib ? (T)dlsym(lib, name) : nullptr;
    return out != nullptr;
}
void load_libs() {
#ifdef __APPLE__
    void* c = dlopen("/usr/lib/libcurl.4.dylib", RTLD_NOW | RTLD_LOCAL); // the system's (in the dyld cache)
#else
    void* c = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
    if (!c) c = dlopen("libcurl-gnutls.so.4", RTLD_NOW | RTLD_LOCAL);
#endif
    Curl& k = s_curl;
    k.ok = sym(c, "curl_global_init", k.global_init) && sym(c, "curl_easy_init", k.easy_init) && sym(c, "curl_easy_setopt", k.easy_setopt) &&
           sym(c, "curl_easy_perform", k.easy_perform) && sym(c, "curl_easy_getinfo", k.easy_getinfo) &&
           sym(c, "curl_easy_cleanup", k.easy_cleanup) && sym(c, "curl_slist_append", k.slist_append) && sym(c, "curl_slist_free_all", k.slist_free_all);
    if (k.ok) k.ok = k.global_init(CURL_GLOBAL_DEFAULT) == 0;
#ifndef __APPLE__
    void* o = dlopen("libcrypto.so.3", RTLD_NOW | RTLD_LOCAL);
    if (!o) o = dlopen("libcrypto.so.1.1", RTLD_NOW | RTLD_LOCAL);
    Crypto& x = s_crypto;
    x.ok = sym(o, "d2i_PUBKEY", x.d2i_PUBKEY) && sym(o, "EVP_PKEY_free", x.EVP_PKEY_free) && sym(o, "EVP_MD_CTX_new", x.EVP_MD_CTX_new) &&
           sym(o, "EVP_MD_CTX_free", x.EVP_MD_CTX_free) && sym(o, "EVP_sha256", x.EVP_sha256) && sym(o, "EVP_DigestInit_ex", x.EVP_DigestInit_ex) &&
           sym(o, "EVP_DigestUpdate", x.EVP_DigestUpdate) && sym(o, "EVP_DigestFinal_ex", x.EVP_DigestFinal_ex) &&
           sym(o, "EVP_DigestVerifyInit", x.EVP_DigestVerifyInit) && sym(o, "EVP_DigestVerifyFinal", x.EVP_DigestVerifyFinal);
#endif
}
bool libs(std::wstring& err) {
    std::call_once(s_libs_once, load_libs);
#ifdef __APPLE__
    if (!s_curl.ok) { err = L"the system's libcurl could not be loaded"; return false; }
#else
    if (!s_curl.ok) { err = L"libcurl is not installed (the system's libcurl4 package)"; return false; }
    if (!s_crypto.ok) { err = L"OpenSSL's libcrypto is not installed"; return false; }
#endif
    return true;
}

// ---------------------------------------------------------------- SHA-256
#ifdef __APPLE__
struct Sha256 {
    CC_SHA256_CTX ctx;
    bool ok = true;
    Sha256() { CC_SHA256_Init(&ctx); }
    void add(const void* p, size_t n) {
        const unsigned char* b = (const unsigned char*)p;
        while (n) { // CC_LONG is 32 bits
            const size_t k = std::min(n, (size_t)1 << 30);
            CC_SHA256_Update(&ctx, b, (CC_LONG)k);
            b += k;
            n -= k;
        }
    }
    std::string hex_digest() {
        unsigned char d[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256_Final(d, &ctx);
        return hex(d, 32);
    }
};
#else
struct Sha256 {
    EVP_MD_CTX* ctx = nullptr;
    bool ok = false;
    Sha256() {
        ctx = s_crypto.EVP_MD_CTX_new();
        ok = ctx && s_crypto.EVP_DigestInit_ex(ctx, s_crypto.EVP_sha256(), nullptr) == 1;
    }
    ~Sha256() { if (ctx) s_crypto.EVP_MD_CTX_free(ctx); }
    void add(const void* p, size_t n) { ok = ok && s_crypto.EVP_DigestUpdate(ctx, p, n) == 1; }
    std::string hex_digest() {
        unsigned char d[32];
        unsigned int n = 0;
        if (!ok || s_crypto.EVP_DigestFinal_ex(ctx, d, &n) != 1 || n != 32) return "";
        return hex(d, 32);
    }
};
#endif

// ---------------------------------------------------------------- HTTP
// test harness: TB_UPDATE_SERVER=http://127.0.0.1:<port> answers for both GitHub hosts (plain HTTP, this machine
// only); TB_UPDATE_TEST_KEY=<file> is then the public key signatures are checked with
bool test_server(std::string& base) {
    const char* s = getenv("TB_UPDATE_SERVER");
    const std::string pre = "http://127.0.0.1:";
    if (!s || std::string(s).rfind(pre, 0) != 0) return false;
    const int port = atoi(s + pre.size());
    if (port <= 0 || port > 65535) return false;
    base = pre + std::to_string(port);
    return true;
}
std::string api_base() { std::string b; return test_server(b) ? b : "https://api.github.com"; }
std::string web_base() { std::string b; return test_server(b) ? b : "https://github.com"; }

struct Get {
    CURL* h = nullptr;
    long long cap = 0, got = 0;
    std::string* mem = nullptr;
    FILE* file = nullptr;
    Sha256* hash = nullptr;
    UpdateProgress* progress = nullptr;
    bool failed = false; // too big, or the file couldn't be written
};
size_t on_data(char* p, size_t sz, size_t n, void* user) {
    Get& g = *(Get*)user;
    const size_t len = sz * n;
    long status = 0;
    s_curl.easy_getinfo(g.h, CURLINFO_RESPONSE_CODE, &status);
    if (status != 200) return len; // an error page: not kept
    g.got += (long long)len;
    if (g.got > g.cap) { g.failed = true; return 0; }
    if (g.mem) g.mem->append(p, len);
    else {
        if (fwrite(p, 1, len, g.file) != len) { g.failed = true; return 0; }
        if (g.hash) g.hash->add(p, len);
    }
    if (g.progress) g.progress->done = g.got;
    return len;
}
int on_progress(void* user, long long total, long long, long long, long long) {
    Get& g = *(Get*)user;
    if (g.progress && total > 0) g.progress->total = total;
    return 0;
}

// a GET (redirects followed, HTTPS only outside the harness); the body of a 200 to mem or to file (and hash).
// false if the request failed or broke off; status = the HTTP status (0 if none)
// api: 0 a plain GET, API_JSON GitHub's API, API_RAW a file through it as it is (contents/<path>)
const int API_JSON = 1, API_RAW = 2;

bool http_get(const std::string& url, int api, long long cap, long& status, std::string* mem, FILE* file = nullptr,
              Sha256* hash = nullptr, UpdateProgress* progress = nullptr) {
    status = 0;
    std::string b;
    const bool plain = test_server(b);
    Get g;
    g.h = s_curl.easy_init();
    if (!g.h) return false;
    g.cap = cap;
    g.mem = mem;
    g.file = file;
    g.hash = hash;
    g.progress = progress;
    curl_slist* headers = nullptr;
    if (api) {
        const char* accept =
            api == API_RAW ? "Accept: application/vnd.github.raw" : "Accept: application/vnd.github+json";
        headers = s_curl.slist_append(headers, accept);
        headers = s_curl.slist_append(headers, "X-GitHub-Api-Version: 2022-11-28");
    }
    CURL* h = g.h;
    s_curl.easy_setopt(h, CURLOPT_URL, url.c_str());
    s_curl.easy_setopt(h, CURLOPT_USERAGENT, "TeamBuddiesLauncher");
    if (headers) s_curl.easy_setopt(h, CURLOPT_HTTPHEADER, headers);
    // never anything but HTTPS (plain HTTP only to the harness's local server), redirects too
    const char* proto = plain ? "http" : "https";
    if (s_curl.easy_setopt(h, CURLOPT_PROTOCOLS_STR, proto) != 0 || s_curl.easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, proto) != 0) {
        const long mask = plain ? CURLPROTO_HTTP : CURLPROTO_HTTPS; // libcurl before 7.85
        s_curl.easy_setopt(h, CURLOPT_PROTOCOLS, mask);
        s_curl.easy_setopt(h, CURLOPT_REDIR_PROTOCOLS, mask);
    }
    s_curl.easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    s_curl.easy_setopt(h, CURLOPT_MAXREDIRS, 8L);
    s_curl.easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    s_curl.easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
    s_curl.easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L); // a stalled transfer: 30 s without a byte
    s_curl.easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 30L);
    if (api) s_curl.easy_setopt(h, CURLOPT_TIMEOUT, 60L);
    s_curl.easy_setopt(h, CURLOPT_WRITEFUNCTION, on_data);
    s_curl.easy_setopt(h, CURLOPT_WRITEDATA, &g);
    s_curl.easy_setopt(h, CURLOPT_XFERINFOFUNCTION, on_progress);
    s_curl.easy_setopt(h, CURLOPT_XFERINFODATA, &g);
    s_curl.easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    const int rc = s_curl.easy_perform(h);
    s_curl.easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    s_curl.easy_cleanup(h);
    if (headers) s_curl.slist_free_all(headers);
    return rc == 0 && !g.failed;
}

// ---------------------------------------------------------------- signature
bool base64(const std::string& in, std::vector<unsigned char>& out) {
    out.clear();
    unsigned v = 0;
    int bits = 0, pad = 0;
    for (char ch : in) {
        if (isspace((unsigned char)ch)) continue;
        int d;
        if (ch >= 'A' && ch <= 'Z') d = ch - 'A';
        else if (ch >= 'a' && ch <= 'z') d = ch - 'a' + 26;
        else if (ch >= '0' && ch <= '9') d = ch - '0' + 52;
        else if (ch == '+') d = 62;
        else if (ch == '/') d = 63;
        else if (ch == '=') { pad++; continue; }
        else return false;
        if (pad) return false; // data after the padding
        v = v << 6 | (unsigned)d;
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back((unsigned char)(v >> bits)); }
        if (out.size() > 96) return false;
    }
    return pad <= 2;
}
// a 32-byte big-endian number as a DER INTEGER
void der_int(std::vector<unsigned char>& o, const unsigned char* p) {
    int i = 0;
    while (i < 31 && p[i] == 0) i++;
    const bool lead = p[i] & 0x80;
    o.push_back(0x02);
    o.push_back((unsigned char)(32 - i + (lead ? 1 : 0)));
    if (lead) o.push_back(0);
    o.insert(o.end(), p + i, p + 32);
}

// sig_b64: base64 of the 64-byte ECDSA P-256 signature (r, s) of data's SHA-256 (tools/sign_release.ps1)
bool signature_ok(const std::string& data, const std::string& sig_b64, const unsigned char (&pub)[72] = k_release_key) {
    std::vector<unsigned char> key(pub, pub + 72);
    std::string b;
    if (test_server(b)) { // the harness's own key, only with its local server
        key.clear();
        if (const char* f = getenv("TB_UPDATE_TEST_KEY"))
            if (FILE* fp = fopen(f, "rbe")) {
                unsigned char k[72];
                if (fread(k, 1, 72, fp) == 72) key.assign(k, k + 72);
                fclose(fp);
            }
    }
    // BCRYPT_ECCPUBLIC_BLOB: "ECS1", 32, X, Y -> SubjectPublicKeyInfo of an uncompressed P-256 point
    if (key.size() != 72 || memcmp(key.data(), "ECS1\x20\0\0\0", 8) != 0) return false;
#ifndef __APPLE__
    static const unsigned char spki_head[] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06,
                                              0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00, 0x04};
    std::vector<unsigned char> spki(spki_head, spki_head + sizeof spki_head);
    spki.insert(spki.end(), key.begin() + 8, key.end());
#endif
    std::vector<unsigned char> raw;
    if (!base64(sig_b64, raw) || raw.size() != 64) return false;
    std::vector<unsigned char> body, der;
    der_int(body, raw.data());
    der_int(body, raw.data() + 32);
    der.push_back(0x30);
    der.push_back((unsigned char)body.size());
    der.insert(der.end(), body.begin(), body.end());
#ifdef __APPLE__
    // Security.framework: the key as its X9.63 point (04, X, Y), the signature as X9.62 (DER) over data's SHA-256
    std::vector<unsigned char> point(1, 0x04);
    point.insert(point.end(), key.begin() + 8, key.end());
    const void* attr_keys[] = {kSecAttrKeyType, kSecAttrKeyClass};
    const void* attr_vals[] = {kSecAttrKeyTypeECSECPrimeRandom, kSecAttrKeyClassPublic};
    CFDictionaryRef attrs = CFDictionaryCreate(nullptr, attr_keys, attr_vals, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDataRef kd = CFDataCreate(nullptr, point.data(), (CFIndex)point.size());
    CFDataRef md = CFDataCreate(nullptr, (const UInt8*)data.data(), (CFIndex)data.size());
    CFDataRef sd = CFDataCreate(nullptr, der.data(), (CFIndex)der.size());
    SecKeyRef pk = attrs && kd ? SecKeyCreateWithData(kd, attrs, nullptr) : nullptr;
    const bool ok = pk && md && sd && SecKeyVerifySignature(pk, kSecKeyAlgorithmECDSASignatureMessageX962SHA256, md, sd, nullptr);
    for (CFTypeRef r : {(CFTypeRef)pk, (CFTypeRef)sd, (CFTypeRef)md, (CFTypeRef)kd, (CFTypeRef)attrs})
        if (r) CFRelease(r);
    return ok;
#else
    const unsigned char* p = spki.data();
    EVP_PKEY* pk = s_crypto.d2i_PUBKEY(nullptr, &p, (long)spki.size());
    if (!pk) return false;
    EVP_MD_CTX* ctx = s_crypto.EVP_MD_CTX_new();
    const bool ok = ctx && s_crypto.EVP_DigestVerifyInit(ctx, nullptr, s_crypto.EVP_sha256(), nullptr, pk) == 1 &&
                    s_crypto.EVP_DigestUpdate(ctx, data.data(), data.size()) == 1 && s_crypto.EVP_DigestVerifyFinal(ctx, der.data(), der.size()) == 1;
    if (ctx) s_crypto.EVP_MD_CTX_free(ctx);
    s_crypto.EVP_PKEY_free(pk);
    return ok;
#endif
}

// ---------------------------------------------------------------- files
bool lexists(const std::string& p) {
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
}

// deletes path and everything under it; a link is removed itself, never followed
bool remove_tree(const std::string& path) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return unlink(path.c_str()) == 0;
    if (DIR* d = opendir(path.c_str())) {
        while (struct dirent* e = readdir(d))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) remove_tree(path + "/" + e->d_name);
        closedir(d);
    }
    return rmdir(path.c_str()) == 0;
}

// a file a release may hold (tools/package_linux.sh, tools/package_mac.sh): the programs, the docs, licenses/<name>
bool allowed(const std::string& rel) {
#ifdef __APPLE__
    static const char* top[] = {"TeamBuddies", "TeamBuddiesLauncher", "libSDL3.0.dylib", "libMoltenVK.dylib", "CHANGELOG.md", "LICENSE", "PLAYING.md", "README.txt"};
#else
    static const char* top[] = {"TeamBuddies", "TeamBuddiesLauncher", "libSDL3.so.0", "CHANGELOG.md", "LICENSE", "PLAYING.md", "README.txt"};
#endif
    for (const char* t : top)
        if (rel == t) return true;
    if (rel.size() <= 9 || rel.compare(0, 9, "licenses/") != 0 || rel.size() > 9 + 64) return false;
    for (size_t i = 9; i < rel.size(); i++)
        if (!(isalnum((unsigned char)rel[i]) || rel[i] == '.' || rel[i] == '-' || rel[i] == '_')) return false;
    return rel[9] != '.';
}

// the files under root + rel; false if there is anything but plain files and folders
bool list_tree(const std::string& root, const std::string& rel, std::vector<std::string>& out) {
    DIR* d = opendir((root + rel).c_str());
    if (!d) return false;
    bool ok = true;
    while (struct dirent* e = ok ? readdir(d) : nullptr) {
        const std::string n = e->d_name;
        if (n == "." || n == "..") continue;
#ifdef __APPLE__
        if (n.compare(0, 2, "._") == 0) continue; // macOS keeps attributes in these on a disk without them (exFAT); never installed
#endif
        struct stat st;
        if (lstat((root + rel + n).c_str(), &st) != 0) ok = false;
        else if (S_ISDIR(st.st_mode)) ok = rel.size() < 64 && list_tree(root, rel + n + "/", out);
        else if (S_ISREG(st.st_mode)) out.push_back(rel + n);
        else ok = false; // a link, a device, a pipe
        if (out.size() > 256) ok = false;
    }
    closedir(d);
    return ok;
}

std::string read_small(const std::string& path, size_t cap) {
    std::string s;
    if (FILE* f = fopen(path.c_str(), "rbe")) {
        char b[4096];
        size_t n;
        while (s.size() < cap && (n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
        fclose(f);
    }
    return s;
}

// unpacks the archive into dest with the system's tar (GNU tar and bsdtar both refuse absolute names and "..")
bool untar(const std::string& archive, const std::string& dest, std::wstring& err) {
    const char* tar = access("/usr/bin/tar", X_OK) == 0 ? "/usr/bin/tar" : access("/bin/tar", X_OK) == 0 ? "/bin/tar" : nullptr;
    if (!tar) { err = L"the system has no tar to unpack it"; return false; }
    const char* argv[] = {tar, "-xzf", archive.c_str(), "-C", dest.c_str(), "--no-same-owner", "--no-same-permissions", nullptr};
    pid_t pid = 0;
    if (posix_spawn(&pid, tar, nullptr, nullptr, const_cast<char* const*>(argv), environ) != 0) { err = L"couldn't start tar"; return false; }
    int st = 0;
    bool done = false;
    for (int i = 0; i < 120 * 20 && !done; i++) { // two minutes
        const pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) done = true;
        else if (r < 0 && errno != EINTR) break;
        else usleep(50000);
    }
    if (!done) { kill(pid, SIGKILL); waitpid(pid, &st, 0); }
    const bool ok = done && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    if (!ok) err = L"couldn't unpack the package";
    return ok;
}

// flushes a file to the disk before it is put in place (a crash mid-update leaves whole files)
void sync_file(const std::string& p) {
    const int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { fsync(fd); close(fd); }
}

// a second copy of a file, flushed to the disk; on failure nothing is left of it and errno says why
bool copy_file(const std::string& from, const std::string& to) {
    const int in = open(from.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0) return false;
    struct stat st = {};
    const int out = fstat(in, &st) == 0 ? open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600) : -1;
    bool ok = out >= 0;
    std::vector<char> buf(1 << 16);
    while (ok) {
        const ssize_t n = read(in, buf.data(), buf.size());
        if (n == 0) break;
        if (n < 0) { ok = errno == EINTR; continue; }
        for (ssize_t at = 0; ok && at < n;) {
            const ssize_t w = write(out, buf.data() + at, (size_t)(n - at));
            if (w > 0) at += w;
            else ok = w < 0 && errno == EINTR;
        }
    }
    if (ok) {
        fchmod(out, st.st_mode & 07777); // FAT keeps no mode
        ok = fsync(out) == 0;
    }
    int e = errno;
    close(in);
    if (out >= 0) {
        if (close(out) != 0 && ok) { ok = false; e = errno; }
        if (!ok) unlink(to.c_str());
    }
    errno = e;
    return ok;
}

// the old file gets a second name and the new one is renamed over it, so no file is missing at any moment: without
// libSDL3 neither the launcher nor the game starts, and nothing could put it back. On a file system without hard links
// (FAT, exFAT) the old file is copied to that name instead. Anything but a plain file is only renamed
bool keep_old(const std::string& target, const std::string& old) {
    unlink(old.c_str());
    if (linkat(AT_FDCWD, target.c_str(), AT_FDCWD, old.c_str(), 0) == 0) return true;
    struct stat st;
    if (lstat(target.c_str(), &st) == 0 && S_ISREG(st.st_mode)) return copy_file(target, old);
    return rename(target.c_str(), old.c_str()) == 0;
}
void put_back(const std::string& target, const std::string& old) {
    rename(old.c_str(), target.c_str()); // does nothing when both are still names of the same file
    if (lexists(target)) unlink(old.c_str());
}

// moves the staged files over the installed ones (the old ones kept as <name>.old until the next start); on any
// failure every file is put back as it was. The launcher goes last: if the swap is cut short (power loss), the old
// launcher is still there and offers the update again, which replaces every file
bool swap_in(const std::string& dir, const std::string& staging, std::vector<std::string> files, std::wstring& err) {
    std::stable_partition(files.begin(), files.end(), [](const std::string& rel) { return rel != "TeamBuddiesLauncher"; });
    struct Done { std::string target; bool had; };
    std::vector<Done> done;
    auto undo = [&] {
        for (auto it = done.rbegin(); it != done.rend(); ++it) {
            if (it->had) put_back(it->target, it->target + ".old");
            else unlink(it->target.c_str());
        }
    };
    for (const std::string& rel : files) {
        const std::string target = dir + rel, staged = staging + rel, old = target + ".old";
        const size_t sub = rel.find('/');
        if (sub != std::string::npos) mkdir((dir + rel.substr(0, sub)).c_str(), 0755);
        // the launcher (the last one, nothing after it can fail) is renamed straight over the old one: that is atomic,
        // so there is never a moment without a launcher to start
        const bool had = lexists(target) && rel != "TeamBuddiesLauncher";
        if (had && !keep_old(target, old)) {
            const int e = errno;
            undo();
            err = L"couldn't replace " + from_utf8(rel) + L" (" + from_utf8(strerror(e)) + L")";
            return false;
        }
        if (rename(staged.c_str(), target.c_str()) != 0) {
            const int e = errno;
            if (had) put_back(target, old);
            undo();
            err = L"couldn't replace " + from_utf8(rel) + L" (" + from_utf8(strerror(e)) + L")";
            return false;
        }
        done.push_back({target, had});
    }
    const int dfd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) { fsync(dfd); close(dfd); }
    return true;
}
} // namespace

// ---------------------------------------------------------------- the interface
bool update_latest(std::wstring& tag, std::wstring& err, std::string* notes, const std::wstring& installed) {
    tag.clear();
    if (notes) notes->clear();
    if (!libs(err)) return false;
    std::string body;
    long status = 0;
    if (!http_get(api_base() + "/repos/" + to_utf8(kRepo) + "/releases/latest", API_JSON, 1 << 20, status, &body)) {
        err = L"couldn't reach GitHub";
        return false;
    }
    if (status == 404) return true; // nothing released yet
    if (status != 200) {
        err = status == 403 || status == 429 ? L"GitHub is limiting requests, try again later" : L"GitHub answered " + std::to_wstring(status);
        return false;
    }
    const std::wstring t = from_utf8(json_field(body, "tag_name"));
    if (!valid_tag(t)) {
        err = L"GitHub's answer named no version";
        return false;
    }
    if (notes) { // what changed since this build: the CHANGELOG at that tag, as the Patch notes page shows it
        std::string md;
        long st = 0;
        if (update_newer(t, installed) &&
            http_get(api_base() + to_utf8(changelog_path(t)), API_RAW, 1 << 20, st, &md) && st == 200)
            *notes = changelog_notes(md, installed, t, kChangelogBytes);
        update_log(L"notes: %ls (CHANGELOG.md: status %d, %d bytes)",
                   notes->empty() ? L"the release's" : L"the CHANGELOG's", (int)st, (int)md.size());
        if (notes->empty()) *notes = release_notes(body, 4096); // none for this tag: the release's own
    }
    tag = t;
    return true;
}

bool update_install(const std::wstring& wdir, const std::wstring& wtag, UpdateProgress& progress, std::wstring& err) {
    progress.phase = UPH_DOWNLOAD;
    progress.done = progress.total = 0;
    if (!valid_tag(wtag)) { err = L"the release's name is not a version"; return false; }
    if (!libs(err)) return false;
    const std::string dir = to_utf8(wdir), tag = ascii(wtag), ver = ascii(without_v(wtag)); // valid_tag: plain ASCII
    const std::string work = dir + "update/", unpacked = work + "files/";
    const std::string top = "TeamBuddies-" + ver + "-" + kPackage, name = top + ".tar.gz", archive = work + name;
    remove_tree(dir + "update");
    if (mkdir(work.c_str(), 0755) != 0) { err = L"can't write to the game folder"; return false; }

    // the signed list of hashes first: nothing big is fetched for a release that isn't ours
    const std::string base = web_base() + "/" + to_utf8(kRepo) + "/releases/download/" + tag + "/";
    std::string sums, sig;
    long status = 0;
    if (!http_get(base + "SHA256SUMS.txt", false, 64 << 10, status, &sums) || status != 200) {
        err = status == 404 ? L"the release has no SHA256SUMS.txt" : L"couldn't download the release";
        return false;
    }
    if (!http_get(base + "SHA256SUMS.txt.sig", false, 4 << 10, status, &sig) || status != 200) {
        err = status == 404 ? L"the release is not signed" : L"couldn't download the release";
        return false;
    }
    if (!signature_ok(sums, sig)) { err = L"the release's signature is not valid"; return false; }
    const std::string want = listed_hash(sums, name);
    if (want.empty()) { err = kNoPackage; return false; }
    update_log(L"signature ok, %ls %ls", from_utf8(name).c_str(), from_utf8(want).c_str());

    // the package, hashed as it arrives
    FILE* f = fopen((archive + ".part").c_str(), "wbe");
    if (!f) { err = L"can't write to the game folder"; return false; }
    Sha256 hash;
    const bool fetched = hash.ok && http_get(base + name, false, 512ll << 20, status, nullptr, f, &hash, &progress) && status == 200;
    const bool written = fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (!fetched || !written) { err = L"couldn't download the release"; return false; }
    if (hash.hex_digest() != want) { err = L"the download is damaged (not the signed file)"; return false; }
    if (rename((archive + ".part").c_str(), archive.c_str()) != 0) { err = L"can't write to the game folder"; return false; }

    // unpack it, and look at every file before anything is replaced
    progress.phase = UPH_CHECK;
    if (mkdir(unpacked.c_str(), 0755) != 0) { err = L"can't write to the game folder"; return false; }
    if (!untar(archive, unpacked, err)) return false;
    std::vector<std::string> all;
    if (!list_tree(unpacked, "", all)) { err = L"the package holds something other than files"; return false; }
    std::vector<std::string> files;
    for (const std::string& rel : all) {
        if (rel.compare(0, top.size() + 1, top + "/") != 0) { err = L"the package holds an unexpected file: " + from_utf8(rel); return false; }
        files.push_back(rel.substr(top.size() + 1));
    }
    const std::string staging = unpacked + top + "/";
    for (const std::string& rel : files)
        if (!allowed(rel)) { err = L"the package holds an unexpected file: " + from_utf8(rel); return false; }
    for (const char* need : {"TeamBuddies", "TeamBuddiesLauncher", "CHANGELOG.md"})
        if (std::find(files.begin(), files.end(), need) == files.end()) {
            err = L"the package has no " + from_utf8(need);
            return false;
        }
    const std::string packaged = changelog_version(read_small(staging + "CHANGELOG.md", 1 << 20));
    if (packaged != ver) { err = L"the package is version " + (packaged.empty() ? std::wstring(L"?") : from_utf8(packaged)) + L", not " + from_utf8(ver); return false; }
    for (const std::string& rel : files) {
        chmod((staging + rel).c_str(), rel == "TeamBuddies" || rel == "TeamBuddiesLauncher" ? 0755 : 0644);
        sync_file(staging + rel);
    }

    int gate = UPG_IDLE;
    if (!progress.gate.compare_exchange_strong(gate, UPG_REPLACING)) { err = L"the launcher was closed"; return false; }
    progress.phase = UPH_REPLACE;
    const bool swapped = swap_in(dir, staging, files, err);
    progress.gate = UPG_IDLE;
    if (!swapped) return false;
    update_log(L"installed %ls (%d files)", from_utf8(ver).c_str(), (int)files.size());
    return true;
}

bool editor_latest(std::wstring& tag, std::wstring& err) {
    tag.clear();
    if (!libs(err)) return false;
    std::string body;
    long status = 0;
    if (!http_get(api_base() + "/repos/" + to_utf8(kEditorRepo) + "/releases/latest", API_JSON, 1 << 20, status, &body)) {
        err = L"couldn't reach GitHub";
        return false;
    }
    if (status == 404) return true; // nothing released yet
    if (status != 200) {
        err = status == 403 || status == 429 ? L"GitHub is limiting requests, try again later" : L"GitHub answered " + std::to_wstring(status);
        return false;
    }
    const std::wstring t = from_utf8(json_field(body, "tag_name"));
    if (!valid_tag(t)) { err = L"GitHub's answer named no version"; return false; }
    tag = t;
    return true;
}

bool editor_download(const std::wstring& wtag, const std::wstring& wpath, UpdateProgress& progress, std::wstring& err) {
    progress.phase = UPH_DOWNLOAD;
    progress.done = progress.total = 0;
    if (!valid_tag(wtag)) { err = L"the release's name is not a version"; return false; }
    if (!libs(err)) return false;
    const std::string path = to_utf8(wpath), name = editor_package(wtag);
    const std::string base = web_base() + "/" + to_utf8(kEditorRepo) + "/releases/download/" + ascii(wtag) + "/";
    std::string sums;
    long status = 0;
    if (!http_get(base + "SHA256SUMS.txt", false, 64 << 10, status, &sums) || status != 200) {
        err = status == 404 ? L"the release has no SHA256SUMS.txt" : L"couldn't download the editor";
        return false;
    }
    std::string sig;
    if (!http_get(base + "SHA256SUMS.txt.sig", false, 4 << 10, status, &sig) || status != 200) {
        err = status == 404 ? L"the editor's release is not signed" : L"couldn't download the editor";
        return false;
    }
    if (!signature_ok(sums, sig, k_editor_key)) { err = L"the editor's signature is not valid"; return false; }
    const std::string want = listed_hash(sums, name);
    if (want.empty()) { err = L"the editor's release has nothing for this system"; return false; }
    FILE* f = fopen((path + ".part").c_str(), "wbe");
    if (!f) { err = L"can't write to the game folder"; return false; }
    Sha256 hash;
    const bool fetched = hash.ok && http_get(base + name, false, 512ll << 20, status, nullptr, f, &hash, &progress) && status == 200;
    const bool written = fflush(f) == 0;
    fclose(f);
    if (!fetched || !written) { unlink((path + ".part").c_str()); err = L"couldn't download the editor"; return false; }
    if (hash.hex_digest() != want) { unlink((path + ".part").c_str()); err = L"the download is damaged (not the listed file)"; return false; }
    if (rename((path + ".part").c_str(), path.c_str()) != 0) { err = L"can't write to the game folder"; return false; }
    update_log(L"editor %ls downloaded (%ls)", wtag.c_str(), from_utf8(want).c_str());
    return true;
}

bool update_cleanup(const std::wstring& wdir) {
    const std::string dir = to_utf8(wdir);
    bool clean = true;
    for (const char* sub : {"", "licenses/"}) {
        DIR* d = opendir((dir + sub).c_str());
        if (!d) continue;
        std::vector<std::string> old;
        while (struct dirent* e = readdir(d)) {
            const std::string n = e->d_name;
            if (n.size() > 4 && n.compare(n.size() - 4, 4, ".old") == 0 && allowed(sub + n.substr(0, n.size() - 4))) old.push_back(n);
        }
        closedir(d);
        for (const std::string& n : old) {
            struct stat st;
            const std::string p = dir + sub + n, target = p.substr(0, p.size() - 4);
            if (lstat(p.c_str(), &st) != 0 || !(S_ISREG(st.st_mode) || S_ISLNK(st.st_mode))) continue;
            // an install cut off between its two renames: the .old file is the only copy, so it goes back
            if (!lexists(target)) {
                if (rename(p.c_str(), target.c_str()) != 0) clean = false;
            } else if (unlink(p.c_str()) != 0) clean = false;
        }
    }
    if (!remove_tree(dir + "update")) clean = false;
    return clean;
}

void update_log(const wchar_t* fmt, ...) {
    const char* path = getenv("TB_UPDATE_LOG");
    if (!path) return;
    wchar_t buf[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    const int n = vswprintf(buf, sizeof buf / sizeof buf[0], fmt, ap);
    va_end(ap);
    if (n < 0) buf[sizeof buf / sizeof buf[0] - 1] = 0; // too long: what fitted
    if (FILE* f = fopen(path, "ae")) {
        fprintf(f, "[%d] %s\n", (int)getpid(), to_utf8(buf).c_str());
        fclose(f);
    }
}
