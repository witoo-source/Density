// SPDX-License-Identifier: GPL-3.0-or-later

#include "devtools/scaffold.h"

#include <cctype>
#include <fstream>

namespace idw::devtools::scaffold {
namespace {

namespace fs = std::filesystem;

bool valid_swift_name(const std::string& name) {
  if (name.empty()) return false;
  const unsigned char first = static_cast<unsigned char>(name[0]);
  if (!std::isalpha(first) && first != '_') return false;
  for (unsigned char c : name) {
    if (!std::isalnum(c) && c != '_') return false;
  }
  return true;
}

std::string lower_slug(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    else if (c == '_' || c == '-') out.push_back('-');
  }
  return out.empty() ? "app" : out;
}

bool write_file(const fs::path& root, const std::string& rel, const std::string& content,
                std::vector<std::string>* created, std::string* error) {
  const fs::path full = root / rel;
  std::error_code ec;
  fs::create_directories(full.parent_path(), ec);
  if (ec) {
    if (error) *error = "cannot create directory for " + rel;
    return false;
  }
  std::ofstream out(full, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot write " + rel;
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  if (!out.good()) {
    if (error) *error = "failed writing " + rel;
    return false;
  }
  created->push_back(rel);
  return true;
}

std::string package_swift(const Options& o) {
  return "// swift-tools-version: 5.9\n"
         "import PackageDescription\n"
         "\n"
         "let package = Package(\n"
         "    name: \"" + o.name + "\",\n"
         "    platforms: [\n"
         "        .iOS(.v" + o.min_ios.substr(0, o.min_ios.find('.')) + ")\n"
         "    ],\n"
         "    products: [\n"
         "        .library(\n"
         "            name: \"" + o.name + "\",\n"
         "            targets: [\"" + o.name + "\"]\n"
         "        )\n"
         "    ],\n"
         "    targets: [\n"
         "        .target(\n"
         "            name: \"" + o.name + "\",\n"
         "            path: \"Sources/" + o.name + "\"\n"
         "        ),\n"
         "        .testTarget(\n"
         "            name: \"" + o.name + "Tests\",\n"
         "            dependencies: [\"" + o.name + "\"],\n"
         "            path: \"Tests/" + o.name + "Tests\"\n"
         "        )\n"
         "    ]\n"
         ")\n";
}

std::string xtool_yml(const Options& o) {
  return "version: 1\n"
         "bundleID: " + o.bundle_id + "\n"
         "infoPath: Resources/Info.plist\n";
}

std::string info_plist(const Options& o) {
  std::string scene_block;
  if (o.tmpl == "uikit") {
    scene_block =
        "    <key>UIApplicationSceneManifest</key>\n"
        "    <dict>\n"
        "        <key>UIApplicationSupportsMultipleScenes</key>\n"
        "        <false/>\n"
        "        <key>UISceneConfigurations</key>\n"
        "        <dict>\n"
        "            <key>UIWindowSceneSessionRoleApplication</key>\n"
        "            <array>\n"
        "                <dict>\n"
        "                    <key>UISceneConfigurationName</key>\n"
        "                    <string>Default Configuration</string>\n"
        "                    <key>UISceneDelegateClassName</key>\n"
        "                    <string>$(PRODUCT_MODULE_NAME).SceneDelegate</string>\n"
        "                </dict>\n"
        "            </array>\n"
        "        </dict>\n"
        "    </dict>\n";
  }
  return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
         "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
         "<plist version=\"1.0\">\n"
         "<dict>\n"
         "    <key>CFBundleDevelopmentRegion</key>\n"
         "    <string>en</string>\n"
         "    <key>CFBundleDisplayName</key>\n"
         "    <string>" + o.name + "</string>\n"
         "    <key>CFBundleExecutable</key>\n"
         "    <string>" + o.name + "</string>\n"
         "    <key>CFBundleIdentifier</key>\n"
         "    <string>" + o.bundle_id + "</string>\n"
         "    <key>CFBundleInfoDictionaryVersion</key>\n"
         "    <string>6.0</string>\n"
         "    <key>CFBundleName</key>\n"
         "    <string>" + o.name + "</string>\n"
         "    <key>CFBundlePackageType</key>\n"
         "    <string>APPL</string>\n"
         "    <key>CFBundleShortVersionString</key>\n"
         "    <string>1.0.0</string>\n"
         "    <key>CFBundleVersion</key>\n"
         "    <string>1</string>\n"
         "    <key>CFBundleSupportedPlatforms</key>\n"
         "    <array>\n"
         "        <string>iPhoneOS</string>\n"
         "    </array>\n"
         "    <key>DTPlatformName</key>\n"
         "    <string>iphoneos</string>\n"
         "    <key>LSRequiresIPhoneOS</key>\n"
         "    <true/>\n"
         "    <key>MinimumOSVersion</key>\n"
         "    <string>" + o.min_ios + "</string>\n"
         "    <key>UIDeviceFamily</key>\n"
         "    <array>\n"
         "        <integer>1</integer>\n"
         "        <integer>2</integer>\n"
         "    </array>\n"
         "    <key>UILaunchScreen</key>\n"
         "    <dict/>\n"
         "    <key>UISupportedInterfaceOrientations</key>\n"
         "    <array>\n"
         "        <string>UIInterfaceOrientationPortrait</string>\n"
         "        <string>UIInterfaceOrientationLandscapeLeft</string>\n"
         "        <string>UIInterfaceOrientationLandscapeRight</string>\n"
         "    </array>\n" +
         scene_block +
         "</dict>\n"
         "</plist>\n";
}

std::string swiftui_app(const Options& o) {
  return "import SwiftUI\n"
         "\n"
         "@main\n"
         "struct " + o.name + "App: App {\n"
         "    var body: some Scene {\n"
         "        WindowGroup {\n"
         "            ContentView()\n"
         "        }\n"
         "    }\n"
         "}\n";
}

std::string swiftui_content_view(const Options& o) {
  return "import SwiftUI\n"
         "\n"
         "struct ContentView: View {\n"
         "    // Use State<T> directly instead of @State/#Preview macros so Windows cross-builds work without Apple macro plugins.\n"
         "    private var _count = State<Int>(initialValue: 0)\n"
         "    private var count: Int {\n"
         "        get { _count.wrappedValue }\n"
         "        nonmutating set { _count.wrappedValue = newValue }\n"
         "    }\n"
         "\n"
         "    var body: some View {\n"
         "        NavigationStack {\n"
         "            VStack(spacing: 20) {\n"
         "                Image(systemName: \"sparkles\")\n"
         "                    .font(.system(size: 48))\n"
         "                    .foregroundStyle(.tint)\n"
         "\n"
         "                Text(\"Hello from " + o.name + "\")\n"
         "                    .font(.title2.bold())\n"
         "\n"
         "                Text(\"Count: \\(count)\")\n"
         "                    .font(.headline)\n"
         "                    .foregroundStyle(.secondary)\n"
         "\n"
         "                Button(\"Tap me\") {\n"
         "                    count += 1\n"
         "                }\n"
         "                .buttonStyle(.borderedProminent)\n"
         "            }\n"
         "            .padding()\n"
         "            .navigationTitle(\"" + o.name + "\")\n"
         "        }\n"
         "    }\n"
         "}\n";
}

std::string uikit_app_delegate() {
  return "import UIKit\n"
         "\n"
         "@main\n"
         "final class AppDelegate: UIResponder, UIApplicationDelegate {\n"
         "    func application(\n"
         "        _ application: UIApplication,\n"
         "        didFinishLaunchingWithOptions launchOptions: [UIApplication.LaunchOptionsKey: Any]?\n"
         "    ) -> Bool {\n"
         "        true\n"
         "    }\n"
         "\n"
         "    func application(\n"
         "        _ application: UIApplication,\n"
         "        configurationForConnecting connectingSceneSession: UISceneSession,\n"
         "        options: UIScene.ConnectionOptions\n"
         "    ) -> UISceneConfiguration {\n"
         "        UISceneConfiguration(name: \"Default Configuration\", sessionRole: connectingSceneSession.role)\n"
         "    }\n"
         "}\n";
}

std::string uikit_scene_delegate() {
  return "import UIKit\n"
         "\n"
         "final class SceneDelegate: UIResponder, UIWindowSceneDelegate {\n"
         "    var window: UIWindow?\n"
         "\n"
         "    func scene(\n"
         "        _ scene: UIScene,\n"
         "        willConnectTo session: UISceneSession,\n"
         "        options connectionOptions: UIScene.ConnectionOptions\n"
         "    ) {\n"
         "        guard let windowScene = scene as? UIWindowScene else { return }\n"
         "        let window = UIWindow(windowScene: windowScene)\n"
         "        window.rootViewController = UINavigationController(rootViewController: ViewController())\n"
         "        window.makeKeyAndVisible()\n"
         "        self.window = window\n"
         "    }\n"
         "}\n";
}

std::string uikit_view_controller(const Options& o) {
  return "import UIKit\n"
         "\n"
         "final class ViewController: UIViewController {\n"
         "    private var count = 0\n"
         "    private let label = UILabel()\n"
         "\n"
         "    override func viewDidLoad() {\n"
         "        super.viewDidLoad()\n"
         "        title = \"" + o.name + "\"\n"
         "        view.backgroundColor = .systemBackground\n"
         "\n"
         "        label.text = \"Count: 0\"\n"
         "        label.font = .preferredFont(forTextStyle: .title2)\n"
         "        label.textAlignment = .center\n"
         "\n"
         "        let button = UIButton(type: .system)\n"
         "        button.setTitle(\"Tap me\", for: .normal)\n"
         "        button.titleLabel?.font = .preferredFont(forTextStyle: .headline)\n"
         "        button.addTarget(self, action: #selector(increment), for: .touchUpInside)\n"
         "\n"
         "        let stack = UIStackView(arrangedSubviews: [label, button])\n"
         "        stack.axis = .vertical\n"
         "        stack.spacing = 16\n"
         "        stack.translatesAutoresizingMaskIntoConstraints = false\n"
         "        view.addSubview(stack)\n"
         "\n"
         "        NSLayoutConstraint.activate([\n"
         "            stack.centerXAnchor.constraint(equalTo: view.centerXAnchor),\n"
         "            stack.centerYAnchor.constraint(equalTo: view.centerYAnchor)\n"
         "        ])\n"
         "    }\n"
         "\n"
         "    @objc private func increment() {\n"
         "        count += 1\n"
         "        label.text = \"Count: \\(count)\"\n"
         "    }\n"
         "}\n";
}

std::string tests_swift(const Options& o) {
  return "import XCTest\n"
         "@testable import " + o.name + "\n"
         "\n"
         "final class " + o.name + "Tests: XCTestCase {\n"
         "    func testExample() throws {\n"
         "        XCTAssertTrue(true)\n"
         "    }\n"
         "}\n";
}

std::string assets_root_json() {
  return "{\n"
         "  \"info\" : {\n"
         "    \"author\" : \"density\",\n"
         "    \"version\" : 1\n"
         "  }\n"
         "}\n";
}

std::string appicon_json() {
  return "{\n"
         "  \"images\" : [\n"
         "    {\n"
         "      \"idiom\" : \"universal\",\n"
         "      \"platform\" : \"ios\",\n"
         "      \"size\" : \"1024x1024\"\n"
         "    }\n"
         "  ],\n"
         "  \"info\" : {\n"
         "    \"author\" : \"density\",\n"
         "    \"version\" : 1\n"
         "  }\n"
         "}\n";
}

std::string gitignore() {
  return ".build/\n"
         ".swiftpm/\n"
         "build/\n"
         "*.xcworkspace/\n"
         "*.xcodeproj/\n"
         "*.ipa\n"
         "*.dSYM/\n"
         ".DS_Store\n";
}

std::string readme(const Options& o) {
  return "# " + o.name + "\n"
         "\n"
         "iOS app (" + o.tmpl + ") generated by **Density**.\n"
         "\n"
         "- Bundle ID: `" + o.bundle_id + "`\n"
         "- Minimum iOS: `" + o.min_ios + "`\n"
         "\n"
         "## Density commands\n"
         "\n"
         "```powershell\n"
         "density dev build\n"
         "density dev run --watch\n"
         "density dev install build\\" + o.name + ".app --launch\n"
         "density dev debug " + o.bundle_id + " --launch\n"
         "```\n";
}

}  // namespace

Result create_app(const Options& raw) {
  Result res;
  Options o = raw;
  if (!valid_swift_name(o.name)) {
    res.error = "invalid app name (use letters, digits, underscore; start with a letter or underscore)";
    return res;
  }
  if (o.tmpl != "swiftui" && o.tmpl != "uikit") {
    res.error = "unknown template '" + o.tmpl + "' (expected: swiftui or uikit)";
    return res;
  }
  if (o.bundle_id.empty()) o.bundle_id = "com.example." + lower_slug(o.name);
  if (o.dir.empty()) o.dir = fs::path(o.name);
  res.dir = o.dir;

  std::error_code ec;
  if (fs::exists(o.dir, ec) && !fs::is_empty(o.dir, ec) && !o.force) {
    res.error = "destination directory is not empty (use --force to overwrite)";
    return res;
  }
  fs::create_directories(o.dir, ec);
  if (ec) {
    res.error = "cannot create destination directory";
    return res;
  }

  const std::string src_prefix = "Sources/" + o.name + "/";
  const std::string test_prefix = "Tests/" + o.name + "Tests/";

  bool ok = write_file(o.dir, "Package.swift", package_swift(o), &res.files, &res.error) &&
            write_file(o.dir, "xtool.yml", xtool_yml(o), &res.files, &res.error) &&
            write_file(o.dir, "Resources/Info.plist", info_plist(o), &res.files, &res.error) &&
            write_file(o.dir, "Resources/Assets.xcassets/Contents.json", assets_root_json(), &res.files, &res.error) &&
            write_file(o.dir, "Resources/Assets.xcassets/AppIcon.appiconset/Contents.json", appicon_json(), &res.files, &res.error) &&
            write_file(o.dir, test_prefix + o.name + "Tests.swift", tests_swift(o), &res.files, &res.error) &&
            write_file(o.dir, ".gitignore", gitignore(), &res.files, &res.error) &&
            write_file(o.dir, "README.md", readme(o), &res.files, &res.error);

  if (ok && o.tmpl == "swiftui") {
    ok = write_file(o.dir, src_prefix + o.name + "App.swift", swiftui_app(o), &res.files, &res.error) &&
         write_file(o.dir, src_prefix + "ContentView.swift", swiftui_content_view(o), &res.files, &res.error);
  } else if (ok) {
    ok = write_file(o.dir, src_prefix + "AppDelegate.swift", uikit_app_delegate(), &res.files, &res.error) &&
         write_file(o.dir, src_prefix + "SceneDelegate.swift", uikit_scene_delegate(), &res.files, &res.error) &&
         write_file(o.dir, src_prefix + "ViewController.swift", uikit_view_controller(o), &res.files, &res.error);
  }

  res.ok = ok;
  return res;
}

}  // namespace idw::devtools::scaffold
