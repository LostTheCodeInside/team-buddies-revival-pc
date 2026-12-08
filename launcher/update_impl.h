// update_impl.h - the parts of the updater both systems share (update_common.cpp); the downloads, the signature
// check and the install are per system (update.cpp on Windows, linux/update_linux.cpp on Linux).
#pragma once
#include <string>
#include <vector>

namespace upd {
extern const wchar_t* const kRepo; // GitHub: where releases are published
extern const wchar_t* const kEditorRepo; // the level editor's releases
// the editor's zip for this system in release tag (a valid_tag): teambuddies-editor-<version>-<system>.zip
std::string editor_package(const std::wstring& tag);

// "v0.12.3" -> {0, 12, 3}; whatever follows the numbers ("-rc1") is ignored
std::vector<int> version_parts(const std::wstring& v);
// a tag we are willing to show and put in a URL: v1.2.3 style, short, plain characters
bool valid_tag(const std::wstring& t);
std::wstring without_v(const std::wstring& t);
std::string ascii(const std::wstring& w); // only for checked names
// the string value of a key of the outermost JSON object ("" if missing)
std::string json_field(const std::string& j, const char* key);
// the SHA-256 (lowercase hex) SHA256SUMS.txt lists for name ("hash  name" lines), "" if none
std::string listed_hash(const std::string& sums, const std::string& name);
std::string hex(const unsigned char* p, size_t n);
// the newest released version in a CHANGELOG.md's text ("## 0.3.0 - 2026-11-30"), "" if none
std::string changelog_version(const std::string& text);
// the release's notes in GitHub's JSON ("body", markdown) as plain text for the launcher's pop-up: "### " headings,
// "- " bullets and paragraphs; links keep their text, emphasis, code marks, images and HTML tags go, control and
// invisible characters (zero-width, direction marks) too; at most max_bytes of UTF-8, cut at a line and ended with
// an ellipsis line. "" if there are none. The text is still untrusted: it is only ever drawn as text.
std::string release_notes(const std::string& json, size_t max_bytes);
// what changed up to release tag, from that release's CHANGELOG.md (markdown, as the repository has it at the tag),
// for the pop-up: each "## x.y.z" section newer than installed, up to and including tag's, newest first, as the
// Patch notes page shows them ("## " version headings, the rest as release_notes makes it). "" if tag's own
// section is missing (show the release's notes then). installed unknown (""): tag's section only.
std::string changelog_notes(const std::string& md, const std::wstring& installed, const std::wstring& tag,
                            size_t max_bytes);
// the API path of CHANGELOG.md at tag (a valid_tag); GET it with the raw media type for the file itself
std::wstring changelog_path(const std::wstring& tag);
const size_t kChangelogBytes = 8192; // of changelog_notes for the pop-up: room for a few versions
} // namespace upd
