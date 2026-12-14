/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2023 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <ranges>
#include "xenia/emulator.h"
#include <condition_variable>
#include <map>
#include <set>
#include <thread>
#include "xenia/vfs/host_storage_errors.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <utility>
#include "config.h"
#include "third_party/fmt/include/fmt/format.h"
#include "xenia/apu/audio_system.h"
#include "xenia/base/assert.h"
#include "xenia/base/byte_stream.h"
#include "xenia/base/clock.h"
#include "xenia/base/cvar.h"
#include "xenia/base/debugging.h"
#include "xenia/base/exception_handler.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/host_storage.h"
#include "xenia/base/cache_storage_owner.h"
#include "xenia/base/literals.h"
#include "xenia/base/logging.h"
#include "xenia/base/mapped_memory.h"
#include "xenia/base/memory.h"
#include "xenia/base/platform.h"
#include "xenia/base/snapshot_publisher.h"
#include "xenia/base/string.h"
#include "xenia/base/system.h"
#include "xenia/base/utf8.h"
#include "xenia/cpu/backend/code_cache.h"
#include "xenia/cpu/backend/null_backend.h"
#include "xenia/cpu/cpu_flags.h"
#include "xenia/cpu/thread_state.h"
#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/hid/input_driver.h"
#include "xenia/hid/input_system.h"
#include "xenia/kernel/console_data_owner.h"
#include "xenia/kernel/guest_scheduler.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/native_file_io_contract_probe.h"
#include "xenia/kernel/native_graphics_device_binding.h"
#include "xenia/kernel/native_input_driver.h"
#include "xenia/kernel/native_system_callback_dispatcher.h"
#include "xenia/kernel/native_system_graphics_notifications.h"
#include "xenia/kernel/native_system_graphics_transport.h"
#include "xenia/kernel/native_system_ui_first_record_probe.h"
#include "xenia/kernel/native_system_ui_notifications.h"
#include "xenia/kernel/native_system_ui_service.h"
#include "xenia/kernel/smc.h"
#include "xenia/kernel/title_id_utils.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/xam/achievement_manager.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/kernel/xam/ui/disc_swap_ui.h"
#include "xenia/kernel/xam/xam_module.h"
#include "xenia/kernel/xam/xam_private.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/kernel/xam/xdbf/spa_info.h"
#include "xenia/kernel/xbdm/xbdm_module.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_module.h"
#include "xenia/kernel/xconfig.h"
#include "xenia/kernel/xfile.h"
#include "xenia/kernel/xthread.h"
#include "xenia/kernel/xtimer.h"
#include "xenia/memory.h"
#include "xenia/ui/file_picker.h"
#include "xenia/ui/imgui_dialog.h"
#include "xenia/ui/imgui_drawer.h"
#include "xenia/ui/window.h"
#include "xenia/ui/windowed_app_context.h"
#include "xenia/vfs/device.h"
#include "xenia/vfs/devices/disc_image_device.h"
#include "xenia/vfs/devices/disc_zarchive_device.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/devices/null_device.h"
#include "xenia/vfs/devices/cache_metadata_device.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"
#include "xenia/vfs/installed_system_source.h"
#include "xenia/vfs/iso_metadata.h"
#include "xenia/vfs/stfs_metadata.h"
#include "xenia/vfs/virtual_file_system.h"
#include "xenia/vfs/xbe_metadata.h"
#include "xenia/vfs/xbox_original_data.h"
#include "xenia/vfs/xex_metadata.h"
#include "xenia/vfs/zar_metadata.h"

#if XE_ARCH_AMD64
#include "xenia/cpu/backend/x64/x64_backend.h"
#elif XE_ARCH_ARM64
#include "xenia/cpu/backend/a64/a64_backend.h"
#endif  // XE_ARCH

// Process-only opt-in. Public defaults do not reserve 20GiB on every volume.
// The research launcher names the actual protected project FS explicitly.
DEFINE_transient_path(host_storage_protected_root, "",
                      "Existing root whose actual filesystem retains a 20GiB reserve.",
                      "Storage");
DEFINE_transient_path(managed_device_state_root, "",
                      "Explicit same-filesystem state parent for nondefault managed Content.",
                      "Storage");

DEFINE_string(system_readonly_source_root, "",
              "Read-only installed-system source. Empty uses local system; "
              "the installer destination stays local.",
              "Storage");

DEFINE_double(time_scalar, 1.0,
              "Scalar used to speed or slow time (1x, 2x, 1/2x, etc).",
              "General");

DEFINE_string(
    launch_module, "",
    "Executable to launch from the .iso or the package instead of default.xex "
    "or the module specified by the game. Leave blank to launch the default "
    "module.",
    "General");

DEFINE_CVar(launch_flags, 0,
            "Launch flags passed from a title restart request. "
            "Used internally for title-to-title launches.",
            "General", true, uint32_t);

DEFINE_CVar(launch_data, "",
            "Hex-encoded launch data passed from a title restart request. "
            "Used internally for title-to-title launches.",
            "General", true, std::string);

DEFINE_CVar(launch_xbox_disc, "",
            "Original Xbox game left in the drive by a title restart request. "
            "Used internally for title-to-title launches.",
            "General", true, std::string);

DEFINE_CVar(launch_package, "",
            "Package on the disc that a title restart request runs from. "
            "Used internally for title-to-title launches.",
            "General", true, std::string);

DEFINE_bool(dump_xex, false, "Dump the main XEX to current directory on launch",
            "General");

DEFINE_string(media_type, "auto",
              "Media the title is told it runs from. Use: [auto, hdd, odd]. "
              "auto matches the launched image - ODD for iso/zar, HDD for a "
              "directly launched default.xex, and STFS containers report "
              "their type based on whether they are disc or digital dumps. "
              "This should mostly be fine, but some disc dumps want to run "
              "as HDD to avoid unnecessary file installs, while others may "
              "need to run as ODD to force those installs.",
              "Content");

DEFINE_bool(allow_game_relative_writes, false,
            "Not useful to non-developers. Allows code to write to paths "
            "relative to game://. Used for "
            "generating test data to compare with original hardware. ",
            "General");

// SetupSubsystems and MountStandardDrives read these, so they live with the
// Emulator rather than in xenia_main.cc - the trace dumps, trace viewers and
// demos all host an Emulator without linking the app.
#if XE_PLATFORM_WIN32
#define APU_OPTIONS "[xaudio2, sdl, nop]"
#define GPU_OPTIONS "[d3d12, vulkan, null]"
DEFINE_string(apu, "xaudio2", "Audio system. Use: " APU_OPTIONS, "APU");
DEFINE_string(gpu, "d3d12", "Graphics system. Use: " GPU_OPTIONS, "GPU");
#elif XE_PLATFORM_MAC
#define APU_OPTIONS "[sdl, nop]"
#define GPU_OPTIONS "[metal, vulkan, null]"
DEFINE_string(apu, "sdl", "Audio system. Use: " APU_OPTIONS, "APU");
DEFINE_string(gpu, "metal", "Graphics system. Use: " GPU_OPTIONS, "GPU");
#else
#define APU_OPTIONS "[sdl, nop]"
#define GPU_OPTIONS "[vulkan, null]"
DEFINE_string(apu, "sdl", "Audio system. Use: " APU_OPTIONS, "APU");
DEFINE_string(gpu, "vulkan", "Graphics system. Use: " GPU_OPTIONS, "GPU");
#endif

DECLARE_bool(allow_plugins);

DEFINE_bool(mount_scratch, false, "Enable scratch mount", "Storage");

DEFINE_bool(mount_cache, true, "Enable cache mount", "Storage");
UPDATE_from_bool(mount_cache, 2024, 8, 31, 20, false);

DEFINE_bool(mount_memory_unit, false, "Enable memory unit (MU) mount",
            "Storage");

DEFINE_bool(
    native_guide_bootstrap_probe, false,
    "Run an isolated native HUD SysApp lifecycle diagnostic after title "
    "launch; this does not enable native guide rendering.",
    "Kernel.Debug");

DEFINE_bool(native_xui_probe, false,
            "Development-only native XUI diagnostic requiring an isolated "
            "process deadline: uninitialized native XAM can wait indefinitely. "
            "Does not enable rendering.",
            "Kernel.Debug");

DEFINE_bool(native_system_ui, false,
            "Opt in to the validated resident native system UI service. "
            "Requires installed system files and a fresh verified startup "
            "plan; mutually exclusive with native diagnostics.",
            "Kernel");
DEFINE_path(native_system_ui_startup_plan, "",
            "Verified17559 native system startup plan including notification "
            "initialization and original-caller input roles. Required only "
            "for native_system_ui; never inferred from a diagnostic plan.",
            "Kernel");

DECLARE_path(native_notification_render_probe_report);
DECLARE_path(native_notification_queue_probe_report);
DECLARE_path(native_notification_preferences_probe_report);

DEFINE_bool(native_system_first_record_probe, false,
            "Observe actual native Task/FE/UI startup and one native manager "
            "record before GPU execution. Requires a separate verified system "
            "startup plan, new absolute report path and external deadline; "
            "does not enable production Guide rendering.",
            "Kernel.Debug");
DEFINE_path(native_system_first_record_report, "",
            "Exclusive new absolute JSONL report for the native first-record "
            "diagnostic; its bounded PM4 observation uses a new .pm4 sibling.",
            "Kernel.Debug");

DEFINE_path(native_file_io_contract_report, "",
            "Explicit opt-in separate exclusive JSONL report for actual-Kernel "
            "file-I/O contract diagnostics. Requires native first-record probe "
            "and disposable isolated storage; never enables production UI.",
            "Kernel.Debug");

DEFINE_path(native_xui_runtime_plan, "",
            "Verified image-specific native runtime plan for isolated XUI "
            "diagnostics. Empty refuses native initialization; no guessed "
            "constructor execution or full XAM DLL entry is performed.",
            "Kernel.Debug");

DEFINE_bool(native_xui_render_probe, false,
            "After the verified native XUI CPU gate, test an owned native "
            "shared/light renderer and drawing context. Requires a verified "
            "runtime plan and external process deadline; does not publish UI.",
            "Kernel.Debug");

DEFINE_bool(
    native_guide_scene_probe, false,
    "Within the isolated native recording diagnostic, load HUD with "
    "one native XUI import family and exercise its real scene. Requires "
    "verified resource/message helpers; does not publish UI.",
    "Kernel.Debug");

DEFINE_path(native_xui_record_capture, "",
            "Optional new absolute private capture file for validated native "
            "XUI PM4. Used only by the isolated recording diagnostic.",
            "Kernel.Debug");

DEFINE_bool(native_hud_controller_probe, false,
            "Isolated native HUD background/controller diagnostic. Requires "
            "verified owner helpers and retains the entire native UI graph "
            "until kernel reset; no UI publication or input acceptance.",
            "Kernel.Debug");

DEFINE_bool(native_xui_target_probe, false,
            "Record a native target, viewport, clear and resolve using the "
            "verified deferred catalog. No GPU execution or presentation.",
            "Kernel.Debug");
DEFINE_bool(native_system_device_binding_probe, false,
            "Use a checked, kernel-resident SYSTEM recording-device owner "
            "for native HUD assets. Requires controller/scene diagnostics; "
            "does not authorize native GPU submission.",
            "Kernel.Debug");
DEFINE_bool(native_gpu_context_probe, false,
            "Allocate independent native rendering resources on the CP "
            "thread after the native CPU render diagnostic. No activation, "
            "native GPU execution or presentation.",
            "Kernel.Debug");
DEFINE_bool(native_guide_host_probe, false,
            "Attach the native HUD to its real app host and record the "
            "composite canvas. Requires retained controller, scene and SYSTEM "
            "device diagnostics; no GPU execution or presentation.",
            "Kernel.Debug");
DEFINE_bool(native_guide_real_time_probe, false,
            "Pace the native scene diagnostic with measured guest uptime "
            "and real timer deadlines. No input pump or presentation.",
            "Kernel.Debug");
DEFINE_bool(native_frame_lease_probe, false,
            "Track the native producer from runtime startup, freeze its "
            "completed record and pin actual backing allocations. Requires "
            "the retained guide/target diagnostics; does not submit GPU work.",
            "Kernel.Debug");

DEFINE_bool(native_frame_execute_probe, false,
            "Execute one verified frozen native guide frame at a title swap "
            "boundary and require its exact GPU fence before retirement. "
            "Diagnostic only; composition requires the separate composite "
            "probe. No input acceptance.",
            "Kernel.Debug");

DEFINE_bool(native_frame_composite_probe, false,
            "GPU-copy the diagnostic native frame to an owned image and "
            "compose it over the title. Requires native_frame_execute_probe; "
            "does not enable normal guide input or keyboard admission.",
            "Kernel.Debug");

DEFINE_path(xefu_path, "",
            "Folder with XeFu, the Xbox 360's original Xbox emulator: xbox.xex "
            "and the xefu*.xex builds it picks from, as the console's system "
            "partition Compatibility folder holds them. Opening an original "
            "Xbox game, as an .xbe, a disc image or an Xbox Original package, "
            "runs it through xbox.xex from there. Empty for the xefu folder "
            "under the storage root.",
            "Storage");

DEFINE_string(xefu_launcher, "xbox.xex",
              "File in xefu_path that original Xbox games start through. "
              "xbox.xex picks the XeFu build for each game as the console "
              "does. A XeFu build, such as config_loader_xefu7.xex, runs every "
              "game.",
              "General");

DECLARE_bool(force_mount_devkit);

DEFINE_int32(priority_class, 0,
             "Forces Xenia to use different process priority than default one. "
             "It might affect performance and cause unexpected bugs. Possible "
             "values: 0 - Normal, 1 - Above normal, 2 - High",
             "General");

DECLARE_int32(console_type);

namespace xe {
using namespace xe::literals;

Emulator::Emulator(const std::filesystem::path& command_line,
                   const std::filesystem::path& storage_root,
                   const std::filesystem::path& content_root,
                   const std::filesystem::path& cache_root,
                   SetupPurpose purpose)
    : on_launch(),
      on_terminate(),
      on_exit(),
      command_line_(command_line),
      setup_purpose_(purpose),
      storage_root_(storage_root),
      content_root_(content_root),
      cache_root_(cache_root),
      title_name_(),
      title_version_(),
      display_window_(nullptr),
      memory_(),
      audio_system_(),
      audio_media_player_(),
      graphics_system_(),
      input_system_(),
      export_resolver_(),
      file_system_(),
      kernel_state_(),
      main_thread_(),
      title_id_(std::nullopt),
      game_info_database_(),
      paused_(false),
      restoring_(false),
      restore_fence_() {
  if (cvars::priority_class != 0) {
    if (SetProcessPriorityClass(cvars::priority_class)) {
      XELOGI("Higher priority class request: Successful. New priority: {}",
             cvars::priority_class);
    }
  }

#if XE_PLATFORM_WIN32 == 1
  // Show a disclaimer that links to the quickstart
  // guide the first time they ever open the emulator
  uint64_t persistent_flags = GetPersistentEmulatorFlags();
  if (!(persistent_flags & EmulatorFlagDisclaimerAcknowledged)) {
    if ((MessageBoxW(
             nullptr,
             L"DISCLAIMER: Xenia is not for enabling illegal activity, and "
             "support is unavailable for illegally obtained software.\n\n"
             "Please respect this policy as no further reminders will be "
             "given.\n\nThe quickstart guide explains how to use digital or "
             "physical games from your Xbox 360 console.\n\nWould you like "
             "to open it?",
             L"Xenia", MB_YESNO | MB_ICONQUESTION) == IDYES)) {
      LaunchWebBrowser(
          "https://github.com/xenia-canary/xenia-canary/wiki/"
          "Quickstart#how-to-rip-games");
    }
    SetPersistentEmulatorFlags(persistent_flags |
                               EmulatorFlagDisclaimerAcknowledged);
  }
#endif
}

Emulator::~Emulator() { Shutdown(); }

void Emulator::StopNativeSystemBeforeProviderShutdown() {
  if (!kernel_state_) {
    return;
  }
  // Seal creation and join the WHOLE actual SYSTEM bootstrap host frame,
  // including failures before a domain/allocation authority was registered.
  // Its admitted native frontend still needs every provider below to be live.
  // Service seals input callback/continuation ingress before its exact host
  // frame join. A private covered-retention capsule may keep heap-owned work
  // through the ACTUAL CPU/IO/GPU stop below; that is not native completion.
  kernel::NativeSystemUiService::StopForKernelOrFailStop(kernel_state_.get());
  const auto fail_stop = []() noexcept {
    try {
      XELOGE(
          "Native SYSTEM teardown lacks a complete CPU/callback stop; "
          "retaining providers until process exit");
      xe::FlushLog();
    } catch (...) {
    }
    // Do not unwind provider/module/memory owners underneath a running native
    // callback. Relaunch/reset are marshalled to an external host thread.
    std::quick_exit(EXIT_FAILURE);
  };
  try {
    if (!kernel_state_->HasNativeImportDomains() &&
        !kernel_state_->HasNativeSystemAllocationAuthorities()) {
      return;
    }
    if (!kernel::GuestScheduler::enabled() ||
        (kernel::XThread::IsInThread() &&
         kernel::XThread::GetCurrentThread()->kernel_state() ==
             kernel_state_.get())) {
      fail_stop();
    }
    {
      const auto threads =
          kernel_state_->object_table()->GetObjectsByType<kernel::XThread>(
              kernel::XObject::Type::Thread);
      for (const auto& thread : threads) {
        // A current scheduler CVar is not proof of how an older thread was
        // created. OS-backed guest threads have no safe cohort join here.
        if (!thread->is_host_thread() && thread->thread()) {
          fail_stop();
        }
      }
    }

    // A heap/bootstrap failure can precede import-domain registration. Seal
    // allocation/frame admission for that retained cohort as well.
    kernel_state_->CloseNativeSystemAllocationAdmission();
    kernel::NativeInputDriver::BeginStopForKernel(kernel_state_.get());
    kernel::NativeSystemCallbackDispatcher::BeginStopForKernel(
        kernel_state_.get());
    // Discard queued callbacks and complete their registration reservations
    // before waiting for the driver's outstanding-operation count to reach
    // zero.
    if (!kernel::NativeSystemCallbackDispatcher::DrainAndJoinForKernel(
            kernel_state_.get()) ||
        !kernel::NativeInputDriver::DrainForKernel(kernel_state_.get())) {
      fail_stop();
    }

    if (graphics_system_) {
      graphics_system_->StopFrameLimiter();
      if (!graphics_system_->StopInterruptCallbacksAndWait()) {
        fail_stop();
      }
    }
    if (audio_system_) {
      audio_system_->StopWorker();
    }
    kernel::XTimer::CancelAll();
    kernel_state_->ShutdownDispatchThread();

    // This joins all guest CPU/I/O workers, including processor-DPC fibers.
    // Keep CP and its backend alive until no guest recorder can publish again.
    kernel_state_->guest_scheduler()->Shutdown();
    {
      auto threads =
          kernel_state_->object_table()->GetObjectsByType<kernel::XThread>(
              kernel::XObject::Type::Thread);
      for (const auto& thread : threads) {
        // Recheck after joining: a producer may have created a thread while the
        // earlier callback drains were in progress.
        if (!thread->is_host_thread() && thread->thread()) {
          fail_stop();
        }
      }
      for (auto& thread : threads) {
        if (!thread->is_host_thread()) {
          thread->Terminate(0);
        }
      }
    }
    // A producer could have rearmed a timer before the CPU join completed.
    kernel::XTimer::CancelAll();
    if (!kernel::NativeInputDriver::
            ReleaseInputTransportAfterProducersStoppedForKernel(
                kernel_state_.get())) {
      fail_stop();
    }
  } catch (...) {
    fail_stop();
  }
}

std::shared_ptr<const kernel::xam::ProfileGpdReadModels>
Emulator::CaptureProfileGpds(uint8_t slot, std::error_code& error) {
  error.clear();
  std::unique_lock lock(launch_mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    error = std::make_error_code(std::errc::device_or_resource_busy);
    return {};
  }
  if (!kernel_state_ || !kernel_state_->xam_state() ||
      title_execution_state_.snapshot().phase ==
          kernel::TitleExecutionState::Phase::kStopping) {
    error = std::make_error_code(std::errc::operation_canceled);
    return {};
  }
  return kernel_state_->xam_state()->profile_manager()->CaptureGpdRead(slot,
                                                                       error);
}
X_RESULT Emulator::WithHostRuntime(
    const std::function<X_RESULT(kernel::KernelState&)>& capture) {
  std::unique_lock lock(launch_mutex_, std::try_to_lock);
  if (!lock.owns_lock()) { return X_ERROR_BUSY; }
  if (!capture || !kernel_state_ ||
      title_execution_state_.snapshot().phase ==
          kernel::TitleExecutionState::Phase::kStopping) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  struct Capture {
    size_t& depth;
    explicit Capture(size_t& value) : depth(value) { ++depth; }
    ~Capture() { --depth; }
  } interval(host_runtime_captures_);
  return capture(*kernel_state_);
}
X_RESULT Emulator::WithContentCatalog(
    const std::function<X_RESULT(kernel::xam::ContentManager&)>& read) {
  if (!read) { return X_ERROR_INVALID_PARAMETER; }
  return WithHostRuntime([&](kernel::KernelState& runtime) {
    return runtime.content_manager()
        ? read(*runtime.content_manager()) : X_ERROR_DEVICE_NOT_CONNECTED;
  });
}

struct Emulator::HostContentImport::State {
  using Job = kernel::xam::ContentManager::PreparedImport;
  explicit State(kernel::KernelState* captured,
                 vfs::InstalledSystemOperationGate::Reservation reservation)
      : kernel_owner(captured), admission(std::move(reservation)) {}
  std::mutex mutex;
  std::condition_variable drained;
  bool closing = false, close_draining = false, closed = false;
  std::thread::id close_thread;
  std::atomic<bool> canceled{false};
  size_t active = 0;
  uint64_t next_job = 1;
  // Valid only while an active Worker excludes Close's Kernel teardown.
  kernel::KernelState* kernel_owner = nullptr;
  std::optional<vfs::InstalledSystemOperationGate::Reservation> admission;
  std::map<uint64_t, std::unique_ptr<Job>> jobs;
  std::map<std::thread::id, size_t> worker_threads;
  std::map<std::atomic<bool>*, size_t> worker_cancellations;

  class Worker final {
   public:
    Worker(std::shared_ptr<State> state, std::atomic<bool>* cancel)
        : state_(std::move(state)), cancel_(cancel) {
      std::lock_guard lock(state_->mutex);
      if (state_->closing || state_->canceled.load(std::memory_order_acquire) ||
          !state_->kernel_owner) { return; }
      try {
        auto [thread, unused_thread] = state_->worker_threads.try_emplace(
            std::this_thread::get_id(), 0);
        auto [flag, unused_flag] = state_->worker_cancellations.try_emplace(
            cancel_, 0);
        ++thread->second;
        ++flag->second;
        ++state_->active;
      } catch (const std::bad_alloc&) {
        return;
      }
      kernel_ = state_->kernel_owner;
    }
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;
    ~Worker() {
      if (!kernel_) { return; }
      std::lock_guard lock(state_->mutex);
      const auto flag = state_->worker_cancellations.find(cancel_);
      if (--flag->second == 0) { state_->worker_cancellations.erase(flag); }
      const auto thread = state_->worker_threads.find(std::this_thread::get_id());
      if (--thread->second == 0) { state_->worker_threads.erase(thread); }
      --state_->active;
      state_->drained.notify_all();
    }
    explicit operator bool() const { return kernel_ != nullptr; }
    kernel::KernelState* runtime() const { return kernel_; }
   private:
    std::shared_ptr<State> state_;
    std::atomic<bool>* cancel_;
    kernel::KernelState* kernel_ = nullptr;
  };
  void Cancel() {
    std::lock_guard lock(mutex);
    canceled.store(true, std::memory_order_release);
    for (const auto& [flag, count] : worker_cancellations) {
      flag->store(true, std::memory_order_release);
    }
  }
  bool Pending() {
    std::lock_guard lock(mutex);
    return !closed;
  }
  bool Close() {
    decltype(jobs) retired;
    std::optional<vfs::InstalledSystemOperationGate::Reservation> released;
    {
      std::unique_lock lock(mutex);
      if (closed) { return true; }
      if (close_draining) {
        if (close_thread == std::this_thread::get_id()) { return false; }
        drained.wait(lock, [&] { return closed; });
        return true;
      }
      closing = true;
      canceled.store(true, std::memory_order_release);
      for (const auto& [flag, count] : worker_cancellations) {
        flag->store(true, std::memory_order_release);
      }
      // These workers only run retained native input/storage operations and
      // never invoke UI or Emulator callbacks. Refuse an invalid self-drain
      // instead of ever waiting for the calling thread to finish itself.
      const auto self = worker_threads.find(std::this_thread::get_id());
      if (self != worker_threads.end() && self->second) { return false; }
      close_draining = true;
      close_thread = std::this_thread::get_id();
      drained.wait(lock, [&] { return active == 0; });
      retired.swap(jobs);
      if (admission) {
        released.emplace(std::move(*admission));
        admission.reset();
      }
      kernel_owner = nullptr;
    }
    // Real input descriptors, roots and MVA flocks unwind outside metadata
    // locks, before Shutdown deletes the original Kernel and its registry.
    retired.clear();
    released.reset();
    {
      std::lock_guard lock(mutex);
      closed = true;
      close_draining = false;
      drained.notify_all();
    }
    return true;
  }
};

namespace {
X_STATUS ImportFailure(Emulator::ContentInstallEntry& entry,
                       const std::error_code& error,
                       std::string message = {}) {
  const auto actual = error ? error : std::make_error_code(std::errc::io_error);
  const auto status = vfs::HostStorageError(actual);
  std::lock_guard lock(*entry.mutex_);
  entry.installation_state_ = Emulator::InstallState::failed;
  entry.installation_result_ = status;
  entry.installation_error_message_ =
      message.empty() ? actual.message() : std::move(message);
  return status;
}
}  // namespace

Emulator::HostContentImport::HostContentImport(std::shared_ptr<State> state)
    : state_(std::move(state)) {}
Emulator::HostContentImport::~HostContentImport() {
  // A final worker-held token is released after Install's Worker has drained.
  // This cannot depend on a live Emulator/window or a UI event-loop callback.
  state_->Close();
}
void Emulator::HostContentImport::Cancel() { state_->Cancel(); }

X_STATUS Emulator::HostContentImport::Prepare(
    const std::filesystem::path& path, ContentInstallEntry& entry,
    const std::optional<ContentImportTarget>& target,
    filesystem::RetainedFileInput retained) {
  State::Worker work(state_, &entry.cancelled_);
  if (!work) {
    return ImportFailure(entry, std::make_error_code(std::errc::operation_canceled));
  }
  std::optional<kernel::xam::ContentImportTarget> destination;
  if (target) {
    destination.emplace();
    destination->device_id = target->device_id;
    destination->title_id = target->title_id;
    destination->owner_xuid = target->owner_xuid;
    destination->content_types = target->content_types;
    destination->expected_title_version = target->expected_title_version;
  }
  {
    std::lock_guard lock(*entry.mutex_);
    if (entry.import_job_id_) {
      return vfs::HostStorageError(
          std::make_error_code(std::errc::device_or_resource_busy));
    }
  }
  std::error_code error;
  std::unique_ptr<State::Job> job;
  std::string name;
  std::filesystem::path selected_path, package_path, header_path;
  std::vector<uint8_t> icon;
  uint64_t bytes = 0;
  XContentType type = XContentType::kInvalid;
  try {
    job = work.runtime()->content_manager()->PrepareHostImport(
        path, destination, error, std::move(retained));
    if (job) {
      const auto& summary = job->summary();
      const auto display = summary.descriptor.display_name();
      // Invalid UTF16 is a malformed package field, not a UI exception or a
      // reason to publish a job whose presentation cannot be completed.
      bool valid = true;
      for (size_t i = 0; i < display.size(); ++i) {
        const auto unit = uint16_t(display[i]);
        if (unit >= 0xD800 && unit <= 0xDBFF) {
          if (++i == display.size() || uint16_t(display[i]) < 0xDC00 ||
              uint16_t(display[i]) > 0xDFFF) { valid = false; break; }
        } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
          valid = false; break;
        }
      }
      if (!valid) { error = std::make_error_code(std::errc::bad_message); }
      else {
        name = xe::to_utf8(display);
        selected_path = path;
        package_path = summary.package_path;
        header_path = summary.header_path;
        icon = summary.icon;
        bytes = summary.bytes;
        type = summary.descriptor.content_type;
      }
    }
  } catch (const std::bad_alloc&) {
    error = std::make_error_code(std::errc::not_enough_memory);
  } catch (const std::system_error& failed) {
    error = failed.code();
  } catch (const std::exception&) {
    error = std::make_error_code(std::errc::bad_message);
  }
  if (!job || error) { return ImportFailure(entry, error); }
  uint64_t id = 0;
  {
    std::lock_guard lock(state_->mutex);
    if (!state_->closing && !state_->canceled.load(std::memory_order_acquire) &&
        !entry.cancelled_.load(std::memory_order_acquire) && state_->next_job) {
      id = state_->next_job++;
    }
  }
  // Allocate the node outside the state lock. Insertion then transfers only
  // metadata; a failure cannot destroy native/source owners under that lock.
  decltype(state_->jobs) prepared;
  if (id) {
    try {
      prepared.emplace(id, std::move(job));
    } catch (const std::bad_alloc&) {
      return ImportFailure(entry, std::make_error_code(std::errc::not_enough_memory));
    }
    std::lock_guard lock(state_->mutex);
    if (state_->closing || state_->canceled.load(std::memory_order_acquire)) {
      id = 0;
    } else {
      state_->jobs.insert(prepared.extract(id));
    }
  }
  if (!id) {
    return ImportFailure(entry, std::make_error_code(std::errc::operation_canceled));
  }
  {
    std::lock_guard lock(*entry.mutex_);
    // Every fallible conversion/allocation completed before job insertion.
    // Preserve the existing entry mutex while publishing detached values.
    entry.path_.swap(selected_path);
    entry.name_.swap(name);
    entry.data_installation_path_.swap(package_path);
    entry.header_installation_path_.swap(header_path);
    entry.content_type_ = type;
    entry.icon_data_.swap(icon);
    entry.content_size_.store(bytes, std::memory_order_release);
    entry.currently_installed_size_.store(0, std::memory_order_release);
    entry.installation_result_ = X_STATUS_SUCCESS;
    entry.installation_state_ = InstallState::pending;
    entry.installation_error_message_.clear();
    entry.import_job_id_ = id;
  }
  return X_STATUS_SUCCESS;
}

X_STATUS Emulator::HostContentImport::Install(ContentInstallEntry& entry) {
  State::Worker work(state_, &entry.cancelled_);
  if (!work) {
    return ImportFailure(entry, std::make_error_code(std::errc::operation_canceled));
  }
  uint64_t id = 0;
  {
    std::lock_guard lock(*entry.mutex_);
    id = std::exchange(entry.import_job_id_, 0);
    entry.installation_state_ = InstallState::installing;
  }
  std::unique_ptr<State::Job> job;
  {
    std::lock_guard lock(state_->mutex);
    const auto found = state_->jobs.find(id);
    if (found != state_->jobs.end()) {
      job = std::move(found->second);
      state_->jobs.erase(found);
    }
  }
  if (!job) {
    return ImportFailure(entry, std::make_error_code(std::errc::invalid_argument),
                         "The prepared import is unavailable or already consumed.");
  }
  std::error_code error;
  try {
    error = job->Execute(&entry.cancelled_, &entry.currently_installed_size_);
  } catch (const std::bad_alloc&) {
    error = std::make_error_code(std::errc::not_enough_memory);
  } catch (const std::system_error& failed) {
    error = failed.code();
  } catch (const std::exception&) {
    error = std::make_error_code(std::errc::io_error);
  }
  if (error || !job->complete()) {
    return ImportFailure(entry, error,
        job->recovery_pending()
            ? "Import requires managed-storage recovery; existing content was preserved."
            : std::string{});
  }
  const bool profile = job->summary().descriptor.content_type == XContentType::kProfile;
  // Dispose the exact input/destination owners before ending the active-worker
  // interval. Shutdown cannot finish its drain and publish a new Kernel early.
  job.reset();
  work.runtime()->BroadcastNotification(kXNotificationLiveContentInstalled, 0);
  if (profile) { work.runtime()->xam_state()->profile_manager()->ReloadProfiles(); }
  {
    std::lock_guard lock(*entry.mutex_);
    entry.installation_result_ = X_STATUS_SUCCESS;
    entry.installation_state_ = InstallState::installed;
    entry.installation_error_message_.clear();
  }
  return X_STATUS_SUCCESS;
}

std::shared_ptr<Emulator::HostContentImport>
Emulator::TryBeginHostContentImport(std::error_code& error) {
  error.clear();
  std::unique_lock lock(launch_mutex_, std::try_to_lock);
  if (!lock.owns_lock() || host_runtime_captures_ || HostContentImportPending() ||
      !kernel_state_ || !file_system_ ||
      title_execution_state_.snapshot().phase !=
          kernel::TitleExecutionState::Phase::kUnloaded ||
      kernel_state_->HasNativeImportDomains() ||
      kernel_state_->HasNativeSystemAllocationAuthorities()) {
    error = std::make_error_code(std::errc::device_or_resource_busy); return {};
  }
  auto admission = system_operations_.TryInstall();
  if (!admission) {
    error = std::make_error_code(std::errc::device_or_resource_busy); return {};
  }
  auto state = std::make_shared<HostContentImport::State>(
      kernel_state_.get(), std::move(*admission));
  auto result = std::shared_ptr<HostContentImport>(
      new HostContentImport(state));
  host_content_import_ = std::move(state);
  return result;
}
bool Emulator::HostContentImportPending() const {
  const auto state = host_content_import_;
  return state && state->Pending();
}
bool Emulator::CloseHostContentImportBeforeShutdown() {
  const auto state = host_content_import_;
  if (state && !state->Close()) { return false; }
  host_content_import_.reset();
  return true;
}

bool Emulator::InstallLifecycle(std::shared_ptr<EmulatorLifecycle> lifecycle) {
  if (lifecycle_ || !lifecycle || !lifecycle->Install(this)) {
    return false;
  }
  lifecycle_ = std::move(lifecycle);
  return true;
}
bool Emulator::ShutdownOnOwnedWorker(EmulatorLifecycle::Work& work) {
  if (!lifecycle_ || !lifecycle_->IsActive(work, this, true)) {
    return false;
  }
  if (!ShutdownInternal(true)) {
    return false;
  }
  return lifecycle_->MarkShutdownReturned(work, this);
}
void Emulator::PrepareTitleStop(bool close_ui) {
  if (!kernel_state_ ||
      native_stop_phase_returned_kernel_ == kernel_state_.get()) {
    title_execution_state_.BeginStopping();
    return;
  }
  // Preserve already-captured receipts before a strict native stop can fail
  // or wait. This existing reporter reads cached host observations only.
  kernel::NativeSystemUiService::ReportForEmulatorOnHostExit(this);
  const auto foreground = title_execution_state_.snapshot();
  if (foreground.phase == kernel::TitleExecutionState::Phase::kRunning &&
      OwnsTitleExecution(kernel_state_.get())) {
    if (const auto transport =
            kernel::NativeSystemGraphicsTransport::Lookup(kernel_state_.get());
        transport && !transport->DrainTitleFramesBeforeForegroundStop()) {
      XELOGW("Native SYSTEM frames did not retire before foreground stop");
    }
  }
  title_execution_state_.BeginStopping();
  kernel::NativeSystemUiService::SealHostUiFallbackForKernelOrFailStop(
      kernel_state_.get());
  if (close_ui) {
    on_title_closing();
  }
  kernel_state_->ShutdownNativeGuideBootstrapProbe();
  StopNativeSystemBeforeProviderShutdown();
  // This records only that the existing phase returned, not native drainage.
  // Exact Service/Kernel guards continue to distinguish retained work.
  native_stop_phase_returned_kernel_ = kernel_state_.get();
}
void Emulator::Shutdown() { (void)ShutdownInternal(false); }
bool Emulator::ShutdownInternal(bool owned_ui_close) {
  std::lock_guard<std::recursive_mutex> profile_capture_boundary(launch_mutex_);
  if (host_runtime_captures_ || !CloseHostContentImportBeforeShutdown()) {
    XELOGE("Shutdown refused inside an active host catalog/import operation");
    return false;
  }
  if(title_cache_owner_)title_cache_owner_->Retire();
  if(!RetireTitleCaches(false))XELOGW("Cache namespace withdrawal remains pending during Kernel stop");
  XELOGI("Emulator::Shutdown: starting teardown");
  PrepareTitleStop(owned_ui_close || relaunching_);
  const uint64_t closing_generation = title_execution_state_.BeginStopping();
  if (owned_ui_close && kernel_state_) {
    // The native path already performs this join. Also close the ordinary
    // scheduler cohort before final provider destruction; this is idempotent.
    for (const auto& thread :
         kernel_state_->object_table()->GetObjectsByType<kernel::XThread>(
             kernel::XObject::Type::Thread)) {
      if (!thread->is_host_thread() && thread->thread()) {
        XELOGE("Owned shutdown cannot join an OS-backed guest thread");
        return false;
      }
    }
    kernel_state_->ShutdownDispatchThread();
    if (graphics_system_) {
      graphics_system_->StopFrameLimiter();
      if (!graphics_system_->StopInterruptCallbacksAndWait()) {
        return false;
      }
    }
    if (audio_system_) {
      audio_system_->StopWorker();
    }
    kernel::XTimer::CancelAll();
    kernel_state_->guest_scheduler()->Shutdown();
    for (const auto& thread :
         kernel_state_->object_table()->GetObjectsByType<kernel::XThread>(
             kernel::XObject::Type::Thread)) {
      if (!thread->is_host_thread()) {
        thread->Terminate(0);
      }
    }
    kernel::XTimer::CancelAll();
  }
  // Native Avatar cleanup must still see its exact title owner above.
  title_execution_owner_.store(nullptr, std::memory_order_release);

  // During relaunch, notify listeners before teardown so they can disconnect
  // UI resources while subsystems are still alive. Skip during normal
  // destructor — the UI loop may not be running.
  if (relaunching_ || owned_ui_close) {
    // Normal relaunch/reset already stopped the CP. Repeat the idempotent
    // boundary here so an error path cannot release UI uploads/drawers before
    // native GPU retirement or the actual device-stop proof.
    if (graphics_system_ && graphics_system_->command_processor()) {
      graphics_system_->command_processor()->Shutdown();
    }
    on_before_shutdown();
  }

  // Note that we delete things in the reverse order they were initialized.

  // Dependents own independent backend drivers; stop before AudioSystem.
  audio_media_player_.reset();

  // Give the systems time to shutdown before we delete them.
  if (graphics_system_) {
    graphics_system_->Shutdown();
  }
  if (audio_system_) {
    audio_system_->Shutdown();
  }

  main_thread_ = nullptr;

  // Keep input_system_ alive across relaunch — it's bound to the persistent
  // window and SDL requires init/quit on the same thread.
  if (!relaunching_) {
    input_system_.reset();
  }
  graphics_system_.reset();
  audio_system_.reset();

  native_stop_phase_returned_kernel_ = nullptr;
  kernel_state_.reset();
  file_system_.reset();
  title_cache_metadata_device_.reset();
  if(title_cache_owner_ && title_cache_owner_->CloseNativeAfterIoDrained())title_cache_owner_.reset();
  title_cache_source_ids_={};title_cache_source_generations_={};
  mounted_system_generation_ = 0;
  patcher_.reset();
  plugin_loader_.reset();

  processor_.reset();
  export_resolver_.reset();
  memory_.reset();

  ExceptionHandler::Uninstall(Emulator::ExceptionCallbackThunk, this);

  title_id_ = std::nullopt;
  title_name_.clear();
  title_version_.clear();
  game_info_database_.reset();
  paused_ = false;
  boot_animation_requested_ = false;
  title_execution_state_.CompleteStop(closing_generation);

  XELOGI("Emulator::Shutdown: teardown complete");
  return !kernel_state_ && !graphics_system_ && !audio_system_ && !memory_;
}

uint32_t Emulator::main_thread_id() {
  return main_thread_ ? main_thread_->thread_id() : 0;
}

bool Emulator::BindProtectedStorageRoot(
    std::shared_ptr<const filesystem::HostStorageRoot> root) {
  if (kernel_state_ || protected_storage_root_ || !root ||
      !root->native_filesystem_authority() ||
      root->Observe().reserve_bytes < filesystem::kHostStorageReserve) {
    return false;
  }
  protected_storage_root_ = std::move(root);
  return true;
}

X_STATUS Emulator::Setup(
    ui::Window* display_window, ui::ImGuiDrawer* imgui_drawer,
    bool require_cpu_backend,
    std::function<std::unique_ptr<apu::AudioSystem>(cpu::Processor*)>
        audio_system_factory,
    std::function<std::unique_ptr<gpu::GraphicsSystem>()>
        graphics_system_factory,
    std::function<std::vector<std::unique_ptr<hid::InputDriver>>(ui::Window*)>
        input_driver_factory) {
  return SetupInternal(display_window, imgui_drawer, require_cpu_backend,
                       std::move(audio_system_factory),
                       std::move(graphics_system_factory),
                       std::move(input_driver_factory), nullptr);
}

X_STATUS Emulator::SetupInternal(
    ui::Window* display_window, ui::ImGuiDrawer* imgui_drawer,
    bool require_cpu_backend,
    std::function<std::unique_ptr<apu::AudioSystem>(cpu::Processor*)>
        audio_system_factory,
    std::function<std::unique_ptr<gpu::GraphicsSystem>()>
        graphics_system_factory,
    std::function<std::vector<std::unique_ptr<hid::InputDriver>>(ui::Window*)>
        input_driver_factory,
    const kernel::xam::ProfileRelaunchRoster* relaunch_roster) {
  std::lock_guard<std::recursive_mutex> runtime_boundary(launch_mutex_);
  if (host_runtime_captures_ || HostContentImportPending()) {
    return X_STATUS_UNSUCCESSFUL;
  }
  if(title_cache_owner_){
    if(!title_cache_owner_->CloseNativeAfterIoDrained())return X_STATUS_UNSUCCESSFUL;
    title_cache_owner_.reset();title_cache_metadata_device_.reset();
    title_cache_source_ids_={};title_cache_source_generations_={};
  }
  if (setup_purpose_ == SetupPurpose::kGraphicsReplay &&
      (require_cpu_backend || !storage_root_.empty() || !content_root_.empty() ||
       !cache_root_.empty())) {
    XELOGE("Graphics replay requires no guest execution or persistent roots");
    return X_STATUS_INVALID_PARAMETER;
  }
  if (!cvars::host_storage_protected_root.empty() && !protected_storage_root_) {
    std::error_code policy_error;
    auto owner = filesystem::HostStorageRoot::Open(
        cvars::host_storage_protected_root, true, policy_error,
        filesystem::kHostStorageReserve);
    if (!owner || policy_error || !BindProtectedStorageRoot(std::move(owner))) {
      XELOGE("Explicit protected filesystem authority unavailable: {}", policy_error.message());
      return X_STATUS_UNSUCCESSFUL;
    }
  }
  if (protected_storage_root_) {
    const auto policy = protected_storage_root_->Observe();
    if (!policy.available || policy.available_bytes < policy.reserve_bytes) {
      XELOGE("Explicit protected filesystem reserve is unavailable");
      return X_STATUS_DISK_FULL;
    }
  }
  // Store parameters for reuse across Shutdown/Setup cycles.
  // Only overwrite if non-null so re-calls after Shutdown keep prior values.
  if (display_window) {
    display_window_ = display_window;
  }
  if (imgui_drawer) {
    imgui_drawer_ = imgui_drawer;
  }
  require_cpu_backend_ = require_cpu_backend;
  if (audio_system_factory) {
    audio_system_factory_ = audio_system_factory;
  }
  if (graphics_system_factory) {
    graphics_system_factory_ = graphics_system_factory;
  }
  if (input_driver_factory) {
    input_driver_factory_ = input_driver_factory;
  }

  // Initialize clock.
  // 360 uses a 50MHz clock.
  Clock::set_guest_tick_frequency(50000000);
  // We could reset this with save state data/constant value to help replays.
  Clock::SetGuestSystemTime(Clock::QueryHostSystemTime());
  // This can be adjusted dynamically, as well.
  Clock::set_guest_time_scalar(cvars::time_scalar);

  // Before we can set thread affinity we must enable the process to use all
  // logical processors.
  xe::threading::EnableAffinityConfiguration();

  XELOGI("{}: Initializing Memory...", __func__);
  // Create memory system first, as it is required for other systems.
  memory_ = std::make_unique<Memory>();
  if (!memory_->Initialize()) {
    XELOGE("{}: Cannot initalize memory!", __func__);
    return X_STATUS_UNSUCCESSFUL;
  }

  XELOGI("{}: Initializing Exports...", __func__);
  // Shared export resolver used to attach and query for HLE exports.
  export_resolver_ = std::make_unique<xe::cpu::ExportResolver>();

  std::unique_ptr<xe::cpu::backend::Backend> backend;
#if XE_ARCH_AMD64
  if (cvars::cpu == "x64") {
    backend.reset(new xe::cpu::backend::x64::X64Backend());
  }
#elif XE_ARCH_ARM64
  if (cvars::cpu == "a64") {
    backend.reset(new xe::cpu::backend::a64::A64Backend());
  }
#endif  // XE_ARCH
  if (cvars::cpu == "any") {
    if (!backend) {
#if XE_ARCH_AMD64
      backend.reset(new xe::cpu::backend::x64::X64Backend());
#elif XE_ARCH_ARM64
      backend.reset(new xe::cpu::backend::a64::A64Backend());
#endif  // XE_ARCH
    }
  }
  if (!backend && !require_cpu_backend_) {
    backend.reset(new xe::cpu::backend::NullBackend());
  }

  XELOGI("{}: Initializing Processor...", __func__);
  // Initialize the CPU.
  processor_ = std::make_unique<xe::cpu::Processor>(memory_.get(),
                                                    export_resolver_.get());
  if (!processor_->Setup(std::move(backend))) {
    XELOGE("{}: Cannot initalize processor!", __func__);
    return X_STATUS_UNSUCCESSFUL;
  }

  // Input system persists across relaunch — SDL requires init/quit on the
  // same thread, so drivers are attached here on the emulator thread.
  if (!input_system_) {
    XELOGI("{}: Initializing HID...", __func__);
    input_system_ = std::make_unique<xe::hid::InputSystem>(display_window_);
    if (!input_system_) {
      XELOGE("{}: Cannot initalize input_system!", __func__);
      return X_STATUS_NOT_IMPLEMENTED;
    }
    if (input_driver_factory_) {
      auto input_drivers = input_driver_factory_(display_window_);
      for (size_t i = 0; i < input_drivers.size(); ++i) {
        input_system_->AddDriver(std::move(input_drivers[i]));
      }
    }
    if (const X_STATUS result = input_system_->Setup(); result) {
      return result;
    }
  }

  // Add inputSystem to UI (if imgui is enabled)
  if (imgui_drawer_) {
    imgui_drawer_->LoadInputSystem(input_system_.get());
  }

  // Establish the console owner before XAM construction or ANY guest host
  // source/mount admission. The Emulator owns it across ordinary title resets.
  if (setup_purpose_ == SetupPurpose::kGuestExecution &&
      !console_data_owner_) {
    std::error_code console_error;
    auto parent = filesystem::HostStorageRoot::Open(storage_root_, false,
                                                   console_error);
    console_data_owner_ =
        kernel::ConsoleDataOwner::Open(std::move(parent), console_error);
  }
  if (console_data_owner_ && console_data_owner_->error()) {
    XELOGE("Console settings unavailable: {} ({}). Existing bytes preserved.",
           console_data_owner_->error().message(),
           console_data_owner_->error().value());
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
    // A corrupt store with proven protection can report errors through XConfig.
    // An unprotected or unknown directory is a prerequisite failure; never
    // proceed into guest mounts that could expose the preserved console data.
    if (!console_data_owner_->private_root()) {
      return X_STATUS_UNSUCCESSFUL;
    }
#endif
  }

  if (console_data_owner_ && console_data_owner_->signing_error()) {
    XELOGE("Console signing identity unavailable: {} ({}). Existing identity preserved.",
        console_data_owner_->signing_error().message(), console_data_owner_->signing_error().value());
  }

  // Recovery is a separate authority, never a console-settings payload or a
  // profile alias. Establish its protection before ANY guest mount; an error
  // after protection must retain that owner rather than expose its files.
  if (setup_purpose_ == SetupPurpose::kGuestExecution &&
      !snapshot_recovery_owner_) {
    std::error_code recovery_parent_error;
    auto parent = filesystem::HostStorageRoot::Open(storage_root_, false,
                                                   recovery_parent_error);
    if (!parent || recovery_parent_error) {
      XELOGE("Snapshot recovery parent unavailable: {} ({}). Existing bytes "
             "preserved.", recovery_parent_error.message(),
             recovery_parent_error.value());
      return X_STATUS_UNSUCCESSFUL;
    }
    snapshot_recovery_owner_ = filesystem::SnapshotRecoveryOwner::Open(
        std::move(parent));
  }
  if (snapshot_recovery_owner_ && snapshot_recovery_owner_->error()) {
    XELOGE("Snapshot recovery unavailable: {} ({}). Existing bytes preserved.",
           snapshot_recovery_owner_->error().message(),
           snapshot_recovery_owner_->error().value());
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
    if (!snapshot_recovery_owner_->root()) {
      return X_STATUS_UNSUCCESSFUL;
    }
#endif
  }

  // Resolve one owned read namespace after private storage protection and
  // before XAM can enumerate installed content. Never create a missing image.
  if (setup_purpose_ == SetupPurpose::kGuestExecution) {
#if XE_PLATFORM_WIN32
    // Preserve the legacy Windows local path. Owned Subroot is POSIX-only.
    if (!cvars::system_readonly_source_root.empty()) {
      return X_STATUS_NOT_SUPPORTED;
    }
#else
    std::error_code source_error;
    if (!installed_system_source_) {
      installed_system_source_ = vfs::InstalledSystemSource::Create(
          system_files_path(), xe::to_path(cvars::system_readonly_source_root),
          source_error);
    }
    if (!installed_system_source_ ||
        !installed_system_source_->MatchesSelection(
            xe::to_path(cvars::system_readonly_source_root))) {
      XELOGE("Installed-system read source unavailable: {}",
             source_error.message());
      return X_STATUS_INVALID_PARAMETER;
    }
#endif
  } else if (!cvars::system_readonly_source_root.empty()) {
    return X_STATUS_INVALID_PARAMETER;
  }

  XELOGI("{}: Initializing VFS...", __func__);
  // Bring up the virtual filesystem used by the kernel.
  file_system_ = std::make_unique<xe::vfs::VirtualFileSystem>();

  patcher_ = std::make_unique<xe::patcher::Patcher>(storage_root_ / "patches");

  XELOGI("{}: Initializing Kernel...", __func__);
  // Shared kernel state.
  kernel_state_ = std::make_unique<xe::kernel::KernelState>(
      this, console_data_owner_ ? console_data_owner_->settings() : nullptr,
      console_data_owner_
          ? console_data_owner_->error()
          : std::make_error_code(std::errc::operation_not_supported),
      snapshot_recovery_owner_,
      console_data_owner_ ? console_data_owner_->signing_identity() : nullptr);
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  if (setup_purpose_ == SetupPurpose::kGuestExecution &&
      !kernel_state_->content_manager()->managed_sources_ready()) {
    // An unreadable/partial private binding may lack protection. Do not admit
    // an ordinary title/filesystem fallback after required device bootstrap
    // failed; retain the actual error owners until subsystem teardown.
    XELOGE("Required managed storage authority unavailable before guest admission");
    return X_STATUS_UNSUCCESSFUL;
  }
#endif
  kernel_state_->xam_state()->profile_manager()->InitializeProfiles(
      relaunch_roster, cvars::native_system_ui);
  if (installed_system_source_) {
    const auto image = installed_system_source_->snapshot();
    const auto catalog =
        kernel_state_->content_manager()->sources().Source("installed-system");
    if (!image || !image->valid() || !catalog ||
        catalog->generation != image->generation()) {
      XELOGE("Installed-system catalog authority unavailable at kernel setup");
      return X_STATUS_UNSUCCESSFUL;
    }
  }
#define LOAD_KERNEL_MODULE(t) \
  static_cast<void>(kernel_state_->LoadKernelModule<kernel::t>())
  // HLE kernel modules.
  LOAD_KERNEL_MODULE(xboxkrnl::XboxkrnlModule);
  LOAD_KERNEL_MODULE(xam::XamModule);

  // 415608C3 anti-cheat checks if XDBM is loaded.
  if (cvars::console_type >= 0) {
    LOAD_KERNEL_MODULE(xbdm::XbdmModule);
  }
#undef LOAD_KERNEL_MODULE
  plugin_loader_ = std::make_unique<xe::patcher::PluginLoader>(
      kernel_state_.get(), storage_root() / "plugins");

  ExceptionHandler::Install(Emulator::ExceptionCallbackThunk, this);

  return X_STATUS_SUCCESS;
}

X_STATUS Emulator::SetupSubsystems() {
  X_STATUS result = X_STATUS_SUCCESS;

  if (audio_system_factory_ && !audio_system_) {
    XELOGI("{}: Initializing Audio...", __func__);
    audio_system_ = audio_system_factory_(processor_.get());
    if (!audio_system_) {
      XELOGE("{}: Cannot initalize audio_system!", __func__);
      return X_STATUS_NOT_IMPLEMENTED;
    }
  }

  if (graphics_system_factory_ && !graphics_system_) {
    XELOGI("{}: Initializing Graphics...", __func__);
    graphics_system_ = graphics_system_factory_();
    if (!graphics_system_) {
      XELOGE("{}: Cannot initalize graphics_system!", __func__);
      return X_STATUS_NOT_IMPLEMENTED;
    }
    graphics_system_->on_shader_compilation.AddListener(
        [this](bool compiling) { on_shader_compilation(compiling); });
  }

  if (graphics_system_) {
    XELOGI("{}: Starting graphics_system...", __func__);
    // Presentation is requested even without a display window - the windowless
    // presenter is what offscreen hosts like the trace dump capture guest
    // output through.
    result = graphics_system_->Setup(
        processor_.get(), kernel_state_.get(),
        display_window_ ? &display_window_->app_context() : nullptr, true);
    if (result) {
      XELOGE("{}: Failed to setup graphics_system!", __func__);
      return result;
    }
  }

  if (audio_system_) {
    XELOGI("{}: Starting audio_system...", __func__);
    result = audio_system_->Setup(kernel_state_.get());
    if (result) {
      XELOGE("{}: Failed to setup audio_system!", __func__);
      return result;
    }
    audio_media_player_ = std::make_unique<apu::AudioMediaPlayer>(
        audio_system_.get(), kernel_state_.get());
    audio_media_player_->Setup();
  }

  active_gpu_backend_ = cvars::gpu;
  active_apu_backend_ = cvars::apu;
  return result;
}

void Emulator::ShutdownSubsystems() {
  // Dependents first: media player holds audio_system_, presenter holds the
  // graphics_system_ provider.
  audio_media_player_.reset();
  if (audio_system_) {
    audio_system_->Shutdown();
    audio_system_.reset();
  }
  if (graphics_system_) {
    graphics_system_->Shutdown();
    graphics_system_.reset();
  }
}

X_STATUS Emulator::TerminateTitle() {
  if (!is_title_open()) {
    return X_STATUS_UNSUCCESSFUL;
  }

  kernel_state_->TerminateTitle();
  title_id_ = std::nullopt;
  title_name_ = "";
  title_version_ = "";
  on_terminate();
  return X_STATUS_SUCCESS;
}

const std::unique_ptr<vfs::Device> Emulator::CreateVfsDevice(
    const std::filesystem::path& path, const std::string_view mount_path,
    std::shared_ptr<const filesystem::ConsoleStorageVolume> forced_volume) {
  std::unique_ptr<vfs::Device> device;
  auto volume=forced_volume ? forced_volume : filesystem::ConsoleStorageVolume::ExternalPackage();
  // Must check if the type has changed e.g. XamSwapDisc
  switch (GetFileSignature(path)) {
    case FileSignatureType::XEX0:
    case FileSignatureType::XEXQ:
    case FileSignatureType::XEXH:
    case FileSignatureType::XEX25:
    case FileSignatureType::XEX1:
    case FileSignatureType::XEX2:
    case FileSignatureType::ELF:
    case FileSignatureType::XBE: {
      // An unpacked package's executable says where it came from, wherever
      // the files now are.
      auto xex = vfs::ExtractXexMetadata(path);
      std::shared_ptr<filesystem::HostStorageRoot> source_directory;
      if (installed_system_source_) {
        const auto source = installed_system_source_->snapshot();
        if (source && source->Contains(path)) {
          std::error_code source_error;
          source_directory =
              source->DirectoryRoot(path.parent_path(), source_error);
          if (!forced_volume) { volume=filesystem::ConsoleStorageVolume::InstalledSystem(); }
          if (!source_directory || source_error) {
            return nullptr;
          }
        }
      }
      if (!source_directory && kernel_state_) {
        bool managed = false;
        std::error_code source_error;
        source_directory = kernel_state_->content_manager()->sources().CaptureSourceDirectory(
            path.parent_path(), !cvars::allow_game_relative_writes, managed, source_error,
            forced_volume ? nullptr : &volume);
        if (source_error || (managed && !source_directory)) { return nullptr; }
        if (!managed && !forced_volume) { volume=filesystem::ConsoleStorageVolume::ExternalPackage(); }
      }
      const bool read_only =
          (source_directory && source_directory->read_only()) || !cvars::allow_game_relative_writes;
      device = std::make_unique<vfs::HostPathDevice>(
          mount_path, path.parent_path(), read_only, false,
          xex && xex->RunsFromPackageOnly() ? "STFS" : "GDFX",
          std::move(source_directory));
    } break;
    case FileSignatureType::LIVE:
    case FileSignatureType::CON:
    case FileSignatureType::PIRS: {
      if (!forced_volume && kernel_state_) {
        bool managed=false; std::error_code source_error;
        auto parent=kernel_state_->content_manager()->sources().CaptureSourceDirectory(
            path.parent_path(),true,managed,source_error,&volume);
        if (source_error || (managed && !parent)) { return nullptr; }
        if (!managed) { volume=filesystem::ConsoleStorageVolume::ExternalPackage(); }
      }
      device = vfs::XContentContainerDevice::CreateContentDevice(mount_path, path);
    } break;
    case FileSignatureType::XISO: {
      if (!forced_volume) { volume=filesystem::ConsoleStorageVolume::OpticalMedia(); }
      device = std::make_unique<vfs::DiscImageDevice>(mount_path, path);
    } break;
    case FileSignatureType::ZAR: {
      if (!forced_volume) { volume=filesystem::ConsoleStorageVolume::OpticalMedia(); }
      device = std::make_unique<vfs::DiscZarchiveDevice>(mount_path, path);
    } break;
    case FileSignatureType::EXE:
    case FileSignatureType::Unknown:
    default:
      return nullptr;
      break;
  }

  // The launched title's own storage, and the only mount given request timing,
  // since nothing streams content through the save, profile or cache mounts.
  if (device) {
    if (!device->SetStorageVolume(std::move(volume))) { return nullptr; }
    device->drive_timing().Configure();
  }
  return device;
}

uint64_t Emulator::GetPersistentEmulatorFlags() {
#if XE_PLATFORM_WIN32 == 1
  uint64_t value = 0;
  DWORD value_size = sizeof(value);
  HKEY xenia_hkey = nullptr;
  LSTATUS lstat =
      RegOpenKeyA(HKEY_CURRENT_USER, "SOFTWARE\\Xenia", &xenia_hkey);
  if (!xenia_hkey) {
    // let the Set function create the key and initialize it to 0
    SetPersistentEmulatorFlags(0ULL);
    return 0ULL;
  }

  lstat = RegQueryValueExA(xenia_hkey, "XEFLAGS", 0, NULL,
                           reinterpret_cast<LPBYTE>(&value), &value_size);
  RegCloseKey(xenia_hkey);
  if (lstat) {
    return 0ULL;
  }
  return value;
#else
  return EmulatorFlagDisclaimerAcknowledged;
#endif
}
void Emulator::SetPersistentEmulatorFlags(uint64_t new_flags) {
#if XE_PLATFORM_WIN32 == 1
  uint64_t value = new_flags;
  DWORD value_size = sizeof(value);
  HKEY xenia_hkey = nullptr;
  LSTATUS lstat =
      RegOpenKeyA(HKEY_CURRENT_USER, "SOFTWARE\\Xenia", &xenia_hkey);
  if (!xenia_hkey) {
    lstat = RegCreateKeyA(HKEY_CURRENT_USER, "SOFTWARE\\Xenia", &xenia_hkey);
  }

  lstat = RegSetValueExA(xenia_hkey, "XEFLAGS", 0, REG_QWORD,
                         reinterpret_cast<const BYTE*>(&value), 8);
  RegFlushKey(xenia_hkey);
  RegCloseKey(xenia_hkey);
#endif
}

X_STATUS Emulator::MountPath(const std::filesystem::path& path,
                             const std::string_view mount_path) {
  auto device = CreateVfsDevice(path, mount_path);
  return MountDevice(std::move(device), mount_path);
}

X_STATUS Emulator::MountDevice(std::unique_ptr<vfs::Device> device,
                               const std::string_view mount_path) {
  if (!device || !device->Initialize()) {
    XELOGE(
        "Unable to mount the selected file, it is an unsupported format or "
        "corrupted.");
    return X_STATUS_NO_SUCH_FILE;
  }
  if (!file_system_->RegisterDevice(std::move(device))) {
    XELOGE("Unable to register the input file to {}.", mount_path);
    return X_STATUS_NO_SUCH_FILE;
  }

  file_system_->UnregisterSymbolicLink(kDefaultPartitionSymbolicLink);
  file_system_->UnregisterSymbolicLink(kDefaultGameSymbolicLink);
  file_system_->UnregisterSymbolicLink("plugins:");

  // Create symlinks to the device.
  file_system_->RegisterSymbolicLink(kDefaultGameSymbolicLink, mount_path);
  file_system_->RegisterSymbolicLink(kDefaultPartitionSymbolicLink, mount_path);
  kernel_state_->title_mount_path_ = mount_path;

  return X_STATUS_SUCCESS;
}

Emulator::FileSignatureType Emulator::GetFileSignature(
    const std::filesystem::path& path) {
  FILE* file = xe::filesystem::OpenFile(path, "rb");

  if (!file) {
    return FileSignatureType::Unknown;
  }

  const uint64_t file_size = std::filesystem::file_size(path);
  constexpr int64_t header_size = 4;

  if (file_size < header_size) {
    return FileSignatureType::Unknown;
  }

  char file_magic[header_size];
  fread(file_magic, sizeof(file_magic), 1, file);

  fourcc_t magic_value =
      make_fourcc(file_magic[0], file_magic[1], file_magic[2], file_magic[3]);

  fclose(file);

  switch (magic_value) {
    case xe::cpu::kXEX0Signature:
      return FileSignatureType::XEX0;
    case xe::cpu::kXEXQSignature:
      return FileSignatureType::XEXQ;
    case xe::cpu::kXEXHSignature:
      return FileSignatureType::XEXH;
    case xe::cpu::kXEX25Signature:
      return FileSignatureType::XEX25;
    case xe::cpu::kXEX1Signature:
      return FileSignatureType::XEX1;
    case xe::cpu::kXEX2Signature:
      return FileSignatureType::XEX2;
    case xe::vfs::kCONSignature:
      return FileSignatureType::CON;
    case xe::vfs::kLIVESignature:
      return FileSignatureType::LIVE;
    case xe::vfs::kPIRSSignature:
      return FileSignatureType::PIRS;
    case xe::vfs::kXSFSignature:
      return FileSignatureType::XISO;
    case xe::cpu::kXBESignature:
      return FileSignatureType::XBE;
    case xe::cpu::kElfSignature:
      return FileSignatureType::ELF;
    default:
      break;
  }

  magic_value = make_fourcc(file_magic[0], file_magic[1], 0, 0);

  if (xe::kernel::kEXESignature == magic_value) {
    return FileSignatureType::EXE;
  }

  file = xe::filesystem::OpenFile(path, "rb");
  xe::filesystem::Seek(file, -header_size, SEEK_END);
  fread(file_magic, 1, header_size, file);
  fclose(file);

  magic_value =
      make_fourcc(file_magic[0], file_magic[1], file_magic[2], file_magic[3]);

  if (xe::vfs::kZarMagic == magic_value) {
    return FileSignatureType::ZAR;
  }

  // Check if XISO
  std::unique_ptr<vfs::Device> device =
      std::make_unique<vfs::DiscImageDevice>("", path);

  XELOGI("Checking for XISO");

  if (device->Initialize()) {
    return FileSignatureType::XISO;
  }

  XELOGE("{}: {} ({:08X})", __func__,
         xe::strip_pii(xe::path_to_utf8(path.extension())), magic_value);
  return FileSignatureType::Unknown;
}

// Whether a disc image holds an original Xbox game rather than an Xbox 360
// one, from the executables in its root.
static bool IsXboxOriginalDisc(const std::filesystem::path& path) {
  auto mmap = xe::MappedMemory::Open(path, xe::MappedMemory::Mode::kRead);
  return mmap &&
         vfs::FindXboxOriginalXbe(mmap->data(), mmap->size()).has_value();
}

X_STATUS Emulator::LaunchPath(const std::filesystem::path& path,
                              std::string_view package_path) {
  if (setup_purpose_ != SetupPurpose::kGuestExecution) {
    return X_STATUS_INVALID_PARAMETER;
  }
  // A relaunch must not tear down what this mounts into and loads from.
  std::lock_guard<std::recursive_mutex> launch_lock(launch_mutex_);
  if (host_runtime_captures_) { return X_STATUS_UNSUCCESSFUL; }
  auto launch_reservation = system_operations_.TryLaunch();
  if (!launch_reservation) {
    XELOGW("Title launch refused during system installation");
    return X_STATUS_UNSUCCESSFUL;
  }
  if (!RefreshInstalledSystemSource()) {
    XELOGE("Installed-system source refresh refused before title mount");
    return X_STATUS_UNSUCCESSFUL;
  }
  // Remember for relaunch fallback
  if (!path.empty()) {
    last_launch_path_ = path;
    last_launch_package_ = package_path;
  }
  if (!KeepsXboxGame(path)) {
    EjectXboxGame();
  }
  // A file an earlier launch missed says nothing about this one.
  missing_xefu_file_.clear();
  // The drive starts empty.
  {
    std::lock_guard<std::mutex> lock(inserted_disc_mutex_);
    inserted_disc_.reset();
  }

  if (!package_path.empty()) {
    return LaunchDiscPackage(path, package_path);
  }

  X_STATUS mount_result = X_STATUS_SUCCESS;

  switch (GetFileSignature(path)) {
    case FileSignatureType::XEX0:
    case FileSignatureType::XEXQ:
    case FileSignatureType::XEXH:
    case FileSignatureType::XEX25:
    case FileSignatureType::XEX1:
    case FileSignatureType::XEX2:
    case FileSignatureType::ELF: {
      mount_result = MountPath(path, "\\Device\\Package_0");
      return mount_result ? mount_result : LaunchXexFile(path);
    } break;
    case FileSignatureType::LIVE:
    case FileSignatureType::CON:
    case FileSignatureType::PIRS: {
      auto header = vfs::XContentContainerDevice::ReadContainerHeader(path);
      if (header && header->content_metadata.content_type.get() ==
                        XContentType::kXboxTitle) {
        return LaunchXboxOriginal(path, "default.xbe");
      }
      mount_result = MountPath(path, "\\Device\\Package_0");
      return mount_result ? mount_result : LaunchStfsContainer(path);
    } break;
    case FileSignatureType::XISO: {
      if (IsXboxOriginalDisc(path)) {
        return LaunchXboxOriginal(path, "default.xbe");
      }
      mount_result = MountPath(path, "\\Device\\Cdrom0");
      return mount_result ? mount_result : LaunchDiscImage(path);
    } break;
    case FileSignatureType::XBE: {
      return LaunchXboxOriginal(path, xe::path_to_utf8(path.filename()));
    } break;
    case FileSignatureType::ZAR: {
      mount_result = MountPath(path, "\\Device\\Cdrom0");
      return mount_result ? mount_result : LaunchDiscArchive(path);
    } break;
    case FileSignatureType::EXE:
    case FileSignatureType::Unknown:
    default:
      return X_STATUS_NOT_SUPPORTED;
      break;
  }
}

void Emulator::SetDeploymentType(XDeploymentType detected_type,
                                 std::string_view media_override) {
  XDeploymentType type = detected_type;
  if (media_override == "hdd") {
    // kDownload is already an HDD device, and says more about the title.
    if (detected_type != XDeploymentType::kDownload) {
      type = XDeploymentType::kInstalledToHDD;
    }
  } else if (media_override == "odd") {
    type = XDeploymentType::kOpticalDisc;
  } else if (media_override != "auto") {
    XELOGW("Unknown media_type '{}', using auto", media_override);
  }

  if (type != detected_type) {
    XELOGI("Deployment type overridden to {}", media_override);
  }
  kernel_state_->deployment_type_ = type;
}

std::optional<uint32_t> Emulator::TitleContentLicenseMask(
    const kernel::KernelState* owner, uint64_t generation) const {
  if (!owner || title_execution_owner_.load(std::memory_order_acquire) != owner) {
    return {};
  }
  return title_execution_state_.ContentLicenseMask(generation);
}

bool Emulator::UpdateTitleContentLicenseConfiguration(
    const kernel::KernelState* owner, uint64_t generation, uint32_t mask) {
  return owner && title_execution_owner_.load(std::memory_order_acquire) == owner &&
         title_execution_state_.UpdateContentLicenseConfiguration(generation, mask);
}

X_STATUS Emulator::LaunchXexFile(const std::filesystem::path& path) {
  if (setup_purpose_ != SetupPurpose::kGuestExecution) {
    return X_STATUS_INVALID_PARAMETER;
  }
  // We create a virtual filesystem pointing to its directory and symlink
  // that to the game filesystem.
  // e.g., /my/files/foo.xex will get a local fs at:
  // \\Device\\Package_0
  // and then get that symlinked to game:\, so
  // -> game:\foo.xex
  // Get just the filename (foo.xex).
  auto file_name = path.filename();

  // Launch the game.
  auto fs_path = fmt::format("{}\\", kDefaultGameSymbolicLink) +
                 xe::path_to_utf8(file_name);
  // A title-local xam supplies fallback Flash outside either installed-native
  // mode. Both owned native modes require the registered read-only Flash.
  std::string package_root;
  if (!cvars::native_system_ui &&
      !cvars::native_system_first_record_probe &&
      file_system_->FindSymbolicLink(kDefaultGameSymbolicLink, package_root) &&
      (file_system_->ResolvePath(
           fmt::format("{}\\xam.xex", kDefaultGameSymbolicLink)) ||
       file_system_->ResolvePath(
           fmt::format("{}\\$flash_xam.xex", kDefaultGameSymbolicLink)))) {
    file_system_->RegisterSymbolicLink("\\SystemRoot", package_root);
  }
  return CompleteLaunch(path, fs_path, XDeploymentType::kInstalledToHDD);
}

static bool CanRetryDefaultLaunchModule() {
  return !cvars::launch_module.empty() &&
         !std::string_view(cvars::launch_module).starts_with(kCatalogLaunchModuleRoot);
}

X_STATUS Emulator::LaunchDiscImage(const std::filesystem::path& path) {
  if (setup_purpose_ != SetupPurpose::kGuestExecution) {
    return X_STATUS_INVALID_PARAMETER;
  }
  const auto original_mount = kernel_state_->title_mount_path_;
  std::string module_path = FindLaunchModule();
  const auto result =
      CompleteLaunch(path, module_path, XDeploymentType::kOpticalDisc);

  if (result == X_STATUS_NOT_FOUND && CanRetryDefaultLaunchModule()) {
    return LaunchDefaultModule(path, XDeploymentType::kOpticalDisc, original_mount);
  }
  return result;
}

std::filesystem::path Emulator::xefu_path() const {
  return cvars::xefu_path.empty() ? storage_root_ / "xefu" : cvars::xefu_path;
}

void Emulator::InsertXboxGame(const std::filesystem::path& path) {
  xbox_disc_path_ = path;
  xbox_game_ = vfs::ExtractXbeMetadata(path);
}

// The drive's device.
constexpr std::string_view kDiscDrivePath = "\\Device\\Cdrom0";

std::optional<Emulator::InsertedDisc> Emulator::inserted_disc() const {
  std::lock_guard<std::mutex> lock(inserted_disc_mutex_);
  return inserted_disc_;
}

bool Emulator::UsesEmulatedDrive() const {
  if (!kernel::IsSystemTitle(kernel_state_->title_id())) {
    return false;
  }
  // A system title launched from a disc keeps that disc.
  const bool drive_empty = !file_system_->GetDevice(kDiscDrivePath);
  std::lock_guard<std::mutex> lock(inserted_disc_mutex_);
  return inserted_disc_ || drive_empty;
}

void Emulator::ChangeDisc() {
  // The tray is open already, waiting on the disc being picked.
  if (picking_disc_.exchange(true)) {
    return;
  }
  EjectDisc();
  // The title runs on while the app picks, so it sees the drive go empty
  // between the two discs.
  const uint64_t launch = relaunch_requests_.load();
  const auto close_tray = [this]() {
    kernel_state_->smc()->SetTrayState(X_DVD_TRAY_STATE::CLOSED);
    picking_disc_ = false;
  };
  if (!disc_picker_ || !display_window_ ||
      !display_window_->app_context().CallInUIThread(
          [this, close_tray, launch]() {
            const std::filesystem::path path = disc_picker_();
            // The pick is dropped for a title launched meanwhile. A launch
            // under way holds the lock while it waits on this thread.
            std::unique_lock<std::recursive_mutex> lock(launch_mutex_,
                                                        std::try_to_lock);
            if (!lock.owns_lock() || relaunch_requests_.load() != launch) {
              picking_disc_ = false;
              return;
            }
            if (!path.empty()) {
              InsertDisc(path);
            }
            close_tray();
          })) {
    close_tray();
  }
}

void Emulator::EjectDisc() {
  {
    std::lock_guard<std::mutex> lock(inserted_disc_mutex_);
    inserted_disc_.reset();
  }
  auto device = file_system_->AcquireDevice(kDiscDrivePath);
  if (!device) { return; }
  if (kernel_state_) {
    const auto status = kernel_state_->RetireMountedDeviceTree(device);
    if (XFAILED(status)) { XELOGW("Disc retirement did not complete: {:08X}", status); }
  } else {
    // Pre-Kernel setup has no guest/native/HLE owner to drain.
    file_system_->UnregisterDevice(kDiscDrivePath, device.get());
  }
}

bool Emulator::InsertDisc(const std::filesystem::path& path) {
  auto device = CreateVfsDevice(path, kDiscDrivePath,
      filesystem::ConsoleStorageVolume::OpticalMedia());
  if (!device || !device->Initialize()) {
    XELOGE("Unable to put {} in the drive, it is an unsupported format",
           xe::strip_pii(xe::path_to_utf8(path)));
    return false;
  }
  InsertedDisc disc{path};
  std::optional<vfs::XbeMetadata> xbe;
  switch (GetFileSignature(path)) {
    case FileSignatureType::XISO:
      if (auto xex = vfs::ExtractIsoMetadata(path)) {
        disc.title_id = xex->title_id;
      } else {
        xbe = vfs::ExtractXbeMetadata(path);
      }
      break;
    case FileSignatureType::ZAR:
      if (auto xex = vfs::ExtractZarMetadata(path)) {
        disc.title_id = xex->title_id;
      }
      break;
    case FileSignatureType::LIVE:
    case FileSignatureType::CON:
    case FileSignatureType::PIRS:
      if (auto stfs = vfs::ExtractStfsMetadata(path)) {
        disc.title_id = stfs->title_id;
        // An original Xbox package names the game its executable is.
        if (stfs->content_type == uint32_t(XContentType::kXboxTitle)) {
          xbe = vfs::ExtractXbeMetadata(path);
        }
      }
      break;
    case FileSignatureType::XBE:
      xbe = vfs::ExtractXbeMetadata(path);
      break;
    default:
      if (auto xex = vfs::ExtractXexMetadata(path)) {
        disc.title_id = xex->title_id;
      }
      break;
  }
  if (xbe) {
    disc.title_id = xbe->title_id;
    disc.xbox_original = true;
  }
  file_system_->RegisterDevice(std::move(device));
  XELOGI("Put {:08X} in the drive", disc.title_id);
  std::lock_guard<std::mutex> lock(inserted_disc_mutex_);
  inserted_disc_ = std::move(disc);
  return true;
}

std::optional<vfs::XbeMetadata> Emulator::running_xbe() const {
  std::lock_guard<std::mutex> lock(running_xbe_mutex_);
  return running_xbe_;
}

void Emulator::SetRunningXbe(vfs::XbeMetadata xbe) {
  {
    std::lock_guard<std::mutex> lock(running_xbe_mutex_);
    // A title opens its data folder more than once as it starts.
    if (running_xbe_ && running_xbe_->title_id == xbe.title_id &&
        running_xbe_->version == xbe.version) {
      return;
    }
    running_xbe_ = std::move(xbe);
  }
  on_title_name_change();
}

bool Emulator::KeepsXboxGame(const std::filesystem::path& path) const {
  // XeFu launches from its own folder.
  std::error_code error;
  return std::filesystem::equivalent(path.parent_path(), xefu_path(), error);
}

// Whether an executable is xbox.xex, which picks the XeFu build for a game.
// The builds share its title ID but not its bounding path, and older xbox.xex
// releases have no original PE name.
static bool IsXeFuDispatcher(const std::optional<vfs::XexMetadata>& xex) {
  return xex &&
         xe::utf8::equal_case(
             xex->bounding_path,
             "\\Device\\Harddisk0\\SystemPartition\\Compatibility\\xbox.xex");
}

X_STATUS Emulator::LaunchXboxOriginal(const std::filesystem::path& path,
                                      std::string_view xbe_name) {
  if (setup_purpose_ != SetupPurpose::kGuestExecution) {
    return X_STATUS_INVALID_PARAMETER;
  }
  // As on the console, xbox.xex picks the XeFu build for the game and launches
  // it with the game's path, unless a XeFu build is set to run every game.
  const std::filesystem::path launcher = xefu_path() / cvars::xefu_launcher;
  if (!std::filesystem::is_regular_file(launcher)) {
    XELOGE("Original Xbox games run through XeFu, which needs {} in {}",
           cvars::xefu_launcher, xe::strip_pii(xe::path_to_utf8(xefu_path())));
    // Somewhere for the user to copy XeFu to.
    std::error_code create_error;
    std::filesystem::create_directories(xefu_path(), create_error);
    ReportMissingXeFuFile(cvars::xefu_launcher);
    return X_STATUS_NOT_SUPPORTED;
  }
  // The dashboard starts xbox.xex with launch data that names the game, at the
  // offset XeFu reads it from too. Its first word is 0 from the dashboard and
  // 1 from xbox.xex starting XeFu.
  const uint32_t launched_by =
      IsXeFuDispatcher(vfs::ExtractXexMetadata(launcher)) ? 0 : 1;
  constexpr size_t kLaunchDataSize = 0x3FC;
  constexpr size_t kLaunchDataPathOffset = 0x1FC;
  const std::string xbe_path = "\\Device\\Cdrom0\\" + std::string(xbe_name);
  if (xbe_path.size() >= kLaunchDataSize - kLaunchDataPathOffset) {
    XELOGE("The original Xbox game's file name is too long: {}", xbe_name);
    return X_STATUS_INVALID_PARAMETER;
  }
  auto xam = kernel_state_->GetKernelModule<kernel::xam::XamModule>("xam.xex");
  if (!xam) {
    return X_STATUS_UNSUCCESSFUL;
  }
  auto& loader_data = xam->loader_data();
  loader_data.launch_data.assign(kLaunchDataSize, 0);
  xe::store_and_swap<uint32_t>(loader_data.launch_data.data(), launched_by);
  std::memcpy(loader_data.launch_data.data() + kLaunchDataPathOffset,
              xbe_path.data(), xbe_path.size());
  loader_data.launch_data_present = true;

  InsertXboxGame(path);
  X_STATUS result = MountPath(launcher, "\\Device\\Package_0");
  return result ? result : LaunchXexFile(launcher);
}

X_STATUS Emulator::LaunchDiscArchive(const std::filesystem::path& path) {
  if (setup_purpose_ != SetupPurpose::kGuestExecution) {
    return X_STATUS_INVALID_PARAMETER;
  }
  const auto original_mount = kernel_state_->title_mount_path_;
  std::string module_path = FindLaunchModule();
  XELOGI("LaunchDiscArchive: FindLaunchModule returned '{}'", module_path);
  const auto result =
      CompleteLaunch(path, module_path, XDeploymentType::kOpticalDisc);
  XELOGI("LaunchDiscArchive: CompleteLaunch returned {:08X}", result);

  if (result == X_STATUS_NOT_FOUND && CanRetryDefaultLaunchModule()) {
    return LaunchDefaultModule(path, XDeploymentType::kOpticalDisc, original_mount);
  }
  return result;
}

X_STATUS Emulator::LaunchStfsContainer(const std::filesystem::path& path) {
  if (setup_purpose_ != SetupPurpose::kGuestExecution) {
    return X_STATUS_INVALID_PARAMETER;
  }
  const auto mounted =
      file_system_->AcquirePathDevice(kernel_state_->title_mount_path_);
  const auto* container =
      dynamic_cast<const vfs::XContentContainerDevice*>(mounted.get());
  if (!container) {
    return X_STATUS_NO_SUCH_FILE;
  }
  const auto content_type = container->content_type();
  // A disc rip installed to the HDD still runs as a disc title.
  const bool is_disc_content =
      content_type == static_cast<uint32_t>(XContentType::kInstalledGame);
  const auto detected_type =
      is_disc_content ? XDeploymentType::kOpticalDisc : XDeploymentType::kDownload;
  XELOGI("LaunchStfsContainer: content type {:08X}, running as {}",
         content_type, is_disc_content ? "optical disc" : "download");
  std::string module_path = FindLaunchModule();
  const auto result = CompleteLaunch(path, module_path, detected_type, mounted);
  if (result == X_STATUS_NOT_FOUND && CanRetryDefaultLaunchModule()) {
    return LaunchDefaultModule(path, detected_type,
                               std::string(mounted->mount_path()), mounted);
  }
  return result;
}

X_STATUS Emulator::LaunchDiscPackage(const std::filesystem::path& path,
                                     std::string_view package_path) {
  if (setup_purpose_ != SetupPurpose::kGuestExecution) {
    return X_STATUS_INVALID_PARAMETER;
  }
  constexpr std::string_view kDiscMountPath = "\\Device\\Cdrom0";
  if (const X_STATUS result = MountPath(path, kDiscMountPath);
      XFAILED(result)) {
    return result;
  }

  const auto parent=file_system_->AcquirePathDevice(kDiscMountPath);
  vfs::Entry* entry = parent ? parent->ResolvePath(package_path) : nullptr;
  if (!entry) {
    XELOGE("Package {} is not on the disc.", package_path);
    return X_STATUS_NO_SUCH_FILE;
  }
  constexpr std::string_view kPackageMountPath = "\\Device\\Package_0";
  auto package = vfs::XContentContainerDevice::CreateContentDevice(
      kPackageMountPath, entry);
  if (package) {
    if (!package->SetStorageVolume(parent->storage_volume())) { return X_STATUS_INVALID_DEVICE_REQUEST; }
    package->drive_timing().Configure();
  }
  if (const X_STATUS result =
          MountDevice(std::move(package), kPackageMountPath);
      XFAILED(result)) {
    return result;
  }
  return LaunchStfsContainer(path);
}

X_STATUS Emulator::LaunchDefaultModule(const std::filesystem::path& path,
                                       XDeploymentType detected_type,
                                       const std::string& original_mount,
                                       const std::shared_ptr<vfs::Device>& package) {
  if (setup_purpose_ != SetupPurpose::kGuestExecution) {
    return X_STATUS_INVALID_PARAMETER;
  }
  const auto mounted = file_system_->AcquirePathDevice(original_mount);
  if (!mounted || mounted->mount_path() != original_mount ||
      (package && mounted != package)) {
    return X_STATUS_NO_SUCH_FILE;
  }
  // A missing named executable may already have remapped GAME: to its
  // subdirectory. Restore the original selected Device before default launch.
  kernel_state_->title_mount_path_ = original_mount;
  for (const auto link : {kDefaultPartitionSymbolicLink, kDefaultGameSymbolicLink}) {
    file_system_->UnregisterSymbolicLink(link);
    file_system_->RegisterSymbolicLink(link, original_mount);
  }
  cvars::launch_module = "";
  const auto module_path = fmt::format("{}\\default.xex", kDefaultGameSymbolicLink);
  return CompleteLaunch(path, module_path, detected_type, package);
}

// Title folders from before profiles, which content/<xuid> replaces. Dashboard
// and profile data stays where it is.
static std::vector<xe::filesystem::FileInfo> ListTitlesToMigrate(
    const std::filesystem::path& content_root) {
  auto titles = xe::filesystem::FilterByName(
      xe::filesystem::ListDirectories(content_root), std::regex("[A-F0-9]{8}"));
  std::erase_if(titles, [](const xe::filesystem::FileInfo& title) {
    const std::string name = xe::path_to_utf8(title.name);
    return name == "FFFE07D1" || name == "00000000";
  });
  return titles;
}

bool Emulator::HasDataToMigrate() const {
  return !ListTitlesToMigrate(content_root_).empty();
}

uint32_t Emulator::DataMigration(const uint64_t xuid) {
  uint32_t failure_count = 0;
  const std::string xuid_string = fmt::format("{:016X}", xuid);
  const std::string common_xuid_string = fmt::format("{:016X}", 0);
  const std::filesystem::path path_to_profile_data =
      content_root_ / xuid_string / "FFFE07D1" / "00010000" / xuid_string;
  // Savefiles must go to user specific directory
  // Everything else goes to common
  for (const auto& title : ListTitlesToMigrate(content_root_)) {
    const auto content_type_dirs = xe::filesystem::FilterByName(
        xe::filesystem::ListDirectories(title.path / title.name),
        std::regex("[A-F0-9]{8}"));

    for (const auto& content_type : content_type_dirs) {
      const std::string used_xuid =
          xe::path_to_utf8(content_type.name) == "00000001"
              ? xuid_string
              : common_xuid_string;

      const auto previous_path = content_root_ / title.name / content_type.name;
      const auto path = content_root_ / used_xuid / title.name;

      std::error_code ec;
      std::filesystem::create_directories(path, ec);
      if (!ec) {
        std::filesystem::rename(previous_path, path / content_type.name, ec);
      }

      if (ec) {
        failure_count++;
        XELOGW("{}: Moving from: {} to: {} failed! Error message: {} ({:08X})",
               __func__, xe::strip_pii(xe::path_to_utf8(previous_path)),
               xe::strip_pii(xe::path_to_utf8(path / content_type.name)),
               ec.message(), ec.value());
      }
    }
    // Other directories:
    // Headers - Just copy everything to both common and xuid locations
    // profile - ?
    std::error_code exists_error;
    const auto headers_path = title.path / title.name / "Headers";
    if (std::filesystem::exists(headers_path, exists_error)) {
      // Copies the headers to |path|, counting a failure if it can't.
      auto copy_headers = [&,
                           func = __func__](const std::filesystem::path& path) {
        std::error_code ec;
        std::filesystem::create_directories(path, ec);
        if (!ec) {
          std::filesystem::copy(
              headers_path, path,
              std::filesystem::copy_options::recursive |
                  std::filesystem::copy_options::skip_existing,
              ec);
        }
        if (ec) {
          failure_count++;
          XELOGW(
              "{}: Copying from: {} to: {} failed! Error message: {} ({:08X})",
              func, xe::strip_pii(xe::path_to_utf8(headers_path)),
              xe::strip_pii(xe::path_to_utf8(path)), ec.message(), ec.value());
          return false;
        }
        return true;
      };

      // Copy to specific user
      bool copied =
          copy_headers(content_root_ / xuid_string / title.name / "Headers");

      const auto header_types = xe::filesystem::ListDirectories(headers_path);

      // Copy to common, skip cases where only savefile header is available
      if (!(header_types.size() == 1 &&
            header_types.at(0).name == "00000001")) {
        if (!copy_headers(content_root_ / common_xuid_string / title.name /
                          "Headers")) {
          copied = false;
        }
      }

      // The originals go only once every copy of them exists.
      if (copied) {
        std::error_code ec;
        std::filesystem::remove_all(headers_path, ec);
      }
    }

    if (std::filesystem::exists(title.path / title.name / "profile",
                                exists_error)) {
      // Find directory with previous username. There should be only one!
      const auto old_profile_data =
          xe::filesystem::ListDirectories(title.path / title.name / "profile");

      xe::filesystem::FileInfo entry_to_copy = xe::filesystem::FileInfo();
      if (old_profile_data.size() != 1) {
        for (const auto& entry : old_profile_data) {
          if (entry.name == "User") {
            entry_to_copy = entry;
          }
        }
      } else {
        entry_to_copy = old_profile_data.front();
      }

      const auto path_from =
          title.path / title.name / "profile" / entry_to_copy.name;
      std::error_code ec;
      // Move files from inside to outside for convenience
      std::filesystem::rename(path_from, path_to_profile_data / title.name, ec);
      if (ec) {
        failure_count++;
        XELOGW(
            "{}: Moving from: {} to: {} failed! Error message: {} ({:08X})",
            __func__, xe::strip_pii(xe::path_to_utf8(path_from)),
            xe::strip_pii(xe::path_to_utf8(path_to_profile_data / title.name)),
            ec.message(), ec.value());
      } else {
        std::error_code ec;
        std::filesystem::remove_all(title.path / title.name / "profile", ec);
      }
    }

    const auto remaining_file_list =
        xe::filesystem::ListDirectories(title.path / title.name);

    if (remaining_file_list.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(title.path / title.name, ec);
    }
  }

  return failure_count;
}

X_STATUS Emulator::ProcessContentPackageHeader(
    const std::filesystem::path&, ContentInstallEntry& entry) {
  return ImportFailure(entry,
      std::make_error_code(std::errc::operation_not_permitted),
      "Use the owned idle content-import workflow.");
}
X_STATUS Emulator::InstallContentPackage(
    const std::filesystem::path&, ContentInstallEntry& entry) {
  return ImportFailure(entry,
      std::make_error_code(std::errc::operation_not_permitted),
      "Use the owned idle content-import workflow.");
}

void Emulator::Pause() {
  if (paused_) {
    return;
  }
  paused_ = true;

  // Don't hold the lock on this (so any waits follow through)
  graphics_system_->Pause();
  audio_system_->Pause();

  auto lock = global_critical_region::AcquireDirect();
  auto threads =
      kernel_state()->object_table()->GetObjectsByType<kernel::XThread>(
          kernel::XObject::Type::Thread);
  auto current_thread = kernel::XThread::IsInThread()
                            ? kernel::XThread::GetCurrentThread()
                            : nullptr;
  for (auto thread : threads) {
    // Don't pause ourself or host threads.
    if (thread == current_thread || !thread->can_debugger_suspend()) {
      continue;
    }

    if (thread->is_running()) {
      thread->thread()->Suspend(nullptr);
    }
  }

  XELOGD("! EMULATOR PAUSED !");
}

void Emulator::Resume() {
  if (!paused_) {
    return;
  }
  paused_ = false;
  XELOGD("! EMULATOR RESUMED !");

  graphics_system_->Resume();
  audio_system_->Resume();

  auto threads =
      kernel_state()->object_table()->GetObjectsByType<kernel::XThread>(
          kernel::XObject::Type::Thread);
  for (auto thread : threads) {
    if (!thread->can_debugger_suspend()) {
      // Don't pause host threads.
      continue;
    }

    if (!thread->is_running()) {
      thread->thread()->Resume(nullptr);
    }
  }
}

bool Emulator::SaveToFile(const std::filesystem::path& path) {
  Pause();

  std::array<uint8_t, apu::AudioSystem::kMaxSaveBytes> audio_state;
  ByteStream audio_stream(audio_state.data(), audio_state.size());
  if (!audio_system_->Save(&audio_stream)) {
    Resume();
    return false;
  }
  filesystem::CreateEmptyFile(path);
  auto map = MappedMemory::Open(path, MappedMemory::Mode::kReadWrite, 0, 2_GiB);
  if (!map) {
    Resume();
    return false;
  }

  // Save the emulator state to a file
  ByteStream stream(map->data(), map->size());
  stream.Write(kEmulatorSaveSignature);
  stream.Write(title_id_.has_value());
  if (title_id_.has_value()) {
    stream.Write(title_id_.value());
  }

  // It's important we don't hold the global lock here! XThreads need to step
  // forward (possibly through guarded regions) without worry!
  processor_->Save(&stream);
  graphics_system_->Save(&stream);
  stream.Write(audio_state.data(), audio_stream.offset());
  kernel_state_->Save(&stream);
  memory_->Save(&stream);
  map->Close(stream.offset());

  Resume();
  return true;
}

bool Emulator::RestoreFromFile(const std::filesystem::path& path) {
  // Restore the emulator state from a file
  auto map = MappedMemory::Open(path, MappedMemory::Mode::kReadWrite);
  if (!map) {
    return false;
  }

  restoring_ = true;

  // Terminate any loaded titles.
  Pause();
  kernel_state_->TerminateTitle();

  auto lock = global_critical_region::AcquireDirect();
  ByteStream stream(map->data(), map->size());
  if (stream.Read<uint32_t>() != kEmulatorSaveSignature) {
    return false;
  }

  auto has_title_id = stream.Read<bool>();
  std::optional<uint32_t> title_id;
  if (!has_title_id) {
    title_id = {};
  } else {
    title_id = stream.Read<uint32_t>();
  }
  if (title_id_.has_value() != title_id.has_value() ||
      title_id_.value() != title_id.value()) {
    // Swapping between titles is unsupported at the moment.
    assert_always();
    return false;
  }

  if (!processor_->Restore(&stream)) {
    XELOGE("Could not restore processor!");
    return false;
  }
  if (!graphics_system_->Restore(&stream)) {
    XELOGE("Could not restore graphics system!");
    return false;
  }
  if (!audio_system_->Restore(&stream)) {
    XELOGE("Could not restore audio system!");
    return false;
  }
  if (!kernel_state_->Restore(&stream)) {
    XELOGE("Could not restore kernel state!");
    return false;
  }
  if (!memory_->Restore(&stream)) {
    XELOGE("Could not restore memory!");
    return false;
  }

  // Update the main thread.
  auto threads =
      kernel_state_->object_table()->GetObjectsByType<kernel::XThread>();
  for (auto thread : threads) {
    if (thread->main_thread()) {
      main_thread_ = thread;
      break;
    }
  }

  Resume();

  restore_fence_.Signal();
  restoring_ = false;

  return true;
}

bool Emulator::RelaunchSystemApplication(
    kernel::KernelState* expected_kernel, uint64_t generation,
    const std::string& guest_path, uint32_t launch_flags,
    std::vector<uint8_t> launch_data) {
#if XE_PLATFORM_MAC
  (void)expected_kernel; (void)generation; (void)guest_path;
  (void)launch_flags; (void)launch_data;
  return false;
#else
  if (kernel::XThread::IsInThread() ||
      kernel::XThread::GetCurrentFiberThread() ||
      global_critical_region::is_held_by_current_thread() || !lifecycle_ ||
      !lifecycle_->IsActivePreparedWorker(this, generation) ||
      guest_path.empty() || guest_path.find('\0') != std::string::npos) {
    return false;
  }
  std::lock_guard<std::recursive_mutex> launch_lock(launch_mutex_);
  const auto current = [&] {
    const auto execution = title_execution_state_.snapshot();
    return expected_kernel && kernel_state_.get() == expected_kernel &&
           title_execution_owner_.load(std::memory_order_acquire) == expected_kernel &&
           execution.generation == generation &&
           execution.phase == kernel::TitleExecutionState::Phase::kRunning &&
           !host_runtime_captures_ && !HostContentImportPending() &&
           lifecycle_->IsActivePreparedWorker(this, generation);
  };
  if (!current()) { return false; }
  // No guest frame or borrowed Entry survives this call. The explicit Kernel
  // is still owned here; the target retains its exact device across teardown.
  auto target = kernel::xam::CaptureSystemLaunchTarget(*expected_kernel, guest_path);
  if (!target || !target->owner || target->owner->namespace_retiring() ||
      !current()) {
    return false;
  }
  RelaunchTitle(xe::path_to_utf8(target->host_path), target->launch_module,
                launch_flags, std::move(launch_data), true,
                target->package_path);
  return true;  // Existing RelaunchTitle owns actual failure/launch reporting.
#endif
}

void Emulator::RelaunchTitle(const std::string& host_path,
                             const std::string& launch_module,
                             uint32_t launch_flags,
                             std::vector<uint8_t> launch_data,
                             bool keep_xbox_game,
                             const std::string& package_path) {
  // Each UI launch and guest launch request relaunches on its own thread, so a
  // burst of them queues here. One a newer request replaced while it waited is
  // dropped.
  {
    std::unique_lock precheck(launch_mutex_, std::try_to_lock);
    if (precheck.owns_lock() &&
        (host_runtime_captures_ || HostContentImportPending())) {
      XELOGW("Relaunch refused during a host runtime/import operation");
      return;
    }
  }
  const uint64_t request = ++relaunch_requests_;
  std::lock_guard<std::recursive_mutex> launch_lock(launch_mutex_);
  if (host_runtime_captures_ || HostContentImportPending()) {
    XELOGW("Relaunch refused during a host catalog/import operation");
    return;
  }
  if (request != relaunch_requests_.load()) {
    XELOGI("RelaunchTitle: skipping {}, a newer request replaces it",
           xe::strip_pii(host_path));
    return;
  }
  XELOGI(
      "RelaunchTitle: starting full in-process relaunch, target={}, module={}, "
      "package={}",
      xe::strip_pii(host_path), launch_module, package_path);

  // Tell WaitUntilExit not to fire on_exit when main thread dies.
  relaunching_ = true;
  PrepareTitleStop(true);

  // Stop the dispatch thread gracefully before force-terminating threads,
  // otherwise TerminateThread corrupts the CV it's blocked on.
  kernel_state_->ShutdownDispatchThread();

  // Stop the GPU command processor before terminating guest threads so its
  // worker can cleanly run ShutdownContext and free its Vulkan resources.
  if (graphics_system_ && graphics_system_->command_processor()) {
    graphics_system_->command_processor()->Shutdown();
  }
  // The other host workers too, as they're not terminated below.
  if (graphics_system_) {
    graphics_system_->StopFrameLimiter();
  }
  if (audio_system_) {
    audio_system_->StopWorker();
  }

  // Force-terminate remaining threads.
  {
    auto threads =
        kernel_state()->object_table()->GetObjectsByType<kernel::XThread>(
            kernel::XObject::Type::Thread);
    XELOGI("RelaunchTitle: terminating {} threads", threads.size());
    for (auto thread : threads) {
      // Their owners stop host threads. Killing one could leave a lock it
      // holds taken for good.
      if (thread->is_host_thread()) {
        continue;
      }
      thread->Terminate(0);
    }
  }

  // Terminate only marks fiber-backed threads. Stop the scheduler so no fiber
  // is still executing guest code when the kernel is torn down.
  kernel_state_->guest_scheduler()->Shutdown();

  // Reports the relaunch failed, unless a newer request replaces it and starts
  // over itself. ResetTitle or that request clears relaunching_.
  auto fail = [this, request]() {
    if (request == relaunch_requests_.load()) {
      ResetTitle();
      on_relaunch_failed();
    }
  };

  const auto relaunch_roster =
      kernel_state_->xam_state()->profile_manager()->CaptureRelaunchRoster();
  Shutdown();
  // After Shutdown() closes the title, which reads the game while it's open.
  if (!keep_xbox_game) {
    EjectXboxGame();
  }
  SetupAgain(relaunch_roster);
  if (const X_STATUS result = SetupSubsystems(); XFAILED(result)) {
    XELOGE("RelaunchTitle: setting up subsystems failed: {:08X}", result);
    fail();
    return;
  }

  const std::string launch_package =
      host_path.empty() ? last_launch_package_ : package_path;

  // Populate launch data on the fresh xam module.
  auto xam_new =
      kernel_state_->GetKernelModule<kernel::xam::XamModule>("xam.xex");
  if (xam_new) {
    auto& ld = xam_new->loader_data();
    ld.host_path =
        host_path.empty() ? xe::path_to_utf8(command_line_) : host_path;
    ld.package_path = launch_package;
    ld.launch_flags = launch_flags;
    ld.launch_data = std::move(launch_data);
    ld.launch_data_present = !ld.launch_data.empty();
  }

  // CompleteLaunch reads this cvar to determine the executable module.
  cvars::launch_module = launch_module;

  // Fall back to the initial launch path if host_path is empty (command-line
  // launch rather than loader_data-driven).
  auto launch_target =
      host_path.empty() ? last_launch_path_ : xe::to_path(host_path);
  XELOGI("RelaunchTitle: launching '{}'",
         xe::strip_pii(xe::path_to_utf8(launch_target)));
  if (const X_STATUS result = LaunchPath(launch_target, launch_package);
      XFAILED(result)) {
    XELOGE("RelaunchTitle: launching '{}' failed: {:08X}",
           xe::strip_pii(xe::path_to_utf8(launch_target)), result);
    fail();
    return;
  }

  relaunching_ = false;
  XELOGI("RelaunchTitle: relaunch complete");
}

void Emulator::ResetTitle() {
  {
    std::unique_lock precheck(launch_mutex_, std::try_to_lock);
    if (precheck.owns_lock() &&
        (host_runtime_captures_ || HostContentImportPending())) {
      XELOGW("ResetTitle refused during a host runtime/import operation");
      return;
    }
  }
  // Drops relaunches requested before an admitted reset.
  ++relaunch_requests_;
  std::lock_guard<std::recursive_mutex> launch_lock(launch_mutex_);
  if (host_runtime_captures_ || HostContentImportPending()) {
    XELOGW("ResetTitle refused during a host catalog/import operation");
    return;
  }
  XELOGI("ResetTitle: stopping title and resetting kernel");

  relaunching_ = true;
  PrepareTitleStop(true);

  kernel_state_->ShutdownDispatchThread();

  // Stop the GPU command processor before terminating guest threads so its
  // worker can cleanly run ShutdownContext and free its Vulkan resources.
  if (graphics_system_ && graphics_system_->command_processor()) {
    graphics_system_->command_processor()->Shutdown();
  }
  // The other host workers too, as they're not terminated below.
  if (graphics_system_) {
    graphics_system_->StopFrameLimiter();
  }
  if (audio_system_) {
    audio_system_->StopWorker();
  }

  // Stop the dispatch thread before tearing down guest threads. Their fibers
  // run on it, so terminating one from this host thread while the dispatcher is
  // executing it would free the fiber out from under it. No-op if the scheduler
  // never started.
  kernel_state_->guest_scheduler()->Shutdown();

  {
    auto threads =
        kernel_state()->object_table()->GetObjectsByType<kernel::XThread>(
            kernel::XObject::Type::Thread);
    XELOGI("ResetTitle: terminating {} threads", threads.size());
    for (auto thread : threads) {
      // Their owners stop host threads. Killing one could leave a lock it
      // holds taken for good.
      if (thread->is_host_thread()) {
        continue;
      }
      thread->Terminate(0);
    }
  }

  const auto relaunch_roster =
      kernel_state_->xam_state()->profile_manager()->CaptureRelaunchRoster();
  Shutdown();
  // Nothing is left in the drive for the next launch.
  EjectXboxGame();
  SetupAgain(relaunch_roster);

  relaunching_ = false;
  XELOGI("ResetTitle: complete");
}

std::filesystem::path Emulator::GetInstalledDashboardPath() const {
#if XE_PLATFORM_WIN32
  return system_files_path() / "flash" / "dash.xex";
#else
  if (!installed_system_source_) {
    return {};
  }
  const auto image = installed_system_source_->snapshot();
  std::error_code error;
  const auto path = image ? image->DashboardPath(error) : std::nullopt;
  return path.value_or(std::filesystem::path{});
#endif
}

std::optional<vfs::InstalledSystemOperationGate::Reservation>
Emulator::TryBeginSystemInstallation() {
  // A pending/active host launch wins without blocking the UI. The token then
  // excludes later launches even through reentrant modal callbacks.
  std::unique_lock<std::recursive_mutex> lock(launch_mutex_, std::try_to_lock);
  if (!lock.owns_lock() || !kernel_state_ || !file_system_ ||
      title_execution_state_.snapshot().phase !=
          kernel::TitleExecutionState::Phase::kUnloaded ||
      kernel_state_->HasNativeImportDomains() ||
      kernel_state_->HasNativeSystemAllocationAuthorities()) {
    return {};
  }
  return system_operations_.TryInstall();
}

bool Emulator::RefreshInstalledSystemSource(bool installed) {
#if XE_PLATFORM_WIN32
  return cvars::system_readonly_source_root.empty();
#else
  std::lock_guard<std::recursive_mutex> launch_lock(launch_mutex_);
  if (!installed_system_source_ || !kernel_state_ || !file_system_ ||
      !installed_system_source_->MatchesSelection(
          xe::to_path(cvars::system_readonly_source_root))) {
    return false;
  }
  std::error_code error;
  const auto next = installed_system_source_->PrepareRefresh(error, installed);
  if (!next || error) {
    return false;
  }
  if (next == installed_system_source_->snapshot() &&
      mounted_system_generation_ == next->generation()) {
    return true;
  }
  // No native/guest provider can acquire a new system file during this idle
  // host transition. A busy existing view is refused before any mutation.
  if (title_execution_state_.snapshot().phase !=
          kernel::TitleExecutionState::Phase::kUnloaded ||
      kernel_state_->HasNativeImportDomains() ||
      kernel_state_->HasNativeSystemAllocationAuthorities()) {
    return false;
  }
  constexpr const char* mounts[] = {"\\Device\\Flash",
                                    "\\Device\\Harddisk0\\SystemExtPartition",
                                    "\\Device\\Harddisk0\\SystemAuxPartition"};
  for (const auto mount : mounts) {
    const auto old = file_system_->GetDevice(mount);
    if (old && (!old->is_read_only() || old->has_open_files())) {
      return false;
    }
  }
  std::vector<std::unique_ptr<vfs::Device>> staged;
  for (size_t i = 0; i < std::size(mounts); ++i) {
    auto root =
        next->PartitionRoot(vfs::InstalledSystemSource::Partition(i), error);
    if (!root && error == std::errc::no_such_file_or_directory) {
      continue;
    }
    if (!root || error) {
      return false;
    }
    const auto host_path = root->path();
    auto device = std::make_unique<vfs::HostPathDevice>(
        mounts[i], host_path, true, false, "FATX", std::move(root));
    if (!device->SetStorageVolume(filesystem::ConsoleStorageVolume::InstalledSystem()) ||
        !device->Initialize() || !device->AdmitGuestStorage(error) || error) {
      return false;
    }
    staged.push_back(std::move(device));
  }
  const auto refuse = [&] {
    // A concurrent host namespace failure cannot leave an executable mixed
    // image. Retain any busy old tree and mark its view retired truthfully.
    for (const auto mount : mounts) {
      if (file_system_->GetDevice(mount)) {
        file_system_->RetireDevice(mount);
        file_system_->UnregisterDevice(mount);
      }
    }
    mounted_system_generation_ = 0;
    return false;
  };
  for (const auto mount : mounts) {
    if (file_system_->GetDevice(mount) &&
        !file_system_->UnregisterDevice(mount)) {
      return refuse();
    }
  }
  for (auto& device : staged) {
    if (!file_system_->RegisterDevice(std::move(device))) {
      return refuse();
    }
  }
  if (!installed_system_source_->Commit(next, error)) {
    return refuse();
  }
  auto content = next->ContentRoot(error);
  if (!content && error != std::errc::no_such_file_or_directory) {
    return refuse();
  }
  if (!kernel_state_->content_manager()->sources().RegisterReadOnly(
          {"installed-system", 1, kernel::xam::DeviceType::HDD,
           kernel::xam::ContentSourceKind::kInstalledSystem,
           next->path() / "sysext" / "Content",
           "\\Device\\Harddisk0\\SystemExtPartition\\Content",
           u"System Content", true, 0,
           "\\Device\\Harddisk0\\SystemExtPartition"},
          std::move(content), next->generation())) {
    return refuse();
  }
  mounted_system_generation_ = next->generation();
  XELOGI(
      "Installed-system read source: generation={} shared={} available={} "
      "root={}",
      next->generation(), next->shared(), next->available(),
      xe::strip_pii(xe::path_to_utf8(next->path())));
  return true;
#endif
}

bool Emulator::RetireTitleCaches(bool release_native) {
  if(title_cache_owner_)title_cache_owner_->Retire();
  bool drained=true;
  if(file_system_ && title_cache_metadata_device_){
    X_STATUS status;
    auto plan=file_system_->PrepareDeviceRetirement(title_cache_metadata_device_,true,status,vfs::DeviceRetirementPolicy::kWithdraw);
    if(!plan || XFAILED(status) || XFAILED(file_system_->CommitDeviceRetirement(*plan)) ||
        XFAILED(file_system_->RetireDeviceBackings(*plan)))drained=false;
    else title_cache_metadata_device_.reset();
  }
  if(kernel_state_ && file_system_){
    auto& registry=kernel_state_->content_manager()->sources();
    for(size_t i=0;i<3;++i)if(!title_cache_source_ids_[i].empty()){
      if(registry.WithdrawCache(title_cache_source_ids_[i],title_cache_source_generations_[i],*file_system_)){
        title_cache_source_ids_[i].clear();title_cache_source_generations_[i]=0;
      }else drained=false;
    }
  }
  if(release_native && title_cache_owner_){
    if(!drained || !title_cache_owner_->CloseNativeAfterIoDrained())return false;
    title_cache_owner_.reset();
  }
  return drained;
}
X_STATUS Emulator::PrepareTitleCaches() {
  if(!cvars::mount_cache)return X_STATUS_SUCCESS;
  const auto current=title_id();
  filesystem::CacheProductIdentity::Kind kind=filesystem::CacheProductIdentity::Kind::kXbox360;
  uint32_t product=current;
  if(current==kXeFuTitleId){
    kind=filesystem::CacheProductIdentity::Kind::kXboxOriginal;
    product=xbox_game_?xbox_game_->title_id:0;
  }else if(kernel::IsSystemTitle(current) || kernel::IsXNTitle(current)){
    // No current launch-bound XNA product provider exists. SYSTEM SysCache is
    // unrelated and never exported to TITLE as a substitute.
    product=0;
  }
  if(!product)return X_STATUS_SUCCESS;
  const auto generation=title_execution_state_.snapshot().generation;
  if(!generation || !kernel_state_ || !file_system_)return X_STATUS_UNSUCCESSFUL;
  const auto storage_path=storage_root_.native();
  if(std::find(storage_path.begin(),storage_path.end(),0)!=storage_path.end())return X_STATUS_INVALID_PARAMETER;
  std::error_code error;
  auto storage=filesystem::HostStorageRoot::Open(storage_root_,false,error,
      filesystem::CacheStorageOwner::kMinimumFreeBytes);
  if(!storage || error)return error?vfs::HostStorageError(error):X_STATUS_UNSUCCESSFUL;
  const auto prepare=[&](const std::shared_ptr<filesystem::HostStorageRoot>& parent,const std::string& leaf){
    auto root=parent->Subroot(leaf,false,error);
    if(!root && error==std::errc::no_such_file_or_directory){
      error=parent->Create(leaf,true);
      if(error && error!=std::errc::file_exists)return std::shared_ptr<filesystem::HostStorageRoot>{};
      root=parent->Subroot(leaf,false,error);
    }
    return root;
  };
  const filesystem::CacheProductIdentity identity(kind,product,generation);
  filesystem::CacheStorageOwner::Options options;
  constexpr std::array<const char*,3> folders{"cache","cache0","cache1"};
  for(size_t i=0;i<3;++i){options.role_parents[i]=prepare(storage,folders[i]);
    if(!options.role_parents[i] || error)return error?vfs::HostStorageError(error):X_STATUS_UNSUCCESSFUL;}
  auto private_base=prepare(storage,".xenia-cache-owners-v1");
  if(!private_base || error)return error?vfs::HostStorageError(error):X_STATUS_UNSUCCESSFUL;
  options.private_parent=prepare(private_base,identity.key());
  if(!options.private_parent || error)return error?vfs::HostStorageError(error):X_STATUS_UNSUCCESSFUL;
  title_cache_owner_=filesystem::CacheStorageOwner::Open(identity,std::move(options),error);
  if(!title_cache_owner_)return error?vfs::HostStorageError(error):X_STATUS_UNSUCCESSFUL;
  const auto fail=[&](std::error_code why){
    RetireTitleCaches(true);return why?vfs::HostStorageError(why):X_STATUS_UNSUCCESSFUL;
  };
  if(error){
    std::error_code inspect_error;const auto roles=title_cache_owner_->PendingFormats(inspect_error);
    if(inspect_error || roles.empty())return fail(inspect_error?inspect_error:error);
    for(const auto role:roles){
      auto handoff=title_cache_owner_->InspectRecovery(role);
      if(!handoff || handoff->receipt().error)return fail(handoff?handoff->receipt().error:std::make_error_code(std::errc::permission_denied));
      const auto recovered=filesystem::CacheStorageOwner::ResumeFormat(*handoff);
      if(recovered.error || !recovered.complete)return fail(recovered.error);
    }
  }
  auto& registry=kernel_state_->content_manager()->sources();
  constexpr std::array<const char*,3> roles{"legacy","cache0","cache1"};
  constexpr std::array<const char*,3> mounts{R"(\CACHE)",R"(\CACHE0)",R"(\CACHE1)"};
  for(size_t i=0;i<3;++i){
    auto root=title_cache_owner_->CaptureRoot(filesystem::CacheStorageOwner::Role(i),error);
    if(!root || error)return fail(error);
    if(title_cache_registration_generation_==UINT64_MAX)return fail(std::make_error_code(std::errc::value_too_large));
    const auto registration=++title_cache_registration_generation_;
    kernel::xam::ContentSource source;
    source.id="cache-v1:"+identity.key()+":"+roles[i];source.device_id=1;
    source.device_type=kernel::xam::DeviceType::HDD;source.kind=kernel::xam::ContentSourceKind::kCache;
    source.root=root->path();source.guest_volume_root=mounts[i];source.guest_root=mounts[i];
    source.name=u"Title Cache";source.read_only=false;source.reserved_bytes=filesystem::CacheStorageOwner::kMinimumFreeBytes;
    if(!registry.RegisterCache(source,title_cache_owner_,filesystem::CacheStorageOwner::Role(i),registration,*file_system_))
      return fail(std::make_error_code(std::errc::device_or_resource_busy));
    title_cache_source_ids_[i]=std::move(source.id);title_cache_source_generations_[i]=registration;
  }
  const auto legacy=registry.Source(title_cache_source_ids_[0]);
  const auto volume=legacy?registry.CaptureStorageVolume(*legacy):nullptr;
  auto device=vfs::CacheMetadataDevice::Create(title_cache_owner_,volume,error);
  if(!device || error)return fail(error);
  std::shared_ptr<vfs::Device> registered;
  const auto status=file_system_->RegisterDeviceExclusive(std::move(device),registered);
  if(XFAILED(status))return fail(std::make_error_code(std::errc::device_or_resource_busy));
  title_cache_metadata_device_=std::move(registered);return X_STATUS_SUCCESS;
}

void Emulator::MountStandardDrives() {
  auto fs = file_system_.get();

  // Public volumes never expose host settings/system/recovery directories.
  // Logical HDD geometry follows Content, even with a separate backing FS.
  std::error_code content_ec;
  const bool default_content_root =
      content_root_.lexically_normal() ==
      (storage_root_ / "content").lexically_normal();
  auto owned_storage =
      filesystem::HostStorageRoot::Open(storage_root_, false, content_ec);
  auto hdd = kernel_state_->content_manager()->sources().Source("hdd");
  if (owned_storage && default_content_root && (!hdd || !hdd->available)) {
    content_ec = owned_storage->Create("content", true);
    hdd = kernel_state_->content_manager()->sources().Source("hdd");
  }
  if (XFAILED(kernel_state_->content_manager()->MountManagedSourceDevices("hdd"))) {
    XELOGW("Managed HDD content is unavailable; no backing folder recreated");
  }

  if (cvars::mount_scratch) {
    auto scratch_device = std::make_unique<xe::vfs::HostPathDevice>(
        "\\SCRATCH", storage_root_ / "scratch", false);
    if (!scratch_device->Initialize()) {
      XELOGE("Unable to scan scratch path");
    } else {
      if (!fs->RegisterDevice(std::move(scratch_device))) {
        XELOGE("Unable to register scratch path");
      } else {
        fs->RegisterSymbolicLink("scratch:", "\\SCRATCH");
      }
    }
  }

  // Cache product metadata is not known here. Preserve all original cache,
  // cache0 and cache1 trees; title views are prepared only after actual launch
  // metadata is recovered. No global/SYSTEM or previous-product fallback.

  if (cvars::mount_memory_unit) {
    if (XFAILED(kernel_state_->content_manager()->MountManagedSourceDevices(
            "memory-unit"))) {
      XELOGW("Configured memory unit is unavailable or uninitialized");
    } else {
      fs->RegisterSymbolicLink("MU:", "\\Device\\Mass0");
      fs->RegisterSymbolicLink("\\MU", "\\Device\\Mass0");
    }
  }

  if (cvars::force_mount_devkit) {
    auto devkit_device =
        std::make_unique<xe::vfs::HostPathDevice>("\\DEVKIT", "devkit", false);

    if (!devkit_device->Initialize()) {
      XELOGE("Unable to scan devkit path");
    }

    if (!fs->RegisterDevice(std::move(devkit_device))) {
      XELOGE("Unable to register devkit path");
    }

    fs->RegisterSymbolicLink("DEVKIT:", "\\DEVKIT");
    fs->RegisterSymbolicLink("e:", "\\DEVKIT");
  }
  if (!RefreshInstalledSystemSource()) {
    XELOGE("Installed-system source unavailable during standard mount setup");
  }
}

const std::filesystem::path Emulator::GetNewDiscPath(
    std::string window_message) {
  std::filesystem::path path = "";

  uint32_t current_title_id = !title_id_.has_value() ? 0 : title_id_.value();
  std::vector<TitleDisc> saved_discs;

  if (current_title_id != 0 && disc_provider_) {
    saved_discs = disc_provider_(current_title_id);
    // Sort discs alphanumerically by label.
    std::sort(saved_discs.begin(), saved_discs.end(),
              [](const TitleDisc& a, const TitleDisc& b) {
                return a.label < b.label;
              });
  }

  // Get the original game launch path from XAM loader data
  std::filesystem::path initial_dir;
  if (kernel_state_) {
    auto xam =
        kernel_state_->GetKernelModule<kernel::xam::XamModule>("xam.xex");
    if (xam) {
      const std::string& host_path = xam->loader_data().host_path;
      if (!host_path.empty()) {
        // Convert the stored host path to a filesystem path and get its parent
        // directory
        std::filesystem::path game_path = xe::to_path(host_path);
        if (std::filesystem::exists(game_path)) {
          initial_dir = game_path.parent_path();
          XELOGI("Setting file picker initial directory to game directory: {}",
                 xe::strip_pii(xe::path_to_utf8(initial_dir)));
        }
      }
    }
  }

  // Check if we need to show the disc selection dialog
  bool show_error = window_message.find("ERROR:") != std::string::npos;
  bool use_file_picker = false;

  if (display_window_ && imgui_drawer_ &&
      (saved_discs.size() > 1 || show_error)) {
    // Convert saved_discs to DiscSwapUI format
    std::vector<kernel::xam::ui::DiscSwapUI::DiscInfo> disc_infos;
    for (const auto& disc : saved_discs) {
      disc_infos.push_back({disc.label, disc.path});
    }

    // Variables to store dialog result (captured by close callback)
    kernel::xam::ui::DiscSwapResult result =
        kernel::xam::ui::DiscSwapResult::kCancelled;
    std::filesystem::path selected_path;

    // Create the dialog and set up the close callback to capture results
    xe::threading::Fence fence;
    display_window_->app_context().CallInUIThreadSynchronous([&, this]() {
      auto* dialog = new kernel::xam::ui::DiscSwapUI(
          imgui_drawer_, input_system_.get(), window_message, disc_infos,
          show_error);
      dialog->set_close_callback([&result, &selected_path, dialog]() {
        result = dialog->result();
        selected_path = dialog->selected_path();
      });
      dialog->Then(&fence);
    });

    // Wait for the dialog to close. Parks the fiber the way every other xam
    // dialog does, so the guest CPU stays free while the prompt is up.
    kernel::GuestScheduler::WaitOnFence(fence);

    // Process the result
    if (result == kernel::xam::ui::DiscSwapResult::kSelected) {
      path = selected_path;
      XELOGI("GetNewDiscPath: Selected disc from saved paths: {}",
             xe::strip_pii(xe::path_to_utf8(path)));
      return path;
    } else if (result == kernel::xam::ui::DiscSwapResult::kBrowse) {
      use_file_picker = true;
    } else {
      // Cancelled - return empty path
      return path;
    }
  } else {
    // No saved discs or no display window - go straight to file picker
    use_file_picker = true;
  }

  // Show file picker if needed
  if (use_file_picker && display_window_) {
    display_window_->app_context().CallInUIThreadSynchronous([&]() {
      auto file_picker = xe::ui::FilePicker::Create();
      file_picker->set_mode(ui::FilePicker::Mode::kOpen);
      file_picker->set_type(ui::FilePicker::Type::kFile);
      file_picker->set_multi_selection(false);

      // Use the message without ERROR: prefix for the title
      std::string picker_title = window_message;
      if (show_error) {
        size_t error_pos = picker_title.find("ERROR:");
        if (error_pos != std::string::npos) {
          picker_title = picker_title.substr(0, error_pos);
        }
      }
      file_picker->set_title(!picker_title.empty() ? picker_title
                                                   : "Select Content Package");

      // Set the initial directory to the game's directory if available
      if (!initial_dir.empty() && std::filesystem::exists(initial_dir)) {
        file_picker->set_initial_directory(initial_dir);
      }

      file_picker->set_extensions({
          {"Supported Files", "*;*.iso;*.xex;*.xcp"},
          {"Disc Image (*.iso)", "*.iso"},
          {"Xbox Executable (*.xex)", "*.xex"},
          {"All Files", "*"},
      });

      if (file_picker->Show(display_window_)) {
        auto selected_files = file_picker->selected_files();
        if (!selected_files.empty()) {
          path = selected_files[0];
        }
      }
    });
  } else if (!display_window_) {
    XELOGE("Cannot show file picker: no display window available");
  }

  return path;
}

bool Emulator::ExceptionCallbackThunk(Exception* ex, void* data) {
  return reinterpret_cast<Emulator*>(data)->ExceptionCallback(ex);
}

// VEH-resume target for a crashed fiber. We can't yield from inside the
// vectored exception handler, so we tell the OS to resume here, then the fiber
// detaches from the scheduler and yields forever. Other fibers keep running,
// only the crashed one is parked.
[[noreturn]] static void HaltCrashedFiberThunk() {
  auto* self = kernel::XThread::GetCurrentFiberThread();
  if (self) {
    self->guest_object<kernel::X_KTHREAD>()->thread_state =
        kernel::KTHREAD_STATE_TERMINATED;
    // The crash may have landed inside a wait poll, which never unwinds, and a
    // dead entry gates every other cooperative waiter on that object.
    kernel::XObject::AbandonCooperativeWait(self);
    auto* scheduler = self->kernel_state()->guest_scheduler();
    scheduler->ForgetThread(self);
    while (true) {
      scheduler->YieldToScheduler();  // never returns
    }
  }
  // Defend against a missing TLS or scheduler, should never happen.
  while (true) {
    xe::threading::NanoSleep(int64_t(1'000'000'000));  // 1 second
  }
}

// Parks a guest thread that faults during an in-process relaunch off the freed
// code; teardown's pending cancel exits it at this NanoSleep.
[[noreturn]] static void HaltDuringRelaunchThunk() {
  while (true) {
    xe::threading::NanoSleep(int64_t(1'000'000'000));
  }
}

bool Emulator::ExceptionCallback(Exception* ex) {
  // In-process relaunch/reset frees state under still-running guest threads;
  // their faults are expected, so park them instead of crashing. The teardown
  // thread isn't a guest thread, so its own faults still surface.
  if (relaunching_ && kernel::XThread::IsInThread()) {
    DivertToThunk(ex, &HaltDuringRelaunchThunk);
    return true;
  }

  auto* active_processor = processor();
  if (!active_processor) {
    return false;
  }

  if (!active_processor->is_debugger_attached() &&
      debugging::IsDebuggerAttached()) {
    // If Xenia's debugger isn't attached but another one is, pass it to that
    // debugger.
    return false;
  } else if (active_processor->is_debugger_attached()) {
    // Let the debugger handle this exception. It may decide to continue past
    // it (if it was a stepping breakpoint, etc).
    return active_processor->OnUnhandledException(ex);
  }

  // NullBackend has no JIT address range. Handle it as a host-side fault.
  auto* backend = active_processor->backend();
  auto* code_cache = backend ? backend->code_cache() : nullptr;
  const auto code_base = code_cache ? code_cache->execute_base_address() : 0;
  if (!code_cache || ex->pc() < code_base ||
      ex->pc() - code_base >= code_cache->total_size()) {
    // Not in JIT'd guest code. In host-thread mode let the OS default handler
    // deal with it. In fiber mode the faulting thread is the shared dispatch
    // loop, so if a fiber is current halt just that fiber to keep the
    // dispatcher and the other fibers alive.
    if (auto* fiber_self = kernel::XThread::GetCurrentFiberThread()) {
      // ASLR moves the absolute PC each run, so log a stable module offset that
      // resolves against the pdb with "ln xenia_edge+<offset>".
      uint64_t module_base = 0;
#if XE_PLATFORM_WIN32 == 1
      module_base = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
#endif
      uint64_t module_offset =
          (module_base && ex->pc() >= module_base) ? ex->pc() - module_base : 0;
      // lr names the guest caller that entered the shim.
      uint32_t guest_lr =
          fiber_self->thread_state()
              ? uint32_t(fiber_self->thread_state()->context()->lr)
              : 0;
      // A #GP from a misaligned aligned-move arrives as an access violation
      // reporting address -1, so the stack pointer and its alignment are what
      // separate that from a real fault.
      uint64_t host_sp = 0;
      if (auto* host_context = ex->thread_context()) {
#if XE_ARCH_AMD64
        host_sp = host_context->rsp;
#elif XE_ARCH_ARM64
        host_sp = host_context->sp;
#endif
      }
      const char* code_name = "unknown exception";
      std::string fault_detail;
      switch (ex->code()) {
        case Exception::Code::kAccessViolation: {
          code_name = "access violation";
          const char* op = "unknown";
          switch (ex->access_violation_operation()) {
            case Exception::AccessViolationOperation::kRead:
              op = "read";
              break;
            case Exception::AccessViolationOperation::kWrite:
              op = "write";
              break;
            default:
              break;
          }
          fault_detail =
              fmt::format(" ({} at 0x{:016X})", op, ex->fault_address());
        } break;
        case Exception::Code::kIllegalInstruction:
          code_name = "illegal instruction";
          break;
        default:
          break;
      }
      XELOGE(
          "Host-side crash on fiber thread (handle 0x{:08X}, guest tid "
          "0x{:08X}): {}{} at host PC 0x{:016X} (module+0x{:X}, guest lr "
          "0x{:08X}, host sp 0x{:016X}, sp%16={}). "
          "Halting fiber to keep the dispatcher alive.",
          fiber_self->handle(), fiber_self->thread_id(), code_name,
          fault_detail, ex->pc(), module_offset, guest_lr, host_sp,
          host_sp % 16);
      DivertToThunk(ex, &HaltCrashedFiberThunk);
      return true;
    }
    return false;
  }

  // Within range. Log the crash and suspend the faulting thread.
  auto current_thread = kernel::XThread::GetCurrentThread();
  assert_not_null(current_thread);

  auto guest_function = code_cache->LookupFunction(ex->pc());

  auto context = current_thread->thread_state()->context();

  std::string crash_msg;
  crash_msg.append("==== CRASH DUMP ====\n");
  // Fiber-backed guest threads have no host thread, so report 0 for the host id
  // and avoid null-dereferencing thread() inside the crash handler.
  crash_msg.append(fmt::format(
      "Thread ID (Host: 0x{:08X} / Guest: 0x{:08X})\n",
      current_thread->thread() ? current_thread->thread()->system_id() : 0,
      current_thread->thread_id()));
  crash_msg.append(
      fmt::format("Thread Handle: 0x{:08X}\n", current_thread->handle()));
  if (guest_function) {
    crash_msg.append(
        fmt::format("PC: 0x{:08X}\n",
                    guest_function->MapMachineCodeToGuestAddress(ex->pc())));
  } else {
    crash_msg.append(fmt::format(
        "PC: unavailable (unmapped host JIT address 0x{:016X})\n", ex->pc()));
  }
  // Usually the caller, which a crash in a shared stub needs.
  crash_msg.append(fmt::format("LR: 0x{:08X}\n", uint32_t(context->lr)));
  if (ex->code() == Exception::Code::kAccessViolation) {
    const char* op_str = "unknown";
    if (ex->access_violation_operation() ==
        Exception::AccessViolationOperation::kRead) {
      op_str = "read";
    } else if (ex->access_violation_operation() ==
               Exception::AccessViolationOperation::kWrite) {
      op_str = "write";
    }
    crash_msg.append(fmt::format("Access Violation: {} at 0x{:016X}\n", op_str,
                                 ex->fault_address()));
  } else if (ex->code() == Exception::Code::kIllegalInstruction) {
    crash_msg.append("Illegal Instruction\n");
  }
  crash_msg.append("Registers:\n");
  for (int i = 0; i < 32; i++) {
    crash_msg.append(fmt::format(" r{:<3} = {:016X}\n", i, context->r[i]));
  }
  for (int i = 0; i < 32; i++) {
    crash_msg.append(fmt::format(" f{:<3} = {:016X} = (double){} = (float){}\n",
                                 i,
                                 *reinterpret_cast<uint64_t*>(&context->f[i]),
                                 context->f[i], *(float*)&context->f[i]));
  }
  for (int i = 0; i < 128; i++) {
    crash_msg.append(
        fmt::format(" v{:<3} = [0x{:08X}, 0x{:08X}, 0x{:08X}, 0x{:08X}]\n", i,
                    context->v[i].u32[0], context->v[i].u32[1],
                    context->v[i].u32[2], context->v[i].u32[3]));
  }
  XELOGE("{}", crash_msg);
  FlushLog();

  // Only pause the entire emulator if debugging is enabled. After the dump,
  // since Pause() can block (e.g. waiting on the GPU/audio systems).
  if (cvars::debug) {
    Pause();
  }

  std::string crash_dlg = fmt::format(
      "The guest has crashed.\n\n"
      "Xenia has now paused itself.\n\n"
      "{}",
      crash_msg);
  // Display a dialog telling the user the guest has crashed.
  if (display_window_ && imgui_drawer_) {
    display_window_->app_context().CallInUIThreadSynchronous([this,
                                                              &crash_dlg]() {
      xe::ui::ImGuiDialog::ShowMessageBox(imgui_drawer_, "Uh-oh!", crash_dlg);
    });
  }

  // Halt the crashed thread without unwinding the rest of the emulator. Host
  // mode suspends self. Fiber mode diverts the resume PC to a halt thunk, since
  // calling Suspend here would yield from inside the exception handler.
  if (current_thread->fiber()) {
    DivertToThunk(ex, &HaltCrashedFiberThunk);
    return true;
  }
  current_thread->Suspend(nullptr);

  // We should not arrive here!
  assert_always();
  return false;
}

void Emulator::WaitUntilExit() { (void)WaitUntilExit(nullptr); }
Emulator::ExitWait Emulator::WaitUntilExit(threading::WaitHandle* control) {
  while (true) {
    kernel::object_ref<kernel::XThread> main;
    {
      std::lock_guard<std::recursive_mutex> lock(launch_mutex_);
      main = main_thread_;
    }
    if (main) {
      if (control) {
        threading::WaitHandle* handles[]{main->wait_handle(), control};
        const auto waited = threading::WaitAny(handles, 2, false);
        if (waited.first != threading::WaitResult::kSuccess ||
            waited.second == 1) {
          return ExitWait::kControl;
        }
      } else {
        xe::threading::Wait(main->wait_handle(), false);
      }
    }
    if (restoring_) {
      if (control) {
        while (restoring_) {
          if (threading::Wait(control, false, std::chrono::milliseconds(10)) ==
              threading::WaitResult::kSuccess) {
            return ExitWait::kControl;
          }
        }
        continue;
      }
      restore_fence_.Wait();
    } else if (relaunching_) {
      while (relaunching_) {
        if (control &&
            threading::Wait(control, false, std::chrono::milliseconds(10)) ==
                threading::WaitResult::kSuccess) {
          return ExitWait::kControl;
        }
        if (!control) {
          xe::threading::Sleep(std::chrono::milliseconds(10));
        }
      }
    } else {
      break;
    }
  }
  on_exit();
  return ExitWait::kTitleExited;
}

std::string Emulator::RemountAndResolveLaunchPath(
    const std::string& launch_path) {
  // Normalize path separators for the platform
  std::string normalized_path = launch_path;
#if XE_PLATFORM_LINUX
  // Convert backslashes to forward slashes for consistent paths on Linux
  std::ranges::replace(normalized_path, '\\', '/');
#endif

  if (kernel_state_->title_mount_path_.empty()) {
    return "";
  }

  std::filesystem::path file_path = kernel_state_->title_mount_path_;

  // Remove previous symbolic links.
  // Some titles can provide root within specific directory.
  kernel_state_->file_system()->UnregisterSymbolicLink(
      kDefaultPartitionSymbolicLink);
  kernel_state_->file_system()->UnregisterSymbolicLink(
      kDefaultGameSymbolicLink);

  file_path /= std::filesystem::path(normalized_path);

  // Re-register symbolic links to point to the parent directory of the module
  kernel_state_->file_system()->RegisterSymbolicLink(
      kDefaultPartitionSymbolicLink, xe::path_to_utf8(file_path.parent_path()));
  kernel_state_->file_system()->RegisterSymbolicLink(
      kDefaultGameSymbolicLink, xe::path_to_utf8(file_path.parent_path()));
  kernel_state_->title_mount_path_ = xe::utf8::canonicalize_guest_path(
      xe::path_to_utf8(file_path.parent_path()));

  return xe::path_to_utf8(file_path);
}

std::string Emulator::FindLaunchModule() {
  std::string path(fmt::format("{}\\", kDefaultGameSymbolicLink));

  const std::string_view requested = cvars::launch_module;
  if (requested.starts_with(kCatalogLaunchModuleRoot)) {
    const auto relative = requested.substr(kCatalogLaunchModuleRoot.size());
    const auto normalized = CatalogLaunchModule(relative);
    if (!normalized || *normalized != requested) {
      return {};
    }
    if (relative.find('\\') != std::string_view::npos) {
      std::string path(relative);
      std::ranges::replace(path, '\\', '/');
      return RemountAndResolveLaunchPath(path);
    }
    return *normalized;
  }

  auto xam = kernel_state()->GetKernelModule<kernel::xam::XamModule>("xam.xex");

  if (!xam->loader_data().launch_path.empty()) {
    std::string result =
        RemountAndResolveLaunchPath(xam->loader_data().launch_path);
    if (!result.empty()) {
      return result;
    }
  }

  if (!cvars::launch_module.empty()) {
    std::string launch_module = cvars::launch_module;
#if XE_PLATFORM_LINUX
    // Convert backslashes to forward slashes for consistent paths on Linux
    std::replace(launch_module.begin(), launch_module.end(), '\\', '/');
#endif

    // If the module is in a subdirectory, remount game:\ to that subdirectory
    std::filesystem::path module_path(launch_module);
    if (module_path.has_parent_path() && module_path.parent_path() != ".") {
      std::string result = RemountAndResolveLaunchPath(launch_module);
      if (!result.empty()) {
        return result;
      }
    }

    // No subdirectory, just return as guest path
    return path + launch_module;
  }

  return path + "default.xex";
}

static std::string format_version(xex2_version version) {
  // fmt::format doesn't like bit fields we use + to bypass it
  return fmt::format("{}.{}.{}.{}", +version.major, +version.minor,
                     +version.build, +version.qfe);
}

X_STATUS Emulator::CompleteLaunch(const std::filesystem::path& path,
                                  std::string_view module_path,
                                  XDeploymentType detected_type,
                                  const std::shared_ptr<vfs::Device>& package) {
  if (setup_purpose_ != SetupPurpose::kGuestExecution) {
    return X_STATUS_INVALID_PARAMETER;
  }
  if (!ValidateNativeSystemUiLaunchSelection()) {
    return X_STATUS_INVALID_PARAMETER;
  }
  const uint64_t generation = title_execution_state_.BeginPreparing();
  if (!generation) {
    XELOGE("Foreground title: another execution generation is still owned");
    return X_STATUS_UNSUCCESSFUL;
  }
  bool accepted = false;
  struct FailedPreparation {
    Emulator& emulator;
    kernel::TitleExecutionState& state;
    uint64_t generation;
    bool& accepted;
    ~FailedPreparation() {
      if (!accepted) {
        // A failed launch may already have published its exact product views.
        // Close admission before dropping the launch generation. Native owners
        // remain retained until ordinary real IO/Kernel teardown can drain.
        if(emulator.title_cache_owner_ &&
            emulator.title_cache_owner_->product().launch_generation()==generation){
          emulator.title_cache_owner_->Retire();
          try {
            if(!emulator.RetireTitleCaches(false))
              XELOGW("Failed launch cache namespace withdrawal remains pending");
          }catch(...){XELOGE("Failed launch cache withdrawal retained after exception");}
        }
        if (state.CancelPreparing(generation)) {
          emulator.kernel_state_->deployment_type_ = XDeploymentType::kOther;
        }
      }
    }
  } failed_preparation{*this, title_execution_state_, generation, accepted};
  const bool boot_animation = std::exchange(boot_animation_requested_, false);
  // The window icon and on_launch listeners need the UI thread.
  X_STATUS result = X_STATUS_UNSUCCESSFUL;
  display_window_->app_context().CallInUIThreadSynchronous(
      [this, &path, module_path, detected_type, &package, &result]() {
        result = PrepareLaunch(path, module_path, detected_type, package.get());
      });
  if (XFAILED(result)) {
    return result;
  }

  // Off the UI thread and after plugins, which patch code in place.
  auto module = kernel_state_->GetExecutableModule();
  if (module->xex_module()) {
    module->xex_module()->PrecompileDiscoveredFunctions();
    module->xex_module()->PrecompileStaticInitializers();
  }

  if (!cvars::native_notification_render_probe_report.empty() &&
      !ValidateNativeSystemUiLaunchSelection()) {
    return X_STATUS_UNSUCCESSFUL;
  }

  // A dashboard asks for xam's resources as soon as it starts.
  if (kernel::IsSystemTitle(kernel_state_->title_id())) {
    PrepareSystemTitle();
  }

  if (cvars::native_system_ui && !StartNativeSystemUiBeforeTitle()) {
    return X_STATUS_UNSUCCESSFUL;
  }
  if (cvars::native_system_first_record_probe &&
      !StartNativeSystemFirstRecordProbeBeforeTitle()) {
    return X_STATUS_UNSUCCESSFUL;
  }

  // Drops only the launch suspend, so a debugger break still holds.
  if (!boot_animation || !PlayBootAnimation()) {
    const auto resume_result = main_thread_->Resume();
    if (XFAILED(resume_result)) {
      return resume_result;
    }
  }
  accepted = true;

  if (cvars::native_guide_bootstrap_probe || cvars::native_xui_probe ||
      cvars::native_xui_render_probe || cvars::native_guide_scene_probe ||
      cvars::native_hud_controller_probe || cvars::native_xui_target_probe ||
      cvars::native_system_device_binding_probe ||
      cvars::native_gpu_context_probe || cvars::native_guide_host_probe ||
      cvars::native_guide_real_time_probe || cvars::native_frame_lease_probe ||
      cvars::native_frame_execute_probe) {
    kernel_state_->StartNativeGuideBootstrapProbe(0);
  }

  return X_STATUS_SUCCESS;
}

void Emulator::NotifyTitleExecutionStarted(uint64_t generation,
                                           uint32_t hmodule, uint32_t thread_id,
                                           kernel::KernelState* owner) {
  if (!OwnsTitleExecution(owner) || !generation) {
    return;
  }
  if (title_execution_state_.MarkRunning(generation, hmodule, thread_id)) {
    const auto snapshot = title_execution_state_.snapshot();
    XELOGI(
        "Foreground title: running generation={} title={:08X} "
        "module={:08X} main_thread={}",
        snapshot.generation, snapshot.title_id, snapshot.hmodule,
        snapshot.main_thread_id);
  }
}

void Emulator::NotifyTitleExecutionStopped(uint64_t generation,
                                           kernel::KernelState* owner) {
  if (!generation) {
    generation = title_execution_state_.snapshot().generation;
  }
  if (generation && OwnsTitleExecution(owner)) {
    title_execution_state_.BeginStopping(generation);
  }
}

void Emulator::PrepareSystemTitle() {
  // Both owned native modes establish installed Flash aliases and load their
  // own fresh XAM root. Keep the resource-only fallback on its separate path.
  if (cvars::native_system_ui || cvars::native_system_first_record_probe) {
    return;
  }
  // Without installed system files the title's folder stands in for the flash.
  std::string system_root;
  if (!file_system_->FindSymbolicLink("\\SystemRoot", system_root)) {
    file_system_->RegisterSymbolicLink(
        "\\SystemRoot", utf8::find_base_guest_path(
                            kernel_state_->GetExecutableModule()->path()));
  }
  // xam links media: to the flash, which holds the system fonts.
  file_system_->RegisterSymbolicLink("media:", "\\SystemRoot");

  // Only its resources are used, through the resource locators.
  auto module =
      kernel_state_->LoadUserModule("\\SystemRoot\\xam.xex", false, true);
  if (!module) {
    module = kernel_state_->LoadUserModule("\\SystemRoot\\$flash_xam.xex",
                                           false, true);
  }
  // A failure here doesn't fail the title.
  if (module) {
    // Bind before compilation: PPC callers may embed a target's host address.
    // This still prepares full code identity and save/restore metadata.
    const bool native_runtime_probe =
        cvars::native_xui_probe || cvars::native_xui_render_probe ||
        cvars::native_guide_scene_probe || cvars::native_hud_controller_probe ||
        cvars::native_xui_target_probe ||
        cvars::native_system_device_binding_probe ||
        cvars::native_gpu_context_probe || cvars::native_guide_host_probe ||
        cvars::native_guide_real_time_probe ||
        cvars::native_frame_lease_probe || cvars::native_frame_execute_probe;
    const X_STATUS result = kernel_state_->FinishLoadingUserModule(
        module, false, !native_runtime_probe);
    if (XFAILED(result)) {
      XELOGE("Failed to load the system xam module: {:08X}", result);
    }
  }
}

bool Emulator::ValidateNativeSystemUiLaunchSelection() const {
  const auto& render_report = cvars::native_notification_render_probe_report;
  if (!render_report.empty() &&
      (!cvars::native_system_ui || cvars::native_system_first_record_probe ||
       !cvars::native_notification_queue_probe_report.empty() ||
       !cvars::native_notification_preferences_probe_report.empty() ||
       !cvars::native_file_io_contract_report.empty() ||
       (!render_report.is_absolute() && render_report.has_parent_path()) ||
       render_report.filename() != "native-notification-render.jsonl")) {
    XELOGE("Production render probe requires its exclusive native mode/report");
    return false;
  }
  if (!cvars::native_system_ui) {
    return true;
  }
  if (cvars::native_system_first_record_probe ||
      cvars::native_guide_bootstrap_probe || cvars::native_xui_probe ||
      cvars::native_xui_render_probe || cvars::native_guide_scene_probe ||
      cvars::native_hud_controller_probe || cvars::native_xui_target_probe ||
      cvars::native_system_device_binding_probe ||
      cvars::native_gpu_context_probe || cvars::native_guide_host_probe ||
      cvars::native_guide_real_time_probe || cvars::native_frame_lease_probe ||
      cvars::native_frame_execute_probe ||
      cvars::native_frame_composite_probe) {
    XELOGE(
        "Native system UI production and diagnostic modes are mutually "
        "exclusive");
    return false;
  }
  if (cvars::native_system_ui_startup_plan.empty() ||
      !cvars::native_system_ui_startup_plan.is_absolute()) {
    XELOGE(
        "Native system UI requires an explicit absolute verified startup plan");
    return false;
  }
  return true;
}

// Both owned native modes require the installed read-only Flash and a fresh
// native XAM root. Resource-only system-title fallback is not this admission.
static std::optional<std::string> PrepareInstalledNativeSystemRoot(
    vfs::VirtualFileSystem& file_system, kernel::KernelState& kernel_state) {
  auto* flash = file_system.GetDevice("\\Device\\Flash");
  auto* flash_root = file_system.ResolvePath("\\Device\\Flash");
  if (!flash || !flash->is_read_only() || !flash_root ||
      flash_root->device() != flash) {
    XELOGE("Native system UI requires installed read-only Flash system files");
    return std::nullopt;
  }
  std::string target;
  if (!file_system.FindSymbolicLink("\\SystemRoot", target) &&
      !file_system.RegisterSymbolicLink("\\SystemRoot", "\\Device\\Flash")) {
    return std::nullopt;
  }
  if (file_system.ResolvePath("\\SystemRoot") != flash_root) {
    XELOGE("Native system UI SystemRoot does not identify installed Flash");
    return std::nullopt;
  }
  // SYSTEM DOS paths are a separate namespace; NtCreateFile captures a
  // native SYSTEM caller's media: as \System??\media:, never the TITLE alias.
  constexpr std::string_view system_media = "\\System??\\media:";
  if (!file_system.FindSymbolicLink(system_media, target) &&
      !file_system.RegisterSymbolicLink(system_media, "\\SystemRoot")) {
    return std::nullopt;
  }
  if (file_system.ResolvePath(system_media) != flash_root) {
    XELOGE("Native system UI SYSTEM media alias conflicts with installed Flash");
    return std::nullopt;
  }
  // Keep the legacy TITLE font alias when it is unclaimed. A title's own
  // media alias remains independent and is never replaced by SYSTEM startup.
  if (!file_system.IsSymbolicLinkRegistered("media:")) {
    file_system.RegisterSymbolicLink("media:", "\\SystemRoot");
  }
  std::string root_path = "\\SystemRoot\\xam.xex";
  auto* image = file_system.ResolvePath(root_path);
  if (!image) {
    root_path = "\\SystemRoot\\$flash_xam.xex";
    image = file_system.ResolvePath(root_path);
  }
  if (!image || image->device() != flash || !image->size()) {
    XELOGE("Native system UI installed native XAM is missing");
    return std::nullopt;
  }
  // Service also checks freshness atomically under the actual loader lock.
  // Refuse resource/native aliases before it loads any separate root.
  if (kernel_state.GetModule("\\SystemRoot\\xam.xex", true) ||
      kernel_state.GetModule("\\SystemRoot\\$flash_xam.xex", true)) {
    XELOGE("Native system UI requires a fresh native XAM root");
    return std::nullopt;
  }
  return root_path;
}

bool Emulator::StartNativeSystemUiBeforeTitle() try {
  // A production build cannot silently compile against the pre-Notify startup
  // contract. BootAdmitted includes the actual native8 mask/count/vector proof.
  static_assert(uint32_t(kernel::NativeSystemUiStartupPhase::kNotifications) ==
                8);
  if (!cvars::native_system_ui || !ValidateNativeSystemUiLaunchSelection() ||
      !kernel_state_ || !file_system_ || !graphics_system_ ||
      !graphics_system_->presenter() || !kernel::GuestScheduler::enabled() ||
      !main_thread_) {
    return false;
  }
#if !(XE_PLATFORM_LINUX && XE_ARCH_AMD64)
  // This profile has only been exercised on the current Linux/AMD64 backend.
  // The common service remains portable; other platform activation awaits its
  // own native lifecycle/render acceptance rather than borrowing this result.
  XELOGE("Native system UI activation profile currently requires Linux/AMD64");
  return false;
#endif
  std::error_code file_error;
  if (!std::filesystem::is_regular_file(cvars::native_system_ui_startup_plan,
                                        file_error) ||
      file_error) {
    XELOGE("Native system UI startup plan is unavailable");
    return false;
  }
  auto* cp = graphics_system_->command_processor();
  const auto supported = [](const gpu::NativeSystemFrameCapacity& capacity) {
    using S = gpu::NativeSystemFrameCapacity::State;
    return capacity.supported && capacity.immutable_input_snapshot_supported &&
           capacity.backend_epoch &&
           capacity.backend_stop_proof.backend_epoch() ==
               capacity.backend_epoch &&
           !capacity.backend_stop_proof.stopped() &&
           (capacity.state == S::kAccepting || capacity.state == S::kQueued ||
            capacity.state == S::kExecuting ||
            capacity.state == S::kBackpressured);
  };
  auto initial = cp ? cp->GetNativeSystemFrameCapacity()
                    : gpu::NativeSystemFrameCapacity{};
  if (!initial.backend_epoch ||
      initial.backend_stop_proof.backend_epoch() != initial.backend_epoch ||
      initial.backend_stop_proof.stopped()) {
    XELOGE(
        "Native system UI backend lifetime is unavailable or already stopped");
    return false;
  }
  const auto expected_backend_epoch = initial.backend_epoch;
  // Initialize starts the actual worker asynchronously. During SetupContext,
  // capability is still Unsupported, or Stopping until worker ingress opens.
  // Wait only on this same real live backend; metadata never grants support.
  const auto prewarm_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!supported(initial)) {
    if (initial.backend_epoch != expected_backend_epoch ||
        initial.backend_stop_proof.backend_epoch() != expected_backend_epoch ||
        initial.backend_stop_proof.stopped() ||
        initial.state == gpu::NativeSystemFrameCapacity::State::kFailed ||
        (initial.supported && !initial.immutable_input_snapshot_supported) ||
        std::chrono::steady_clock::now() >= prewarm_deadline) {
      XELOGE(
          "Native system UI backend did not establish the actual snapshot "
          "profile before startup");
      return false;
    }
    xe::threading::Sleep(std::chrono::milliseconds(5));
    initial = cp->GetNativeSystemFrameCapacity();
  }
  if (initial.backend_epoch != expected_backend_epoch ||
      initial.backend_stop_proof.backend_epoch() != expected_backend_epoch ||
      initial.backend_stop_proof.stopped()) {
    XELOGE("Native system UI backend lifetime changed during prewarm");
    return false;
  }
  auto root_path =
      PrepareInstalledNativeSystemRoot(*file_system_, *kernel_state_);
  if (!root_path) {
    return false;
  }
  const auto transport = kernel::NativeSystemGraphicsTransport::Create();
  if (!transport) {
    return false;
  }
  kernel::NativeSystemUiService::Config config;
  config.kernel = kernel_state_.get();
  const auto prepared = title_execution_state_.snapshot();
  const auto prepared_module = kernel_state_->GetExecutableModule();
  if (!OwnsTitleExecution(kernel_state_.get()) || !prepared_module ||
      prepared.phase != kernel::TitleExecutionState::Phase::kPreparing ||
      !main_thread_ || !main_thread_->suspend_count() ||
      prepared.hmodule != prepared_module->hmodule_ptr() ||
      prepared.main_thread_id != main_thread_->thread_id()) {
    XELOGE("Native system UI requires its actual suspended prepared Title");
    return false;
  }
  config.prepared_title = {prepared.generation, prepared.hmodule,
                           prepared_module->load_generation(),
                           prepared.main_thread_id};
  config.native_root_guest_path = std::move(*root_path);
  config.validated_plan_path = cvars::native_system_ui_startup_plan;
  config.transport = transport;
  const auto service = kernel::NativeSystemUiService::Create(std::move(config));
  if (!service || !service->Start()) {
    XELOGE("Native system UI service bootstrap refused");
    if (service) {
      service->BeginStop();
    }
    return false;
  }
  const auto fail = [&](const std::string& reason) {
    XELOGE("Native system UI pre-title startup failed: {}", reason);
    service->ReportProfileIdentityRefusalOnCoordinator(kernel_state_.get());
    service->BeginStop();  // Whole actual bootstrap/provider stop stays at the
                           // existing Kernel boundary.
    return false;
  };
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(12);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto status = service->snapshot();
    const auto graphics = transport->snapshot();
    const auto capacity = cp->GetNativeSystemFrameCapacity();
    if (!status.failure.empty() || status.stopping || graphics.stopping ||
        graphics.retired || !supported(capacity) ||
        capacity.backend_epoch != initial.backend_epoch) {
      // These are the already-fetched coordinator observations, not a new
      // native admission or a linearized cross-subsystem lifetime proof.
      if (!kernel::XThread::IsInThread() &&
          !kernel::XThread::GetCurrentFiberThread() &&
          !global_critical_region::is_held_by_current_thread()) {
        XELOGE(
            "Native system UI coordinator failure observations: "
            "service_failure_present={} service_stopping={} "
            "boot_admitted={} title_heap_ready={} source_frame_ready={} "
            "transport_stopping={} transport_retired={} transport_ready={} "
            "transport_mode={} transport_blocker={} transport_epoch={} "
            "capacity_supported={} immutable_input_supported={} "
            "capacity_state={} capacity_epoch={} stop_proof_epoch={} "
            "stop_proof_stopped={} initial_epoch={}; advisory only",
            !status.failure.empty(), status.stopping, status.boot_admitted,
            status.title_heap_ready, status.source_frame_ready,
            graphics.stopping, graphics.retired, graphics.ready,
            uint32_t(graphics.mode), uint32_t(graphics.blocker),
            graphics.backend_epoch, capacity.supported,
            capacity.immutable_input_snapshot_supported,
            uint32_t(capacity.state), capacity.backend_epoch,
            capacity.backend_stop_proof.backend_epoch(),
            capacity.backend_stop_proof.stopped(), initial.backend_epoch);
      }
      return fail(status.failure.empty()
                      ? "transport/backend stopped or startup failed"
                      : status.failure);
    }
    auto* native_kernel = kernel_state_.get();
    const auto receiver =
        kernel::NativeSystemGraphicsNotifications::Lookup(native_kernel);
    const auto ui_notifications =
        kernel::NativeSystemUiNotifications::Lookup(native_kernel);
    const auto binding = service->graphics_binding();
    if (status.boot_admitted && status.title_heap_ready &&
        status.source_frame_ready && binding &&
        binding->CheckCpuResourceContext() &&
        graphics.mode ==
            kernel::NativeSystemGraphicsTransport::Mode::kProduction &&
        graphics.ready &&
        graphics.blocker ==
            kernel::NativeSystemGraphicsTransport::Blocker::kNone &&
        graphics.backend_epoch == initial.backend_epoch && receiver &&
        receiver->IsRegistered() && ui_notifications &&
        ui_notifications->IsAccepting()) {
      service->ReportProfileIdentityRefusalOnCoordinator(kernel_state_.get(),"ForegroundReady");
      XELOGI(
          "Native system UI startup prerequisites established before "
          "foreground resume: backend_epoch={}",
          initial.backend_epoch);
      return true;
    }
    xe::threading::Sleep(std::chrono::milliseconds(5));
  }
  return fail("actual boot/shared binding/receiver prerequisites timed out");
} catch (...) {
  // Bootstrap creation may already be visible. Keep the Kernel service cohort
  // poisoned/retained; existing shutdown joins it before providers or memory.
  if (kernel_state_) {
    kernel::NativeSystemUiService::StopForKernelOrFailStop(kernel_state_.get());
  }
  XELOGE("Native system UI pre-title coordinator threw");
  return false;
}

bool Emulator::StartNativeSystemFirstRecordProbeBeforeTitle() {
  if (!kernel_state_ || !file_system_ ||
      cvars::native_xui_runtime_plan.empty() ||
      cvars::native_system_first_record_report.empty() ||
      cvars::native_guide_bootstrap_probe || cvars::native_xui_probe ||
      cvars::native_xui_render_probe || cvars::native_guide_scene_probe ||
      cvars::native_hud_controller_probe || cvars::native_xui_target_probe ||
      cvars::native_system_device_binding_probe ||
      cvars::native_gpu_context_probe || cvars::native_guide_host_probe ||
      cvars::native_guide_real_time_probe || cvars::native_frame_lease_probe ||
      cvars::native_frame_execute_probe) {
    XELOGE(
        "Native first-record diagnostic requires its own plan/report and "
        "an installed native root without manual scene diagnostics");
    return false;
  }
  auto root_path =
      PrepareInstalledNativeSystemRoot(*file_system_, *kernel_state_);
  if (!root_path) {
    return false;
  }
  std::shared_ptr<kernel::NativeSystemUiDiagnosticObservation> diagnostic =
      kernel::NativeSystemUiFirstRecordProbe::Create(
      kernel_state_.get(), cvars::native_system_first_record_report);
  if (!diagnostic) {
    XELOGE("Native first-record diagnostic could not reserve backend/report");
    return false;
  }
  if (!cvars::native_file_io_contract_report.empty()) {
    diagnostic = kernel::WrapFileIoContractProbe(
        kernel_state_.get(), std::move(diagnostic),
        cvars::native_file_io_contract_report);
    if (!diagnostic) {
      XELOGE("Actual-Kernel file-I/O diagnostic report admission failed");
      return false;
    }
  }
  kernel::NativeSystemUiService::Config config;
  config.kernel = kernel_state_.get();
  const auto prepared = title_execution_state_.snapshot();
  const auto prepared_module = kernel_state_->GetExecutableModule();
  if (!OwnsTitleExecution(kernel_state_.get()) || !prepared_module ||
      prepared.phase != kernel::TitleExecutionState::Phase::kPreparing ||
      !main_thread_ || !main_thread_->suspend_count() ||
      prepared.hmodule != prepared_module->hmodule_ptr() ||
      prepared.main_thread_id != main_thread_->thread_id()) {
    XELOGE("Native system UI requires its actual suspended prepared Title");
    return false;
  }
  config.prepared_title = {prepared.generation, prepared.hmodule,
                           prepared_module->load_generation(),
                           prepared.main_thread_id};
  config.native_root_guest_path = std::move(*root_path);
  config.validated_plan_path = cvars::native_xui_runtime_plan;
  config.diagnostic = std::move(diagnostic);
  const auto service = kernel::NativeSystemUiService::Create(std::move(config));
  if (!service || !service->Start()) {
    XELOGE("Native first-record diagnostic service bootstrap refused");
    return false;
  }
  // Native startup/notification registration precedes the title's D3D video
  // notifications. The real bootstrap then waits for the original foreground
  // to run before calling the public native Guide API in its SYSTEM context.
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(12);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto status = service->snapshot();
    if (!status.failure.empty() || status.stopping) {
      XELOGE("Native first-record startup failed: {}", status.failure);
      service->BeginStop();
      return false;
    }
    const auto notifications =
        kernel::NativeSystemGraphicsNotifications::Lookup(kernel_state_.get());
    if (status.diagnostic_boot_observed && status.title_heap_ready &&
        notifications && notifications->IsRegistered()) {
      return true;
    }
    xe::threading::Sleep(std::chrono::milliseconds(5));
  }
  XELOGE("Native first-record startup/graphics registration timed out");
  service->BeginStop();
  return false;
}

bool Emulator::PlayBootAnimation() {
  auto title = kernel_state_->GetExecutableModule();
  // A launched boot animation is the title itself.
  if (title->is_dll_module() && !title->entry_point()) {
    return false;
  }

  auto animation =
      kernel_state_->LoadUserModule("\\Device\\Flash\\bootanim.xex");
  if (!animation) {
    XELOGE("The boot animation isn't in the system files");
    return false;
  }
  if (XFAILED(kernel_state_->FinishLoadingUserModule(animation))) {
    XELOGE("Failed to initialize the boot animation");
    kernel_state_->UnloadUserModule(animation);
    return false;
  }
  auto xboxkrnl =
      kernel_state_->GetKernelModule<kernel::xboxkrnl::XboxkrnlModule>(
          "xboxkrnl.exe");
  auto animation_thread =
      xboxkrnl->StartBootAnimation(animation, /*main_thread=*/false);
  if (!animation_thread) {
    kernel_state_->UnloadUserModule(animation);
    return false;
  }

  uint32_t logo = 0;
  title->GetOptHeader(XEX_HEADER_XBOX360_LOGO, &logo);
  const uint32_t first_frame = xe::logging::GetFrameNumber();
  // Does what xam's title startup routine does before the entry point.
  auto loader = kernel::object_ref<kernel::XHostThread>(new kernel::XHostThread(
      kernel_state_.get(), 128 * 1024, 0,
      [this, xboxkrnl, animation, animation_thread, logo, first_frame,
       main_thread = main_thread_]() {
        // Its startup clears an end request made before its first frame.
        uint64_t timeout = static_cast<uint64_t>(-100000ll);
        while (xe::logging::GetFrameNumber() == first_frame &&
               animation_thread->Wait(3, 1, 0, &timeout) == X_STATUS_TIMEOUT) {
        }
        if (logo) {
          auto header =
              memory_->TranslateVirtual<const xex2_opt_ms_logo*>(logo);
          constexpr uint32_t kLogoOffset = offsetof(xex2_opt_ms_logo, logo);
          if (header->section_size > kLogoOffset) {
            xboxkrnl->SetBootAnimationLogo(logo + kLogoOffset,
                                           header->logo_size);
          }
        }
        xboxkrnl->EndBootAnimation(0);
        kernel_state_->UnloadUserModule(animation);
        main_thread->Resume();
        return 0;
      },
      0, true));
  loader->set_name("Boot Animation Loader");
  if (XFAILED(loader->Create())) {
    XELOGE("Could not create the boot animation loader thread");
    animation_thread->Terminate(0);
    kernel_state_->UnloadUserModule(animation);
    return false;
  }
  animation_thread->Resume();
  return true;
}

void Emulator::SetupAgain(
    const kernel::xam::ProfileRelaunchRoster& relaunch_roster) {
  const X_STATUS result =
      SetupInternal(nullptr, nullptr, require_cpu_backend_, nullptr, nullptr,
                    nullptr, &relaunch_roster);
  if (XFAILED(result)) {
    xe::FatalError(
        fmt::format("Failed to set the emulator up again: {:08X}", result));
  }
  MountStandardDrives();
}

void Emulator::ResetTitleState() {
  title_id_ = std::nullopt;
  title_name_ = "";
  title_version_ = "";
  display_window_->SetIcon(nullptr, 0);
}

X_STATUS Emulator::PrepareLaunch(const std::filesystem::path& path,
                                 std::string_view module_path,
                                 XDeploymentType detected_type,
                                 const vfs::Device* package) {
  if(!RetireTitleCaches(true))return vfs::HostStorageError(
      std::make_error_code(std::errc::device_or_resource_busy));
  // Per-title config has been applied by now and no guest code has been
  // translated yet, which is the only window where this can be picked up.
  processor_->RefreshTraceCountsEnabled();

  if (input_system_) {
    input_system_->ResetKeystrokes();
  }

  // Refresh the actual managed Content child through its common producer.
  // A busy/foreign/replaced view is preserved, with a truthful diagnostic.
  const auto refreshed=kernel_state_->content_manager()->RefreshManagedContentView("hdd");
  if(XFAILED(refreshed))XELOGW("Managed HDD Content refresh unavailable: {:08X}",refreshed);

#if XE_PLATFORM_WIN32
  // The files of an installed system update.
  for (const auto& [mount_path, folder] :
       {std::pair{"\\Device\\Flash", "flash"},
        std::pair{"\\Device\\Harddisk0\\SystemExtPartition", "sysext"},
        std::pair{"\\Device\\Harddisk0\\SystemAuxPartition", "sysaux"}}) {
    const auto host_path = system_files_path() / folder;
    if (file_system_->GetDevice(mount_path) ||
        !std::filesystem::is_directory(host_path)) {
      continue;
    }
    auto device =
        std::make_unique<vfs::HostPathDevice>(mount_path, host_path, true);
    if (device->SetStorageVolume(filesystem::ConsoleStorageVolume::InstalledSystem()) && device->Initialize()) {
      file_system_->RegisterDevice(std::move(device));
    }
  }
#else
  const auto image =
      installed_system_source_ ? installed_system_source_->snapshot() : nullptr;
  if (!image || !image->valid() ||
      mounted_system_generation_ != image->generation()) {
    return X_STATUS_UNSUCCESSFUL;
  }
#endif
  // \SystemRoot is the flash, where titles find the system fonts.
  std::string system_root;
  if (file_system_->GetDevice("\\Device\\Flash") &&
      !file_system_->FindSymbolicLink("\\SystemRoot", system_root)) {
    file_system_->RegisterSymbolicLink("\\SystemRoot", "\\Device\\Flash");
  }

  // Raw cache metadata is installed later from the exact launch product.
  // Unsupported/unidentified products have no stale raw-device fallback.

  ResetTitleState();

  // Allow xam to request module loads.
  auto xam = kernel_state()->GetKernelModule<kernel::xam::XamModule>("xam.xex");

  XELOGI("Loading module {}", module_path);
  auto module = kernel_state_->LoadUserModule(module_path);
  if (!module) {
    XELOGE("Failed to load user module {}",
           xe::strip_pii(xe::path_to_utf8(path)));
    return X_STATUS_NOT_FOUND;
  }

  if (!module->is_executable()) {
    kernel_state_->UnloadUserModule(module, false);
    XELOGE("Failed to load user module {}",
           xe::strip_pii(xe::path_to_utf8(path)));
    return X_STATUS_NOT_SUPPORTED;
  }

  // Capture license authority only from the Device that supplied this
  // executable. An update can change title data, not the selected base mount.
  const uint32_t base_title_id = module->title_id();
  const auto* launch_package =
      dynamic_cast<const vfs::XContentContainerDevice*>(package);
  const auto* launch_entry =
      launch_package ? file_system_->ResolvePath(module_path) : nullptr;
  const uint32_t package_mask =
      launch_package && launch_entry && launch_entry->device() == launch_package &&
              base_title_id && base_title_id == launch_package->title_id()
          ? launch_package->unrestricted_license_mask()
          : 0;

  X_RESULT result = kernel_state_->ApplyTitleUpdate(module);
  if (XFAILED(result)) {
    XELOGE("Failed to apply title update! Cannot run module {}",
           xe::strip_pii(xe::path_to_utf8(path)));
    return result;
  }

  result = kernel_state_->FinishLoadingUserModule(module);
  if (XFAILED(result)) {
    XELOGE("Failed to initialize user module {}",
           xe::strip_pii(xe::path_to_utf8(path)));
    return result;
  }
  // A XeFu build calls into the modules it imports from without checking they
  // loaded.
  if (module->title_id() == kXeFuTitleId) {
    const auto& missing = module->xex_module()->missing_import_libraries();
    if (!missing.empty()) {
      XELOGE("XeFu needs {} in {}", missing.front(),
             xe::strip_pii(xe::path_to_utf8(path.parent_path())));
      ReportMissingXeFuFile(missing.front());
      return X_STATUS_DLL_NOT_FOUND;
    }
  }
  // Grab the current title ID.
  xex2_opt_execution_info* info = nullptr;
  uint32_t workspace_address = 0;
  module->GetOptHeader(XEX_HEADER_EXECUTION_INFO, &info);

  kernel_state_->memory()
      ->LookupHeapByType(false, 0x1000)
      ->Alloc(module->workspace_size(), 0x1000,
              kMemoryAllocationReserve | kMemoryAllocationCommit,
              kMemoryProtectRead | kMemoryProtectWrite, false,
              &workspace_address);

  {
    std::lock_guard<std::mutex> lock(running_xbe_mutex_);
    running_xbe_.reset();
  }
  if (!info) {
    title_id_ = 0;
    current_disc_number_ = 0;
  } else {
    title_id_ = info->title_id;
    current_disc_number_ = info->disc_number;
    auto title_version = info->version();
    if (title_version.value != 0) {
      title_version_ = format_version(title_version);
    }
  }

  if (title_id_ == kXeFuTitleId) {
    // A signed-in profile has its own saves, and the console's MAC address,
    // which some games encrypt them with, follows the same profile. They are
    // ready before the Compatibility device reads its folder. Without a folder
    // of its own the launch reads the shared saves.
    const uint64_t xuid = kernel_state_->xconfig()->owner_xuid();
    const auto saves =
        xuid ? vfs::PrepareXboxOriginalSaves(compatibility_path(), xuid)
             : std::filesystem::path();
    auto compatibility_device = std::make_unique<vfs::HostPathDevice>(
        "\\Device\\Harddisk0\\Partition1\\Compatibility", compatibility_path(),
        false);
    if (compatibility_device->Initialize()) {
      file_system_->RegisterDevice(std::move(compatibility_device));
    }
    if (!saves.empty()) {
      auto saves_device = std::make_unique<vfs::HostPathDevice>(
          "\\Device\\Harddisk0\\Partition1\\Compatibility\\Xbox1\\UDATA", saves,
          false);
      if (saves_device->Initialize()) {
        file_system_->RegisterDevice(std::move(saves_device));
      }
    }
    // xbox.xex and the XeFu builds, which XeFu also writes its config.bin to.
    auto system_device = std::make_unique<vfs::HostPathDevice>(
        "\\Device\\Harddisk0\\SystemPartition\\Compatibility", xefu_path(),
        false);
    if (system_device->Initialize()) {
      file_system_->RegisterDevice(std::move(system_device));
    }
    // The original Xbox game is the disc in the drive, which D: names.
    if (!xbox_disc_path_.empty()) {
      auto disc_device = CreateVfsDevice(xbox_disc_path_, "\\Device\\Cdrom0");
      if (disc_device && disc_device->Initialize()) {
        file_system_->RegisterDevice(std::move(disc_device));
        file_system_->UnregisterSymbolicLink(kDefaultPartitionSymbolicLink);
        file_system_->RegisterSymbolicLink(kDefaultPartitionSymbolicLink,
                                           "\\Device\\Cdrom0");
      }
    }
  }

  // Try and load the resource database (xex only).
  if (module->title_id()) {
    auto title_id = fmt::format("{:08X}", module->title_id());

    const auto db = kernel_state_->module_xdbf(module);

    game_info_database_ =
        std::make_unique<kernel::util::GameInfoDatabase>(db.get());
    kernel_state_->xam_state()->LoadSpaInfo(db.get());

    if (game_info_database_->IsValid()) {
      title_name_ = game_info_database_->GetTitleName(static_cast<XLanguage>(
          kernel_state_->xconfig()->ReadSetting<uint32_t>(
              kernel::XCONFIG_USER_CATEGORY, kernel::XCONFIG_USER_LANGUAGE)));
      XELOGI("Title name: {}", title_name_);

      // Show achievments data
      const std::vector<kernel::util::GameInfoDatabase::Achievement>
          achievement_list = game_info_database_->GetAchievements();
      {
        std::string body;
        for (const kernel::util::GameInfoDatabase::Achievement& entry :
             achievement_list) {
          body += fmt::format("  [{}] {} ({}g) — {}: {}\n", entry.id,
                              entry.label, entry.gamerscore,
                              GetAchievementTypeName(
                                  kernel::xam::GetAchievementType(entry.flags)),
                              entry.description);
        }
        XELOGI("-- ACHIEVEMENTS ({}) --\n{}", achievement_list.size(), body);
      }

      const std::vector<kernel::util::GameInfoDatabase::Property>
          properties_list = game_info_database_->GetProperties();
      {
        // 4D5307DC SPA contains a lot of properties, limit to log.
        const auto properties_list_limit =
            properties_list | std::views::take(150);
        std::string body;
        for (const kernel::util::GameInfoDatabase::Property& entry :
             properties_list_limit) {
          body += fmt::format(
              "  {:08X} [{} bytes{}] {}\n", entry.id, entry.data_size,
              entry.is_matchmaking ? ", matchmaking" : "",
              string_util::remove_eol(string_util::trim(entry.description)));
        }
        XELOGI("-- PROPERTIES ({}{}) --\n{}", properties_list_limit.size(),
               properties_list.size() > properties_list_limit.size()
                   ? fmt::format(" of {}", properties_list.size())
                   : "",
               body);
      }

      const std::vector<kernel::util::GameInfoDatabase::Context> contexts_list =
          game_info_database_->GetContexts();
      {
        std::string body;
        for (const kernel::util::GameInfoDatabase::Context& entry :
             contexts_list) {
          body += fmt::format(
              "  {:08X} [default={}, max={}{}] {}\n", entry.id,
              entry.default_value, entry.max_value,
              entry.is_matchmaking ? ", matchmaking" : "",
              string_util::remove_eol(string_util::trim(entry.description)));
        }
        XELOGI("-- CONTEXTS ({}) --\n{}", contexts_list.size(), body);
      }

      const std::vector<kernel::util::GameInfoDatabase::StatsView> stats_views =
          game_info_database_->GetStatsViews();
      {
        // 4D5307EA SPA contains a lot of stats, limit to log.
        const auto stats_views_limit = stats_views | std::views::take(100);
        std::string body;
        for (const kernel::util::GameInfoDatabase::StatsView& entry :
             stats_views_limit) {
          std::string flags;
          auto add = [&](bool b, const char* tag) {
            if (b) {
              if (!flags.empty()) {
                flags += ",";
              }
              flags += tag;
            }
          };
          add(entry.view.skilled, "skilled");
          add(entry.view.arbitrated, "arbitrated");
          add(entry.view.hidden, "hidden");
          add(entry.view.team_view, "team");
          add(entry.view.online_only, "online_only");
          body += fmt::format(
              "  {:08X} [{}{}{}] {}\n", entry.view.id,
              kernel::xam::GetViewTypeName(entry.view.view_type),
              flags.empty() ? "" : ", ", flags,
              string_util::remove_eol(string_util::trim(entry.view.name)));
        }
        XELOGI("-- STATS VIEWS ({}{}) --\n{}", stats_views_limit.size(),
               stats_views.size() > stats_views_limit.size()
                   ? fmt::format(" of {}", stats_views.size())
                   : "",
               body);
      }

      const std::vector<kernel::util::GameInfoDatabase::PresenceMode>
          presence_modes = game_info_database_->GetPresenceModes();
      {
        std::string body;
        for (const kernel::util::GameInfoDatabase::PresenceMode& entry :
             presence_modes) {
          body += fmt::format("  ctx={}: {} contexts, {} properties\n",
                              entry.context_value,
                              entry.property_bag.contexts.size(),
                              entry.property_bag.properties.size());
        }
        XELOGI("-- PRESENCE MODES ({}) --\n{}", presence_modes.size(), body);
      }

      auto icon_block = game_info_database_->GetIcon();
      if (!icon_block.empty()) {
        display_window_->SetIcon(icon_block.data(), icon_block.size());
      }
    }
  }

  // XeFu goes by the original Xbox game it runs.
  if (title_id_ == kXeFuTitleId && xbox_game_) {
    if (!xbox_game_->title_name.empty()) {
      title_name_ = xbox_game_->title_name;
    }
    if (display_window_ && !xbox_game_->icon_png.empty()) {
      display_window_->SetIcon(xbox_game_->icon_png.data(),
                               xbox_game_->icon_png.size());
    }
  }

  // xbox.xex only relaunches into the XeFu build it picks, which loads the
  // same storage.
  const bool xefu_dispatcher =
      title_id_ == kXeFuTitleId &&
      IsXeFuDispatcher(vfs::ExtractXexMetadata(
          reinterpret_cast<const uint8_t*>(module->xex_header()),
          module->xex_header()->header_size));

  const auto cache_status=PrepareTitleCaches();
  if(XFAILED(cache_status))return cache_status;

  // Initialize shader storage asynchronously - pipeline compilation happens in
  // background while the game goes through its normal startup (loading screens,
  // intro videos, etc.). With async_shader_compilation enabled, draws are
  // skipped until pipelines are ready, so this is safe. By the time actual
  // gameplay starts, most cached pipelines should be compiled.
  if (graphics_system_ && !xefu_dispatcher) {
    // XeFu's shaders come from the original Xbox game it runs, its own without
    // one.
    const uint32_t storage_title_id = game_config_title_id();
    graphics_system_->InitializeShaderStorage(
        cache_root_, storage_title_id ? storage_title_id : title_id_.value(),
        false, [this]() { on_shader_storage_initialization(true); },
        [this]() { on_shader_storage_initialization(false); });
  }

  const uint32_t license_config_title =
      base_title_id == kXeFuTitleId ? game_config_title_id() : base_title_id;
  const auto content_config =
      config::ResolveTitleContentConfig(license_config_title);
  SetDeploymentType(detected_type, content_config.media_type);
  const kernel::TitleExecutionState::Content content{
      kernel_state_->deployment_type_, package_mask, content_config.license_mask};

  auto main_thread = kernel_state_->LaunchModule(module);
  if (!main_thread) {
    ResetTitleState();
    return X_STATUS_UNSUCCESSFUL;
  }
  main_thread_ = main_thread;
  const uint64_t generation = title_execution_state_.snapshot().generation;
  if (!title_execution_state_.SetPreparedIdentity(generation, title_id_.value(),
                                                  module->hmodule_ptr(),
                                                  main_thread_->thread_id(),
                                                  content)) {
    ResetTitleState();
    return X_STATUS_UNSUCCESSFUL;
  }
  main_thread_->set_title_execution_identity(generation, module->hmodule_ptr());
  title_execution_owner_.store(kernel_state_.get(), std::memory_order_release);
  on_launch(title_id_.value(), title_name_);

  // Plugins must be loaded after calling LaunchModule() and
  // FinishLoadingUserModule() which will apply TUs and patching to the main
  // xex.
  if (cvars::allow_plugins) {
    if (plugin_loader_->IsAnyPluginForTitleAvailable(title_id_.value(),
                                                     module->hash().value())) {
      plugin_loader_->LoadTitlePlugins(title_id_.value(),
                                       module->hash().value());
    }
  }

  return X_STATUS_SUCCESS;
}

}  // namespace xe
