# Density DevTools (fork de iBolo64)

**Density** es un fork de [iBolo64](https://github.com/git9976/iBolo64) (GPL-3.0-or-later) orientado a desarrollo, depuración y previsualización en vivo de apps iOS en Windows x64 sin VM ni Mac.

> **Créditos y licencias:** Density mantiene la licencia **GPL-3.0-or-later** de iBolo64. El diseño del stub `gdb-remote` y del daemon invitado `density-devagent` sigue los patrones de [x86sim](https://github.com/x86sim/x86sim) (GPL-3.0-or-later) y el flujo de recarga/preview de [simbox](https://github.com/anshpay/simbox) (MIT). No incluye ni redistribuye binarios propietarios de Apple.

## Comandos principales (`density dev ...`)

```powershell
# 0. Ver estado del toolchain (swiftc, iPhoneOS.sdk, clang/ld.lld, lldb, instancia iOS)
density dev status

# 1. Crear estructura de proyecto Swift (SwiftUI por defecto, o UIKit)
density dev new MyApp
density dev new MyApp C:\Projects\MyApp --template uikit --bundle-id com.acme.myapp

# 2. Compilar directamente a arm64 iPhoneOS .app
density dev build MyApp --sdk C:\path\to\iPhoneOS.sdk
density dev build MyApp --json

# 3. Instalación automática (.ipa, .app, .xcarchive) con firma ad-hoc automática
density dev install App.app --launch
density dev install App.xcarchive --json

# 4. Auto-compilar, instalar, lanzar y abrir Live Preview Studio automáticamente en --watch
density dev run MyApp --watch
density dev run MyApp --watch --port 7070 --no-open
density dev run MyApp --watch --no-preview

# 3. Control de apps (via density-devagent)
density dev apps --json
density dev launch org.example.idroid.sample --terminate
density dev terminate org.example.idroid.sample
density dev openurl "https://example.com"
density dev uninstall org.example.idroid.sample

# 4. Debug interactivo con LLVM LLDB / lldb-dap (stub gdb-remote en 127.0.0.1)
density dev debug org.example.idroid.sample --launch --symbols App.dSYM
density dev debug 1234 --no-lldb --json
density dev debug org.example.idroid.sample --dap

# 5. Logs y crash reports estructurados (JSON en <instancia>\crashes\)
density dev logs --tail 100 --follow
density dev crashes --latest

# 6. Live Preview Studio (http://127.0.0.1:7070)
density dev preview App.app --port 7070
density dev preview _build\app\Payload\Sample.app --build-cmd "powershell -File tests\app\build.ps1"

# 7. Port forwarding TCP loopback (para Metro / Flutter VM Service)
density dev forward 8081:8081

# 8. Firma / iCloud
density dev sign App.ipa
density dev auth
```

## ¿Hace falta iCloud / cuenta gratuita de Apple?

**No** para instalar, hacer Live Preview o depurar dentro de Density:
- `fwprep.exe install-app` firma ad-hoc automáticamente (team `SIDELOADED`) y añade entitlements necesarios para Keychain y LaunchServices.
- El flujo de autenticación iCloud/GrandSlam (`xtool auth`) solo es necesario si en el futuro se despliega en un **iPhone físico real por USB**.
- Los binarios compilados únicamente para `iPhoneSimulator` son rechazados explícitamente (`LC_BUILD_VERSION` platform `7` / `CFBundleSupportedPlatforms = iPhoneSimulator`), ya que Density ejecuta binarios `arm64 iPhoneOS` descifrados.

## Componentes añadidos

| Archivo | Función |
|---|---|
| `src/fwprep/installapp.go`, `signapp.go` | Soporte de `.app`, `.xcarchive` y detección de binarios `iPhoneSimulator` |
| `src/guest/devagent.m`, `scripts/build-devagent.ps1` | Daemon invitado ARM64 (compilado en Windows con `llvm-mingw` + stubs `.tbd`, sin SDK de Apple) |
| `src/devtools/gdbstub.h/.cpp` | Stub Darwin `gdb-remote` en `ikernel` (`127.0.0.1`), breakpoints en fetch JIT (`0xD4200000`) sin modificar memoria del guest |
| `src/devtools/crash_store.h/.cpp` | Persistencia de crash reports JSON en `<instancia>\crashes\` |
| `src/devtools/preview_server.h/.cpp` | Servidor HTTP local Live Preview (viewport interactivo PNG, logs, apps, crashes y botón Rebuild & Reload) |
| `src/devtools/watcher.h/.cpp` | Watcher de archivos con debounce para `--watch` y Live Preview |
| `src/devtools/port_forward.h/.cpp` | Relay TCP loopback (`127.0.0.1`) |
| `src/devtools/scaffold.h/.cpp` | Generador de proyectos Swift (`swiftui` / `uikit`) para `density dev new` |
| `src/devtools/cli.h/.cpp` | Subcomandos `density dev ...` con salida `--json` |
