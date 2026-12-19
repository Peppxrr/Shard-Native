// Files a theme uses: from the web through a made-up server (no test uses the
// network), and prepared for RmlUi. Also layout.rml.
#include "theme_tests.h"

#include "themes/css/value.h"
#include "themes/file_kind.h"
#include "themes/layout.h"
#include "themes/remote/remote_files.h"
#include "themes/theme_files.h"
#include "themes/theme_fonts.h"

#include "fake_transport.h"

#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace shard::ui::themes;
using themetest::FakeTransport;
namespace fs = std::filesystem;

namespace {

using shardtest::writeFile;

constexpr const char* kPng = "\x89PNG\r\n\x1a\n and so on";

void testAddresses()
{
  const auto allowed = [](const char* text) {
    const auto url = parseHttpsUrl(text);
    return url ? url->text() : std::string("refused");
  };
  CHECK_EQ(allowed("https://example.com/a/b.css?v=2#part"), "https://example.com/a/b.css?v=2");
  CHECK_EQ(allowed("HTTPS://Example.COM"), "https://example.com/");
  CHECK_EQ(allowed("https://example.com:443/x"), "https://example.com/x");
  CHECK_EQ(allowed("https://example.com?q=a b"), "https://example.com/?q=a%20b");
  CHECK_EQ(allowed("https://fonts.example.com/css2?family=A:wght@400;700&b=\xC3\xA9"), "https://fonts.example.com/css2?family=A:wght@400;700&b=%C3%A9");
  for (const char* bad : {"http://example.com/a.css", "ftp://example.com/", "file:///C:/Windows/win.ini", "//example.com/a", "example.com/a", "", "https://",
                          "https:///a", "https://localhost/a", "https://printer/a", "https://nas.local/a", "https://router.lan/", "https://db.internal/",
                          "https://pc.localdomain/", "https://a.private/", "https://a.test/", "https://a.invalid/", "https://abc.onion/",
                          "https://127.0.0.1/", "https://127.1/", "https://2130706433/", "https://0x7f.0.0.0x1/", "https://[::1]/", "https://user@example.com/",
                          "https://user:pw@example.com/", "https://example.com:8443/", "https://example.com.:80/", "https://example.com./", "https://exa mple.com/",
                          "https://example.com\\@evil.com/", "https://-a.example.com/", "https://a..example.com/", "https://example.com/a\r\nHost: evil", "https://ex%61mple.com/",
                          "https://example.com/a\\b", "javascript:alert(1)", "\\\\server\\share\\a.png"})
    CHECK_EQ(allowed(bad), "refused");
  CHECK_EQ(allowed(("https://example.com/" + std::string(3000, 'a')).c_str()), "refused");
}

struct Web {
  explicit Web(const fs::path& folder) : files(folder, std::make_unique<FakeTransport>(server), [this] { return now; }) {}

  std::string fetch(const std::string& url, RemoteKind kind = RemoteKind::Asset)
  {
    try {
      return files.fetch(url, kind, budget, cancelled);
    } catch (const std::exception& error) {
      return std::string("error: ") + error.what();
    }
  }

  FakeTransport::Server server;
  int64_t now = 1'000'000'000'000;
  std::atomic<bool> cancelled{false};
  RemoteBudget budget;
  RemoteFiles files;
};

void testDownloads(const fs::path& folder)
{
  Web web(folder / "web");
  auto& pages = web.server.pages;
  pages["https://example.com/a.png"] = {200, "", kPng};
  CHECK(!web.files.cached("https://example.com/a.png", RemoteKind::Asset));
  CHECK_EQ(web.fetch("https://example.com/a.png"), kPng);
  CHECK_EQ(*web.files.cached("https://example.com/a.png", RemoteKind::Asset), kPng);
  CHECK_EQ(web.fetch("https://example.com/a.png"), kPng);
  CHECK_EQ(web.server.requests.size(), size_t{1}); // the second one came from the disk
  CHECK_EQ(web.server.limits.back().bytes, size_t{10 * 1024 * 1024});
  CHECK(web.server.limits.back().time <= std::chrono::seconds(8));

  // Asked for again after a week. An old copy is better than none.
  web.now += 8LL * 24 * 60 * 60 * 1000;
  const std::string newer = std::string(kPng) + " 2";
  pages["https://example.com/a.png"] = {200, "", newer};
  CHECK_EQ(web.fetch("https://example.com/a.png"), newer);
  web.now += 8LL * 24 * 60 * 60 * 1000;
  pages["https://example.com/a.png"] = {500, "", ""};
  CHECK_EQ(web.fetch("https://example.com/a.png"), newer);
  // A clock that was wrong does not keep a file forever.
  web.now -= 365LL * 24 * 60 * 60 * 1000;
  pages["https://example.com/a.png"] = {200, "", kPng};
  CHECK_EQ(web.fetch("https://example.com/a.png"), kPng);

  // What comes back has to be what it was asked for as.
  pages["https://example.com/page"] = {200, "", "<!DOCTYPE html><html><body>Sign in</body></html>"};
  CHECK_EQ(web.fetch("https://example.com/page"), "error: The address does not lead to a picture or a font.");
  pages["https://example.com/tool.exe"] = {200, "", std::string("MZ\x90\0\x03\0\0\0", 8)};
  CHECK_EQ(web.fetch("https://example.com/tool.exe"), "error: The address does not lead to a picture or a font.");
  CHECK_EQ(web.fetch("https://example.com/tool.exe", RemoteKind::Sheet), "error: The address does not lead to a style sheet.");
  CHECK(!web.files.cached("https://example.com/tool.exe", RemoteKind::Asset));
  pages["https://example.com/a.css"] = {200, "", "a { color: red }"};
  CHECK_EQ(web.fetch("https://example.com/a.css", RemoteKind::Sheet), "a { color: red }");
  CHECK(!web.files.cached("https://example.com/a.css", RemoteKind::Asset));
  CHECK_EQ(web.fetch("https://example.com/none"), "error: The server answered with an error (404).");

  // A transport that ignores the limit does not get its file through.
  pages["https://example.com/huge.css"] = {200, "", std::string(3 * 1024 * 1024, ' ')};
  web.server.careless = true;
  CHECK_EQ(web.fetch("https://example.com/huge.css", RemoteKind::Sheet), "error: The file is too large.");
  web.server.careless = false;

  // One budget for all files of a theme, also while one is on its way. Copies
  // from the disk and what came for nothing count too.
  const auto left = [&] { return web.budget.bytes; };
  web.budget.bytes = 1000;
  CHECK_EQ(web.fetch("https://example.com/a.css", RemoteKind::Sheet), "a { color: red }");
  CHECK_EQ(left(), size_t{984});
  pages["https://example.com/large.png"] = {200, "", kPng + std::string(2000, ' ')};
  CHECK_EQ(web.fetch("https://example.com/large.png"), "error: The theme uses too much from the web.");
  CHECK_EQ(web.server.limits.back().bytes, size_t{984});
  CHECK_EQ(left(), size_t{0});
  web.server.requests.clear();
  CHECK_EQ(web.fetch("https://example.com/other.png"), "error: The theme uses too much from the web.");
  CHECK_EQ(web.fetch("https://example.com/a.css", RemoteKind::Sheet), "error: The theme uses too much from the web.");
  web.budget = {1000, std::chrono::milliseconds(0)};
  CHECK_EQ(web.fetch("https://example.com/other.png"), "error: The theme uses too much from the web.");
  CHECK_EQ(web.server.requests.size(), size_t{0});
  web.budget = {};

  // Themes read the copy, so without one they have to hear about it.
  writeFile(folder / "no folder", "");
  Web full(folder / "no folder");
  full.server.pages["https://example.com/a.png"] = {200, "", kPng};
  CHECK_EQ(full.fetch("https://example.com/a.png"), "error: The file could not be saved.");

  // Files that were changed on disk are not trusted.
  for (const auto& entry : fs::directory_iterator(folder / "web"))
    std::ofstream(entry.path(), std::ios::binary) << "shard-remote-1\nhttps://example.com/other.png\n1\n" << kPng;
  CHECK(!web.files.cached("https://example.com/a.png", RemoteKind::Asset));

  web.cancelled = true;
  CHECK_EQ(web.fetch("https://example.com/b.png"), "error: cancelled");
}

// The folder keeps what is used. The oldest download may be the picture a theme
// shows every day.
void testTrimming(const fs::path& folder)
{
  Web web(folder / "trim");
  web.budget.bytes = 200 * 1024 * 1024;
  for (const char* name : {"1", "2", "3", "4", "5", "6", "7", "8"}) {
    const std::string url = std::string("https://example.com/") + name + ".png";
    web.server.pages[url] = {200, "", kPng + std::string(9'500'000, name[0])};
    web.fetch(url);
  }
  const auto now = fs::file_time_type::clock::now();
  int age = 0;
  for (const auto& entry : fs::directory_iterator(folder / "trim"))
    fs::last_write_time(entry.path(), now - std::chrono::hours(48 + age++));
  for (const char* name : {"1", "2", "3"})
    CHECK(web.files.cached(std::string("https://example.com/") + name + ".png", RemoteKind::Asset).has_value());
  writeFile(folder / "trim" / "x.bin.1-1.tmp", "half");
  writeFile(folder / "trim" / "y.bin.1-1.tmp", "half");
  fs::last_write_time(folder / "trim" / "x.bin.1-1.tmp", now - std::chrono::hours(2));
  web.files.trim();
  CHECK(!fs::exists(folder / "trim" / "x.bin.1-1.tmp"));
  CHECK(fs::exists(folder / "trim" / "y.bin.1-1.tmp")); // may be in the making
  int kept = 0;
  for (const char* name : {"1", "2", "3", "4", "5", "6", "7", "8"})
    kept += web.files.cached(std::string("https://example.com/") + name + ".png", RemoteKind::Asset).has_value();
  CHECK_EQ(kept, 7);
  for (const char* name : {"1", "2", "3"})
    CHECK(web.files.cached(std::string("https://example.com/") + name + ".png", RemoteKind::Asset).has_value());
}

void testRedirects(const fs::path& folder)
{
  Web web(folder / "redirects");
  auto& pages = web.server.pages;
  const auto redirect = [&](const std::string& to) {
    web.server.requests.clear();
    pages["https://example.com/start"] = {302, to, ""};
    return web.fetch("https://example.com/start");
  };
  pages["https://cdn.example.org/a.png"] = {200, "", kPng};
  pages["https://example.com/b.png"] = {200, "", kPng};
  CHECK_EQ(redirect("https://cdn.example.org/a.png"), kPng);
  fs::remove_all(folder / "redirects");
  CHECK_EQ(redirect("/b.png"), kPng);
  fs::remove_all(folder / "redirects");
  for (const char* bad : {"http://example.com/b.png", "//localhost/b.png", "https://127.0.0.1/b.png", "https://nas.local/b.png", "file:///etc/passwd", "https://example.com:8443/b.png", "b.png"}) {
    CHECK_EQ(redirect(bad), "error: The server redirects to an address that is not allowed.");
    CHECK_EQ(web.server.requests.size(), size_t{1}); // never asked
  }
  CHECK_EQ(redirect("https://example.com/start"), "error: The server redirects too often.");
  CHECK_EQ(web.server.requests.size(), size_t{6});
  CHECK_EQ(redirect(""), "error: The server answered with an error (302).");
}

void testKinds()
{
  CHECK(fileKind(kPng) == FileKind::Png);
  CHECK(fileKind("\xFF\xD8\xFF\xE0 jpeg") == FileKind::Jpeg);
  CHECK(fileKind("GIF89a....") == FileKind::Gif);
  CHECK(fileKind(std::string_view("RIFF\x10\0\0\0WEBPVP8 ", 16)) == FileKind::WebP);
  CHECK(fileKind("<?xml version=\"1.0\"?>\n<!-- c --><svg xmlns=\"http://www.w3.org/2000/svg\"/>") == FileKind::Svg);
  CHECK(fileKind("wOF2....") == FileKind::Woff2);
  CHECK(fileKind(std::string_view("\0\1\0\0....", 8)) == FileKind::OpenType);
  CHECK(fileKind("body { color: red }") == FileKind::Text);
  CHECK(fileKind(std::string_view("\1\2\0\3", 4)) == FileKind::Unknown);

}

#ifdef _WIN32
// A pipe with a path like that of a file on a server. Whoever asks Windows about
// the path connects to it.
class Tripwire {
public:
  Tripwire() : name_("shard-theme-test-" + std::to_string(GetCurrentProcessId()))
  {
    pipe_ = CreateNamedPipeA(("\\\\.\\pipe\\" + name_).c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_NOWAIT, 1, 0, 0, 0, nullptr);
    CHECK(pipe_ != INVALID_HANDLE_VALUE);
  }
  ~Tripwire() { CloseHandle(pipe_); }
  const std::string& name() const { return name_; }
  bool touched() const { return !ConnectNamedPipe(pipe_, nullptr) && GetLastError() != ERROR_PIPE_LISTENING; }

private:
  std::string name_;
  HANDLE pipe_;
};
#endif

// Addresses that would leave the Themes folder are refused before anything is
// opened: on Windows a path can be a server, which would get to see the user.
void testOutside(const fs::path& folder)
{
  const fs::path dir = folder / "Outside" / "Themes";
  const std::string drawing = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"8\" height=\"8\"/>";
  writeFile(dir / "a" / "theme.css", "");
  writeFile(folder / "Outside" / "secret.svg", drawing);
  writeFile(folder / "Outside" / "secret.css", "a { color: red }");
  const ThemeStore store(dir, "0.2.0");
  const std::map<std::string, std::string> none;
  ThemeFiles files(&store, nullptr, none, folder / "outside-stage", 1);
  const auto refused = [&](const std::string& path) {
    const std::string address = "shard-theme://local/" + path;
    CHECK_THROWS_MSG(files.sheet(address), "no such file in the Themes folder");
    CHECK_THROWS_MSG(files.picture(address, {}), "no such file in the Themes folder");
    CHECK_THROWS_MSG(files.icon("video", address), "no such file in the Themes folder");
    CHECK_THROWS_MSG(files.fontFace(address, "A", "", ""), "no such file in the Themes folder");
  };
  for (const char* path : {"", "%2Fetc%2Fpasswd", "/etc/passwd", "C%3A/Windows/win.ini", "C:%5CWindows%5Cwin.ini", "%5CWindows%5Cwin.ini", "%2E%2E/secret.svg", "a/..%5C..%5Csecret.svg",
                           "a/theme.css%3A%3A$DATA", "a%00.css", "a%FF.png", "NUL", "a/aux.svg"})
    refused(path);
  const auto absolute = (folder / "Outside" / "secret").generic_u8string();
  std::string encoded;
  for (const char8_t c : absolute)
    encoded += c == ':' ? std::string("%3A") : c == '/' ? std::string("%2F") : std::string(1, static_cast<char>(c));
  refused(encoded + ".svg");
  refused(encoded + ".css");
#ifdef _WIN32
  const Tripwire wire;
  refused("%2F%2F.%2Fpipe%2F" + wire.name());
  refused("%5C%5C.%5Cpipe%5C" + wire.name());
  refused("//./pipe/" + wire.name());
  CHECK(!store.exists("//./pipe/" + wire.name()));
  CHECK_THROWS(store.readText("\\\\.\\pipe\\" + wire.name()));
  // The same from a style sheet, for a theme that only lies in the folder.
  TranslatorInput input;
  input.sources.push_back({"a/theme.css", "shard-theme://local/a/theme.css",
                           "@import url(\"shard-theme://local/%2F%2F.%2Fpipe%2F" + wire.name() + "\"); @import \"shard-theme://local/%5C%5C.%5Cpipe%5C" + wire.name() + "\";", false});
  CHECK_EQ(translateTheme(input, files).notes.size(), size_t{2});
  CHECK(!wire.touched());
#endif
}

void testPreparing(const fs::path& folder)
{
  const fs::path dir = folder / "Themes";
  const std::string drawing = "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 8 8\"><rect width=\"8\" height=\"8\" fill=\"currentColor\"/></svg>";
  writeFile(dir / "a b" / "line.svg", drawing);
  writeFile(dir / "a b" / "leak.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\"><image href=\"//server/share/a.png\"/></svg>");
  writeFile(dir / "a b" / "color.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect width=\"8\" height=\"8\" fill=\"#f00\"/></svg>");
  writeFile(dir / "a b" / "text.png", "not a picture");
  const ThemeStore store(dir, "0.2.0");

  CHECK_EQ(localAddress("a b/l#\xC3\xA9.svg"), "shard-theme://local/a%20b/l%23\xC3\xA9.svg");
  CHECK_EQ(localPath("shard-theme://local/a%20b/l%23\xC3\xA9.svg").value_or(""), "a b/l#\xC3\xA9.svg");
  CHECK(!localPath("https://example.com/a.svg"));

  Web web(folder / "cache");
  web.server.pages["https://example.com/a.svg"] = {200, "", drawing};
  web.fetch("https://example.com/a.svg");
  std::map<std::string, std::string> failed{{"https://example.com/gone.png", "The server answered with an error (404)."}};
  const fs::path stage = folder / "stage";
  {
    ThemeFiles files(&store, &web.files, failed, stage, 1.5f);
    const auto picture = [&](const std::string& address, PictureSize size = {}) {
      try {
        return files.picture(address, size);
      } catch (const css::Unsupported& error) {
        return std::string("error: ") + error.what();
      }
    };
    const std::string first = picture(localAddress("a b/line.svg"));
    CHECK_EQ(first, "/theme/0.png");
    std::ifstream in(stage / "theme/0.png", std::ios::binary);
    std::stringstream bytes;
    bytes << in.rdbuf();
    CHECK(fileKind(bytes.str()) == FileKind::Png);
    CHECK_EQ(picture(localAddress("a b/line.svg")), first);
    CHECK_EQ(picture(localAddress("a b/line.svg"), {32, 16}), "/theme/1.png");
    CHECK_EQ(picture("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='4' height='4'/%3E"), "/theme/2.png");
    CHECK_EQ(picture("https://example.com/a.svg"), "/theme/3.png");
    CHECK(picture(localAddress("a b/leak.svg")).find("error: ") == 0);
    CHECK(picture(localAddress("a b/text.png")).find("error: ") == 0);
    CHECK(picture(localAddress("a b/none.png")).find("error: ") == 0);
    CHECK(picture(localAddress("../outside.png")).find("error: ") == 0);
    CHECK(picture("file:///C:/a.png").find("error: ") == 0);
    CHECK(picture("http://example.com/a.png").find("error: ") == 0);
    CHECK_EQ(picture("https://example.com/new.png"), "error: The file has not been downloaded yet.");
    CHECK_EQ(picture("https://example.com/gone.png"), "error: The server answered with an error (404).");
    CHECK_EQ(files.remote().size(), size_t{3});
    CHECK_EQ(web.server.requests.size(), size_t{1}); // preparing never goes to the web

    files.icon("video", localAddress("a b/line.svg"));
    files.icon("film", localAddress("a b/color.svg"));
    CHECK(fs::exists(stage / "icons/video.svg"));
    CHECK_EQ(files.coloredIcons().size(), size_t{1});
    CHECK(files.coloredIcons().count("film") == 1);
  }
  CHECK(!fs::exists(stage));

  int lookups = 2;
  CHECK_EQ(chooseFontFamily({"No Such Font 123", "ui-monospace", "Inter"}, lookups), "Shard Mono");
  CHECK_EQ(chooseFontFamily({"system-ui"}, lookups), "Inter");
  CHECK_EQ(chooseFontFamily({"No Such Font 123"}, lookups), "");
  CHECK_EQ(lookups, 1); // it was not looked for again
  CHECK_EQ(chooseFontFamily({"No Such Font 4", "No Such Font 5", "No Such Font 6", "monospace"}, lookups), "Shard Mono");
  CHECK_EQ(lookups, 0);
}

// --- layout.rml --------------------------------------------------------------

std::string compose(const std::string& layout, const std::string& shell)
{
  try {
    return composeShell(shell, layout, [](const std::string& address) { return "/theme/" + address; });
  } catch (const std::exception& error) {
    return std::string("error: ") + error.what();
  }
}

void testLayout()
{
  std::ifstream in(fs::path(SHARD_SOURCE_DIR) / "ui/assets/rml/shell.rml", std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  const std::string shell = text.str();
  const std::string needed = "<part name=\"navigation\"/><part name='content'/><part name=\"window-controls\" />";

  const std::string composed = compose("<!-- mine --><layout>\n<div class=\"frame\" data-app-region=\"drag\"><img src=\"art.png\"/><p>Good evening &amp; hi</p></div>" + needed + "</layout>", shell);
  CHECK(composed.find("<div class=\"frame\" data-app-region=\"drag\"><img src=\"/theme/art.png\"/><p>Good evening &amp; hi</p></div>") != std::string::npos);
  CHECK(composed.find("id=\"app\"") != std::string::npos);
  CHECK(composed.find("data-shard-slot=\"statusbar\"") == std::string::npos); // left out by the theme
  CHECK(composed.find("data-shard-component=\"navigation\"") != std::string::npos);
  CHECK(composed.find("<layout>") == std::string::npos);
  CHECK(composed.find("backdrop--before") < composed.find("backdrop--after") && composed.find("backdrop--after") != std::string::npos);
  CHECK_EQ(composed.substr(0, composed.find("<body")), shell.substr(0, shell.find("<body")));

  const auto refused = [&](const std::string& layout) { return compose(layout, shell).find("error: layout.rml: ") == 0; };
  for (const std::string inner : {"", "<part name=\"navigation\"/>", "<part name=\"nothing\"/>", "<part name=\"content\"/>", "<part/>", "text", "<script>x</script>", "<rml/>", "<div onclick=\"x\"/>",
                                  "<div data-event-click=\"save\"/>", "<div data-model=\"shell\"/>", "<div id=\"app\"/>", "<div style=\"width: 1dp\"/>", "<p>{{name}}</p>", "<p class=\"{{name}}\"/>",
                                  "<img src='{{x}}'/>", "<div>", "</div>", "<div class=a/>", "<div class=\"a/>", "<", "<>", "<div", "<body/>", "<layout/>"})
    CHECK(refused("<layout>" + (inner.find("name=\"content\"") == std::string::npos && !inner.empty() ? needed : "") + inner + "</layout>"));
  for (const std::string whole : {"", "  ", "<div/>", "<layout/>", "<layout>", "</layout>", "<!-- "})
    CHECK(refused(whole));
  CHECK(refused("<layout>" + needed + "</layout><div/>"));
  std::string deep = "<layout>" + needed, many = deep;
  for (int i = 0; i < 100; ++i)
    deep += "<div>";
  for (int i = 0; i < 1000; ++i)
    many += "<div/>";
  CHECK_EQ(compose(deep, shell), "error: layout.rml: the elements are nested too deeply.");
  CHECK_EQ(compose(many, shell), "error: layout.rml: there are too many elements.");
}

} // namespace

void themetest::testThemeFiles()
{
  const shardtest::TempDir temp;
  testAddresses();
  testDownloads(temp.path);
  testTrimming(temp.path);
  testRedirects(temp.path);
  testKinds();
  testOutside(temp.path);
  testPreparing(temp.path);
  testLayout();
}

void themetest::printReport(const fs::path& theme, bool rcss)
{
  const ThemeStore store(theme.parent_path(), "99.0.0");
  const auto name = theme.filename().u8string();
  const auto document = store.read(shard::themes::sanitizeThemeId(std::string(name.begin(), name.end())));
  if (!document) {
    std::printf("no theme\n");
    return;
  }
  const shardtest::TempDir temp;
  const std::map<std::string, std::string> none;
  ThemeFiles files(&store, nullptr, none, temp.path / "stage", 1);
  TranslatorInput input;
  std::ifstream in(fs::path(SHARD_SOURCE_DIR) / "ui/assets/rcss/tokens.rcss", std::ios::binary);
  std::stringstream base;
  base << in.rdbuf();
  input.base = base.str();
  input.accepts = acceptsProperty;
  input.attributes["data-theme"] = document->meta.id;
  for (const SheetFile& sheet : document->sheets)
    input.sources.push_back({sheet.path, localAddress(sheet.path), store.readText(sheet.path), sheet.native});
  input.sources.push_back({"", "", shard::themes::themeOptionCss({document->options.begin(), document->options.end()}, nlohmann::json::object()), false});
  const Translation translation = translateTheme(input, files);
  if (rcss) {
    std::printf("%s", translation.rcss.c_str());
    for (const auto& [variable, value] : translation.variables)
      std::printf("/* %s: %s */\n", variable.c_str(), value.c_str());
    return;
  }
  for (const ThemeNote& note : translation.notes)
    std::printf("%s %s:%d %s { %s: %s } %s\n", toString(note.kind), note.file.c_str(), note.line, note.selector.c_str(), note.property.c_str(), note.value.c_str(), note.reason.c_str());
}
