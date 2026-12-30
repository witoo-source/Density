cmake_minimum_required(VERSION 3.20)
project(ibolo64 VERSION 0.4 LANGUAGES C CXX ASM RC)

if (NOT WIN32 OR NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "Build with clang for x86_64 Windows (see scripts/build.ps1)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(DYNARMIC_DIR "${CMAKE_SOURCE_DIR}/third_party/dynarmic" CACHE PATH "dynarmic source")
set(IDROID_DIR "${CMAKE_SOURCE_DIR}/third_party/idroid" CACHE PATH "iDroid sources in use")

# dynarmic relies on standard headers that newer libc++ no longer includes for it.
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_FRONTENDS "A64" CACHE STRING "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(own_cxx_flags "${CMAKE_CXX_FLAGS}")
string(APPEND CMAKE_CXX_FLAGS " -include cstdlib -include vector -include algorithm -include string")
add_subdirectory("${DYNARMIC_DIR}" "${CMAKE_BINARY_DIR}/dynarmic" EXCLUDE_FROM_ALL)
set(CMAKE_CXX_FLAGS "${own_cxx_flags}")

add_executable(ikernel
  src/main.cpp
  src/base/log.cpp
  src/base/shared_arena.cpp
  src/base/world.cpp
  src/cpu/half_float.cpp
  src/cpu/isa_fallback.cpp
  src/cpu/vector_fallback.cpp
  src/ikernel/attributes.cpp
  third_party/idroid/kernel/iokit.cpp
  third_party/idroid/kernel/iosurface.cpp
  third_party/idroid/kernel/psynch.cpp
  third_party/idroid/kernel/scaler.cpp
  src/xnu/battery.cpp
  src/xnu/hostlink.cpp
  src/xnu/iokit_host.cpp
  src/xnu/surface_memory.cpp
  src/devtools/crash_store.cpp
  src/devtools/gdbstub.cpp
  src/ikernel/accounting.cpp
  src/ikernel/async_files.cpp
  src/ikernel/channels.cpp
  src/ikernel/crash_report.cpp
  src/ikernel/semaphores.cpp
  src/ikernel/file_events.cpp
  src/ikernel/file_locks.cpp
  src/ikernel/code_signature.cpp
  src/ikernel/commpage.cpp
  src/ikernel/exec.cpp
  src/ikernel/fd_events.cpp
  src/ikernel/file_info.cpp
  src/ikernel/file_table.cpp
  src/ikernel/files.cpp
  src/ikernel/identity.cpp
  src/ikernel/futex.cpp
  src/ikernel/interfaces.cpp
  src/ikernel/loader.cpp
  src/ikernel/necp.cpp
  src/ikernel/network_settings.cpp
  src/ikernel/path.cpp
  src/ikernel/parcels.cpp
  src/ikernel/pasteboard.cpp
  src/ikernel/policy.cpp
  src/ikernel/poll.cpp
  src/ikernel/process.cpp
  src/ikernel/process_info.cpp
  src/ikernel/session.cpp
  src/ikernel/shared_cache.cpp
  src/ikernel/sysctl.cpp
  src/ikernel/sockets.cpp
  src/ikernel/system.cpp
  src/ikernel/threads.cpp
  src/ikernel/trap.cpp
  src/ikernel/volumes.cpp
  src/vm/guest_space.cpp
  src/wrappers/block_recorder.cpp
  src/wrappers/camera_host.cpp
  src/wrappers/clipboard_host.cpp
  src/wrappers/control_host.cpp
  src/wrappers/gpu_host.cpp
  src/wrappers/guest_cpu.cpp
  src/ikernel/audio.cpp
  src/wrappers/network_host.cpp
  src/wrappers/shared_folder_host.cpp
  src/wrappers/sound_host.cpp
  src/wrappers/translation_store.cpp
  src/wrappers/panel_window.cpp
  src/xnu/gpu.cpp
  src/xnu/host.cpp
  src/xnu/memobj.cpp
  src/xnu/panel.cpp
  src/xnu/jetsam.cpp
  src/xnu/proc.cpp
  src/xnu/shm.cpp
  src/xnu/signals.cpp
  src/xnu/vm.cpp
  src/xnu/workqueue.cpp
  "${IDROID_DIR}/kernel/ipc.cpp"
  "${IDROID_DIR}/kernel/kevent.cpp"
  "${IDROID_DIR}/kernel/mach.cpp"
  "${IDROID_DIR}/kernel/mig.cpp")
target_include_directories(ikernel PRIVATE src "${IDROID_DIR}")
target_compile_definitions(ikernel PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_compile_options(ikernel PRIVATE -Wall -Wextra -mcx16 "-iquote${CMAKE_SOURCE_DIR}/src/xnu")
target_link_libraries(ikernel PRIVATE dynarmic avrt bcrypt gdi32 imm32 iphlpapi mf mfplat mfreadwrite mfuuid ntdll ole32 user32 winpthread ws2_32)
# Without high-entropy ASLR the host's stacks and heaps stay below 4 GiB, clear of
# the guest range. It is loaded at one address always: translations that are kept name it. They are for
# one ikernel.exe, so that without a change in the code it must come out the same: no time in it.
target_link_options(ikernel PRIVATE -municode -static -Wl,--disable-high-entropy-va -Wl,--disable-dynamicbase
  -Wl,--image-base=0x7ff600000000 -Wl,--no-insert-timestamp)

add_executable(density src/cli/main.cpp src/cli/png.cpp src/cli/share.cpp src/cli/settings.cpp src/cli/systems.cpp
  src/cli/translation_order.cpp
  src/devtools/builder.cpp src/devtools/cli.cpp src/devtools/port_forward.cpp src/devtools/preview_server.cpp src/devtools/scaffold.cpp src/devtools/watcher.cpp)
target_include_directories(density PRIVATE src)
target_compile_definitions(density PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_compile_options(density PRIVATE -Wall -Wextra)
target_link_libraries(density PRIVATE ole32 shell32 user32 uuid windowscodecs ws2_32)
target_link_options(density PRIVATE -municode -static)

# The control window. The command line does the work, so the two stay together.
add_library(window_resources OBJECT src/gui/ibolo64w.rc)
target_include_directories(window_resources PRIVATE src)
set_source_files_properties(src/gui/ibolo64w.rc PROPERTIES OBJECT_DEPENDS
  "${CMAKE_SOURCE_DIR}/src/ibolo64.ico;${CMAKE_SOURCE_DIR}/src/gui/ibolo64w.manifest")
add_executable(ibolo64w WIN32 src/gui/main.cpp src/cli/share.cpp src/cli/settings.cpp src/cli/systems.cpp $<TARGET_OBJECTS:window_resources>)
target_include_directories(ibolo64w PRIVATE src)
target_compile_definitions(ibolo64w PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_compile_options(ibolo64w PRIVATE -Wall -Wextra)
target_link_libraries(ibolo64w PRIVATE comctl32 dwmapi gdi32 gdiplus ntdll ole32 shell32 user32 uuid)
target_link_options(ibolo64w PRIVATE -municode -static)
add_dependencies(ibolo64w density)

# The icon of the other programs; apart, as their compiler options are not for the resource compiler.
add_library(icon OBJECT src/ibolo64.rc)
target_include_directories(icon PRIVATE src)
set_source_files_properties(src/ibolo64.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/src/ibolo64.ico")
target_sources(ikernel PRIVATE $<TARGET_OBJECTS:icon>)
target_sources(density PRIVATE $<TARGET_OBJECTS:icon>)

# The graphics device's host, a library of its own: built where scripts/build-graphics.ps1 has made
# reims-vgpu.
set(REIMS_DIR "${CMAKE_SOURCE_DIR}/_deps/src/reims-vgpu" CACHE PATH "reims-vgpu source")
set(REIMS_BUILD "${CMAKE_SOURCE_DIR}/_build/reims/release" CACHE PATH "reims-vgpu build")
if (EXISTS "${REIMS_BUILD}/libreims_vgpu_c.dll.a")
  add_library(ikernel_gpu SHARED "${IDROID_DIR}/gpu/host/gpu-host.cpp")
  set_target_properties(ikernel_gpu PROPERTIES PREFIX "" OUTPUT_NAME ikernel-gpu)
  target_include_directories(ikernel_gpu PRIVATE "${IDROID_DIR}/kernel" "${REIMS_DIR}/crates/reims-vgpu-c/include"
    "${REIMS_DIR}/crates/reims-vgpu-graphics/include" "${REIMS_DIR}/guest/kext/src")
  target_compile_definitions(ikernel_gpu PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
  target_link_libraries(ikernel_gpu PRIVATE "${REIMS_BUILD}/libreims_vgpu_c.dll.a" winpthread)
  target_link_options(ikernel_gpu PRIVATE -static)
  foreach (file reims_vgpu_c.dll reims-vgpu-compile.exe)
    add_custom_command(TARGET ikernel_gpu POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${REIMS_BUILD}/${file}" "${CMAKE_BINARY_DIR}" VERBATIM)
  endforeach()
endif()

enable_testing()
add_executable(elf2macho tests/elf2macho.cpp)
target_link_options(elf2macho PRIVATE -static)

# The compiler also targets arm64, which is enough for assembly tests.
function(add_guest name)
  set(base "${CMAKE_BINARY_DIR}/guest/${name}")
  add_custom_command(
    OUTPUT "${base}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/guest"
    COMMAND ${CMAKE_CXX_COMPILER} -no-canonical-prefixes --target=aarch64-none-elf -c
            "${CMAKE_SOURCE_DIR}/tests/guest/${name}.S" -o "${base}.o"
    COMMAND ld.lld -static -e _start -z max-page-size=0x4000 -z separate-loadable-segments
            --image-base=0x100004000 -Ttext=0x100008000 "${base}.o" -o "${base}.elf"
    COMMAND elf2macho "${base}.elf" "${base}"
    DEPENDS "tests/guest/${name}.S" elf2macho
    VERBATIM)
  add_custom_target(guest_${name} ALL DEPENDS "${base}")
endfunction()
function(add_guest_test name)
  add_guest(${name})
  file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/root/${name}/dev")
  add_test(NAME guest_${name} COMMAND ikernel --root "${CMAKE_BINARY_DIR}/root/${name}" "${CMAKE_BINARY_DIR}/guest/${name}")
endfunction()

add_guest_test(basic)
add_guest_test(vectors)
add_guest_test(fork)
add_guest_test(threads)
add_guest_test(exclusive)
add_guest_test(shared)
add_guest_test(fork_threads)
add_guest_test(files)
add_guest_test(async_files)
add_guest_test(signals)
add_guest_test(channels)
add_guest_test(internet)
add_guest_test(queues)
add_guest_test(vouchers)
add_guest_test(personas)
add_guest_test(mapped_files)
add_guest_test(file_events)

add_guest(memory_choice)
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/root/memory_choice/root/dev")
file(WRITE "${CMAKE_BINARY_DIR}/root/memory_choice/memory" "5\n")
add_test(NAME guest_memory_choice COMMAND ikernel --root "${CMAKE_BINARY_DIR}/root/memory_choice/root" "${CMAKE_BINARY_DIR}/guest/memory_choice")

add_guest(camera)
set(camera_root "${CMAKE_BINARY_DIR}/root/camera/root")
file(MAKE_DIRECTORY "${camera_root}/dev" "${camera_root}/usr/libexec")
file(WRITE "${CMAKE_BINARY_DIR}/root/camera/camera" "test\n")
add_custom_command(TARGET guest_camera POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
  "${CMAKE_BINARY_DIR}/guest/camera" "${camera_root}/usr/libexec/cameracaptured" VERBATIM)
add_test(NAME guest_camera COMMAND ikernel --root "${camera_root}" /usr/libexec/cameracaptured)

add_guest(first_start)
set(first_root "${CMAKE_BINARY_DIR}/root/first_start")
file(MAKE_DIRECTORY "${first_root}/dev" "${first_root}/sbin" "${first_root}/private/var/preferences")
add_custom_command(TARGET guest_first_start POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
  "${CMAKE_BINARY_DIR}/guest/first_start" "${first_root}/sbin/launchd" VERBATIM)
add_test(NAME guest_first_start COMMAND ikernel --no-window --no-gpu --root "${first_root}" /sbin/launchd)

add_guest(waits)
add_guest(shared_events)
add_test(NAME cli COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/tests/cli.ps1" -Build "${CMAKE_BINARY_DIR}")
add_test(NAME gui COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/tests/gui.ps1" -Build "${CMAKE_BINARY_DIR}")
add_test(NAME systems COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/tests/systems.ps1" -Build "${CMAKE_BINARY_DIR}")
