// SPDX-License-Identifier: GPL-3.0-or-later

#include "devtools/builder.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

#include "devtools/json.h"

namespace idw::devtools::builder {
namespace {

namespace fs = std::filesystem;

std::string env_utf8(const wchar_t* name) {
  std::wstring out(32768, 0);
  const DWORD n = GetEnvironmentVariableW(name, out.data(), static_cast<DWORD>(out.size()));
  out.resize(n);
  return to_utf8(out);
}

fs::path find_in_path(const wchar_t* exe) {
  wchar_t buf[MAX_PATH * 4];
  const DWORD n = SearchPathW(nullptr, exe, nullptr, static_cast<DWORD>(std::size(buf)), buf, nullptr);
  return n ? fs::path(buf) : fs::path{};
}

fs::path find_first_existing(const std::vector<fs::path>& candidates) {
  std::error_code ec;
  for (const auto& p : candidates) {
    if (!p.empty() && fs::exists(p, ec)) return p;
  }
  return {};
}

fs::path find_llvm_mingw_bin(const Places& places, const fs::path& override_dir) {
  std::error_code ec;
  if (!override_dir.empty() && fs::exists(override_dir / L"clang.exe", ec)) return override_dir;
  const std::string env_dir = env_utf8(L"DENSITY_CLANG");
  if (!env_dir.empty() && fs::exists(fs::path(to_wide(env_dir)) / L"clang.exe", ec)) return to_wide(env_dir);
  // Bundled beside repo (_deps/llvm-mingw/*/bin) or next to installed Density.
  for (const fs::path& base : {places.bin.parent_path().parent_path() / L"_deps" / L"llvm-mingw",
                               places.bin / L"llvm-mingw"}) {
    if (!fs::is_directory(base, ec)) continue;
    for (const auto& entry : fs::directory_iterator(base, ec)) {
      const fs::path bin = entry.path() / L"bin";
      if (fs::exists(bin / L"clang.exe", ec) && fs::exists(bin / L"ld.lld.exe", ec)) return bin;
    }
  }
  return {};
}

std::string read_text(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string trim(std::string s) {
  const auto ws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!s.empty() && ws(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
  while (!s.empty() && ws(static_cast<unsigned char>(s.back()))) s.pop_back();
  return s;
}

std::string yaml_value(const std::string& text, const std::string& key) {
  const std::string prefix = key + ":";
  std::istringstream iss(text);
  std::string line;
  while (std::getline(iss, line)) {
    const std::string t = trim(line);
    if (t.starts_with(prefix)) return trim(t.substr(prefix.size()));
  }
  return {};
}

std::string plist_string(const std::string& xml, const std::string& key) {
  const std::string needle = "<key>" + key + "</key>";
  size_t at = xml.find(needle);
  if (at == std::string::npos) return {};
  at = xml.find("<string>", at + needle.size());
  if (at == std::string::npos) return {};
  at += 8;
  const size_t end = xml.find("</string>", at);
  if (end == std::string::npos) return {};
  return trim(xml.substr(at, end - at));
}

bool run_capture(const std::wstring& exe, const std::wstring& cmdline, const fs::path& cwd,
                 DWORD* exit_code, std::string* output) {
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = wr;
  si.hStdError = wr;
  PROCESS_INFORMATION pi{};
  std::wstring mut = cmdline;
  const bool ok = CreateProcessW(exe.empty() ? nullptr : exe.c_str(), mut.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW, nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
  CloseHandle(wr);
  if (!ok) {
    CloseHandle(rd);
    return false;
  }
  if (output) {
    output->clear();
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(rd, buf, sizeof buf, &got, nullptr) && got) output->append(buf, got);
  }
  CloseHandle(rd);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (exit_code) *exit_code = code;
  return true;
}

bool write_stub(const fs::path& path, const std::string& install_name,
                const std::string& symbols, const std::string& classes) {
  std::string body =
      "--- !tapi-tbd\n"
      "tbd-version: 4\n"
      "targets: [ arm64-ios ]\n"
      "install-name: '" + install_name + "'\n"
      "exports:\n"
      "  - targets: [ arm64-ios ]\n";
  if (!symbols.empty()) body += "    symbols: [ " + symbols + " ]\n";
  if (!classes.empty()) body += "    objc-classes: [ " + classes + " ]\n";
  body += "...\n";
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(body.data(), static_cast<std::streamsize>(body.size()));
  return out.good();
}

void write_default_info_plist(const fs::path& dst, const ProjectInfo& info) {
  const std::string xml =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
      "<plist version=\"1.0\"><dict>\n"
      "<key>CFBundleIdentifier</key><string>" + info.bundle_id + "</string>\n"
      "<key>CFBundleExecutable</key><string>" + info.name + "</string>\n"
      "<key>CFBundleName</key><string>" + info.name + "</string>\n"
      "<key>CFBundleDisplayName</key><string>" + info.name + "</string>\n"
      "<key>CFBundlePackageType</key><string>APPL</string>\n"
      "<key>CFBundleInfoDictionaryVersion</key><string>6.0</string>\n"
      "<key>CFBundleShortVersionString</key><string>1.0.0</string>\n"
      "<key>CFBundleVersion</key><string>1</string>\n"
      "<key>CFBundleSupportedPlatforms</key><array><string>iPhoneOS</string></array>\n"
      "<key>DTPlatformName</key><string>iphoneos</string>\n"
      "<key>LSRequiresIPhoneOS</key><true/>\n"
      "<key>MinimumOSVersion</key><string>" + info.min_ios + "</string>\n"
      "<key>UIDeviceFamily</key><array><integer>1</integer></array>\n"
      "<key>UILaunchScreen</key><dict/>\n"
      "<key>UISupportedInterfaceOrientations</key><array><string>UIInterfaceOrientationPortrait</string></array>\n"
      "</dict></plist>\n";
  std::ofstream out(dst, std::ios::binary | std::ios::trunc);
  if (out) out.write(xml.data(), static_cast<std::streamsize>(xml.size()));
}

std::vector<std::string> collect_imported_frameworks(const std::vector<fs::path>& sources,
                                                     const fs::path& ios_sdk) {
  std::set<std::string> found{"Foundation", "UIKit"};
  const fs::path fw_root = ios_sdk / L"System" / L"Library" / L"Frameworks";
  std::error_code ec;
  for (const auto& src : sources) {
    const std::string text = read_text(src);
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
      std::string t = trim(line);
      if (!t.starts_with("import ") && !t.starts_with("@testable import ")) continue;
      if (t.starts_with("@testable ")) t = trim(t.substr(10));
      t = trim(t.substr(7));
      size_t end = 0;
      while (end < t.size() && (std::isalnum(static_cast<unsigned char>(t[end])) || t[end] == '_')) ++end;
      const std::string mod = t.substr(0, end);
      if (mod.empty()) continue;
      if (fs::is_directory(fw_root / (to_wide(mod) + L".framework"), ec)) {
        found.insert(mod);
      }
    }
  }
  return {found.begin(), found.end()};
}

bool write_ios_compat_c(const fs::path& path) {
  static constexpr const char kCompat[] =
      "#include <stdint.h>\n"
      "typedef struct {\n"
      "  uint32_t platform;\n"
      "  uint32_t version;\n"
      "} dyld_build_version_t;\n"
      "extern int _availability_version_check(uint32_t count, const dyld_build_version_t versions[]) __attribute__((weak_import));\n"
      "int32_t __isPlatformVersionAtLeast(uint32_t platform, uint32_t major, uint32_t minor, uint32_t subminor) {\n"
      "  uint32_t packed = ((major & 0xffffu) << 16) | ((minor & 0xffu) << 8) | (subminor & 0xffu);\n"
      "  if (_availability_version_check) {\n"
      "    dyld_build_version_t v = {platform, packed};\n"
      "    return _availability_version_check(1, &v) ? 1 : 0;\n"
      "  }\n"
      "  return major <= 27;\n"
      "}\n";
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(kCompat, static_cast<std::streamsize>(sizeof(kCompat) - 1));
  return out.good();
}

BuildResult build_swift_local(const Toolchain& tc, const ProjectInfo& info, const BuildOptions& opt) {
  BuildResult res;
  res.kind = ProjectKind::kSwift;
  res.name = info.name;
  res.bundle_id = opt.bundle_id.empty() ? info.bundle_id : opt.bundle_id;
  std::error_code ec;
  const fs::path out_dir = opt.out_dir.empty() ? (info.root / L"build") : opt.out_dir;
  const fs::path obj_dir = out_dir / L"obj";
  const fs::path app_dir = out_dir / (to_wide(info.name) + L".app");
  fs::create_directories(obj_dir, ec);
  fs::create_directories(app_dir, ec);

  const std::wstring target = L"arm64-apple-ios" + to_wide(info.min_ios);
  const std::wstring res_arg = tc.swift_res.empty() ? L"" : (L" -resource-dir " + quoted(tc.swift_res));
  const bool use_lld = !tc.clang.empty() && !tc.lld.empty();
  const fs::path swift_obj = obj_dir / (to_wide(info.name) + L".o");
  const fs::path exe_out = app_dir / to_wide(info.name);

  std::wstring cmd = quoted(tc.swiftc) +
                     L" -target " + target +
                     L" -sdk " + quoted(tc.ios_sdk) +
                     res_arg +
                     L" -module-name " + to_wide(info.name) +
                     L" -parse-as-library" +
                     (opt.release ? L" -O" : L" -Onone -g");
  if (use_lld) {
    cmd += L" -whole-module-optimization -c -o " + quoted(swift_obj);
  } else {
    cmd += L" -emit-executable -o " + quoted(exe_out);
  }
  for (const auto& s : info.sources) cmd += L" " + quoted(s);

  DWORD code = 1;
  std::string output;
  if (!run_capture(tc.swiftc, cmd, info.root, &code, &output)) {
    res.error = "failed to launch swiftc: " + to_utf8(tc.swiftc.wstring());
    return res;
  }
  res.log = output;
  if (code != 0) {
    res.error = "swiftc failed (exit " + std::to_string(code) + ")";
    return res;
  }

  if (use_lld) {
    const fs::path compat_c = obj_dir / L"compat.c";
    const fs::path compat_o = obj_dir / L"compat.o";
    if (!write_ios_compat_c(compat_c)) {
      res.error = "failed to write iOS compat shim";
      return res;
    }
    const std::wstring c_cmd = quoted(tc.clang) +
                               L" -no-canonical-prefixes --target=" + target +
                               L" -O2 -c " + quoted(compat_c) +
                               L" -o " + quoted(compat_o);
    DWORD ccode = 1;
    std::string cout;
    if (!run_capture(tc.clang, c_cmd, info.root, &ccode, &cout) || ccode != 0) {
      res.log += cout;
      res.error = "clang failed compiling iOS compat shim";
      return res;
    }
    res.log += cout;

    std::wstring link = quoted(tc.lld) + L" -flavor darwin -arch arm64 -platform_version ios " +
                        to_wide(info.min_ios) + L" " + to_wide(info.min_ios) +
                        L" -syslibroot " + quoted(tc.ios_sdk) +
                        L" -L " + quoted(tc.ios_sdk / L"usr" / L"lib" / L"swift") +
                        L" -L " + quoted(tc.ios_sdk / L"usr" / L"lib") +
                        L" -F " + quoted(tc.ios_sdk / L"System" / L"Library" / L"Frameworks") +
                        L" -rpath /usr/lib/swift -headerpad 0x200 -o " + quoted(exe_out) +
                        L" " + quoted(swift_obj) + L" " + quoted(compat_o);

    for (const char* lib : {"System", "objc", "swiftCore", "swift_Concurrency", "swift_StringProcessing",
                            "swiftDarwin", "swiftDispatch", "swiftFoundation", "swiftObjectiveC", "swiftos"}) {
      const fs::path p1 = tc.ios_sdk / L"usr" / L"lib" / L"swift" / (L"lib" + to_wide(lib) + L".tbd");
      const fs::path p2 = tc.ios_sdk / L"usr" / L"lib" / (L"lib" + to_wide(lib) + L".tbd");
      if (fs::exists(p1, ec) || fs::exists(p2, ec)) {
        link += L" -l" + to_wide(lib);
      }
    }
    for (const auto& fw : collect_imported_frameworks(info.sources, tc.ios_sdk)) {
      link += L" -framework " + to_wide(fw);
    }

    DWORD lcode = 1;
    std::string lout;
    if (!run_capture(tc.lld, link, info.root, &lcode, &lout) || lcode != 0) {
      res.log += lout;
      res.error = "ld.lld failed (exit " + std::to_string(lcode) + ")";
      return res;
    }
    res.log += lout;
  }

  const fs::path plist_dst = app_dir / L"Info.plist";
  if (!info.info_plist.empty() && fs::exists(info.info_plist, ec)) {
    fs::copy_file(info.info_plist, plist_dst, fs::copy_options::overwrite_existing, ec);
  } else {
    ProjectInfo pi = info;
    pi.bundle_id = res.bundle_id;
    write_default_info_plist(plist_dst, pi);
  }
  res.ok = true;
  res.artifact = app_dir;
  return res;
}

BuildResult build_objc_local(const Toolchain& tc, const ProjectInfo& info, const BuildOptions& opt) {
  BuildResult res;
  res.kind = ProjectKind::kObjC;
  res.name = info.name;
  res.bundle_id = opt.bundle_id.empty() ? info.bundle_id : opt.bundle_id;
  if (tc.clang.empty() || tc.lld.empty()) {
    res.error = "clang/ld.lld not found (pass --clang DIR or set DENSITY_CLANG)";
    return res;
  }
  std::error_code ec;
  const fs::path out_dir = opt.out_dir.empty() ? (info.root / L"build") : opt.out_dir;
  const fs::path obj_dir = out_dir / L"obj";
  const fs::path app_dir = out_dir / (to_wide(info.name) + L".app");
  fs::create_directories(obj_dir, ec);
  fs::create_directories(app_dir, ec);

  const std::string fw = "/System/Library/Frameworks";
  const fs::path stub_sys = obj_dir / L"System.tbd";
  const fs::path stub_objc = obj_dir / L"objc.tbd";
  const fs::path stub_cf = obj_dir / L"CoreFoundation.tbd";
  const fs::path stub_fnd = obj_dir / L"Foundation.tbd";
  const fs::path stub_sec = obj_dir / L"Security.tbd";
  const fs::path stub_ui = obj_dir / L"UIKit.tbd";
  write_stub(stub_sys, "/usr/lib/libSystem.B.dylib",
             "dyld_stub_binder, ___stack_chk_fail, ___stack_chk_guard, __NSConcreteStackBlock, "
             "__Block_object_assign, __Block_object_dispose", "");
  write_stub(stub_objc, "/usr/lib/libobjc.A.dylib",
             "_objc_msgSend, _objc_alloc, _objc_alloc_init, _objc_retain, _objc_release, _objc_storeStrong, "
             "_objc_getProperty, _objc_setProperty_atomic, _objc_setProperty_nonatomic, "
             "_objc_retainAutoreleasedReturnValue, _objc_autoreleaseReturnValue, _objc_claimAutoreleasedReturnValue, "
             "__objc_empty_cache, _objc_autoreleasePoolPush, _objc_autoreleasePoolPop", "NSObject");
  write_stub(stub_cf, fw + "/CoreFoundation.framework/CoreFoundation", "___CFConstantStringClassReference", "NSDictionary");
  write_stub(stub_fnd, fw + "/Foundation.framework/Foundation", "_NSLog", "NSString, NSUserDefaults, NSArray, NSNumber");
  write_stub(stub_sec, fw + "/Security.framework/Security",
             "_SecItemAdd, _kSecClass, _kSecClassGenericPassword, _kSecAttrAccount, _kSecAttrService", "");
  write_stub(stub_ui, fw + "/UIKit.framework/UIKit", "_UIApplicationMain",
             "UIColor, UIScreen, UILabel, UIView, UIViewController, UIWindow, UIResponder, UIButton");

  std::vector<fs::path> objs;
  for (size_t i = 0; i < info.sources.size(); ++i) {
    const fs::path obj = obj_dir / (L"src_" + std::to_wstring(i) + L".o");
    const std::wstring cmd = quoted(tc.clang) +
                             L" -no-canonical-prefixes --target=arm64-apple-ios" + to_wide(info.min_ios) +
                             L" -fobjc-runtime=ios-" + to_wide(info.min_ios) +
                             (opt.release ? L" -O2" : L" -O1") +
                             L" -Wno-objc-root-class -c " + quoted(info.sources[i]) +
                             L" -o " + quoted(obj);
    DWORD code = 1;
    std::string output;
    if (!run_capture(tc.clang, cmd, info.root, &code, &output) || code != 0) {
      res.log += output;
      res.error = "clang failed on " + to_utf8(info.sources[i].filename().wstring());
      return res;
    }
    res.log += output;
    objs.push_back(obj);
  }

  std::wstring link = quoted(tc.lld) + L" -flavor darwin -arch arm64 -platform_version ios " +
                      to_wide(info.min_ios) + L" " + to_wide(info.min_ios) +
                      L" -no_adhoc_codesign -headerpad 0x200 -o " + quoted(app_dir / to_wide(info.name));
  for (const auto& o : objs) link += L" " + quoted(o);
  for (const auto& s : {stub_sys, stub_objc, stub_cf, stub_fnd, stub_sec, stub_ui}) link += L" " + quoted(s);

  DWORD lcode = 1;
  std::string lout;
  if (!run_capture(tc.lld, link, info.root, &lcode, &lout) || lcode != 0) {
    res.log += lout;
    res.error = "ld.lld failed";
    return res;
  }
  res.log += lout;
  const fs::path plist_dst = app_dir / L"Info.plist";
  if (!info.info_plist.empty() && fs::exists(info.info_plist, ec)) {
    fs::copy_file(info.info_plist, plist_dst, fs::copy_options::overwrite_existing, ec);
  } else {
    ProjectInfo pi = info;
    pi.bundle_id = res.bundle_id;
    write_default_info_plist(plist_dst, pi);
  }
  res.ok = true;
  res.artifact = app_dir;
  return res;
}

}  // namespace

Toolchain detect_toolchain(const Places& places, const BuildOptions& opt) {
  Toolchain tc;
  if (!opt.swiftc.empty()) {
    tc.swiftc = opt.swiftc;
  } else {
    const std::string env_sw = env_utf8(L"DENSITY_SWIFTC");
    const std::string local_app = env_utf8(L"LOCALAPPDATA");
    std::vector<fs::path> cands;
    if (!env_sw.empty()) cands.emplace_back(to_wide(env_sw));
    if (const fs::path p = find_in_path(L"swiftc.exe"); !p.empty()) cands.push_back(p);
    cands.emplace_back(L"C:\\Program Files\\Swift\\Toolchains\\0.0.0+Asserts\\usr\\bin\\swiftc.exe");
    if (!local_app.empty()) {
      cands.emplace_back(fs::path(to_wide(local_app)) / L"Programs\\Swift\\Toolchains\\0.0.0+Asserts\\usr\\bin\\swiftc.exe");
    }
    tc.swiftc = find_first_existing(cands);
  }

  if (!opt.sdk.empty()) {
    tc.ios_sdk = opt.sdk;
  } else {
    const std::string env_sdk = env_utf8(L"DENSITY_IOS_SDK");
    const std::string local_app = env_utf8(L"LOCALAPPDATA");
    const std::string profile = env_utf8(L"USERPROFILE");
    std::vector<fs::path> cands;
    if (!env_sdk.empty()) cands.emplace_back(to_wide(env_sdk));
    if (!local_app.empty()) cands.emplace_back(fs::path(to_wide(local_app)) / L"Density\\sdk\\iPhoneOS.sdk");
    if (!profile.empty()) cands.emplace_back(fs::path(to_wide(profile)) / L".local\\share\\omarchy-apple-dev\\sdk-free\\iPhoneOS.sdk");
    tc.ios_sdk = find_first_existing(cands);
  }

  {
    const std::string env_res = env_utf8(L"DENSITY_SWIFT_RESOURCE_DIR");
    const std::string local_app = env_utf8(L"LOCALAPPDATA");
    std::vector<fs::path> cands;
    if (!env_res.empty()) cands.emplace_back(to_wide(env_res));
    if (!local_app.empty()) cands.emplace_back(fs::path(to_wide(local_app)) / L"Density\\swift-res");
    tc.swift_res = find_first_existing(cands);
  }

  const fs::path llvm_bin = find_llvm_mingw_bin(places, opt.clang_dir);
  if (!llvm_bin.empty()) {
    tc.clang = llvm_bin / L"clang.exe";
    tc.lld = llvm_bin / L"ld.lld.exe";
  } else {
    tc.clang = find_in_path(L"clang.exe");
    tc.lld = find_in_path(L"ld.lld.exe");
  }
  tc.lldb = find_in_path(L"lldb.exe");
  tc.ssh = find_in_path(L"ssh.exe");
  tc.wsl = find_in_path(L"wsl.exe");
  return tc;
}

ProjectInfo inspect_project(const fs::path& raw_path) {
  ProjectInfo info;
  std::error_code ec;
  info.root = fs::absolute(raw_path, ec);
  if (ec) info.root = raw_path;

  const std::wstring ext = info.root.extension().wstring();
  if (!_wcsicmp(ext.c_str(), L".ipa") || !_wcsicmp(ext.c_str(), L".app") || !_wcsicmp(ext.c_str(), L".xcarchive")) {
    info.kind = ProjectKind::kPrebuilt;
    info.name = to_utf8(info.root.stem().wstring());
    return info;
  }

  info.name = to_utf8(info.root.filename().wstring());
  info.bundle_id = "com.example." + info.name;

  const fs::path yml = info.root / L"xtool.yml";
  if (fs::exists(yml, ec)) {
    const std::string t = read_text(yml);
    if (const std::string bid = yaml_value(t, "bundleID"); !bid.empty()) info.bundle_id = bid;
    if (const std::string ip = yaml_value(t, "infoPath"); !ip.empty()) info.info_plist = info.root / to_wide(ip);
  }
  if (info.info_plist.empty() && fs::exists(info.root / L"Resources" / L"Info.plist", ec)) {
    info.info_plist = info.root / L"Resources" / L"Info.plist";
  }
  if (info.info_plist.empty() && fs::exists(info.root / L"Info.plist", ec)) {
    info.info_plist = info.root / L"Info.plist";
  }
  if (!info.info_plist.empty() && fs::exists(info.info_plist, ec)) {
    const std::string xml = read_text(info.info_plist);
    if (const std::string bid = plist_string(xml, "CFBundleIdentifier"); !bid.empty()) info.bundle_id = bid;
    if (const std::string exe = plist_string(xml, "CFBundleExecutable"); !exe.empty()) info.name = exe;
    if (const std::string minv = plist_string(xml, "MinimumOSVersion"); !minv.empty()) info.min_ios = minv;
  }

  const fs::path src_dir = fs::is_directory(info.root / L"Sources", ec) ? (info.root / L"Sources") : info.root;
  std::vector<fs::path> swift_files, objc_files;
  fs::recursive_directory_iterator it(src_dir, fs::directory_options::skip_permission_denied, ec);
  fs::recursive_directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    const std::wstring name = it->path().filename().wstring();
    if (name == L".git" || name == L"build" || name == L".build" || name == L"_build" || name == L"_deps") {
      if (it->is_directory(ec)) it.disable_recursion_pending();
      continue;
    }
    if (!it->is_regular_file(ec)) continue;
    const std::wstring e = it->path().extension().wstring();
    if (!_wcsicmp(e.c_str(), L".swift")) swift_files.push_back(it->path());
    else if (!_wcsicmp(e.c_str(), L".m") || !_wcsicmp(e.c_str(), L".mm") || !_wcsicmp(e.c_str(), L".c")) objc_files.push_back(it->path());
  }

  if (fs::exists(info.root / L"Package.swift", ec) || !swift_files.empty()) {
    info.kind = ProjectKind::kSwift;
    info.sources = std::move(swift_files);
  } else if (!objc_files.empty()) {
    info.kind = ProjectKind::kObjC;
    info.sources = std::move(objc_files);
  }
  return info;
}

BuildResult build_project(const Places& places, const BuildOptions& opt) {
  BuildResult res;
  const ProjectInfo info = inspect_project(opt.path);
  res.kind = info.kind;
  res.name = info.name;
  res.bundle_id = opt.bundle_id.empty() ? info.bundle_id : opt.bundle_id;

  if (info.kind == ProjectKind::kPrebuilt) {
    res.ok = true;
    res.artifact = info.root;
    return res;
  }
  if (info.kind == ProjectKind::kUnknown) {
    res.error = "unrecognized project in " + to_utf8(info.root.wstring()) +
                " (expected Package.swift, .swift/.m sources, .app, .xcarchive, or .ipa)";
    return res;
  }

  const Toolchain tc = detect_toolchain(places, opt);
  if (info.kind == ProjectKind::kObjC) {
    return build_objc_local(tc, info, opt);
  }

  // Swift project: try local swiftc + iPhoneOS.sdk first.
  if (!tc.swiftc.empty() && !tc.ios_sdk.empty()) {
    return build_swift_local(tc, info, opt);
  }

  std::string missing;
  if (tc.swiftc.empty()) missing += "swiftc.exe (install: winget install --id Swift.Toolchain -e, or set DENSITY_SWIFTC)";
  if (tc.ios_sdk.empty()) {
    if (!missing.empty()) missing += "; ";
    missing += "iPhoneOS.sdk (set DENSITY_IOS_SDK or pass --sdk PATH)";
  }
  const std::string remote = opt.remote_mac.empty() ? env_utf8(L"DENSITY_REMOTE_MAC") : opt.remote_mac;
  if (!remote.empty()) {
    res.error = "remote Mac build (" + remote + ") requires configuring your Xcode scheme/archive command via --build-cmd";
    return res;
  }
  res.error = "cannot compile Swift project locally — missing: " + missing +
              ". Tip: provide a prebuilt arm64 iPhoneOS .app/.ipa, use --build-cmd, or build Objective-C directly with bundled llvm-mingw.";
  return res;
}

std::string status_json(const Places& places, const Toolchain& tc, bool ios_running) {
  return "{\"ios_running\":" + std::string(ios_running ? "true" : "false") +
         ",\"root\":" + json::quote(to_utf8(places.root.wstring())) +
         ",\"swiftc\":" + json::quote(to_utf8(tc.swiftc.wstring())) +
         ",\"ios_sdk\":" + json::quote(to_utf8(tc.ios_sdk.wstring())) +
         ",\"swift_res\":" + json::quote(to_utf8(tc.swift_res.wstring())) +
         ",\"clang\":" + json::quote(to_utf8(tc.clang.wstring())) +
         ",\"lld\":" + json::quote(to_utf8(tc.lld.wstring())) +
         ",\"lldb\":" + json::quote(to_utf8(tc.lldb.wstring())) +
         ",\"ssh\":" + json::quote(to_utf8(tc.ssh.wstring())) +
         ",\"wsl\":" + json::quote(to_utf8(tc.wsl.wstring())) + "}";
}

std::string status_text(const Places& places, const Toolchain& tc, bool ios_running) {
  const auto line = [](const char* k, const fs::path& p, const char* hint) {
    return std::string("  ") + k + ": " + (p.empty() ? std::string("missing (") + hint + ")" : to_utf8(p.wstring())) + "\n";
  };
  std::string out = "Density DevTools Status\n";
  out += "  iOS root: " + (places.root.empty() ? std::string("(none)") : to_utf8(places.root.wstring())) + "\n";
  out += "  iOS running: " + std::string(ios_running ? "yes" : "no") + "\n";
  out += line("swiftc", tc.swiftc, "winget install --id Swift.Toolchain -e or DENSITY_SWIFTC");
  out += line("iPhoneOS.sdk", tc.ios_sdk, "DENSITY_IOS_SDK or --sdk");
  out += line("swift-res", tc.swift_res, "DENSITY_SWIFT_RESOURCE_DIR or %LOCALAPPDATA%\\Density\\swift-res");
  out += line("clang", tc.clang, "bundled in _deps/llvm-mingw or DENSITY_CLANG");
  out += line("ld.lld", tc.lld, "bundled in _deps/llvm-mingw or DENSITY_CLANG");
  out += line("lldb", tc.lldb, "LLVM LLDB for `density dev debug`");
  out += line("ssh", tc.ssh, "optional remote Mac builds");
  out += line("wsl", tc.wsl, "optional WSL xtool/Swift builds");
  return out;
}

}  // namespace idw::devtools::builder
