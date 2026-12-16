#!/bin/sh
# Host tests for the runtime: the copy of stdout/stderr into its log, Horizon
# file access (rights, descriptor modes, open-file path matching) and the
# analog-stick mouse cursor.
set -eu
root="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
build="$(mktemp -d "${TMPDIR:-/tmp}/wine-nx-console.XXXXXX")"
trap 'rm -rf "$build"' EXIT HUP INT TERM
flags="-std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer"
jobs="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
# Tests that build their mutants side by side (CHECK_JOBS) take few at a time here:
# with every core busy already, more only fill the memory.
CHECK_JOBS="${CHECK_JOBS:-2}"
export CHECK_JOBS

# Every step is a job of its own (a test, or a test built and then run), with a
# TMPDIR of its own; they run side by side, JOBS at once (JOBS=1: one by one), and
# their output is printed in this order once all are done.
: > "$build/jobs"
job() { printf '%s\n' "$1" >> "$build/jobs"; }
# A race whose mutants are caught only when threads meet in time runs alone,
# after the rest: under a full machine a mutant there once lived (check_sync_lock).
alone() { printf '#alone %s\n' "$1" >> "$build/jobs"; }

job '"${CC:-clang}" $flags "$root/horizon-wine/tests/std_stream_lines.c" -o "$build/std_stream_lines" && "$build/std_stream_lines"'
job '"${CC:-clang}" $flags -I"$root/include" "$root/horizon-wine/tests/horizon_file_access.c" -o "$build/file_access" && "$build/file_access"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/pointer_cursor.c" -o "$build/pointer_cursor" && "$build/pointer_cursor"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_message_queue.c" -o "$build/message_queue" && "$build/message_queue"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_win_timers.c" -o "$build/win_timers" && "$build/win_timers"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_msg_queue.c" -o "$build/msg_queue" && "$build/msg_queue"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_clipboard.c" -o "$build/clipboard" && "$build/clipboard"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/launcher_list.c" -o "$build/launcher_list" && "$build/launcher_list"'
job 'python3 "$root/horizon-wine/tests/check_process_strings.py"'
job 'python3 "$root/horizon-wine/tests/check_process_queries.py"'
job 'python3 "$root/horizon-wine/tests/check_security_query.py"'
job 'python3 "$root/horizon-wine/tests/check_rawinput_rescan.py"'
job 'python3 "$root/horizon-wine/tests/check_dinput_input_thread.py"'
job 'python3 "$root/horizon-wine/tests/check_sync_wine_ports.py"'
job 'python3 "$root/horizon-wine/tests/check_dll_manifest_wine.py"'
job 'python3 "$root/horizon-wine/tests/check_dll_plan_listing.py"'
job 'python3 "$root/horizon-wine/tests/check_dll_bundle_memory.py"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/launcher_settings.c" -o "$build/launcher_settings" && "$build/launcher_settings"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/launcher_pe.c" -o "$build/launcher_pe" && "$build/launcher_pe"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/sd_read_cache.c" -o "$build/sd_read_cache" && "$build/sd_read_cache"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/sd_write_buffer.c" -o "$build/sd_write_buffer" && "$build/sd_write_buffer"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/sd_stat_cache.c" -o "$build/sd_stat_cache" && "$build/sd_stat_cache"'
# The device itself (sd_cache.c) over a card in memory; glibc's mallinfo is
# deprecated and its fields are int, where libnx's are not.
job '"${CC:-clang}" $flags -pthread -Wno-deprecated-declarations -Wno-sign-compare -I"$root/horizon-wine/tests/sd-cache-shims" "$root/horizon-wine/tests/sd_cache_device.c" -o "$build/sd_cache_device" && "$build/sd_cache_device"'
# The listing of directories for "not there" (sd_stat_cache.h), against mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sd_dir_listing.py"'
# Reading the card ahead in the background (sd_ahead_main), against mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sd_readahead.py"'
# Mesa's shader cache to the card in chunks, not a shader at a time.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sd_shader_chunks.py"'
# Every take of the cache's lock counted (sd_lock_counted), against mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sd_cache_lock.py"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/box64_code_arena.c" -o "$build/box64_code_arena" && "$build/box64_code_arena"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_registry.c" -o "$build/registry" && "$build/registry"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/registry_paths.c" -o "$build/registry_paths" && "$build/registry_paths"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_read_redirect.c" -o "$build/read_redirect" && "$build/read_redirect"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_object_dirs.c" -o "$build/object_dirs" && "$build/object_dirs"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_cdrom.c" -o "$build/cdrom" && "$build/cdrom"'
job 'python3 "$root/horizon-wine/tests/check_cdrom.py"'
# A file's NT name from its unix name, under kernelbase's GetFinalPathNameByHandleW (PUKEY's USNA), with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_file_object_name.py"'
# A card file's object id from its path: CopyFile over another file is no sharing violation (Carafe 0141), with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_object_id.py"'
# Card names out of ASCII in a listing, masks by Wine's rules, short names (Carafe 0139/0140), with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dir_names.py"'
# opengl32: a sync of 0 goes to the driver as 0, glDeleteSync(0) is ignored (Wolfenstein TNO), with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_gl_sync_null.py"'
# A fault in a Unix call returns its status, as on Linux: dispatcher and escape under qemu-aarch64, with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_unix_call_fault.py"'
job 'python3 "$root/horizon-wine/tests/check_list_touch.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sdl_hints.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_early_log.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_hid_gamepad.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dll_store_features.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_screen_map.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_async_key_poll.py"'
# WindowFromPoint under the desktop, the mouse to a child window's thread, the buttons' 0x40 (Carafe 0210-0212), with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_mouse_windows.py"'
# Win32 child controls paint after their parent, new paint work wakes the thread (Carafe 0178/0179/0183/0184), with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_paint_children.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_display_modes_720p.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_startup_show.py"'
# WM_SHOWWINDOW for the main window maximized for the screen (Carafe 0208), with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_show_message.py"'
job 'python3 "$root/horizon-wine/tests/check_gpu_cache.py"'
job 'python3 "$root/horizon-wine/tests/check_forwarder_restart.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_generals.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dxhr.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_mewgenics.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_prince_resolution.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_registry_fill.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_registry_winrt.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_gog_script.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_game_profiles.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_unreal.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_first_run.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_re2_config.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_low_memory.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_d3d12_mark.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_combase_implicit_mta.py"'
# The fork's user32.dll keeps the process's DPI awareness context (dlls/user32/sysparams.c)
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_user32_dpi_cache.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_metadata_open.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_file_share_writer.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_commit_no_memory.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dialog_answer.py"'
# Forwarders without video capture, and the ones from before updated in place;
# the builder part needs the loader NPDM of a build ($WINE_NX_HBL_NPDM).
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_forwarder_update.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_stall_watch.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_watch_file.py"'
# The log on the card: off unless set, nothing written while off, the crash note kept.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_log_switch.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_crash_close.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_guest_x86.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_nx_edid.py"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_keyboard.c" -o "$build/keyboard" && "$build/keyboard"'
job '"${CC:-clang}" $flags -D__WINESRC__ -DWINE_UNIX_LIB -D_WIN64 -I"$root/include" "$root/horizon-wine/tests/horizon_completion.c" -o "$build/completion" && "$build/completion"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_free_range.c" -o "$build/free_range" && "$build/free_range"'
job 'python3 "$root/horizon-wine/tests/check_horizon_va_search.py"'
job 'python3 "$root/horizon-wine/tests/check_horizon_guest_reserve.py"'
job 'python3 "$root/horizon-wine/tests/check_horizon_reservation_transition.py"'
job 'python3 "$root/horizon-wine/tests/check_horizon_reservation_bounds.py"'
job 'python3 "$root/horizon-wine/tests/check_horizon_thread_tls.py"'
job '"${CC:-clang}" $flags -pthread -I"$root/horizon-wine/tests/horizon_virtmem" "$root/horizon-wine/tests/horizon_virtmem.c" -o "$build/virtmem" && "$build/virtmem"'
# Wine's views packed above 4 GB once a program reserves a lot, reservations taken away without a
# search (horizon_virtmem_remove.c), and their mutants (horizon_virtmem.c)
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_va_pack.py"'
job 'python3 "$root/horizon-wine/tests/check_commit_chunks.py"'
# VirtualQuery never answers an empty region for a SEC_RESERVE view the server does not know (Carafe 0206), with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_reserve_query.py"'
job 'python3 "$root/horizon-wine/tests/check_waitable_timer.py"'
job '"${CC:-clang}" $flags -D__WINESRC__ -DWINE_UNIX_LIB -D_WIN64 -I"$root/horizon-wine/tests/xinput-shims" -I"$root/include" "$root/horizon-wine/tests/xinput_nx_pad.c" "$root/horizon-wine/source/input_profile.c" -lm -o "$build/xinput_pad" && "$build/xinput_pad"'
# The input profiles, key repeat among them; check-launcher-host.sh runs it too,
# but needs the DLL repository's checkout.
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/input_profile.c" "$root/horizon-wine/source/input_profile.c" -lm -o "$build/input_profile" && "$build/input_profile"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/thread_profile.c" -o "$build/thread_profile" && "$build/thread_profile"'
job 'python3 "$root/horizon-wine/tests/check_core_affinity.py"'
# [PHYSX]: PhysX and APEX threads by module, and affinity-all-cores-free, with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_physx_threads.py"'
job '"${CC:-clang}" $flags -I"$root/horizon-wine/source" "$root/horizon-wine/tests/core_spread.c" -o "$build/core_spread" && "$build/core_spread"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_core_spread.py"'
# Shared cores, placement v2 (core_place.h): the guard, own cores, the runtime's part, the new
# thread's first core, the setting, and their mutants
job '"${CC:-clang}" $flags -I"$root/horizon-wine/source" "$root/horizon-wine/tests/core_place.c" -o "$build/core_place" && "$build/core_place"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_core_place.py"'
# Where a thread runs ([THREADS] @ideal[seen]), the kernel's count by core.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_thread_cores.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_shader_affinity.py"'
# The Bink player for DmC (dlls/binkw32, bink_player.h, bink_unix.c): the frame queue, binkw32.dll's
# part, the runtime's choice, under ASan, UBSan and TSan, and their mutants. The frames themselves
# against ffmpeg: check_bink_corpus.py, with the game's movies.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_bink_player.py"'
# [SYNC] lock, the lock boost and the processor number (horizon_sync_lock.h).
job '"${CC:-clang}" $flags -pthread "$root/horizon-wine/tests/sync_lock.c" -o "$build/sync_lock" && "$build/sync_lock"'
alone 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sync_lock.py"'
# Targeted wakes with Standard sync and [SYNC] wakes (horizon.c, thread_profile.c).
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sync_wakes.py"'
# Fast waits: events, semaphores and mutexes without the server's lock (horizon_sync_fast.h), races.
alone 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sync_fast.py"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/box64_options.c" -o "$build/box64_options" && "$build/box64_options"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/fex_options.c" -o "$build/fex_options" && "$build/fex_options"'
job '"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_pool.c" -o "$build/horizon_pool" && "$build/horizon_pool"'
# The arena of an address by the pool's index, against a walk, and its mutants (horizon_pool.h)
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_horizon_pool_index.py"'
job 'python3 "$root/horizon-wine/tests/check_horizon_backings.py"'
job 'python3 "$root/horizon-wine/tests/check_horizon_refused_sources.py"'
job '"${CC:-clang}" $flags -pthread "$root/horizon-wine/tests/horizon_memfile.c" -o "$build/horizon_memfile" && "$build/horizon_memfile"'
job '"${CC:-clang}" $flags -pthread "$root/horizon-wine/tests/horizon_memfile_pieces.c" -o "$build/horizon_memfile_pieces" && "$build/horizon_memfile_pieces"'
job 'python3 "$root/horizon-wine/tests/check_horizon_sections.py"'
job 'python3 "$root/horizon-wine/tests/check_horizon_image_info.py"'
job 'python3 "$root/horizon-wine/tests/check_image_refusals.py"'
job 'python3 "$root/horizon-wine/tests/check_exception_fault_lines.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_exception_dump_guard.py"'
# An old kernel's switch inside the exception entry spoils v0-v7 and v16-v31 at few places (fex_context.S)
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_exception_fpu_window.py"'
# The registers of the fault a program ends on, past the probes of new threads' stacks (horizon.c)
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fault_registers.py"'
# A context handed out with an exception and continued as it was keeps its vector registers ([XMMGUARD], horizon.c)
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_xmm_guard.py"'
# The shared CPU context and the user shared data clock with fast-qpc's usd_init_qpc; native stack writes
# of the dispatcher with [XMMGUARD]: built for aarch64, under qemu-aarch64 on an x86_64 host.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_shared_cpu_context.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_native_stack_write.py"'
# Raised exceptions to the log, with the registers of an access violation, with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_raise_diagnostics.py"'
# A thread's descriptors freed with its server object; delete-on-close with fast waits and dir streams.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_horizon_thread_fds.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_delete_on_close.py"'
# Mewgenics' growth factor counted in integers in its image, every proven place or none (horizon_game_fix.h)
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_game_fix.py"'
job 'python3 "$root/horizon-wine/tests/check_dll_open_paths.py"'
job 'python3 "$root/horizon-wine/tests/check_memory_status.py"'
job 'python3 "$root/horizon-wine/tests/check_memuse.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_native_heap.py"'
# Wine's heap with the traps of the fork's ntdll.dll (dlls/ntdll/heap.c, HEAPTRAP)
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_heap_traps.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_code_memory.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_code_reserve.py"'
# The FEX tests below need FEX's source: this tree's toolchains/fex-2611-fork, or the build
# stand's by WINE_NX_FEX_DIR (scripts/vchk.sh gives ~/autorun's); without it they fail, not skip.
# FEX's errors to the log (fex/errors-to-the-runtime-log.patch), LogMan run on the host
job 'WINE_NX_FEX_DIR="${WINE_NX_FEX_DIR:-$root/horizon-wine/toolchains/fex-2611-fork}" TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_errors.py"'
# FEX's ThreadCreationMutex taken again by its holder (fex/thread-mutex-taken-again.patch), the mutex run on the host
job 'WINE_NX_FEX_DIR="${WINE_NX_FEX_DIR:-$root/horizon-wine/toolchains/fex-2611-fork}" TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_thread_mutex.py"'
# FEX's hot code pages check themselves (fex/hot-code-pages-check-themselves.patch), the counter run on the host
job 'WINE_NX_FEX_DIR="${WINE_NX_FEX_DIR:-$root/horizon-wine/toolchains/fex-2611-fork}" TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_hot_code_pages.py"'
job 'python3 "$root/horizon-wine/tests/check_user_profile.py"'
job 'python3 "$root/horizon-wine/tests/check_sims2_setup.py"'
job 'python3 "$root/horizon-wine/tests/check_sims2_layout.py"'
job 'python3 "$root/horizon-wine/tests/check_lazy_file_views.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_file_pages.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_cmem.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_cmem_locks.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_cmem_windows.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_refill_retry.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_state_kept.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_block_list.py"'
# FEX's heap bridge (fex_unix.c) and HorizonHeap.h as the shipped FEX-2611 has them
job 'WINE_NX_FEX_DIR="${WINE_NX_FEX_DIR:-$root/horizon-wine/toolchains/fex-2611-fork}" TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_heap.py"'
# FEX's per-thread counters to the runtime and the [FEXSTAT] line (fex/thread-stats-to-the-runtime.patch)
job 'WINE_NX_FEX_DIR="${WINE_NX_FEX_DIR:-$root/horizon-wine/toolchains/fex-2611-fork}" TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_stats.py"'
# Our FEX-2611 builds: no preserve_all, no 3DNow! in CPUID, as FEX-2609
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fex_build_options.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_memory_report.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dxvk_state_cache.py"'
# The shader caches outside switch/wine, moved there, an older Mesa's removed; Mesa's line
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_shader_cache.py"'
# Mesa's shader cache queue written out before its workers end, [PROGRESS] mesa_queued=
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_mesa_cache_queue.py"'
# A game closed from the HOME menu writes out what is held first, with a budget (home-flush)
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_home_flush.py"'
job 'python3 "$root/horizon-wine/tests/check_open_fs_result.py"'
job 'python3 "$root/horizon-wine/tests/check_file_fd_cache.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_find_file_in_dir.py"'
job 'python3 "$root/horizon-wine/tests/check_horizon_sock_bind.py"'
job 'python3 "$root/horizon-wine/tests/check_afd_layouts.py"'
job 'python3 "$root/horizon-wine/tests/check_afd_poll_timeout.py"'
# QueryPerformanceCounter read by kernelbase without the system call (fast-qpc): values as the
# unix side's, FEX's TSC scale, Box64 and the switch, both multiplies, with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fast_qpc.py"'
# fork-dlls: the list, opens, FEX's choice and the 64-bit kernelbase.dll of fast-qpc, with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_fork_dlls.py"'
# The audio pump's events set by a thread of its own, the resampler's switch audio-linear-resample, with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_audio_signal.py"'
job 'python3 "$root/horizon-wine/tests/check_tcp_keepalive_tolerant.py"'
job 'python3 "$root/horizon-wine/tests/check_xinput_rumble.py"'
job 'python3 "$root/horizon-wine/tests/check_launch_chain.py"'
job 'python3 "$root/horizon-wine/tests/check_wow64_buffer_flush.py"'
job 'python3 "$root/horizon-wine/tests/check_dxvk_payload.py"'
job 'python3 "$root/horizon-wine/tests/check_vulkan_wow64_mapping.py"'
job 'python3 "$root/horizon-wine/tests/check_vulkan_cursor.py"'
job 'python3 "$root/horizon-wine/tests/check_vulkan_srgb.py"'
job 'python3 "$root/horizon-wine/tests/check_frame_metrics.py"'
job 'python3 "$root/horizon-wine/tests/check_d3dkmt_resources.py"'
job 'python3 "$root/horizon-wine/tests/check_package_amd64.py"'
job 'python3 "$root/horizon-wine/tests/check_dxvk_sarek_package.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dxvk_downscale.py"'
# Our DXVK's shader cache keeps its entries: written when idle, a broken tail cut.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dxvk_shader_cache_keep.py"'
# Our DXVK 3.x build's shader options: pipeline libraries only, the cache's switch.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dxvk_shader_defaults.py"'
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dxvk_stats.py"'
# A DXVK build the card lacks stands in by order; 3.1.1-carafe-autorun no build of ours, removed, with mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_dxvk_stand_in.py"'
# Recorded pipelines: the codec of create-infos, round trips, fuzzing, mutants.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_pipeline_codec.py"'
# The native probe asks what the DXVK source requires: vendor/dxvk, or WINE_NX_DXVK_SOURCE
# (scripts/vchk.sh: the stand's toolchains/dxvk-3.1.1); without it the check fails, not skips.
job 'python3 "$root/horizon-wine/tests/check_dxvk_requirements.py"'
# The recorder of pipelines: its file, timed batches among them,
# so alone; and its hooks in win32u's Vulkan and the runtime.
alone 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_pipeline_store.py"'
job 'python3 "$root/horizon-wine/tests/check_pipeline_record_hooks.py"'
# The shader prebuild before a game: the codec's records
# made again on lavapipe, crash, hang, B, boost, with mutants; timed, so alone.
alone 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_pipeline_prebuild.py"'
# Its clean exit by the program's exit code: an exception is none.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_prebuild_clean_exit.py"'
# The settings that were files: an empty no-*.txt turns its thing off.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_config_markers.py"'
# The record file the launcher builds: none of another release.
job 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_prebuild_tag.py"'

export root build flags
[ -z "${CC:-}" ] || export CC
count=$(wc -l < "$build/jobs")
seq 1 "$count" | xargs -P "$jobs" -I{} sh -c '
    n=$1
    line=$(sed -n "${n}p" "$build/jobs")
    case "$line" in "#alone "*) exit 0 ;; esac
    mkdir -p "$build/t.$n"
    start=$(date +%s)
    TMPDIR="$build/t.$n" sh -c "$line" > "$build/log.$n" 2>&1
    echo $? > "$build/rc.$n"
    echo "$(( $(date +%s) - start ))s $line" > "$build/time.$n"
' sh {}
n=1
while [ "$n" -le "$count" ]; do
    line=$(sed -n "${n}p" "$build/jobs")
    case "$line" in
    "#alone "*)
        line=${line#"#alone "}
        start=$(date +%s)
        mkdir -p "$build/t.$n"
        TMPDIR="$build/t.$n" sh -c "$line" > "$build/log.$n" 2>&1
        echo $? > "$build/rc.$n"
        echo "$(( $(date +%s) - start ))s $line" > "$build/time.$n"
        ;;
    esac
    n=$((n + 1))
done
failed=0
n=1
while [ "$n" -le "$count" ]; do
    cat "$build/log.$n"
    if [ "$(cat "$build/rc.$n" 2>/dev/null)" != 0 ]; then
        echo "FAILED: $(sed -n "${n}p" "$build/jobs")"
        failed=1
    fi
    n=$((n + 1))
done
echo "slowest jobs:"
cat "$build"/time.* | sort -rn | head -5 | cut -c1-160
exit "$failed"
