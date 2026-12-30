// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"flag"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"reflect"
	"strings"

	"github.com/blacktop/go-plist"
)

// fwprep install-app -root DIR -service FILE -library FILE [-key KEY [-tracked] APP.ipa]: puts an app into the
// inbox of iDroid's installer (guest/installer/idroid-installd.m), which installs it: at once while
// iOS runs, else when it starts next. -service is that program, -library what makes it register only
// the new app (src/guest/register_app.m); they are put into the system if they are not there yet. Its launchd job is in every system that fwprep has made.
//
// What takes long is done here, by a native program: unpacking, checking and signing.

const (
	maxLinkText   = 4096
	installer     = "usr/libexec/idroid-installd"
	devAgent      = "usr/libexec/density-devagent"
	devAgentKey   = "/System/Library/LaunchDaemons/io.density.devagent.plist"
	devAgentLabel = "io.density.devagent"
	registrar     = "usr/libexec/ibolo64-register.dylib"
	inbox         = "private/var/mobile/Media/iDroidInbox"
	installJobs   = "private/var/idroid/install-jobs" // for these the installer writes what became of them to .results
)

func init() {
	if len(os.Args) < 2 {
		return
	}
	switch os.Args[1] {
	case "install-app":
		if err := installAppCmd(os.Args[2:]); err != nil {
			fmt.Fprintln(os.Stderr, "install-app:", err)
			os.Exit(1)
		}
		os.Exit(0)
	case "install-devagent":
		if err := installDevAgentCmd(os.Args[2:]); err != nil {
			fmt.Fprintln(os.Stderr, "install-devagent:", err)
			os.Exit(1)
		}
		os.Exit(0)
	}
}

func installDevAgentCmd(args []string) error {
	flags := flag.NewFlagSet("install-devagent", flag.ExitOnError)
	root := flags.String("root", "", "the system's root directory")
	service := flags.String("service", "", "Density's devagent binary")
	flags.Parse(args)
	if *root == "" || *service == "" || flags.NArg() != 0 {
		return errors.New("usage: fwprep install-devagent -root DIR -service FILE")
	}
	if _, err := os.Stat(filepath.Join(*root, "System/Library/xpc/launchd.plist")); err != nil {
		return fmt.Errorf("%s is not a prepared system: %w", *root, err)
	}
	if err := putProgram(*service, filepath.Join(*root, devAgent), devAgentLabel, func(p *program) (map[string]any, error) {
		values := p.entitlements()
		if values == nil {
			values = map[string]any{}
		}
		values["platform-application"] = true
		values["com.apple.frontboard.launchapplications"] = true
		values["com.apple.springboard.opensensitiveurl"] = true
		return values, nil
	}); err != nil {
		return err
	}
	cachePath := filepath.Join(*root, "System/Library/xpc/launchd.plist")
	raw, err := os.ReadFile(cachePath)
	if err != nil {
		return fmt.Errorf("read launchd.plist: %w", err)
	}
	var doc map[string]any
	if _, err := plist.Unmarshal(raw, &doc); err != nil {
		return fmt.Errorf("unmarshal launchd.plist: %w", err)
	}
	lds, ok := doc["LaunchDaemons"].(map[string]any)
	if !ok {
		return errors.New("launchd.plist has no LaunchDaemons dictionary")
	}
	want := map[string]any{
		"Label":            devAgentLabel,
		"ProgramArguments": []any{"/" + devAgent},
		"UserName":         "root",
		"RunAtLoad":        true,
		"KeepAlive":        true,
		"ProcessType":      "Background",
	}
	if reflect.DeepEqual(lds[devAgentKey], want) {
		return nil
	}
	backupPath := cachePath + ".pre-density"
	if _, err := os.Stat(backupPath); os.IsNotExist(err) {
		if err := writeFileAtomicMode(backupPath, raw, 0o644); err != nil {
			return fmt.Errorf("backup launchd.plist: %w", err)
		}
	}
	lds[devAgentKey] = want
	out, err := plist.Marshal(doc, plist.BinaryFormat)
	if err != nil {
		return fmt.Errorf("marshal launchd.plist: %w", err)
	}
	if err := writeFileAtomicMode(cachePath, out, 0o644); err != nil {
		return fmt.Errorf("write launchd.plist: %w", err)
	}
	sum := sha256.Sum256(out)
	sumPath := filepath.Join(filepath.Dir(cachePath), ".launchd.sha256")
	return writeFileAtomicMode(sumPath, []byte(hex.EncodeToString(sum[:])+"\n"), 0o644)
}

func installAppCmd(args []string) error {
	flags := flag.NewFlagSet("install-app", flag.ExitOnError)
	root := flags.String("root", "", "the system's root directory")
	service := flags.String("service", "", "iDroid's installer")
	library := flags.String("library", "", "what registers a single app")
	key := flags.String("key", "", "the name of the app's directory in the inbox; the first in order is installed first")
	tracked := flags.Bool("tracked", false, "somebody waits for the result")
	flags.Parse(args)
	if *root == "" || *service == "" || *library == "" || flags.NArg() > 1 || (flags.NArg() == 1) != (*key != "") || strings.ContainsAny(*key, "./\\") {
		return errors.New("usage: fwprep install-app -root DIR -service FILE -library FILE [-key KEY [-tracked] APP.ipa]")
	}
	if err := prepareInstaller(*root, *service, *library); err != nil || *key == "" {
		return err
	}
	name, id, err := queueApp(*root, flags.Arg(0), *key, *tracked)
	if err != nil {
		return err
	}
	fmt.Printf("%s (%s)\n", name, id)
	return nil
}

func prepareInstaller(root, service, library string) error {
	if _, err := os.Stat(filepath.Join(root, "private/var/containers/Bundle/Application")); err != nil {
		return fmt.Errorf("%s is not a prepared system: %w", root, err)
	}
	// A directory instead of the FIFO that wakes the installer: that cannot be opened, and it looks
	// into the inbox every ten seconds, as it does wherever it has no FIFO.
	if err := os.MkdirAll(filepath.Join(root, inbox, ".wake"), 0o755); err != nil {
		return err
	}
	if err := putProgram(library, filepath.Join(root, registrar), "ibolo64-register", nil); err != nil {
		return err
	}
	return putProgram(service, filepath.Join(root, installer), "idroid-installd", func(p *program) (map[string]any, error) {
		values := p.entitlements()
		if values == nil {
			return nil, errMalformed
		}
		// What installd and LaunchServices ask of a program that uses the library's functions.
		values["com.apple.private.coreservices.can-register-install-results"] = true
		values["com.apple.private.mobileinstall.allowedSPI"] = []any{"CopyContainerizedAppInfoForLaunchServices"}
		return values, p.addLibrary("/" + registrar)
	})
}

// putProgram puts a program into the system, signed again; `change` returns its entitlements.
func putProgram(from, to, identifier string, change func(*program) (map[string]any, error)) error {
	b, err := os.ReadFile(from)
	if err != nil {
		return err
	}
	p, err := parseProgram(b)
	if err != nil {
		return fmt.Errorf("%s: %w", filepath.Base(from), err)
	}
	var values map[string]any
	if change != nil {
		if values, err = change(p); err != nil {
			return fmt.Errorf("%s: %w", filepath.Base(from), err)
		}
	}
	signed, err := p.sign(identifier, values, nil)
	if err != nil {
		return fmt.Errorf("%s: %w", filepath.Base(from), err)
	}
	if now, err := os.ReadFile(to); err == nil && bytes.Equal(now, signed) {
		return nil
	}
	return writeFileAtomicMode(to, signed, 0o755)
}

// stageApp accepts an .ipa archive, an .app bundle directory, or an .xcarchive directory.
func stageApp(src, work string) (string, error) {
	info, err := os.Stat(src)
	if err != nil {
		return "", err
	}
	if !info.IsDir() {
		return unpackApp(src, work)
	}
	ext := strings.ToLower(filepath.Ext(src))
	var appDir string
	switch ext {
	case ".app":
		appDir = src
	case ".xcarchive":
		appsDir := filepath.Join(src, "Products", "Applications")
		entries, err := os.ReadDir(appsDir)
		if err != nil {
			return "", fmt.Errorf("the xcarchive has no Products/Applications directory: %w", err)
		}
		for _, e := range entries {
			if e.IsDir() && strings.HasSuffix(strings.ToLower(e.Name()), ".app") {
				if appDir != "" {
					return "", errors.New("the xcarchive has more than one app in it")
				}
				appDir = filepath.Join(appsDir, e.Name())
			}
		}
		if appDir == "" {
			return "", errors.New("the xcarchive has no app in it")
		}
	default:
		return "", fmt.Errorf("unsupported app directory %q (expected .app or .xcarchive)", filepath.Base(src))
	}
	dst := filepath.Join(work, filepath.Base(appDir))
	if err := copyAppBundle(appDir, dst); err != nil {
		return "", err
	}
	return dst, nil
}

// copyAppBundle copies a local .app bundle preserving internal symlinks and skipping macOS sidecars.
func copyAppBundle(src, dst string) error {
	srcClean := filepath.Clean(src)
	type link struct{ at, target string }
	var links []link
	err := filepath.WalkDir(srcClean, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		name := d.Name()
		if strings.HasPrefix(name, "._") {
			return nil
		}
		rel, err := filepath.Rel(srcClean, p)
		if err != nil {
			return err
		}
		target := dst
		if rel != "." {
			target = filepath.Join(dst, rel)
		}
		if d.Type()&fs.ModeSymlink != 0 {
			to, err := os.Readlink(p)
			if err != nil {
				return err
			}
			slashTo := filepath.ToSlash(to)
			relDir := filepath.ToSlash(path.Dir(filepath.ToSlash(rel)))
			inside := path.Clean(path.Join(relDir, slashTo))
			if path.IsAbs(slashTo) || inside == ".." || strings.HasPrefix(inside, "../") {
				return fmt.Errorf("a link leads out of the app: %q", rel)
			}
			links = append(links, link{target, to})
			return nil
		}
		if d.IsDir() {
			return os.MkdirAll(target, 0o755)
		}
		if !d.Type().IsRegular() {
			return nil
		}
		if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
			return err
		}
		in, err := os.Open(p)
		if err != nil {
			return err
		}
		defer in.Close()
		out, err := os.OpenFile(target, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o755)
		if err != nil {
			return err
		}
		_, err = io.Copy(out, in)
		return errors.Join(err, out.Close())
	})
	if err != nil {
		return err
	}
	for _, l := range links {
		if err := os.MkdirAll(filepath.Dir(l.at), 0o755); err != nil {
			return err
		}
		if err := os.Symlink(l.target, l.at); err != nil {
			return err
		}
	}
	return nil
}

func queueApp(root, ipa, key string, tracked bool) (name, id string, err error) {
	entry := filepath.Join(root, inbox, key)
	part := entry + ".part" // the installer leaves such alone
	if err := os.MkdirAll(filepath.Join(part, "Payload"), 0o755); err != nil {
		return "", "", err
	}
	defer os.RemoveAll(part)

	app, err := stageApp(ipa, filepath.Join(part, "Payload"))
	if err != nil {
		return "", "", err
	}
	info, _, err := bundleInfo(app)
	if err != nil {
		return "", "", err
	}
	id, _ = info["CFBundleIdentifier"].(string)
	if strings.HasPrefix(strings.ToLower(id), "com.apple.") {
		return "", "", fmt.Errorf("%s belongs to the system", id)
	}
	if isSimulatorBundle(info) {
		return "", "", errSimulator
	}
	if !runsOnPhone(info) {
		return "", "", errors.New("it is not an app for the iPhone")
	}
	if err := signApp(app); err != nil {
		return "", "", err
	}
	for _, key := range []string{"CFBundleDisplayName", "CFBundleName"} {
		if s, _ := info[key].(string); s != "" {
			name = s
			break
		}
	}
	if name == "" {
		name = strings.TrimSuffix(filepath.Base(app), ".app")
	}
	if tracked {
		jobs := filepath.Join(root, installJobs)
		if err := os.MkdirAll(jobs, 0o755); err != nil {
			return "", "", err
		}
		if err := os.WriteFile(filepath.Join(jobs, key), nil, 0o644); err != nil {
			return "", "", err
		}
	}
	return name, id, os.Rename(part, entry)
}

// unpackApp unpacks the one app in an IPA below `work` and returns its directory.
func unpackApp(ipa, work string) (string, error) {
	in, err := os.Open(ipa)
	if err != nil {
		return "", err
	}
	defer in.Close()
	stat, err := in.Stat()
	if err != nil {
		return "", err
	}
	z, err := zip.NewReader(in, stat.Size())
	if err != nil {
		return "", fmt.Errorf("not an IPA file: %w", err)
	}
	type link struct{ at, target string }
	var links []link
	bundle := ""
	made := map[string]bool{}
	for _, f := range z.File {
		name := strings.TrimPrefix(f.Name, "./")
		parts := strings.Split(strings.TrimSuffix(name, "/"), "/")
		// What macOS adds for extended attributes is not the app's.
		if len(parts) < 2 || parts[0] != "Payload" || strings.HasPrefix(parts[len(parts)-1], "._") ||
			!strings.HasSuffix(parts[1], ".app") {
			continue
		}
		for _, p := range parts {
			if p == "" || p == "." || p == ".." || strings.ContainsRune(p, 0) {
				return "", fmt.Errorf("invalid name in the IPA file: %q", f.Name)
			}
		}
		if bundle == "" {
			bundle = parts[1]
		} else if bundle != parts[1] {
			return "", errors.New("the IPA file has more than one app in it")
		}
		target := filepath.Join(work, strings.Join(parts[1:], "/"))
		if f.Mode()&fs.ModeSymlink != 0 {
			text, err := readMember(f, maxLinkText)
			if err != nil {
				return "", err
			}
			to := string(text)
			if inside := path.Join(path.Join(parts[1:len(parts)-1]...), to); path.IsAbs(to) ||
				(inside != bundle && !strings.HasPrefix(inside, bundle+"/")) {
				return "", fmt.Errorf("a link leads out of the app: %q", f.Name)
			}
			links = append(links, link{target, to})
			continue
		}
		if dir := filepath.Dir(target); !made[dir] {
			if err := os.MkdirAll(dir, 0o755); err != nil {
				return "", err
			}
			made[dir] = true
		}
		if strings.HasSuffix(name, "/") {
			if err := os.MkdirAll(target, 0o755); err != nil {
				return "", err
			}
			made[target] = true
			continue
		}
		if err := unpackMember(f, target); err != nil {
			return "", fmt.Errorf("%s: %w", f.Name, err)
		}
	}
	if bundle == "" {
		return "", errors.New("the IPA file has no app in it")
	}
	// Last, so that nothing is written through them.
	for _, l := range links {
		if err := os.MkdirAll(filepath.Dir(l.at), 0o755); err != nil {
			return "", err
		}
		if err := os.Symlink(l.target, l.at); err != nil {
			return "", err
		}
	}
	return filepath.Join(work, bundle), nil
}

func readMember(f *zip.File, limit int64) ([]byte, error) {
	r, err := f.Open()
	if err != nil {
		return nil, err
	}
	defer r.Close()
	b, err := io.ReadAll(io.LimitReader(r, limit+1))
	if err == nil && int64(len(b)) > limit {
		err = errors.New("too large")
	}
	return b, err
}

func unpackMember(f *zip.File, target string) error {
	r, err := f.Open()
	if err != nil {
		return err
	}
	defer r.Close()
	out, err := os.OpenFile(target, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o755)
	if err != nil {
		return err
	}
	_, err = io.Copy(out, r)
	return errors.Join(err, out.Close())
}

// bundleInfo returns a bundle's Info.plist, also as it is in the file.
func bundleInfo(dir string) (map[string]any, []byte, error) {
	raw, err := os.ReadFile(filepath.Join(dir, "Info.plist"))
	if err != nil {
		return nil, nil, err
	}
	var info map[string]any
	if _, err := plist.Unmarshal(raw, &info); err != nil {
		return nil, nil, fmt.Errorf("its Info.plist cannot be read: %w", err)
	}
	id, _ := info["CFBundleIdentifier"].(string)
	program, _ := info["CFBundleExecutable"].(string)
	if id == "" || strings.ContainsAny(id, "/\\\x00") || program == "" || strings.Contains(program, "/") {
		return nil, nil, errors.New("its Info.plist has no bundle identifier or executable")
	}
	return info, raw, nil
}

func isSimulatorBundle(info map[string]any) bool {
	platforms, _ := info["CFBundleSupportedPlatforms"].([]any)
	for _, p := range platforms {
		if p == "iPhoneSimulator" {
			return true
		}
	}
	return false
}

func runsOnPhone(info map[string]any) bool {
	platforms, _ := info["CFBundleSupportedPlatforms"].([]any)
	for _, p := range platforms {
		if p == "iPhoneOS" {
			return true
		}
	}
	return len(platforms) == 0
}

// signApp signs the app's unsigned programs, and the main ones that could not use the keychain.
func signApp(app string) error {
	type bundle struct {
		id, program string
		info        []byte
	}
	bundles := map[string]bundle{}
	return filepath.WalkDir(app, func(file string, entry fs.DirEntry, err error) error {
		if err != nil || !entry.Type().IsRegular() {
			return err
		}
		dir := filepath.Dir(file)
		b, known := bundles[dir]
		if !known {
			if info, raw, err := bundleInfo(dir); err == nil {
				b = bundle{info["CFBundleIdentifier"].(string), info["CFBundleExecutable"].(string), raw}
			}
			bundles[dir] = b
		}
		main := false
		if b.program == entry.Name() {
			ext := filepath.Ext(dir)
			main = ext == ".app" || ext == ".appex"
		} else {
			b = bundle{id: entry.Name()}
		}
		if err := signFile(file, b.id, main, b.info); err != nil {
			return fmt.Errorf("%s: %w", entry.Name(), err)
		}
		return nil
	})
}

// signFile signs one file if it is a program that needs it. `main`: of an app or extension.
func signFile(file, identifier string, main bool, info []byte) error {
	f, err := os.Open(file)
	if err != nil {
		return err
	}
	head := make([]byte, 32)
	n, _ := io.ReadFull(f, head)
	f.Close()
	if !isMachO(head[:n]) {
		if main {
			return errNoArm64
		}
		return nil
	}
	b, err := os.ReadFile(file)
	if err != nil {
		return err
	}
	thin, err := arm64Slice(b)
	if errors.Is(err, errNoArm64) && !main {
		return nil // a library for another processor is of no use, but does no harm
	}
	if err != nil {
		return err
	}
	p, err := parseProgram(thin)
	if err != nil {
		return err
	}
	var values map[string]any
	if main {
		values = p.entitlements()
		if values["application-identifier"] != nil || values["keychain-access-groups"] != nil {
			return nil
		}
		values = developerEntitlements(values, identifier)
	} else if p.signed() {
		return nil
	}
	signed, err := p.sign(identifier, values, info)
	if err != nil {
		return err
	}
	return os.WriteFile(file, signed, 0o755)
}
