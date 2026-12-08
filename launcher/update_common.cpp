// update_common.cpp - the updater's text handling, the same on both systems: versions, tags, GitHub's JSON,
// SHA256SUMS.txt and the CHANGELOG.md version.
#include "update.h"
#include "update_impl.h"
#include <algorithm>
#include <cctype>
#include <cwctype>

namespace upd {
const wchar_t* const kRepo = L"LostTheCodeInside/team-buddies-revival-pc";
const wchar_t* const kEditorRepo = L"mattiadelfranco/teambuddies-level-editor";

std::string editor_package(const std::wstring& tag) {
#if defined(_WIN32)
    const char* sys = "windows-x86_64";
#elif defined(__APPLE__) && defined(__aarch64__)
    const char* sys = "macos-arm64";
#elif defined(__APPLE__)
    const char* sys = "macos-x86_64";
#else
    const char* sys = "linux-x86_64";
#endif
    return "teambuddies-editor-" + ascii(without_v(tag)) + "-" + sys + ".zip";
}

std::vector<int> version_parts(const std::wstring& v) {
    std::vector<int> p;
    size_t i = !v.empty() && (v[0] == L'v' || v[0] == L'V') ? 1 : 0;
    while (i < v.size() && iswdigit(v[i]) && p.size() < 8) {
        int n = 0;
        while (i < v.size() && iswdigit(v[i])) n = std::min(n * 10 + (v[i++] - L'0'), 1000000);
        p.push_back(n);
        if (i < v.size() && v[i] == L'.') i++;
        else break;
    }
    return p;
}

bool valid_tag(const std::wstring& t) {
    if (t.empty() || t.size() > 40 || version_parts(t).empty()) return false;
    for (wchar_t c : t)
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'.' || c == L'-' || c == L'+' || c == L'_'))
            return false;
    return true;
}

std::wstring without_v(const std::wstring& t) { return !t.empty() && (t[0] == L'v' || t[0] == L'V') ? t.substr(1) : t; }

std::string ascii(const std::wstring& w) { return std::string(w.begin(), w.end()); }

// \" and \\ are unescaped, nothing else
std::string json_field(const std::string& j, const char* key) {
    int depth = 0;
    bool value = false; // after "key": at depth 1
    std::string s, last_key;
    for (size_t i = 0; i < j.size(); i++) {
        const char c = j[i];
        if (c == '"') {
            s.clear();
            for (i++; i < j.size() && j[i] != '"'; i++) {
                if (j[i] == '\\' && i + 1 < j.size()) i++;
                s += j[i];
            }
            if (depth != 1) continue;
            if (!value) last_key = s;
            else if (last_key == key) return s;
            else value = false;
        } else if (c == ':' && depth == 1) value = true;
        else if (c == ',' && depth == 1) value = false;
        else if (c == '{' || c == '[') depth++;
        else if (c == '}' || c == ']') depth--;
    }
    return "";
}

std::string listed_hash(const std::string& sums, const std::string& name) {
    size_t p = 0;
    while (p < sums.size()) {
        size_t e = sums.find('\n', p);
        std::string ln = sums.substr(p, e == std::string::npos ? std::string::npos : e - p);
        p = e == std::string::npos ? sums.size() : e + 1;
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        if (ln.size() != 66 + name.size() || ln.compare(64, 2, "  ") != 0 || ln.compare(66, std::string::npos, name) != 0) continue;
        std::string h = ln.substr(0, 64);
        for (char& c : h) {
            c = (char)tolower((unsigned char)c);
            if (!isxdigit((unsigned char)c)) return "";
        }
        return h;
    }
    return "";
}

std::string hex(const unsigned char* p, size_t n) {
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}

std::string changelog_version(const std::string& text) {
    size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        if (e - p > 3 && text.compare(p, 3, "## ") == 0 && isdigit((unsigned char)text[p + 3])) {
            size_t n = p + 3;
            while (n < e && !isspace((unsigned char)text[n])) n++;
            return text.substr(p + 3, n - p - 3);
        }
        p = e + 1;
    }
    return "";
}

// ---------------------------------------------------------------- a release's notes, for the launcher's pop-up
namespace {
const size_t kNoteChars = 16384; // of GitHub's text decoded: plenty for 4 KB of notes, a bound on the work
const size_t kLineChars = 1024;  // of one line

void put_utf8(std::string& o, char32_t c) {
    if (c < 0x80) o += (char)c;
    else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    else {
        o += (char)(0xF0 | (c >> 18));
        o += (char)(0x80 | ((c >> 12) & 0x3F));
        o += (char)(0x80 | ((c >> 6) & 0x3F));
        o += (char)(0x80 | (c & 0x3F));
    }
}

// the UTF-8 character at s[i] (i moves past it); a broken one is U+FFFD
char32_t get_utf8(const std::string& s, size_t& i) {
    const unsigned char c = (unsigned char)s[i++];
    if (c < 0x80) return c;
    const int n = c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : 0;
    if (!n) return 0xFFFD;
    char32_t v = c & (0x3F >> n);
    for (int k = 0; k < n; k++) {
        if (i >= s.size() || ((unsigned char)s[i] & 0xC0) != 0x80) return 0xFFFD;
        v = v << 6 | ((unsigned char)s[i++] & 0x3F);
    }
    const char32_t least[4] = {0, 0x80, 0x800, 0x10000};
    return v < least[n] || v > 0x10FFFF || (v >= 0xD800 && v < 0xE000) ? 0xFFFD : v;
}

// four hex digits at j[i] (i moves past them)
bool hex4(const std::string& j, size_t& i, size_t e, char32_t& v) {
    if (i > e || e - i < 4) return false;
    v = 0;
    for (int k = 0; k < 4; k++) {
        const char h = j[i + k];
        const int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | (char32_t)d;
    }
    i += 4;
    return true;
}

// the JSON string j[i, e) (between its quotes), escapes decoded
std::u32string json_decode(const std::string& j, size_t i, size_t e) {
    std::u32string o;
    while (i < e && o.size() < kNoteChars) {
        if (j[i] != '\\') { o += get_utf8(j, i); continue; }
        if (++i >= e) break;
        const char c = j[i++];
        if (c == 'n') o += U'\n';
        else if (c == 't') o += U'\t';
        else if (c == 'r') o += U'\r';
        else if (c == 'b' || c == 'f') {}
        else if (c == 'u') {
            char32_t v;
            if (!hex4(j, i, e, v)) { o += 0xFFFD; continue; }
            if (v >= 0xD800 && v < 0xDC00) { // the first half of a pair
                char32_t lo = 0;
                const size_t back = i;
                if (e - i >= 6 && j[i] == '\\' && j[i + 1] == 'u' && (i += 2, hex4(j, i, e, lo)) && lo >= 0xDC00 && lo < 0xE000)
                    v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                else { i = back; v = 0xFFFD; }
            } else if (v >= 0xDC00 && v < 0xE000) v = 0xFFFD;
            o += v;
        } else o += (char32_t)(unsigned char)c; // \" \\ \/ (and anything else) as itself
    }
    return o;
}

// the string value of key in the outermost object, decoded; false if there is none (or it is not a string)
bool json_text(const std::string& j, const char* key, std::u32string& out) {
    int depth = 0;
    bool value = false; // after "key": at depth 1
    std::string last_key;
    for (size_t i = 0; i < j.size(); i++) {
        const char c = j[i];
        if (c == '"') {
            const size_t a = ++i;
            for (; i < j.size() && j[i] != '"'; i++)
                if (j[i] == '\\') i++;
            const size_t e = std::min(i, j.size());
            if (depth != 1) continue;
            if (!value) { last_key = j.substr(a, e - a); continue; }
            value = false;
            if (last_key == key) { out = json_decode(j, a, e); return true; }
        } else if (c == ':' && depth == 1) value = true;
        else if (c == ',' && depth == 1) value = false;
        else if (c == '{' || c == '[') depth++;
        else if (c == '}' || c == ']') depth--;
    }
    return false;
}

// never drawn: control characters, and the invisible ones (zero-width, joiners, direction marks and overrides,
// tags, variation selectors, fillers), which could hide or reorder what the notes say
bool hidden_char(char32_t c) {
    return c < 0x20 || (c >= 0x7F && c < 0xA0) || c == 0xAD || c == 0x34F || c == 0x61C || c == 0x115F || c == 0x1160 ||
           c == 0x17B4 || c == 0x17B5 || (c >= 0x180B && c <= 0x180F) || (c >= 0x200B && c <= 0x200F) ||
           (c >= 0x2028 && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0x3164 || (c >= 0xFE00 && c <= 0xFE0F) ||
           c == 0xFEFF || c == 0xFFA0 || (c >= 0xFFF0 && c <= 0xFFFB) || (c >= 0xE0000 && c <= 0xE0FFF);
}

bool ascii_punct(char32_t c) { return c < 0x80 && std::ispunct((int)c); }
bool ascii_alpha(char32_t c) { return c < 0x80 && std::isalpha((int)c); }

// one line's inline markdown: [text](link) and ![text](image) keep the text, <https://...> its address; emphasis
// and code marks, ~~ and HTML tags go; \* and the like are the character itself
std::u32string inline_plain(const std::u32string& s) {
    std::u32string o;
    size_t skip_at = std::u32string::npos, skip_to = 0; // a link's "](...)" after its text
    for (size_t i = 0; i < s.size(); i++) {
        if (i == skip_at) { i = skip_to; skip_at = std::u32string::npos; continue; }
        const char32_t c = s[i];
        if (c == U'\\' && i + 1 < s.size() && ascii_punct(s[i + 1])) { o += s[++i]; continue; }
        if (c == U'`' || c == U'*') continue;
        if (c == U'~' && i + 1 < s.size() && s[i + 1] == U'~') { i++; continue; }
        if (c == U'!' && i + 1 < s.size() && s[i + 1] == U'[') continue;
        if (c == U'[' && skip_at == std::u32string::npos) {
            const size_t mid = s.find(U"](", i + 1);
            const size_t end = mid == std::u32string::npos ? mid : s.find(U')', mid + 2);
            if (end != std::u32string::npos) { skip_at = mid; skip_to = end; continue; }
        }
        if (c == U'<' && i + 1 < s.size() && (s[i + 1] == U'/' || s[i + 1] == U'!' || ascii_alpha(s[i + 1]))) {
            const size_t end = s.find(U'>', i + 1);
            if (end != std::u32string::npos) {
                const std::u32string in = s.substr(i + 1, end - i - 1);
                if (in.compare(0, 7, U"http://") == 0 || in.compare(0, 8, U"https://") == 0) o += in;
                i = end;
                continue;
            }
        }
        o += c;
    }
    return o;
}

void trim(std::u32string& s) {
    const size_t a = s.find_first_not_of(U' ');
    if (a == std::u32string::npos) { s.clear(); return; }
    s.erase(0, a);
    while (!s.empty() && s.back() == U' ') s.pop_back();
}

// markdown as the pop-up's plain text (release_notes); versions: a "## " heading stays one (a CHANGELOG's version)
std::string plain_notes(const std::u32string& body, size_t max_bytes, bool versions) {
    std::string out, last;      // last: the kind of line put out last ("" blank or nothing yet, "- ", "p")
    bool fence = false;
    size_t p = 0;
    while (p < body.size()) {
        size_t e = body.find(U'\n', p);
        if (e == std::u32string::npos) e = body.size();
        std::u32string ln;
        for (size_t i = p; i < e && ln.size() < kLineChars; i++) {
            const char32_t c = body[i] == U'\t' ? U' ' : body[i];
            if (!hidden_char(c)) ln += c;
        }
        p = e + 1;
        const size_t indent = ln.find_first_not_of(U' ');
        trim(ln);
        if (ln.empty()) {
            if (!last.empty() && out.size() < max_bytes) out += '\n';
            last.clear();
            continue;
        }
        if (ln.compare(0, 3, U"```") == 0 || ln.compare(0, 3, U"~~~") == 0) { fence = !fence; continue; }
        std::string kind = "p", prefix;
        if (!fence) {
            if (ln[0] == U'#') { // a heading, any level
                const size_t h = ln.find_first_not_of(U'#');
                if (h != std::u32string::npos && h <= 6 && ln[h] == U' ') {
                    ln.erase(0, h + 1);
                    kind = prefix = versions && h == 2 ? "## " : "### ";
                }
            }
            while (!ln.empty() && ln[0] == U'>') { ln.erase(0, 1); trim(ln); } // a quote: its text
            bool rule = ln.size() >= 3;
            for (char32_t c : ln) rule = rule && (c == ln[0] && (c == U'-' || c == U'*' || c == U'_'));
            if (rule) continue;
            if (ln.size() > 1 && (ln[0] == U'-' || ln[0] == U'*' || ln[0] == U'+') && ln[1] == U' ') {
                ln.erase(0, 2);
                kind = prefix = "- ";
            } else if (kind == "p" && last == "- " && indent >= 2) prefix = "  "; // the bullet's text goes on
            ln = inline_plain(ln);
            trim(ln);
            if (ln.empty()) continue;
        }
        std::string line = prefix;
        for (char32_t c : ln) put_utf8(line, c);
        line += '\n';
        if ((kind == "### " || kind == "## ") && !last.empty()) line = "\n" + line;
        if (out.size() + line.size() > max_bytes) { // cut: what is left is on the release page
            if (!out.empty() && out.back() != '\n') out += '\n';
            if (!last.empty()) out += '\n';
            put_utf8(out, 0x2026);
            out += '\n';
            break;
        }
        out += line;
        last = prefix == "  " ? "- " : kind;
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}
} // namespace

std::string release_notes(const std::string& json, size_t max_bytes) {
    std::u32string body;
    return json_text(json, "body", body) ? plain_notes(body, max_bytes, false) : "";
}

std::string changelog_notes(const std::string& md, const std::wstring& installed, const std::wstring& tag,
                            size_t max_bytes) {
    const size_t kKeptChars = 65536; // of the sections wanted, decoded: far more than max_bytes of text
    const bool known = !version_parts(installed).empty();
    std::u32string kept;
    bool in = false, fence = false, has_tag = false;
    size_t p = 0;
    while (p < md.size() && kept.size() < kKeptChars) {
        size_t e = md.find('\n', p);
        if (e == std::string::npos) e = md.size();
        const size_t a = md.find_first_not_of(" \t", p);
        const bool fence_line = a < e && e - a >= 3 && (md.compare(a, 3, "```") == 0 || md.compare(a, 3, "~~~") == 0);
        if (!fence && e - p > 3 && md.compare(p, 3, "## ") == 0) { // "## 0.9.0 - 2026-12-05"; "## Unreleased" is not
            std::wstring v;                                         // one (only its digits count)
            for (size_t n = p + 3; n < e && v.size() < 40 && !isspace((unsigned char)md[n]); n++)
                v += (wchar_t)(unsigned char)md[n];
            const bool version = isdigit((unsigned char)md[p + 3]) && !update_newer(v, tag);
            const bool is_tag = version && !update_newer(tag, v);
            has_tag = has_tag || is_tag;
            in = version && (is_tag || (known && update_newer(v, installed)));
        } else if (!fence && e - p >= 2 && md.compare(p, 2, "# ") == 0) in = false; // the title
        if (fence_line) fence = !fence;
        for (size_t i = p; in && i < e && kept.size() < kKeptChars;) kept += get_utf8(md, i);
        if (in) kept += U'\n';
        p = e + 1;
    }
    return has_tag ? plain_notes(kept, max_bytes, true) : "";
}

std::wstring changelog_path(const std::wstring& tag) {
    std::wstring ref; // a '+' in a query is a space
    for (wchar_t c : tag) ref += c == L'+' ? std::wstring(L"%2B") : std::wstring(1, c);
    return std::wstring(L"/repos/") + kRepo + L"/contents/CHANGELOG.md?ref=" + ref;
}
} // namespace upd

bool update_newer(const std::wstring& a, const std::wstring& b) {
    std::vector<int> x = upd::version_parts(a), y = upd::version_parts(b);
    size_t n = std::max(x.size(), y.size());
    x.resize(n);
    y.resize(n);
    return x > y;
}

std::wstring update_release_page() { return std::wstring(L"https://github.com/") + upd::kRepo + L"/releases/latest"; }
