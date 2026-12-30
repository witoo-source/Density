// SPDX-License-Identifier: GPL-3.0-or-later

// The command line: starts and stops iOS, installs apps and works the phone. Its commands for the
// panel are those of iDroid's tools/panel.py.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "base/camera_choice.h"
#include "base/memory_choice.h"
#include "base/microphone_choice.h"
#include "base/refresh_choice.h"
#include "base/serial_choice.h"
#include "base/sound_choice.h"
#include "cli/keys.h"
#include "cli/png.h"
#include "cli/session.h"
#include "cli/settings.h"
#include "cli/share.h"
#include "cli/systems.h"
#include "cli/translation_order.h"
#include "devtools/cli.h"

namespace {

namespace fs = std::filesystem;
using idw::Places;
using idw::quoted;
using idw::Session;
using idw::to_utf8;
using idw::to_wide;

constexpr char kUsage[] =
    "usage: density [--system NAME | --root DIRECTORY] COMMAND...\n"
    "\n"
    "  systems                   the systems of this computer; * is the one that commands are for\n"
    "  import FILE.ipsw [NAME]   make a system out of a firmware file; the others stay as they are.\n"
    "                            Or out of a folder with the files of one that are needed\n"
    "  use NAME                  the system that commands are for from now on\n"
    "  folder                    where the systems are\n"
    "    folder PLACE            another folder from now on, or \"default\"; the systems stay where they are\n"
    "    folder PLACE move       the same, and the systems go along: within one drive, and none may run\n"
    "  window                    show the window that does these things\n"
    "  dev COMMAND...            Density DevTools: new, install (.app/.xcarchive/.ipa), run --watch,\n"
    "                            launch, terminate, apps, openurl, debug (LLDB/DAP), logs, crashes, preview, forward\n"
    "\n"
    "  start                     start iOS; the home screen follows after about a minute, the first time after several\n"
    "  stop                      shut it down\n"
    "  restart                   shut it down and start it, with the apps that wait\n"
    "  install [APP.ipa ...]     install apps, without a restart; while iOS is off they\n"
    "                            wait for the next start.\n"
    "                            Without a file: those that wait\n"
    "  memory [GB]               how much memory iOS believes to have, 4 to 16; from the next start on.\n"
    "                            Without a number: what is set. 6 as on the phone is what is tested most\n"
    "  refresh [60|90|120]       how many pictures a second iOS draws at most, from the next start on. More looks\n"
    "                            smoother and takes more of the processor. Without a number: what is set\n"
    "  language [CODE]           the language of iOS, from the next start on; the region stays.\n"
    "                            Without a code: what is set, and which there are\n"
    "  serial [NUMBER]           the serial number that iOS shows, from the next start on: letters and digits,\n"
    "                            \"random\" or \"default\". Without one: what is set\n"
    "  camera [on|off|test]      whether iOS has a camera, the PC's webcam. It is off at first. The webcam\n"
    "                            runs only while iOS uses it. test: a test picture instead\n"
    "  microphone [on|off]       whether iOS hears the PC's microphone. It is off at first\n"
    "  sound [on|off]            whether the PC plays the sound of iOS\n"
    "  clean                     delete the temporary files that earlier starts of iOS have left; it must be off\n"
    "  share                     where the folder is that Windows and iOS share; whether iOS runs or not:\n"
    "    share ls [FOLDER]       what is in it\n"
    "    share put FILE...       copy files or folders into it\n"
    "    share get NAME [TO]     copy something out of it, to the current directory or to TO\n"
    "    share open              show it in the Explorer\n"
    "    share link PLACE        make it a folder of Windows at PLACE, too\n"
    "  order FOLDER [NUMBER ...] make iOS faster by what \"ikernel --record FOLDER\" wrote down while it was used:\n"
    "                            the next start translates that first, together. Numbers: processes to begin with\n"
    "\n"
    "Several of these can follow each other. Places are 0 to 1 from the top left:\n"
    "\n"
    "  status                    whether it runs (exit code 1: no)\n"
    "  ps                        its processes: number, Windows process, program\n"
    "  shot FILE.png             save the screen\n"
    "  tap X Y [SECONDS]         touch, or hold for so long\n"
    "  swipe X0 Y0 X1 Y1 [SECONDS]\n"
    "  home, switcher            go to the home screen, show the open apps\n"
    "  key NAME                  power, volup, voldown, or keys: return, cmd+v, shift+tab, ...\n"
    "                            (power does not lock iOS while its lock screen is switched off)\n"
    "  type TEXT                 type on the keyboard (US layout); for other letters: copy, then key cmd+v\n"
    "  copy TEXT                 put a text on the clipboard of iOS\n"
    "  clipboard                 print the text on it\n"
    "  wake                      press the side button if the screen is off\n"
    "  sleep SECONDS\n";

// UTF-8 in files and pipes; a console shows every letter whatever its code page.
void write(DWORD where, const std::string& text) {
  const HANDLE to = GetStdHandle(where);
  DWORD mode, done;
  if (GetConsoleMode(to, &mode)) {
    const std::wstring wide = to_wide(text);
    WriteConsoleW(to, wide.data(), static_cast<DWORD>(wide.size()), &done, nullptr);
  } else {
    WriteFile(to, text.data(), static_cast<DWORD>(text.size()), &done, nullptr);
  }
}
void say(const std::string& text) { write(STD_OUTPUT_HANDLE, text + "\n"); }
int fail(const std::string& text, int code = 1) {
  write(STD_ERROR_HANDLE, "density: " + text + "\n");
  return code;
}

// ---- systems -------------------------------------------------------------------------------------

int list_systems(const Places& places) {
  const std::wstring current = idw::systems::current(places.home);
  std::string out;
  for (const idw::systems::System& s : idw::systems::all(places.home)) {
    const bool here = !_wcsicmp(s.name.c_str(), current.c_str());
    out += (here ? "* " : "  ") + to_utf8(s.name) + "\t" + (s.version.empty() ? "-" : s.version + " (" + s.build + ")") + "\t" +
           (!s.complete ? "incomplete" : idw::systems::runs(s) ? "runs" : "off") + "\t" + to_utf8(s.directory) + "\n";
  }
  write(STD_OUTPUT_HANDLE, out);
  return out.empty() ? fail("there is no system yet: density import FILE.ipsw") : 0;
}
int import_command(const Places& places, const std::vector<std::wstring>& words) {
  std::wstring name = words.size() == 3 ? words[2] : L"";
  std::string wrong, last;
  DWORD mode;
  const bool console = GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode);
  int percent = -1;
  // On a console one line that changes; in a pipe "step NAME PERCENT" for the window.
  const auto tell = [&](const std::string& step, double share) {
    const int now = static_cast<int>(share * 100);
    if (step == last && now == percent) return;
    if (console && step != last && !last.empty()) say("");
    last = step;
    percent = now;
    write(STD_OUTPUT_HANDLE, console ? "\r" + step + ": " + std::to_string(now) + "%  " : "step " + step + " " + std::to_string(now) + "\n");
  };
  const bool done = idw::systems::import(places, words[1], &name, tell, &wrong);
  if (console && !last.empty()) say("");
  if (!done) return fail(wrong);
  if (!wrong.empty()) say(wrong);
  say("imported " + to_utf8(name));
  return 0;
}

// ---- starting and installing ---------------------------------------------------------------------

constexpr wchar_t kInstaller[] = L"idroid-installd", kRegister[] = L"ibolo64-register.dylib";

bool has_installer(const Places& places) {
  std::error_code error;
  return fs::exists(places.part(kInstaller), error) && fs::exists(places.part(kRegister), error);
}

// Has fwprep put iDroid's installer into iOS, and an app into its inbox unless there is none. The
// installer tells what became of a tracked one.
bool to_installer(const Places& places, const fs::path& app = {}, const std::wstring& key = {}, bool tracked = false) {
  const fs::path tool = places.part(L"fwprep.exe");
  std::wstring command = quoted(tool) + L" install-app -root " + quoted(places.root) + L" -service " + quoted(places.part(kInstaller)) +
                         L" -library " + quoted(places.part(kRegister));
  if (!app.empty()) command += L" -key " + key + (tracked ? L" -tracked " : L" ") + quoted(app);
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process;
  if (!CreateProcessW(tool.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process)) {
    fail("missing: " + to_utf8(tool) + " (see README.md)");
    return false;
  }
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return !code;
}

// Sorts by time.
std::wstring new_key() {
  SYSTEMTIME t;
  GetSystemTime(&t);
  wchar_t out[64];
  swprintf(out, 64, L"%04u%02u%02u-%02u%02u%02u%03u-%lu", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId());
  return out;
}

bool installer_runs(const Places& places) {
  std::string processes;
  Session session(places.root);
  return session.busy() || (session.runs() && session.ask({"ps"}, &processes) && processes.find("/usr/libexec/idroid-installd") != std::string::npos);
}

// Until the installer is done with it.
int wait_for_app(const Places& places, const std::wstring& key) {
  constexpr ULONGLONG kUntilItRuns = 40000, kLongest = 20 * 60000;
  constexpr DWORD kLook = 500, kLookForIt = 5000;
  const fs::path result = places.inbox() / L".results" / key, job = places.root / L"private/var/idroid/install-jobs" / key;
  std::error_code error;
  std::string before;
  const ULONGLONG began = GetTickCount64();
  for (ULONGLONG seen = began, looked = began, now; (now = GetTickCount64()) - began < kLongest; Sleep(kLook)) {
    std::string stage, detail;
    std::ifstream in(result, std::ios::binary);
    std::getline(in, stage);
    std::getline(in, detail, '\0');
    in.close();
    if (stage != before && !stage.empty()) say(before = stage);
    const bool installed = stage == "installed";
    if (installed || stage == "invalid" || stage == "failed" || stage == "restored" || stage == "recovery") {
      fs::remove(result, error);
      fs::remove(job, error);
      return installed ? 0 : fail("not installed: " + detail);
    }
    if (now - looked < kLookForIt) continue;
    looked = now;
    if (installer_runs(places)) seen = now;
    if (now - seen < kUntilItRuns) continue;
    fs::remove(job, error);  // so that iOS itself tells when it fails
    say("it is installed at the next start");
    return 0;
  }
  return fail("not installed: iOS takes too long, see " + to_utf8(places.log));
}

int setting_command(const Places& places, const std::vector<std::wstring>& words) {
  namespace settings = idw::settings;
  const std::string what = to_utf8(words[0]);
  const bool language = what == "language";
  if (words.size() > 2) return fail(what + " takes one value", 2);
  if (words.size() == 1 && !language) {
    say(settings::serial(places.root));
    return 0;
  }
  if (words.size() == 1) {
    const settings::Spoken now = settings::language(places.root);
    say((now.code.empty() ? "not known" : now.code) + (now.waits ? " (from the next start on)" : "") + "\n");
    for (const auto& l : settings::languages()) say("  " + std::string(l.code) + "\t" + to_utf8(l.name));
    return 0;
  }
  const std::string value = to_utf8(words[1]);
  if (language) {
    const auto& all = settings::languages();
    if (std::none_of(all.begin(), all.end(), [&](const auto& l) { return value == l.code; }))
      return fail("no such language: " + value + " (density language lists them)", 2);
    if (!settings::set_language(places.root, value)) return fail("cannot save the language");
  } else {
    const std::string serial = value == "random" ? settings::random_serial() : value == "default" ? "" : value;
    if (!serial.empty() && !idw::serial_choice::valid(serial)) return fail("serial: 1 to 32 letters and digits, random or default", 2);
    if (!settings::set_serial(places.root, serial)) return fail("cannot save the serial number");
    say(settings::serial(places.root));
  }
  if (Session(places.root).runs()) say("from the next start on");
  return 0;
}

int device_command(const Places& places, const std::vector<std::wstring>& words) {
  using idw::camera_choice::Camera;
  const std::string what = to_utf8(words[0]), value = words.size() > 1 ? to_utf8(words[1]) : "";
  if (what != "camera") {
    const bool sound = what == "sound";
    if (words.size() == 1) {
      say((sound ? idw::sound_choice::read(places.root) : idw::microphone_choice::read(places.root)) ? "on" : "off");
      return 0;
    }
    if (words.size() > 2 || (value != "on" && value != "off")) return fail(what + ": on or off", 2);
    const bool on = value == "on";
    return (sound ? idw::sound_choice::write(places.root, on) : idw::microphone_choice::write(places.root, on)) ? 0 : fail("cannot save this");
  }
  if (words.size() == 1) {
    const Camera now = idw::camera_choice::read(places.root);
    say(now == Camera::kOff ? "off" : now == Camera::kWebcam ? "on" : "test");
    return 0;
  }
  if (words.size() > 2 || (value != "on" && value != "off" && value != "test")) return fail("camera: on, off or test", 2);
  if (value != "off" && !idw::settings::has_camera_part(places))
    return fail("missing: " + to_utf8(places.part(idw::settings::kCameraPart)) + " (see README.md)");
  const std::string wrong = idw::settings::switch_camera(
      places, value == "on" ? Camera::kWebcam : value == "test" ? Camera::kTestPicture : Camera::kOff);
  return wrong.empty() ? 0 : fail(wrong);
}

// What waits for a start. It says what does not work; that does not keep iOS from starting.
bool prepare(const Places& places) {
  const std::string wrong = idw::settings::apply(places);
  if (!wrong.empty()) fail(wrong);
  const bool ready = !has_installer(places) || to_installer(places);
  return ready && wrong.empty();
}

int install_command(const Places& places, bool running, const std::vector<std::wstring>& apps) {
  if (apps.empty()) {
    if (!running) return prepare(places) ? 0 : 1;
    for (const fs::path& app : places.waiting_apps()) say(to_utf8(app) + ": waits");
    return 0;
  }
  if (!has_installer(places))
    return fail("missing: " + to_utf8(places.part(kInstaller)) + " or " + to_utf8(places.part(kRegister)) + " (see README.md)");
  int code = 0;
  std::vector<std::wstring> keys;
  for (const std::wstring& app : apps) {
    keys.push_back(new_key());
    if (to_installer(places, app, keys.back(), running)) continue;
    keys.pop_back();
    code = 1;
  }
  if (!running && !keys.empty()) say("iOS installs this at the next start");
  if (running)
    for (const std::wstring& key : keys) code |= wait_for_app(places, key);
  return code;
}

int start_command(const Places& places) {
  const fs::path ikernel = places.bin / L"ikernel.exe", &log = places.log;
  std::error_code error;
  if (!fs::is_directory(places.root, error)) return fail("missing: " + to_utf8(places.root) + " (see density import)");
  prepare(places);
  fs::create_directories(log.parent_path(), error);
  SECURITY_ATTRIBUTES inherited{sizeof inherited, nullptr, TRUE};
  HANDLE files[] = {
      CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr),
      CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, &inherited, CREATE_ALWAYS, 0, nullptr)};
  if (files[1] == INVALID_HANDLE_VALUE) return fail("cannot write " + to_utf8(log));
  // Nothing else of ours goes along: whoever reads our output would wait for iOS to end.
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof startup;
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = startup.StartupInfo.hStdOutput = files[0];
  startup.StartupInfo.hStdError = files[1];
  alignas(16) char attributes[256];
  SIZE_T size = sizeof attributes;
  startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes);
  if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size) ||
      !UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, files, sizeof files, nullptr, nullptr))
    return fail("cannot start iOS");
  std::wstring command = quoted(ikernel) + L" --root " + quoted(places.root) + L" /sbin/launchd";
  PROCESS_INFORMATION process;
  // A console of its own that nobody sees: iOS goes on when this one is closed.
  const auto create = [&](DWORD more) {
    return CreateProcessW(ikernel.c_str(), command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | more,
                          nullptr, places.bin.c_str(), &startup.StartupInfo, &process);
  };
  if (!create(CREATE_BREAKAWAY_FROM_JOB) && !create(0)) return fail("missing: " + to_utf8(ikernel) + " (see README.md)");
  constexpr DWORD kLook = 200;
  constexpr int kLooks = 100;
  for (int i = 0; i < kLooks; ++i) {
    if (WaitForSingleObject(process.hProcess, kLook) == WAIT_OBJECT_0) return fail("iOS did not start, see " + to_utf8(log));
    std::string status;
    Session session(places.root);
    if (session.runs() && session.ask({"status"}, &status)) {
      say("iOS starts; the home screen follows after about a minute; the first time, or after an update, after several.\nlog: " + to_utf8(log));
      return 0;
    }
  }
  return fail("iOS does not answer, see " + to_utf8(log));
}

int window_command(const Places& places, const fs::path& root) {
  std::error_code error;
  const fs::path finished = places.bin.parent_path() / L"iBolo64.exe";
  const fs::path program = fs::exists(finished, error) ? finished : places.bin / L"ibolo64w.exe";
  std::wstring command = quoted(program) + (root.empty() ? L"" : L" --root " + quoted(root));
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process;
  if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
    return fail("missing: " + to_utf8(program) + " (see README.md)");
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return 0;
}

int stop_command(Session& session) {
  constexpr DWORD kLimit = 30000;
  std::string answer;
  unsigned id = 0;
  if (!session.ask({"status"}, &answer)) return fail(answer);
  sscanf(answer.c_str(), "process %u", &id);
  const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, id);
  if (!session.ask({"stop"}, &answer)) return fail(answer);
  const bool ended = process && WaitForSingleObject(process, kLimit) == WAIT_OBJECT_0;
  if (process) CloseHandle(process);
  return ended ? 0 : fail("iOS has not ended yet");
}

// ---- the phone -----------------------------------------------------------------------------------

struct Action {
  std::vector<std::string> request;  // empty: only a pause
  fs::path picture;                  // of "shot"
  double pause = 0;
  bool prints = false, moves = false;
};

bool number(const std::wstring& word, double* out) {
  wchar_t* end;
  *out = wcstod(word.c_str(), &end);
  return end != word.c_str() && !*end && std::isfinite(*out);
}

// All of them before anything is done. Empty: `*wrong` says why.
std::vector<Action> parse(const std::vector<std::wstring>& words, std::string* wrong) {
  std::vector<Action> out;
  for (size_t i = 0; i < words.size();) {
    const std::string name = to_utf8(words[i++]);
    const auto refuse = [&](const std::string& why) {
      *wrong = name + ": " + why;
      return std::vector<Action>{};
    };
    Action a;
    if (name == "tap" || name == "swipe") {
      const size_t places = name == "tap" ? 2 : 4;
      std::vector<double> n;
      for (double v; n.size() <= places && i < words.size() && number(words[i], &v); ++i) n.push_back(v);
      if (n.size() < places) return refuse("needs " + std::to_string(places) + " numbers");
      for (size_t k = 0; k < places; ++k)
        if (n[k] < 0 || n[k] > 1) return refuse("places are 0 to 1");
      const double time = n.size() > places ? n[places] : name == "tap" ? 0.08 : 0.3;
      if (time < 0 || time > 60) return refuse("takes 0 to 60 seconds");
      if (places == 2) n = {n[0], n[1], n[0], n[1]};
      a.request = {"swipe"};
      for (size_t k = 0; k < 4; ++k) a.request.push_back(std::to_string(n[k]));
      a.request.push_back(std::to_string(time * 1000));
      a.moves = true;
    } else if (name == "home" || name == "switcher" || name == "wake") {
      a.request = {name};
      a.moves = true;
    } else if (name == "status" || name == "clipboard" || name == "ps") {
      a.request = {name};
      a.prints = true;
    } else if (name != "shot" && name != "key" && name != "type" && name != "copy" && name != "sleep") {
      return refuse("no such command");
    } else if (i == words.size()) {
      return refuse("needs a value");
    } else if (name == "shot") {
      a.request = {name};
      a.picture = words[i++];
    } else if (name == "key") {
      const std::string key = to_utf8(words[i++]);
      if (const uint32_t button = idw::keys::button(key)) {
        char usage[16];
        snprintf(usage, sizeof usage, "%x", static_cast<unsigned>(button));
        a.request = {"button", usage};
      } else {
        const std::string chord = idw::keys::chord(key);
        if (chord.empty()) return refuse("no such key: " + key);
        a.request = {"keys", chord};
      }
      a.moves = true;
    } else if (name == "type") {
      a.request = {"keys"};
      for (const wchar_t c : words[i++]) {
        const std::string chord = idw::keys::of_letter(c);
        if (chord.empty()) return refuse("not on the keyboard: " + to_utf8(std::wstring(1, c)) + " (use copy, then key cmd+v)");
        a.request.push_back(chord);
      }
      a.moves = true;
    } else if (name == "copy") {
      a.request = {name, to_utf8(words[i++])};
    } else if (!number(words[i++], &a.pause) || a.pause < 0 || a.pause > 86400) {
      return refuse("needs a number of seconds");
    }
    out.push_back(std::move(a));
  }
  return out;
}

bool shoot(Session& session, const fs::path& file, bool settle, std::string* wrong) {
  // After an action the screen gets a moment, until it stands still.
  constexpr DWORD kBetween = 300;
  constexpr int kMost = 8;
  std::string picture, next;
  if (settle) Sleep(kBetween);
  if (!session.ask({"shot"}, &picture)) {
    *wrong = picture;
    return false;
  }
  for (int i = 0; settle && i < kMost; ++i) {
    Sleep(kBetween);
    if (!session.ask({"shot"}, &next)) {
      *wrong = next;
      return false;
    }
    settle = next != picture;
    picture.swap(next);
  }
  uint32_t size[2]{};
  if (picture.size() >= sizeof size) memcpy(size, picture.data(), sizeof size);
  if (size[0] && picture.size() == sizeof size + 4ull * size[0] * size[1] &&
      idw::png::write(file.c_str(), size[0], size[1], picture.data() + sizeof size))
    return true;
  *wrong = "cannot write " + to_utf8(file);
  return false;
}

int perform(Session& session, const std::vector<Action>& actions) {
  bool moved = false;
  for (const Action& a : actions) {
    std::string answer;
    if (a.request.empty()) {
      Sleep(static_cast<DWORD>(a.pause * 1000));
    } else if (!a.picture.empty()) {
      if (!shoot(session, a.picture, moved, &answer)) return fail(answer);
      moved = false;
    } else {
      if (!session.ask(a.request, &answer)) return fail(answer);
      moved |= a.moves;
      if (a.prints) write(STD_OUTPUT_HANDLE, answer.empty() || answer.back() == '\n' ? answer : answer + "\n");
    }
  }
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  std::vector<std::wstring> words(argv + 1, argv + argc);
  Places places;
  fs::path root;
  std::wstring system;
  while (words.size() >= 2 && (words[0] == L"--root" || words[0] == L"--system")) {
    if (words[0] == L"--root") root = words[1];
    else system = words[1];
    words.erase(words.begin(), words.begin() + 2);
  }
  if (words.empty() || words[0] == L"help" || words[0] == L"--help" || words[0] == L"-h") {
    write(words.empty() ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE, kUsage);
    return words.empty() ? 2 : 0;
  }

  if (words[0] == L"systems" && words.size() == 1) return list_systems(places);
  if (words[0] == L"import" && (words.size() == 2 || words.size() == 3)) return import_command(places, words);
  if (words[0] == L"use" && words.size() == 2) {
    std::string wrong;
    return idw::systems::use(places.home, words[1], &wrong) ? 0 : fail(wrong);
  }
  if (words[0] == L"folder" && (words.size() <= 2 || (words.size() == 3 && words[2] == L"move"))) {
    std::string wrong;
    const bool set = words.size() == 1 || idw::systems::set_folder(places.home, words[1] == L"default" ? L"" : words[1], words.size() == 3, &wrong);
    if (!set) return fail(wrong);
    say(to_utf8(idw::systems::folder(places.home)));
    return 0;
  }
  if (words[0] == L"window" && words.size() == 1) return window_command(places, root);
  if (words[0] == L"dev" && (words.size() == 1 || words[1] == L"help" || words[1] == L"--help" || words[1] == L"-h" ||
                             words[1] == L"auth" || words[1] == L"sign" || words[1] == L"forward" ||
                             words[1] == L"new" || words[1] == L"build" || words[1] == L"status")) {
    return idw::devtools::cli::run(places, {words.begin() + 1, words.end()});
  }

  if (root.empty()) {
    const std::wstring name = system.empty() ? idw::systems::current(places.home) : system;
    const auto systems = idw::systems::all(places.home);
    const auto found = std::find_if(systems.begin(), systems.end(), [&](const auto& s) { return !_wcsicmp(s.name.c_str(), name.c_str()); });
    if (systems.empty()) return fail("there is no system yet: density import FILE.ipsw");
    if (found == systems.end()) return fail("no such system: " + to_utf8(name));
    if (!found->complete) return fail(to_utf8(name) + " is not complete");
    root = found->root();
  }
  places.set_root(root);

  if (words[0] == L"dev") {
    return idw::devtools::cli::run(places, {words.begin() + 1, words.end()});
  }

  if (words[0] == L"memory") {
    namespace choice = idw::memory_choice;
    if (words.size() == 1) {
      say(std::to_string(choice::read(places.root)) + " GB");
      return 0;
    }
    double value;
    if (words.size() != 2 || !number(words[1], &value) || value != std::floor(value) || value < choice::kLeast || value > choice::kMost)
      return fail("memory: a whole number of GB, " + std::to_string(choice::kLeast) + " to " + std::to_string(choice::kMost), 2);
    if (!choice::write(places.root, static_cast<unsigned>(value))) return fail("cannot write " + to_utf8(idw::beside_root::file(places.root, choice::kFile)));
    if (Session(places.root).runs()) say("from the next start on");
    return 0;
  }
  if (words[0] == L"refresh") {
    namespace choice = idw::refresh_choice;
    if (words.size() == 1) {
      say(std::to_string(choice::read(places.root)) + " Hz");
      return 0;
    }
    double value;
    if (words.size() != 2 || !number(words[1], &value) || value != std::floor(value) || value < 0 || value > 1000 || !choice::valid(static_cast<unsigned>(value)))
      return fail("refresh: 60, 90 or 120", 2);
    if (!choice::write(places.root, static_cast<unsigned>(value))) return fail("cannot write " + to_utf8(idw::beside_root::file(places.root, choice::kFile)));
    if (Session(places.root).runs()) say("from the next start on");
    return 0;
  }
  if (words[0] == L"language" || words[0] == L"serial") return setting_command(places, words);
  if (words[0] == L"camera" || words[0] == L"microphone" || words[0] == L"sound") return device_command(places, words);
  if (words[0] == L"clean") {
    if (words.size() != 1) return fail("clean stands alone", 2);
    {
      const Session session(places.root);
      if (session.busy()) return fail("another command is still at work");
      if (session.runs()) return fail("shut iOS down first");
    }
    uint64_t freed;
    const bool all = idw::systems::clean(places.root, &freed);
    char text[32];
    snprintf(text, sizeof text, freed >> 30 ? "%.1f GB" : "%.0f MB", static_cast<double>(freed) / (freed >> 30 ? 1 << 30 : 1 << 20));
    say(text);
    return all ? 0 : fail("some temporary files could not be deleted");
  }
  if (words[0] == L"share") {
    std::wstring out, wrong;
    const bool done = idw::share::command(places.root, {words.begin() + 1, words.end()}, &out, &wrong);
    write(STD_OUTPUT_HANDLE, to_utf8(out));
    return done ? 0 : fail(to_utf8(wrong));
  }
  if (words[0] == L"order" && words.size() >= 2) {
    size_t count;
    std::string wrong;
    const fs::path file = places.root.parent_path() / idw::translation_order::kFile;
    if (!idw::translation_order::make(words[1], {words.begin() + 2, words.end()}, file, &count, &wrong)) return fail(wrong);
    say(std::to_string(count) + " blocks in " + to_utf8(file));
    return 0;
  }

  const bool installs = words[0] == L"install", starts = words[0] == L"start", stops = words[0] == L"stop",
             restarts = words[0] == L"restart";
  std::vector<Action> actions;
  if (installs) {
    std::error_code error;
    for (size_t i = 1; i < words.size(); ++i)
      if (!fs::is_regular_file(words[i], error)) return fail("no such file: " + to_utf8(words[i]), 2);
  } else if (starts || stops || restarts) {
    if (words.size() > 1) return fail(to_utf8(words[0]) + " stands alone", 2);
  } else {
    std::string wrong;
    actions = parse(words, &wrong);
    if (actions.empty()) return fail(wrong + "\ndensity help lists the commands", 2);
  }

  if (restarts) {
    {
      Session session(places.root);
      if (session.busy()) return fail("another command is still at work");
      if (const int code = session.runs() ? stop_command(session) : 0) return code;
    }
    return start_command(places);
  }
  if (installs) {
    // Not connected while it waits: others want to talk to iOS, too.
    const auto runs = [&] { const Session session(places.root); return session.runs() || session.busy(); };
    return install_command(places, runs(), {words.begin() + 1, words.end()});
  }
  Session session(places.root);
  if (session.busy()) return fail("another command is still at work");
  if (starts && session.runs()) {
    say("iOS runs already");
    return 0;
  }
  if (starts) return start_command(places);
  if (!session.runs()) return fail("iOS is not running");
  return stops ? stop_command(session) : perform(session, actions);
}
