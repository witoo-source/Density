// SPDX-License-Identifier: GPL-3.0-or-later

// The control window: the systems of this computer, and what is done with the chosen one. It looks at
// them itself; what it does, it does through the command line beside it, so that both behave the same.
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winternl.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// gdiplus.h uses them without a namespace.
using std::max;
using std::min;
#include <gdiplus.h>

#include "base/memory_choice.h"
#include "base/camera_choice.h"
#include "base/microphone_choice.h"
#include "base/refresh_choice.h"
#include "base/serial_choice.h"
#include "base/sound_choice.h"
#include "cli/session.h"
#include "cli/settings.h"
#include "cli/share.h"
#include "cli/systems.h"
#include "gui/texts.h"

namespace {

namespace fs = std::filesystem;
namespace t = idw::texts;
using t::fill;
using t::say;
using Files = std::vector<std::wstring>;

constexpr UINT kLooked = WM_APP + 1, kFinished = WM_APP + 2, kImportStep = WM_APP + 3, kImportEnded = WM_APP + 4;
constexpr DWORD kBetweenLooks = 2000;
// At 96 dots per inch, as all measures here.
// The systems are in a column at the left, what can be done with the chosen one is at its right.
constexpr int kWidth = 690, kHeight = 680, kSide = 210, kRow = 46;
constexpr int kLeft = kSide + 20, kAcross = kWidth - kSide - 40, kHalf = (kAcross - 10) / 2, kThird = (kAcross - 20) / 3;

enum Id : int { kStart = 100, kStop, kRestart, kInstall, kFolder, kShot, kStatus, kMessage, kSystems, kImport, kImportShown, kMemory, kLanguage, kSerial, kCamera, kMicrophone, kFolderOfAll, kRefresh, kSound, kInterface, kClean, kDownload, kShowPlace = 200, kShowFolder, kOtherFolder, kUsualFolder, kGigabytes = 300, kLanguages = 400, kRates = 500, kInterfaces = 700 };
enum SerialBox : int { kSerialBox = 2, kSerialNote = 10, kSerialText, kSerialRandom, kSerialDefault };  // in ibolo64w.rc

// ---- what is seen --------------------------------------------------------------------------------

struct Look {
  bool has_root = false, runs = false, busy = false;
  unsigned process = 0;
  int guests = 0;
  ULONGLONG age = 0;           // milliseconds since iOS was started
  double own = 0;              // GB in memory that belong to its processes alone
  unsigned memory = 0;         // GB that iOS believes to have, from the next start on
  unsigned refresh = idw::refresh_choice::kOfThePhone;  // Hz, from the next start on
  idw::settings::Spoken language;
  std::string serial;
  bool camera = false, microphone = false, sound = true;
  double used = 0, total = 0;  // GB of the computer
  std::vector<std::wstring> waiting;
  struct Row {
    std::wstring name, about;
    fs::path directory;
    bool complete, runs;
    bool operator==(const Row&) const = default;
  };
  std::vector<Row> systems;
  fs::path folder;  // that they are in
  std::wstring of;  // the system all but the last two are about
};

std::mutex g_places_lock;
idw::Places g_places;     // read it with here()
bool g_one_root = false;  // the root was named: no systems to choose from
idw::Places here() {
  const std::lock_guard hold(g_places_lock);
  return g_places;
}
// The one that was used last, or another that is there.
void find_system() {
  const fs::path home = here().home;
  const std::wstring name = idw::systems::current(home);
  const auto all = idw::systems::all(home);
  fs::path root = idw::systems::folder(home) / name / L"root";
  auto found = std::find_if(all.begin(), all.end(), [&](const auto& s) { return !_wcsicmp(s.name.c_str(), name.c_str()); });
  if (found == all.end()) found = std::find_if(all.begin(), all.end(), [](const auto& s) { return s.complete; });
  if (found != all.end()) root = found->root();
  const std::lock_guard hold(g_places_lock);
  g_places.set_root(root);
}
HWND g_window;
HANDLE g_look_now;
Look g_look;
bool g_looked = false;
std::wstring g_working;  // what is being done
fs::path g_shown_file;   // that a click on the message shows
HANDLE g_importing;      // the command line that imports
bool g_import_busy = false, g_cancelled = false;
std::wstring g_import_text;
int g_import_percent = 0;

double private_memory(const std::set<ULONG_PTR>& processes) {
  // The first fields of SYSTEM_PROCESS_INFORMATION; winternl.h does not name them all.
  struct Entry {
    ULONG next, threads;
    LONGLONG private_working_set;
    char unused[40];
    UNICODE_STRING name;
    LONG priority;
    ULONG_PTR id;
  };
  static_assert(offsetof(Entry, name) == 56 && offsetof(Entry, id) == 80);
  constexpr NTSTATUS kTooSmall = static_cast<NTSTATUS>(0xC0000004);
  std::vector<char> data(1 << 20);
  ULONG size;
  NTSTATUS status;
  while ((status = NtQuerySystemInformation(SystemProcessInformation, data.data(), static_cast<ULONG>(data.size()), &size)) == kTooSmall)
    data.resize(size + (1 << 16));
  if (status) return 0;
  LONGLONG sum = 0;
  for (const char* at = data.data();;) {
    const auto* e = reinterpret_cast<const Entry*>(at);
    if (processes.count(e->id)) sum += e->private_working_set;
    if (!e->next) break;
    at += e->next;
  }
  return static_cast<double>(sum) / (1ull << 30);
}
ULONGLONG age_of(unsigned id) {
  const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
  FILETIME began{}, now, unused;
  if (!process) return 0;
  GetProcessTimes(process, &began, &unused, &unused, &unused);
  CloseHandle(process);
  GetSystemTimeAsFileTime(&now);
  const auto ticks = [](const FILETIME& t) { return static_cast<ULONGLONG>(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
  return ticks(now) > ticks(began) ? (ticks(now) - ticks(began)) / 10000 : 0;
}
Look look() {
  Look out;
  std::error_code error;
  const idw::Places places = here();
  out.of = places.root.parent_path().filename().wstring();
  out.folder = idw::systems::folder(places.home);
  if (!g_one_root)
    for (const auto& s : idw::systems::all(places.home)) {
      const std::wstring version = idw::to_wide(s.version + " (" + s.build + ")");
      out.systems.push_back({s.name, s.version.empty() ? L"" : L"iOS " + version, s.directory, s.complete, s.complete && idw::systems::runs(s)});
    }
  out.has_root = fs::is_directory(places.root, error);
  out.memory = idw::memory_choice::read(places.root);
  out.refresh = idw::refresh_choice::read(places.root);
  if (out.has_root) out.language = idw::settings::language(places.root), out.serial = idw::settings::serial(places.root);
  out.camera = idw::camera_choice::read(places.root) != idw::camera_choice::Camera::kOff;
  out.microphone = idw::microphone_choice::read(places.root);
  out.sound = idw::sound_choice::read(places.root);
  std::string answer, processes;
  if (out.has_root) {
    idw::Session session(places.root, 200);
    out.busy = session.busy();
    out.runs = session.runs() && session.ask({"status"}, &answer) && session.ask({"ps"}, &processes);
  }
  if (out.runs) {
    sscanf(answer.c_str(), "process %u\nguests %d", &out.process, &out.guests);
    out.age = age_of(out.process);
    std::set<ULONG_PTR> ids{out.process};
    for (size_t at = 0, end; (end = processes.find('\n', at)) != std::string::npos; at = end + 1) {
      unsigned id;
      if (sscanf(processes.c_str() + at, "%*d %u", &id) == 1) ids.insert(id);
    }
    out.own = private_memory(ids);
  }
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof memory;
  GlobalMemoryStatusEx(&memory);
  out.total = static_cast<double>(memory.ullTotalPhys) / (1ull << 30);
  out.used = static_cast<double>(memory.ullTotalPhys - memory.ullAvailPhys) / (1ull << 30);
  for (const fs::path& app : places.waiting_apps()) out.waiting.push_back(app.wstring());
  return out;
}
void keep_looking() {
  for (;;) {
    if (!IsIconic(g_window)) {
      auto seen = std::make_unique<Look>(look());
      if (PostMessageW(g_window, kLooked, 0, reinterpret_cast<LPARAM>(seen.get()))) seen.release();
    }
    WaitForSingleObject(g_look_now, kBetweenLooks);
  }
}

// ---- what is done --------------------------------------------------------------------------------

struct Result {
  bool done;
  std::wstring text;
  fs::path file;
  Look look{};  // after it
};

// The command line's exit code, and what it said. `started` is given the process.
DWORD command(const std::vector<std::wstring>& words, std::string* said, const std::function<void(HANDLE)>& started = {},
              const std::function<void(const std::string&)>& heard = {}) {
  const idw::Places places = here();
  const fs::path program = places.bin / L"density.exe";
  std::wstring line = idw::quoted(program) + L" --root " + idw::quoted(places.root);
  for (const std::wstring& w : words) line += L" " + idw::quoted(w);
  SECURITY_ATTRIBUTES inherited{sizeof inherited, nullptr, TRUE};
  HANDLE read, write;
  if (!CreatePipe(&read, &write, &inherited, 0)) return 1;
  SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = startup.hStdError = write;
  PROCESS_INFORMATION process;
  const bool made = CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  CloseHandle(write);
  DWORD code = 1;
  if (made) {
    char part[4096];
    if (started) started(process.hProcess);
    for (DWORD size; ReadFile(read, part, sizeof part, &size, nullptr) && size;) {
      said->append(part, size);
      if (heard) heard(*said);
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  } else {
    *said = "missing: " + idw::to_utf8(program);
  }
  CloseHandle(read);
  return code;
}

std::wstring explain(const std::string& said) {
  for (const auto& k : t::kKnownFailures)
    if (said.find(k.part) != std::string::npos) return fill(k.text, {here().log.wstring()});
  size_t end = said.find_last_not_of("\r\n ");
  if (end == std::string::npos) return say(t::kUnknownFailure);
  const size_t begin = said.find_last_of('\n', end);
  std::string last = said.substr(begin == std::string::npos ? 0 : begin + 1);
  last.resize(last.find_last_not_of("\r\n ") + 1);
  constexpr char kSelf[] = "density: ";
  if (!last.compare(0, sizeof kSelf - 1, kSelf)) last.erase(0, sizeof kSelf - 1);
  return fill(t::kFailure, {idw::to_wide(last)});
}

Result start() {
  std::string said;
  if (command({L"start"}, &said)) return {false, explain(said), {}};
  return {true, say(t::kStarted), {}};
}
Result stop() {
  std::string said;
  if (command({L"stop"}, &said)) return {false, explain(said), {}};
  return {true, say(t::kIsOff), {}};
}
Result restart() {
  const Result stopped = stop();
  return stopped.done ? start() : stopped;
}
Result take(const Files& files) {
  Files apps{L"install"}, others{L"share", L"put"};
  std::error_code error;
  for (const std::wstring& f : files)
    (!_wcsicmp(fs::path(f).extension().c_str(), L".ipa") && !fs::is_directory(f, error) ? apps : others).push_back(f);
  Result out{true, {}, {}};
  const auto run = [&](const Files& words, const std::wstring& good) {
    std::string said;
    const bool done = !command(words, &said);
    out.done &= done;
    const bool waits = said.find("next start") != std::string::npos;
    if (!out.text.empty()) out.text += L' ';
    out.text += !done ? explain(said) : waits ? say(t::kQueued) : good;
  };
  if (apps.size() > 1) run(apps, fill(t::kInstalled, {std::to_wstring(apps.size() - 1)}));
  if (others.size() > 2) run(others, fill(t::kShared, {std::to_wstring(others.size() - 2)}));
  return out;
}
// Importing goes on beside everything else.
struct Imported {
  bool done, cancelled;
  std::wstring text, name;
};
struct ImportStep {
  std::wstring text;
  int percent;
};
void import(const std::wstring& file) {
  // How much of the whole each step is, about.
  static constexpr struct {
    const char* step;
    t::Text text;
    int from, to;
  } kSteps[] = {{"system", t::kStepSystem, 0, 60},  {"cryptex", t::kStepCryptex, 60, 80},   {"cache", t::kStepCache, 80, 93}, {"registry", t::kStepRegistry, 93, 94},
                {"data", t::kStepData, 94, 96},     {"graphics", t::kStepGraphics, 96, 97}, {"disk", t::kStepDisk, 97, 100}};
  g_import_busy = true;
  g_cancelled = false;
  g_import_text = fill(t::kChecking, {fs::path(file).filename().wstring()});
  g_import_percent = 0;
  std::thread([file] {
    std::string said, last;
    DWORD process = 0;
    const DWORD code = command({L"import", file}, &said, [&](HANDLE p) {
      process = GetProcessId(p);
      HANDLE mine = nullptr;
      DuplicateHandle(GetCurrentProcess(), p, GetCurrentProcess(), &mine, 0, FALSE, DUPLICATE_SAME_ACCESS);
      PostMessageW(g_window, kImportStep, reinterpret_cast<WPARAM>(mine), 0);
    }, [&](const std::string& all) {
      const size_t end = all.rfind('\n'), from = end == std::string::npos || !end ? std::string::npos : all.rfind('\n', end - 1);
      const std::string line = end == std::string::npos ? "" : all.substr(from == std::string::npos ? 0 : from + 1, end - (from == std::string::npos ? 0 : from + 1));
      char name[32];
      int percent;
      if (line == last || sscanf(line.c_str(), "step %31s %d", name, &percent) != 2) return;
      last = line;
      for (const auto& s : kSteps)
        if (!strcmp(name, s.step)) {
          auto step = std::make_unique<ImportStep>(ImportStep{say(s.text), s.from + (s.to - s.from) * percent / 100});
          if (PostMessageW(g_window, kImportStep, 0, reinterpret_cast<LPARAM>(step.get()))) step.release();
        }
    });
    auto out = std::make_unique<Imported>();
    out->done = !code;
    const size_t at = said.rfind("imported ");
    if (out->done && at != std::string::npos) out->name = idw::to_wide(said.substr(at + 9, said.find('\n', at) - at - 9));
    if (code) idw::systems::discard(here().home, process);  // nothing is left of it unless it was ended
    const bool plain = said.find("without the graphics") != std::string::npos;
    out->text = code ? explain(said) : fill(plain ? t::kImportedPlain : t::kImported, {out->name});
    if (PostMessageW(g_window, kImportEnded, 0, reinterpret_cast<LPARAM>(out.get()))) out.release();
  }).detach();
}
Result clean() {
  std::string said;
  if (command({L"clean"}, &said)) return {false, explain(said), {}};
  said.resize(said.find_last_not_of("\r\n ") + 1);
  return {true, fill(t::kCleaned, {idw::to_wide(said)}), {}};
}
Result shoot() {
  // Not in Pictures: Windows may keep programs it does not know out of there.
  const fs::path folder = here().root.parent_path() / L"screenshots";
  std::error_code error;
  fs::create_directories(folder, error);
  SYSTEMTIME t;
  GetLocalTime(&t);
  wchar_t name[64];
  swprintf(name, 64, L"iBolo64 %04d-%02d-%02d %02d.%02d.%02d.%03d.png", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
  std::string said;
  if (command({L"shot", (folder / name).wstring()}, &said)) return {false, explain(said), {}};
  return {true, say(t::kShotSaved), folder / name};
}

// ---- the look of it ------------------------------------------------------------------------------

struct Colors {
  COLORREF back, card, line, text, faint, button, hover, accent, accent_hover, on_accent, good, idle, bad, link;
};
constexpr Colors kLight{RGB(250, 248, 243), RGB(255, 255, 255), RGB(226, 221, 209), RGB(38, 34, 26),   RGB(112, 104, 88),
                        RGB(255, 255, 255), RGB(244, 239, 227), RGB(251, 181, 34),  RGB(255, 198, 72), RGB(48, 33, 0),
                        RGB(31, 138, 76),   RGB(160, 152, 136), RGB(186, 50, 32),  RGB(0, 95, 184)};
constexpr Colors kDark{RGB(30, 28, 24),  RGB(42, 39, 34), RGB(68, 63, 54),   RGB(244, 240, 231), RGB(174, 166, 149),
                       RGB(50, 47, 41),  RGB(64, 60, 52), RGB(251, 181, 34), RGB(255, 198, 72),  RGB(48, 33, 0),
                       RGB(76, 196, 124), RGB(134, 127, 112), RGB(255, 138, 118), RGB(110, 190, 255)};

Colors g_colors = kLight;
int g_dpi = 96;
HFONT g_title, g_big, g_text, g_small, g_link, g_symbols;
HICON g_icon, g_folder_icon;
HWND g_hovered;
bool g_failed = false;  // the message tells of something that went wrong

int px(int v) { return MulDiv(v, g_dpi, 96); }
Gdiplus::Color solid(COLORREF c) { return {255, GetRValue(c), GetGValue(c), GetBValue(c)}; }

void make_fonts() {
  const auto make = [](int size, int weight, bool underlined = false, const wchar_t* face = t::kLanguages[t::g_language].font) {
    return CreateFontW(-px(size), 0, 0, 0, weight, FALSE, underlined, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
  };
  for (HFONT* f : {&g_title, &g_big, &g_text, &g_small, &g_link, &g_symbols})
    if (*f) DeleteObject(*f);
  g_title = make(22, FW_BOLD);
  g_big = make(17, FW_BOLD);
  g_text = make(14, FW_NORMAL);
  g_small = make(12, FW_NORMAL);
  g_link = make(12, FW_NORMAL, true);
  g_symbols = make(18, FW_NORMAL, false, L"Segoe MDL2 Assets");
  if (g_icon) DestroyIcon(g_icon);
  g_icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, px(56), px(56), 0));
  if (g_folder_icon) DestroyIcon(g_folder_icon);
  SHSTOCKICONINFO folder{};
  folder.cbSize = sizeof folder;
  g_folder_icon = SUCCEEDED(SHGetStockIconInfo(SIID_FOLDER, SHGSI_ICON, &folder)) ? folder.hIcon : nullptr;
}

// Draws off the screen; what is drawn appears at once.
class Canvas {
 public:
  Canvas(HDC to, RECT area, COLORREF back) : to_(to), area_(area) {
    dc_ = CreateCompatibleDC(to);
    bitmap_ = CreateCompatibleBitmap(to, area.right, area.bottom);
    before_ = SelectObject(dc_, bitmap_);
    SetBkMode(dc_, TRANSPARENT);
    const HBRUSH brush = CreateSolidBrush(back);
    FillRect(dc_, &area_, brush);
    DeleteObject(brush);
  }
  ~Canvas() {
    BitBlt(to_, 0, 0, area_.right, area_.bottom, dc_, 0, 0, SRCCOPY);
    SelectObject(dc_, before_);
    DeleteObject(bitmap_);
    DeleteDC(dc_);
  }
  Canvas(const Canvas&) = delete;
  Canvas& operator=(const Canvas&) = delete;

  HDC dc() const { return dc_; }
  void box(RECT r, int radius, COLORREF fill, COLORREF line, float width = 1, bool dashed = false) {
    using namespace Gdiplus;
    Graphics g(dc_);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    const float half = width / 2, d = static_cast<float>(2 * px(radius));
    const RectF b(static_cast<float>(r.left) + half, static_cast<float>(r.top) + half, static_cast<float>(r.right - r.left) - width,
                  static_cast<float>(r.bottom - r.top) - width);
    GraphicsPath path;
    path.AddArc(b.X, b.Y, d, d, 180, 90);
    path.AddArc(b.GetRight() - d, b.Y, d, d, 270, 90);
    path.AddArc(b.GetRight() - d, b.GetBottom() - d, d, d, 0, 90);
    path.AddArc(b.X, b.GetBottom() - d, d, d, 90, 90);
    path.CloseFigure();
    const SolidBrush brush(solid(fill));
    g.FillPath(&brush, &path);
    Pen pen(solid(line), width);
    if (dashed) pen.SetDashStyle(DashStyleDash);
    g.DrawPath(&pen, &path);
  }
  void dot(int x, int y, int size, COLORREF fill) {
    Gdiplus::Graphics g(dc_);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const Gdiplus::SolidBrush brush(solid(fill));
    g.FillEllipse(&brush, x, y, size, size);
  }
  void text(const std::wstring& s, RECT r, HFONT font, COLORREF color, UINT how) {
    const HGDIOBJ before = SelectObject(dc_, font);
    SetTextColor(dc_, color);
    DrawTextW(dc_, s.c_str(), static_cast<int>(s.size()), &r, how | DT_NOPREFIX);
    SelectObject(dc_, before);
  }
  int width(const std::wstring& s, HFONT font) {
    const HGDIOBJ before = SelectObject(dc_, font);
    SIZE size{};
    GetTextExtentPoint32W(dc_, s.c_str(), static_cast<int>(s.size()), &size);
    SelectObject(dc_, before);
    return size.cx;
  }

 private:
  HDC to_, dc_;
  RECT area_;
  HBITMAP bitmap_;
  HGDIOBJ before_;
};

RECT at(int x, int y, int width, int height) { return {px(x), px(y), px(x + width), px(y + height)}; }
HWND item(Id id) { return GetDlgItem(g_window, id); }
std::wstring text_of(HWND window) {
  std::wstring out(static_cast<size_t>(GetWindowTextLengthW(window)), 0);
  GetWindowTextW(window, out.data(), static_cast<int>(out.size()) + 1);
  return out;
}
std::wstring gigabytes(double v) {
  wchar_t out[32];
  swprintf(out, 32, L"%.1f", v);
  return out;
}

void paint() {
  PAINTSTRUCT ps;
  const HDC dc = BeginPaint(g_window, &ps);
  RECT all;
  GetClientRect(g_window, &all);
  {
    Canvas c(dc, all, g_colors.back);
    for (const auto& [area, color] : {std::pair{at(0, 0, kSide, kHeight), g_colors.card}, {RECT{px(kSide), 0, px(kSide) + 1, px(kHeight)}, g_colors.line}}) {
      const HBRUSH brush = CreateSolidBrush(color);
      FillRect(c.dc(), &area, brush);
      DeleteObject(brush);
    }
    constexpr UINT kLine = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
    DrawIconEx(c.dc(), px(16), px(16), g_icon, px(36), px(36), 0, nullptr, DI_NORMAL);
    c.text(L"iBolo64", at(60, 16, kSide - 70, 36), g_big, g_colors.text, kLine);
    c.text(say(g_one_root ? t::kNamedSystem : t::kSystems), at(18, 68, kSide - 36, 22), g_small, g_colors.faint, kLine);
    c.text(g_looked && !g_look.has_root ? say(t::kGetStarted) : here().root.parent_path().filename().wstring(), at(kLeft, 14, kAcross - 42, 32), g_title, g_colors.text, kLine);
    static constexpr struct {
      t::Text name;
      int y;
    } kGroups[] = {{t::kAppsAndFiles, 204}, {t::kCameraAndSound, 382}, {t::kSystemSettings, 464}};
    for (const auto& group : kGroups) c.text(say(group.name), at(kLeft, group.y, kAcross, 22), g_small, g_colors.faint, kLine);
    c.box(at(kLeft, 130, kAcross, 62), 10, g_colors.card, g_colors.line);
    const std::wstring none = L"—";
    const std::wstring values[] = {g_look.runs ? std::to_wstring(g_look.guests) : none, g_look.runs ? gigabytes(g_look.own) + L" GB" : none,
                                   g_looked ? gigabytes(g_look.used) + L" / " + gigabytes(g_look.total) + L" GB" : none};
    const wchar_t* names[] = {say(t::kProcesses), say(t::kOwnMemory), say(t::kUsedMemory)};
    constexpr int kFrom[] = {0, 110, 260}, kSize[] = {110, 150, 180};
    static_assert(kFrom[2] + kSize[2] == kAcross);
    for (int i = 0; i < 3; ++i) {
      c.text(values[i], at(kLeft + kFrom[i], 138, kSize[i], 24), g_big, g_colors.text, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
      c.text(names[i], at(kLeft + kFrom[i], 164, kSize[i], 20), g_small, g_colors.faint, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
    }
  }
  EndPaint(g_window, &ps);
}

void draw_system(const DRAWITEMSTRUCT& d) {
  if (d.itemID >= g_look.systems.size()) return;
  const Look::Row& s = g_look.systems[d.itemID];
  const RECT all{0, 0, d.rcItem.right - d.rcItem.left, d.rcItem.bottom - d.rcItem.top};
  const HDC dc = d.hDC;
  POINT before;
  SetViewportOrgEx(dc, d.rcItem.left, d.rcItem.top, &before);
  {
    Canvas c(dc, all, g_colors.card);
    const bool chosen = d.itemState & ODS_SELECTED;
    const RECT r{px(2), px(2), all.right - px(2), all.bottom - px(2)};
    if (chosen) c.box(r, 7, g_colors.hover, (d.itemState & ODS_FOCUS) && !(d.itemState & ODS_NOFOCUSRECT) ? g_colors.text : g_colors.accent, static_cast<float>(px(1)) * 1.5f);
    const int size = px(9), left = px(16);
    c.dot(left, (all.bottom - size) / 2, size, s.runs ? g_colors.good : g_colors.line);
    const RECT middle{left + px(22), 0, all.right - px(8), all.bottom};
    c.text(s.name, {middle.left, px(4), middle.right, px(25)}, g_text, g_colors.text, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    c.text(!s.complete ? say(g_importing ? t::kImporting : t::kIncomplete) : s.runs ? say(t::kRunning) : s.about, {middle.left, px(24), middle.right, px(41)}, g_small,
           s.runs ? g_colors.good : s.complete || g_importing ? g_colors.faint : g_colors.bad, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
  }
  SetViewportOrgEx(dc, before.x, before.y, nullptr);
}

std::wstring name_of(const std::string& language) {
  for (const auto& l : idw::settings::languages())
    if (language == l.code) return l.name;
  return idw::to_wide(language);
}
void draw_item(const DRAWITEMSTRUCT& d) {
  const auto id = static_cast<Id>(d.CtlID);
  if (id == kSystems) return draw_system(d);
  const RECT r = d.rcItem;
  Canvas c(d.hDC, r, id == kDownload || id == kImport || id == kImportShown || id == kFolderOfAll ? g_colors.card : g_colors.back);
  const std::wstring text = text_of(d.hwndItem);
  if (id == kStatus) {
    const int size = px(9);
    c.dot(px(1), (r.bottom - size) / 2, size, g_look.runs ? g_colors.good : g_working.empty() ? g_colors.idle : g_colors.accent);
    RECT rest = r;
    rest.left = px(17);
    c.text(text, rest, g_text, g_colors.faint, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    return;
  }
  if (id == kImportShown) {
    c.text(g_import_text, {0, 0, r.right - px(50), px(22)}, g_small, g_colors.text, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    c.text(std::to_wstring(g_import_percent) + L"%", {r.right - px(50), 0, r.right, px(22)}, g_small, g_colors.faint, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    const RECT bar{0, px(26), r.right, px(34)};
    c.box(bar, 4, g_colors.line, g_colors.line);
    const RECT done{0, bar.top, std::max<LONG>(px(8), r.right * g_import_percent / 100), bar.bottom};
    c.box(done, 4, g_colors.accent, g_colors.accent);
    return;
  }
  if (id == kMessage) {
    const COLORREF color = g_failed ? g_colors.bad : g_colors.faint;
    if (g_shown_file.empty()) {
      c.text(text, r, g_small, color, DT_WORDBREAK | DT_END_ELLIPSIS | DT_EDITCONTROL);
      return;
    }
    constexpr UINT kLine = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
    const int half = r.bottom / 2;
    c.text(text, {0, 0, r.right, half}, g_small, color, kLine);
    DrawIconEx(c.dc(), 0, half + (half - px(16)) / 2, g_folder_icon, px(16), px(16), 0, nullptr, DI_NORMAL);
    c.text(say(t::kShowInFolder), {px(20), half, r.right, r.bottom}, g_link, g_colors.link, kLine);
    return;
  }
  const bool off = d.itemState & ODS_DISABLED, down = d.itemState & ODS_SELECTED, hovered = g_hovered == d.hwndItem && !off;
  const bool focus = (d.itemState & ODS_FOCUS) && !(d.itemState & ODS_NOFOCUSRECT);
  const bool primary = id == kStart && !off;
  const COLORREF fill = primary ? (hovered != down ? g_colors.accent_hover : g_colors.accent) : off ? g_colors.back
                        : hovered || down                                                    ? g_colors.hover
                                                                                             : g_colors.button;
  const COLORREF line = focus ? g_colors.text : primary ? g_colors.accent : id == kInstall && hovered ? g_colors.accent : g_colors.line;
  c.box(r, id == kInstall ? 10 : 8, fill, line, static_cast<float>(focus ? px(2) : id == kInstall ? px(1) * 1.5f : px(1)), id == kInstall && !focus);
  const COLORREF color = off ? g_colors.idle : primary ? g_colors.on_accent : g_colors.text;
  if (id == kInterface) {
    constexpr wchar_t kGlobe[] = L"\xE774";
    c.text(kGlobe, r, g_symbols, color, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
    return;
  }
  if (id == kCamera || id == kMicrophone || id == kSound) {
    const bool on = id == kCamera ? g_look.camera : id == kMicrophone ? g_look.microphone : g_look.sound;
    const int height = px(20), top = (r.bottom - height) / 2, right = r.right - px(10), left = right - px(34), gap = px(3);
    c.text(say(id == kCamera ? t::kCamera : id == kMicrophone ? t::kMicrophone : t::kSound), {px(12), 0, left, r.bottom}, g_text, color, DT_SINGLELINE | DT_VCENTER);
    c.box({left, top, right, top + height}, 10, on && !off ? g_colors.good : g_colors.line, on && !off ? g_colors.good : g_colors.line);
    c.dot(on ? right - height + gap : left + gap, top + gap, height - 2 * gap, g_colors.card);
    return;
  }
  if (id == kMemory || id == kRefresh || id == kLanguage || id == kSerial) {
    const std::wstring value = id == kMemory ? std::to_wstring(g_look.memory ? g_look.memory : idw::memory_choice::kOfThePhone) + L" GB"
                               : id == kRefresh ? std::to_wstring(g_look.refresh) + L" Hz"
                               : id == kLanguage ? name_of(g_look.language.code) : idw::to_wide(g_look.serial);
    const std::wstring name = say(id == kMemory ? t::kMemory : id == kRefresh ? t::kRefreshRate : id == kLanguage ? t::kLanguage : t::kSerial);
    const int from = px(14) + c.width(name, g_text) + px(8);
    c.text(name, {px(14), 0, from, r.bottom}, g_text, color, DT_SINGLELINE | DT_VCENTER);
    c.text(value, {from, 0, r.right - px(12), r.bottom}, g_text, off ? g_colors.idle : g_colors.faint, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_END_ELLIPSIS);
    return;
  }
  if (id != kInstall) {
    c.text(text, r, g_text, color, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
    return;
  }
  const auto row = [&](int y, int height) { return RECT{px(12), px(y), r.right - px(12), px(y + height)}; };
  const UINT middle = DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS;
  const size_t waiting = g_look.waiting.size();
  const int top = waiting ? 7 : 17;
  c.text(say(t::kDropHere), row(top, 24), g_text, color, middle);
  c.text(say(t::kOtherFiles), row(top + 26, 20), g_small, off ? g_colors.idle : g_colors.faint, middle);
  if (waiting)
    c.text(t::fill(g_look.runs ? t::kInstallingNow : t::kInstalledAtStart,
                {waiting > 1 ? t::fill(t::kAndOthers, {g_look.waiting.front(), std::to_wstring(waiting)}) : g_look.waiting.front()}),
           row(top + 48, 20), g_small, g_colors.good, middle);
}

void apply_theme() {
  DWORD light = 1, size = sizeof light;
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD,
               nullptr, &light, &size);
  g_colors = light ? kLight : kDark;
  const BOOL dark = !light;
  constexpr DWORD kImmersiveDarkMode = 20;
  DwmSetWindowAttribute(g_window, kImmersiveDarkMode, &dark, sizeof dark);
}
void redraw() { RedrawWindow(g_window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN); }

void put(Id id, int x, int y, int width, int height) {
  SetWindowPos(item(id), nullptr, px(x), px(y), px(width), px(height), SWP_NOZORDER | SWP_NOACTIVATE);
}
void lay_out() {
  put(kSystems, 8, 94, kSide - 16, 394);
  put(kImportShown, 16, 496, kSide - 32, 36);
  put(kDownload, 16, 538, kSide - 32, 36);
  put(kImport, 16, 584, kSide - 32, 36);
  put(kFolderOfAll, 16, 630, kSide - 32, 36);
  put(kInterface, kLeft + kAcross - 34, 14, 34, 34);
  put(kStatus, kLeft, 50, kAcross - 42, 22);
  put(kStart, kLeft, 80, kAcross, 38);
  put(kRestart, kLeft, 80, kHalf, 38);
  put(kStop, kLeft + kHalf + 10, 80, kHalf, 38);
  put(kInstall, kLeft, 228, kAcross, 84);
  put(kFolder, kLeft, 322, kHalf, 38);
  put(kShot, kLeft + kHalf + 10, 322, kHalf, 38);
  put(kCamera, kLeft, 406, kThird, 40);
  put(kMicrophone, kLeft + kThird + 10, 406, kThird, 40);
  put(kSound, kLeft + 2 * (kThird + 10), 406, kThird, 40);
  put(kMemory, kLeft, 488, kHalf, 40);
  put(kRefresh, kLeft + kHalf + 10, 488, kHalf, 40);
  put(kLanguage, kLeft, 536, kHalf, 40);
  put(kSerial, kLeft + kHalf + 10, 536, kHalf, 40);
  put(kClean, kLeft, 584, kAcross, 38);
  put(kMessage, kLeft, 632, kAcross, 38);
  SendMessageW(item(kSystems), LB_SETITEMHEIGHT, 0, px(kRow));
}

// ---- the window's behaviour ----------------------------------------------------------------------

void set_text(Id id, const std::wstring& text) {
  if (text_of(item(id)) != text) SetWindowTextW(item(id), text.c_str());
  InvalidateRect(item(id), nullptr, FALSE);
}
void tell(const std::wstring& text, bool failed = false, const fs::path& file = {}) {
  g_failed = failed;
  g_shown_file = file;
  set_text(kMessage, text);
}
constexpr DWORD kStyle = (WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX)) | WS_CLIPCHILDREN;
void size_window() {
  RECT frame{0, 0, px(kWidth), px(kHeight)};
  AdjustWindowRectExForDpi(&frame, kStyle, FALSE, 0, static_cast<UINT>(g_dpi));
  SetWindowPos(g_window, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}
void show_systems() {
  static std::vector<Look::Row> shown;
  const HWND list = item(kSystems);
  if (shown != g_look.systems) {
    shown = g_look.systems;
    const int top = ListBox_GetTopIndex(list);
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListBox_ResetContent(list);
    for (const Look::Row& s : shown) ListBox_AddString(list, (s.name + L", " + s.about + (s.runs ? std::wstring(L", ") + say(t::kRunning) : L"")).c_str());
    ListBox_SetTopIndex(list, top);
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
  }
  const std::wstring chosen = here().root.parent_path().filename().wstring();
  const auto at = std::find_if(shown.begin(), shown.end(), [&](const Look::Row& s) { return s.name == chosen; });
  const int index = at == shown.end() ? LB_ERR : static_cast<int>(at - shown.begin());
  if (ListBox_GetCurSel(list) != index) ListBox_SetCurSel(list, index);
}
void refresh() {
  constexpr ULONGLONG kUntilHome = 60000;
  show_systems();
  const bool idle = g_working.empty(), runs = g_look.runs || g_look.busy;
  set_text(kStatus, !idle                          ? g_working
                    : !g_looked                    ? say(t::kReading)
                    : !g_look.has_root             ? say(g_one_root ? t::kNotFound : t::kNoSystem)
                    : g_look.busy                  ? say(t::kBusy)
                    : !g_look.runs                 ? say(t::kNotRunning)
                    : g_look.age < kUntilHome      ? say(t::kComingUp)
                                                   : say(t::kRunning));
  const HWND focus = GetFocus();
  ShowWindow(item(kStart), runs ? SW_HIDE : SW_SHOW);
  ShowWindow(item(kRestart), runs ? SW_SHOW : SW_HIDE);
  ShowWindow(item(kStop), runs ? SW_SHOW : SW_HIDE);
  EnableWindow(item(kStart), idle && g_looked && g_look.has_root);
  for (const Id id : {kRestart, kStop, kShot}) EnableWindow(item(id), idle && g_look.runs);
  set_text(kMemory, say(t::kMemory) + (L" " + std::to_wstring(g_look.memory ? g_look.memory : idw::memory_choice::kOfThePhone) + L" GB"));
  set_text(kRefresh, say(t::kRefreshRate) + (L" " + std::to_wstring(g_look.refresh) + L" Hz"));
  set_text(kLanguage, say(t::kLanguage) + (L" " + name_of(g_look.language.code)));
  const auto switched = [](bool on, const t::Text& name) { return fill(on ? t::kSwitchedOn : t::kSwitchedOff, {say(name)}); };
  set_text(kCamera, switched(g_look.camera, t::kCamera));
  set_text(kMicrophone, switched(g_look.microphone, t::kMicrophone));
  set_text(kSound, switched(g_look.sound, t::kSound));
  for (const Id id : {kInstall, kFolder, kMemory, kRefresh, kLanguage, kSerial, kCamera, kMicrophone, kSound, kClean}) EnableWindow(item(id), idle && g_look.has_root);
  EnableWindow(item(kSystems), idle);
  EnableWindow(item(kFolderOfAll), idle && g_looked && !g_import_busy && !g_one_root);
  if (focus && (!IsWindowVisible(focus) || !IsWindowEnabled(focus))) SetFocus(g_window);
  redraw();
}
template <typename F>
void work(const std::wstring& what, F f) {
  if (!g_working.empty()) return;
  g_working = what;
  tell(L"");
  refresh();
  std::thread([f] {
    auto result = std::make_unique<Result>(f());
    result->look = look();
    if (PostMessageW(g_window, kFinished, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
  }).detach();
}
void begin_import(const std::wstring& file) {
  if (g_import_busy) return tell(say(t::kImportFirst), true);
  import(file);
}
void choose_system(int index) {
  if (index < 0 || index >= static_cast<int>(g_look.systems.size())) return;
  const Look::Row s = g_look.systems[static_cast<size_t>(index)];
  if (!s.complete) return tell(say(g_importing ? t::kNotImportedYet : t::kImportBroken), true, s.directory);
  if (s.directory / L"root" == here().root) return;
  std::string wrong;
  if (!idw::systems::use(here().home, s.name, &wrong)) return tell(explain(wrong), true);
  {
    const std::lock_guard hold(g_places_lock);
    g_places.set_root(s.directory / L"root");
  }
  g_looked = false;
  Look next;
  next.systems = g_look.systems;
  next.of = s.name;
  g_look = next;
  tell(L"");
  refresh();
  SetEvent(g_look_now);
}
void give(Files files) {
  const auto firmware = std::stable_partition(files.begin(), files.end(), [](const std::wstring& f) { return _wcsicmp(fs::path(f).extension().c_str(), L".ipsw"); });
  if (firmware != files.end()) begin_import(*firmware);
  files.erase(firmware, files.end());
  if (files.empty()) return;
  if (!g_look.has_root && g_looked) return tell(say(t::kNoSystemYet), true);
  if (!g_working.empty()) return tell(say(t::kStillWorking), true);
  const bool app = std::any_of(files.begin(), files.end(), [](const std::wstring& f) { return !_wcsicmp(fs::path(f).extension().c_str(), L".ipa"); });
  work(app && g_look.runs ? say(t::kInstalling) : fill(t::kHandling, {std::to_wstring(files.size())}), [files] { return take(files); });
}

// The button that was pressed; IDCANCEL also for none.
int ask(const wchar_t* question, const wchar_t* more, const std::vector<TASKDIALOG_BUTTON>& buttons) {
  TASKDIALOGCONFIG c{};
  c.cbSize = sizeof c;
  c.hwndParent = g_window;
  c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
  c.pszWindowTitle = L"iBolo64";
  c.pszMainInstruction = question;
  c.pszContent = more;
  c.cButtons = static_cast<UINT>(buttons.size());
  c.pButtons = buttons.data();
  c.nDefaultButton = buttons.front().nButtonID;
  int pressed = IDCANCEL;
  return SUCCEEDED(TaskDialogIndirect(&c, &pressed, nullptr, nullptr)) ? pressed : IDCANCEL;
}
bool confirmed(const wchar_t* question, const wchar_t* yes, const wchar_t* more = say(t::kUnsavedIsLost), const wchar_t* no = say(t::kCancel)) {
  return ask(question, more, {{IDOK, yes}, {IDCANCEL, no}}) == IDOK;
}
fs::path choose_place(const fs::path& now) {
  fs::path out;
  IFileOpenDialog* dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return out;
  dialog->SetTitle(say(t::kChooseLocation));
  dialog->SetOptions(FOS_PICKFOLDERS | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM);
  IShellItem* item = nullptr;
  if (SUCCEEDED(SHCreateItemFromParsingName(now.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
    dialog->SetFolder(item);
    std::exchange(item, nullptr)->Release();
  }
  wchar_t* name;
  if (SUCCEEDED(dialog->Show(g_window)) && SUCCEEDED(dialog->GetResult(&item))) {
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
      out = name;
      CoTaskMemFree(name);
    }
    item->Release();
  }
  dialog->Release();
  return out;
}
Files choose(bool firmware) {
  Files out;
  IFileOpenDialog* dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return out;
  const COMDLG_FILTERSPEC apps[] = {{say(t::kIosApps), L"*.ipa"}, {say(t::kAllFiles), L"*.*"}}, systems[] = {{say(t::kIosFirmware), L"*.ipsw"}};
  dialog->SetFileTypes(firmware ? 1 : 2, firmware ? systems : apps);
  dialog->SetTitle(say(firmware ? t::kChooseFirmware : t::kChooseIpa));
  dialog->SetOptions((firmware ? 0 : FOS_ALLOWMULTISELECT) | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM);
  IShellItemArray* items = nullptr;
  DWORD count = 0;
  if (SUCCEEDED(dialog->Show(g_window)) && SUCCEEDED(dialog->GetResults(&items))) items->GetCount(&count);
  for (DWORD i = 0; i < count; ++i) {
    IShellItem* one;
    wchar_t* name;
    if (FAILED(items->GetItemAt(i, &one))) continue;
    if (SUCCEEDED(one->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
      out.push_back(name);
      CoTaskMemFree(name);
    }
    one->Release();
  }
  if (items) items->Release();
  dialog->Release();
  return out;
}
void show_file(const fs::path& file) {
  if (const auto list = ILCreateFromPathW(file.c_str())) {
    SHOpenFolderAndSelectItems(list, 0, nullptr, 0);
    ILFree(list);
  }
}

// Where the systems are kept.
void choose_folder() {
  const fs::path home = here().home, now = g_look.folder;
  const bool usual = now == home / L"instances";
  const HMENU menu = CreatePopupMenu();
  std::wstring shown;  // an ampersand would mark a key
  for (const wchar_t c : now.wstring()) shown.append(c == L'&' ? 2 : 1, c);
  AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, shown.c_str());
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kShowFolder, say(t::kOpenFolder));
  AppendMenuW(menu, MF_STRING, kOtherFolder, say(t::kChangeLocation));
  if (!usual) AppendMenuW(menu, MF_STRING, kUsualFolder, say(t::kUsualLocation));
  RECT r;
  GetWindowRect(item(kFolderOfAll), &r);
  const int picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_BOTTOMALIGN, r.left, r.top, 0, g_window, nullptr);
  DestroyMenu(menu);
  std::error_code error;
  if (picked == kShowFolder) {
    fs::create_directories(now, error);
    ShellExecuteW(g_window, L"open", now.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }
  if (picked != kOtherFolder && picked != kUsualFolder) return;
  const fs::path to = picked == kUsualFolder ? home / L"instances" : choose_place(now);
  if (to.empty() || to == now) return;
  bool move = false;
  if (!g_look.systems.empty()) {
    const bool can = idw::systems::same_drive(now, to);
    const std::wstring more = fill(can ? t::kAskMoveMore : t::kAskOtherDriveMore, {to.wstring()});
    std::vector<TASKDIALOG_BUTTON> buttons;
    if (can) buttons.push_back({IDYES, say(t::kMoveSystems)});
    buttons.push_back({IDNO, say(t::kOnlyLocation)});
    buttons.push_back({IDCANCEL, say(t::kCancel)});
    const int pressed = ask(say(can ? t::kAskMove : t::kAskOtherDrive), more.c_str(), buttons);
    if (pressed != IDYES && pressed != IDNO) return;
    move = pressed == IDYES;
  }
  work(say(move ? t::kMoving : t::kChangingLocation), [home, to, move] {
    std::string wrong;
    if (!idw::systems::set_folder(home, to, move, &wrong)) return Result{false, explain(wrong), {}};
    find_system();
    return Result{true, fill(t::kLocationChanged, {to.wstring()}), {}};
  });
}

std::wstring when_it_applies() { return say(g_look.runs ? t::kAfterRestart : t::kAtNextStart); }
void choose_memory() {
  const HMENU menu = CreatePopupMenu();
  for (const unsigned size : {4u, 6u, 8u, 12u}) {
    if (size >= g_look.total) break;
    std::wstring text = std::to_wstring(size) + L" GB";
    if (size == idw::memory_choice::kOfThePhone) text = fill(t::kAsOnPhone, {text});
    AppendMenuW(menu, MF_STRING | (size == g_look.memory ? MF_CHECKED : 0), kGigabytes + size, text.c_str());
  }
  RECT r;
  GetWindowRect(item(kMemory), &r);
  const int picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_BOTTOMALIGN, r.left, r.top, 0, g_window, nullptr);
  DestroyMenu(menu);
  if (picked < kGigabytes) return;
  const auto size = static_cast<unsigned>(picked - kGigabytes);
  if (size == g_look.memory) return;
  if (!idw::memory_choice::write(here().root, size)) return tell(say(t::kNotSaved), true);
  g_look.memory = size;
  tell(fill(t::kMemorySet, {std::to_wstring(size) + L" GB", when_it_applies()}));
  refresh();
}

void choose_refresh() {
  const HMENU menu = CreatePopupMenu();
  for (const unsigned rate : idw::refresh_choice::kRates) {
    const std::wstring text = fill(rate == idw::refresh_choice::kOfThePhone ? t::kAsOnPhone : t::kSmoother, {std::to_wstring(rate) + L" Hz"});
    AppendMenuW(menu, MF_STRING | (rate == g_look.refresh ? MF_CHECKED : 0), kRates + rate, text.c_str());
  }
  RECT r;
  GetWindowRect(item(kRefresh), &r);
  const int picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_BOTTOMALIGN, r.left, r.top, 0, g_window, nullptr);
  DestroyMenu(menu);
  if (picked < kRates) return;
  const auto rate = static_cast<unsigned>(picked - kRates);
  if (rate == g_look.refresh) return;
  if (!idw::refresh_choice::write(here().root, rate)) return tell(say(t::kNotSaved), true);
  g_look.refresh = rate;
  tell(fill(t::kRefreshSet, {std::to_wstring(rate) + L" Hz", when_it_applies()}));
  refresh();
}

void choose_language() {
  const HMENU menu = CreatePopupMenu();
  const auto& all = idw::settings::languages();
  for (size_t i = 0; i < all.size(); ++i)
    AppendMenuW(menu, MF_STRING | (g_look.language.code == all[i].code ? MF_CHECKED : 0), kLanguages + i, all[i].name);
  RECT r;
  GetWindowRect(item(kLanguage), &r);
  const int picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_BOTTOMALIGN, r.left, r.top, 0, g_window, nullptr);
  DestroyMenu(menu);
  if (picked < kLanguages) return;
  const auto& language = all[static_cast<size_t>(picked - kLanguages)];
  if (g_look.language.code == language.code) return;
  if (!idw::settings::set_language(here().root, language.code)) return tell(say(t::kNotSaved), true);
  g_look.language = {language.code, true};
  tell(fill(t::kLanguageSet, {language.name, when_it_applies()}));
  refresh();
}

INT_PTR CALLBACK serial_box(HWND box, UINT message, WPARAM w, LPARAM) {
  if (message == WM_INITDIALOG) {
    SetWindowTextW(box, say(t::kSerial));
    SetDlgItemTextW(box, kSerialNote, say(t::kSerialNote));
    SetDlgItemTextW(box, kSerialRandom, say(t::kRandom));
    SetDlgItemTextW(box, kSerialDefault, say(t::kDefault));
    SetDlgItemTextW(box, IDOK, say(t::kSave));
    SetDlgItemTextW(box, IDCANCEL, say(t::kCancel));
    SendDlgItemMessageW(box, kSerialText, EM_SETLIMITTEXT, idw::serial_choice::kLongest, 0);
    SetDlgItemTextW(box, kSerialText, idw::to_wide(g_look.serial).c_str());
    return TRUE;
  }
  if (message != WM_COMMAND) return FALSE;
  switch (LOWORD(w)) {
    case kSerialRandom: SetDlgItemTextW(box, kSerialText, idw::to_wide(idw::settings::random_serial()).c_str()); return TRUE;
    case kSerialDefault: SetDlgItemTextW(box, kSerialText, idw::to_wide(idw::serial_choice::kDefault).c_str()); return TRUE;
    case IDCANCEL: EndDialog(box, IDCANCEL); return TRUE;
    case IDOK: {
      const std::string text = idw::to_utf8(text_of(GetDlgItem(box, kSerialText)));
      if (!idw::serial_choice::valid(text)) {
        SetDlgItemTextW(box, kSerialNote, say(t::kSerialWrong));
        MessageBeep(MB_ICONWARNING);
        return TRUE;
      }
      if (text == g_look.serial) {
        EndDialog(box, IDCANCEL);
        return TRUE;
      }
      g_look.serial = text;
      EndDialog(box, IDOK);
      return TRUE;
    }
  }
  return FALSE;
}
void choose_serial() {
  const fs::path root = here().root;
  if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kSerialBox), g_window, serial_box, 0) != IDOK) return;
  if (!idw::settings::set_serial(root, g_look.serial)) return tell(say(t::kNotSaved), true);
  refresh();
  tell(fill(t::kSerialSet, {idw::to_wide(g_look.serial), when_it_applies()}));
}

void switch_camera() {
  using idw::camera_choice::Camera;
  const idw::Places places = here();
  const bool on = !g_look.camera;
  if (on && !idw::settings::has_camera_part(places))
    return tell(fill(t::kNoCameraPart, {idw::settings::kCameraPart}), true);
  work(say(on ? t::kCameraGoesOn : t::kCameraGoesOff), [places, on] {
    const std::string wrong = idw::settings::switch_camera(places, on ? Camera::kWebcam : Camera::kOff);
    if (!wrong.empty()) return Result{false, explain(wrong), {}};
    const std::wstring name = places.root.parent_path().filename().wstring();
    return Result{true, fill(on ? t::kCameraOn : t::kCameraOff, {name}), {}};
  });
}
void switch_microphone() {
  const bool on = !g_look.microphone;
  if (!idw::microphone_choice::write(here().root, on)) return tell(say(t::kNotSaved), true);
  g_look.microphone = on;
  tell(fill(on ? t::kMicrophoneOn : t::kMicrophoneOff, {here().root.parent_path().filename().wstring()}));
  refresh();
}
void switch_sound() {
  const bool on = !g_look.sound;
  if (!idw::sound_choice::write(here().root, on)) return tell(say(t::kNotSaved), true);
  g_look.sound = on;
  tell(fill(on ? t::kSoundOn : t::kSoundOff, {here().root.parent_path().filename().wstring()}));
  refresh();
}

// The window's own language: the one that was chosen here, or that of Windows.
fs::path language_file() { return here().home / L"window-language"; }
int chosen_language() {
  char code[16] = "";
  if (FILE* f = _wfopen(language_file().c_str(), L"rb")) {
    if (fscanf(f, "%15s", code) != 1) code[0] = 0;
    fclose(f);
  }
  for (int i = 0; i < static_cast<int>(std::size(t::kLanguages)); ++i)
    if (!strcmp(code, t::kLanguages[i].code)) return i;
  return -1;
}
int language_of_windows() {
  const LANGID id = GetUserDefaultUILanguage();
  const WORD sub = SUBLANGID(id);
  switch (PRIMARYLANGID(id)) {
    case LANG_CHINESE:
      return sub == SUBLANG_CHINESE_TRADITIONAL || sub == SUBLANG_CHINESE_HONGKONG || sub == SUBLANG_CHINESE_MACAU ? t::kHant : t::kHans;
    case LANG_JAPANESE: return t::kJapanese;
    case LANG_KOREAN: return t::kKorean;
    default: return t::kEnglish;
  }
}
void speak() {
  const int chosen = chosen_language();
  t::g_language = chosen < 0 ? language_of_windows() : chosen;
}
void label() {
  SetWindowTextW(g_window, say(t::kTitle));
  SetWindowTextW(item(kInterface), say(t::kInterfaceLanguage));
  SetWindowTextW(item(kDownload), say(t::kDownload));
  SetWindowTextW(item(kImport), say(g_importing ? t::kCancelImport : t::kImport));
  SetWindowTextW(item(kFolderOfAll), say(t::kLocation));
  SetWindowTextW(item(kStart), say(t::kStart));
  SetWindowTextW(item(kRestart), say(t::kRestart));
  SetWindowTextW(item(kStop), say(t::kShutDown));
  SetWindowTextW(item(kInstall), say(t::kChooseIpa));
  SetWindowTextW(item(kFolder), say(t::kSharedFolder));
  SetWindowTextW(item(kShot), say(t::kScreenshot));
  SetWindowTextW(item(kSerial), say(t::kSerial));
  SetWindowTextW(item(kClean), say(t::kClean));
}
void choose_interface() {
  const HMENU menu = CreatePopupMenu();
  const int now = chosen_language();
  AppendMenuW(menu, MF_STRING | (now < 0 ? MF_CHECKED : 0), kInterfaces, say(t::kLikeWindows));
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  for (int i = 0; i < static_cast<int>(std::size(t::kLanguages)); ++i)
    AppendMenuW(menu, MF_STRING | (now == i ? MF_CHECKED : 0), static_cast<UINT_PTR>(kInterfaces + 1 + i), t::kLanguages[i].name);
  RECT r;
  GetWindowRect(item(kInterface), &r);
  const int picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTALIGN, r.right, r.bottom, 0, g_window, nullptr) - kInterfaces - 1;
  DestroyMenu(menu);
  if (picked < -1 || picked == now) return;
  bool saved = false;
  if (picked < 0) {
    saved = DeleteFileW(language_file().c_str());
  } else if (FILE* f = _wfopen(language_file().c_str(), L"wb")) {
    const bool written = fprintf(f, "%s\n", t::kLanguages[picked].code) > 0;
    saved = !fclose(f) && written;
  }
  if (!saved) return tell(say(t::kNotSaved), true);
  speak();
  make_fonts();
  label();
  tell(L"");
  refresh();
}

// The browser does it, from Apple.
void download_firmware() {
  constexpr wchar_t kFirmware[] =
      L"https://updates.cdn-apple.com/2026FallFCS/c88fcdd7-5c0b-4f57-81f3-42fc081327fc/iPhone14,7_27.2.1_24B156_Restore.ipsw";
  const bool opened = reinterpret_cast<INT_PTR>(ShellExecuteW(g_window, L"open", kFirmware, nullptr, nullptr, SW_SHOWNORMAL)) > 32;
  tell(say(opened ? t::kDownloadOpened : t::kNoBrowser), !opened);
}

void press(int id) {
  if (id == kMessage && !g_shown_file.empty()) return show_file(g_shown_file);
  if (id == kImport && !g_import_busy) return give(choose(true));
  if (id == kImport) {
    if (confirmed(say(t::kAskCancelImport), say(t::kCancelImport), say(t::kAskCancelImportMore), say(t::kKeepImporting)) && g_importing) {
      g_cancelled = true;
      TerminateProcess(g_importing, 1);
    }
    return;
  }
  if (id == kInterface) return choose_interface();
  if (id == kDownload) return download_firmware();
  if (!g_working.empty()) return;
  switch (id) {
    case kStart: return work(say(t::kStarting), start);
    case kStop:
      if (confirmed(say(t::kAskShutDown), say(t::kShutDown))) work(say(t::kShuttingDown), stop);
      return;
    case kRestart:
      if (confirmed(say(t::kAskRestart), say(t::kRestart))) work(say(t::kRestarting), restart);
      return;
    case kInstall: return give(choose(false));
    case kFolderOfAll: return choose_folder();
    case kMemory: return choose_memory();
    case kRefresh: return choose_refresh();
    case kLanguage: return choose_language();
    case kSerial: return choose_serial();
    case kCamera: return switch_camera();
    case kMicrophone: return switch_microphone();
    case kSound: return switch_sound();
    case kShot: return work(say(t::kShooting), shoot);
    case kClean: return work(say(t::kCleaning), clean);
    case kFolder: {
      std::wstring said, wrong;
      if (!idw::share::command(here().root, {L"open"}, &said, &wrong)) tell(explain(idw::to_utf8(wrong)), true);
      return;
    }
  }
}

LRESULT CALLBACK button_proc(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
  if (message == WM_MOUSEMOVE && g_hovered != window) {
    g_hovered = window;
    TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, window, 0};
    TrackMouseEvent(&track);
    InvalidateRect(window, nullptr, FALSE);
  } else if (message == WM_MOUSELEAVE && g_hovered == window) {
    g_hovered = nullptr;
    InvalidateRect(window, nullptr, FALSE);
  } else if (message == WM_ERASEBKGND) {
    return 1;
  }
  return DefSubclassProc(window, message, w, l);
}

LRESULT CALLBACK handle(HWND window, UINT message, WPARAM w, LPARAM l) {
  switch (message) {
    case WM_CREATE: {
      g_window = window;
      const auto add = [&](const wchar_t* kind, DWORD style, Id id) {
        return CreateWindowW(kind, L"", WS_CHILD | style, 0, 0, 0, 0, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
      };
      add(L"STATIC", WS_VISIBLE | SS_OWNERDRAW, kStatus);
      add(L"LISTBOX", WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, kSystems);
      for (const Id id : {kDownload, kImport, kFolderOfAll, kStart, kRestart, kStop, kInstall, kFolder, kShot, kMemory, kRefresh, kLanguage, kSerial, kClean, kCamera, kMicrophone, kSound, kInterface})
        SetWindowSubclass(add(L"BUTTON", WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, id), button_proc, 0, 0);
      add(L"STATIC", WS_VISIBLE | SS_OWNERDRAW | SS_NOTIFY, kMessage);
      add(L"STATIC", SS_OWNERDRAW, kImportShown);
      label();
      DragAcceptFiles(window, TRUE);
      apply_theme();
      return 0;
    }
    case kLooked: {
      const std::unique_ptr<Look> seen(reinterpret_cast<Look*>(l));
      if (seen->of != here().root.parent_path().filename().wstring()) return 0;  // of the one chosen before
      g_look = *seen;
      g_looked = true;
      refresh();
      return 0;
    }
    case kFinished: {
      const std::unique_ptr<Result> result(reinterpret_cast<Result*>(l));
      g_working.clear();
      g_look = result->look;
      tell(result->text, !result->done, result->file);
      refresh();
      return 0;
    }
    case kImportStep: {
      if (w) {
        g_importing = reinterpret_cast<HANDLE>(w);
        SetWindowTextW(item(kImport), say(t::kCancelImport));
        ShowWindow(item(kImportShown), SW_SHOW);
        tell(say(t::kImportTime));
      } else {
        const std::unique_ptr<ImportStep> step(reinterpret_cast<ImportStep*>(l));
        g_import_text = step->text;
        g_import_percent = step->percent;
      }
      SetWindowTextW(item(kImportShown), g_import_text.c_str());
      InvalidateRect(item(kImportShown), nullptr, FALSE);
      SetEvent(g_look_now);
      return 0;
    }
    case kImportEnded: {
      const std::unique_ptr<Imported> ended(reinterpret_cast<Imported*>(l));
      if (g_importing) CloseHandle(g_importing);
      g_importing = nullptr;
      g_import_busy = false;
      SetWindowTextW(item(kImport), say(t::kImport));
      ShowWindow(item(kImportShown), SW_HIDE);
      std::string wrong;
      if (ended->done && !g_one_root && !g_look.has_root && idw::systems::use(here().home, ended->name, &wrong)) {  // the first one
        find_system();
      }
      tell(g_cancelled ? say(t::kImportCancelled) : ended->text, !ended->done && !g_cancelled);
      SetEvent(g_look_now);
      if (!g_cancelled && GetForegroundWindow() != window) FlashWindow(window, TRUE);
      return 0;
    }
    case WM_MEASUREITEM: reinterpret_cast<MEASUREITEMSTRUCT*>(l)->itemHeight = static_cast<UINT>(px(kRow)); return TRUE;
    case WM_CTLCOLORLISTBOX: {
      static HBRUSH brush;
      if (brush) DeleteObject(brush);
      brush = CreateSolidBrush(g_colors.card);
      return reinterpret_cast<LRESULT>(brush);
    }
    case WM_CONTEXTMENU: {
      const HWND list = item(kSystems);
      if (reinterpret_cast<HWND>(w) != list) break;
      POINT at{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
      int index = ListBox_GetCurSel(list);
      if (l == -1) {  // from the keyboard
        at = {px(40), px(20)};
        ClientToScreen(list, &at);
      } else {
        POINT in = at;
        ScreenToClient(list, &in);
        const LRESULT hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, MAKELPARAM(in.x, in.y));
        index = HIWORD(hit) ? -1 : LOWORD(hit);
      }
      if (index < 0 || index >= static_cast<int>(g_look.systems.size())) return 0;
      const fs::path place = g_look.systems[static_cast<size_t>(index)].directory;
      const HMENU menu = CreatePopupMenu();
      AppendMenuW(menu, MF_STRING, kShowPlace, say(t::kShowInExplorer));
      if (TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, window, nullptr) == kShowPlace) show_file(place);
      DestroyMenu(menu);
      return 0;
    }
    case WM_COMMAND:
      if (LOWORD(w) == kSystems) {
        if (HIWORD(w) == LBN_SELCHANGE) {
          choose_system(ListBox_GetCurSel(item(kSystems)));
          show_systems();
        }
        return 0;
      }
      if (LOWORD(w) == IDOK) {
        const HWND focus = GetFocus();
        if (focus && focus != window && focus != item(kSystems)) SendMessageW(focus, BM_CLICK, 0, 0);
      } else if (HIWORD(w) == BN_CLICKED) {  // the same number as STN_CLICKED
        press(LOWORD(w));
      }
      return 0;
    case WM_DRAWITEM: draw_item(*reinterpret_cast<const DRAWITEMSTRUCT*>(l)); return TRUE;
    case WM_SETCURSOR:
      if (reinterpret_cast<HWND>(w) == item(kMessage) && !g_shown_file.empty()) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
      }
      break;
    case WM_DROPFILES: {
      const auto drop = reinterpret_cast<HDROP>(w);
      Files files(DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0));
      for (UINT i = 0; i < files.size(); ++i) {
        files[i].resize(DragQueryFileW(drop, i, nullptr, 0));
        DragQueryFileW(drop, i, files[i].data(), static_cast<UINT>(files[i].size()) + 1);
      }
      DragFinish(drop);
      SetForegroundWindow(window);
      give(files);
      return 0;
    }
    case WM_COPYDATA: {  // files, from another start of this program
      const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(l);
      const std::wstring all(static_cast<const wchar_t*>(data->lpData), data->cbData / sizeof(wchar_t));
      Files files;
      for (size_t from = 0, end; (end = all.find(L'\n', from)) != std::wstring::npos; from = end + 1) files.push_back(all.substr(from, end - from));
      give(files);
      return TRUE;
    }
    case WM_SIZE:
      if (w != SIZE_MINIMIZED) SetEvent(g_look_now);
      return 0;
    case WM_DPICHANGED: {
      g_dpi = HIWORD(w);
      make_fonts();
      const RECT& r = *reinterpret_cast<const RECT*>(l);
      SetWindowPos(window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
      lay_out();
      redraw();
      return 0;
    }
    case WM_SETTINGCHANGE:
      apply_theme();
      redraw();
      return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_CLOSE:
      // Half a start or an installation cut off would leave a mess.
      if (!g_working.empty() || g_import_busy) {
        tell(say(g_import_busy ? t::kCloseAfterImport : t::kCloseAfterWork), true);
        return 0;
      }
      DestroyWindow(window);
      return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
  }
  return DefWindowProcW(window, message, w, l);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, wchar_t*, int show) {
  int count;
  wchar_t** all = CommandLineToArgvW(GetCommandLineW(), &count);
  Files files(all + 1, all + count);
  LocalFree(all);
  std::error_code error;
  if (files.size() >= 2 && files[0] == L"--root") {
    g_one_root = true;
    g_places.set_root(files[1]);
    files.erase(files.begin(), files.begin() + 2);
  } else {
    fs::create_directories(g_places.home, error);
    find_system();
  }
  for (std::wstring& f : files) f = fs::absolute(f, error).wstring();

  // One window for the systems, and for each root that was named.
  const std::wstring pipe = idw::control_link::pipe_name((g_one_root ? g_places.root : g_places.home).c_str());
  const std::wstring name = L"iBolo64Control" + pipe.substr(std::min(pipe.size(), pipe.find_last_of(L'-')));
  if (const HWND other = FindWindowW(name.c_str(), nullptr)) {
    if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
    SetForegroundWindow(other);
    std::wstring lines;
    for (const std::wstring& f : files) lines += f + L'\n';
    COPYDATASTRUCT data{0, static_cast<DWORD>(lines.size() * sizeof(wchar_t)), lines.data()};
    if (!files.empty()) SendMessageW(other, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data));
    return 0;
  }

  speak();
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  ULONG_PTR drawing;
  const Gdiplus::GdiplusStartupInput input;
  Gdiplus::GdiplusStartup(&drawing, &input, nullptr);
  g_look_now = CreateEventW(nullptr, FALSE, FALSE, nullptr);

  WNDCLASSW kind{};
  kind.lpfnWndProc = handle;
  kind.hInstance = instance;
  kind.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  kind.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
  kind.lpszClassName = name.c_str();
  RegisterClassW(&kind);
  CreateWindowExW(0, kind.lpszClassName, L"", kStyle, CW_USEDEFAULT, CW_USEDEFAULT, 0, 0, nullptr, nullptr, instance, nullptr);
  if (!g_window) return 1;
  g_dpi = static_cast<int>(GetDpiForWindow(g_window));
  make_fonts();
  size_window();
  lay_out();
  refresh();
  ShowWindow(g_window, show);
  std::thread(keep_looking).detach();
  give(files);

  for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;) {
    if (IsDialogMessageW(g_window, &m)) continue;
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  return 0;
}
