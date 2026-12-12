/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/emulator_window.h"
#include <wx/choicdlg.h>
#include <wx/modalhook.h>
#include <wx/timer.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <sstream>
#include <thread>
#include "third_party/imgui/imgui.h"
#include "third_party/stb/stb_image_write.h"
#include "third_party/tomlplusplus/toml.hpp"
#include "xenia/app/discord/discord_presence.h"
#include "xenia/app/game_compat_db.h"
#include "xenia/app/game_title_db.h"
#include "xenia/base/assert.h"
#include "xenia/base/clock.h"
#include "xenia/base/cvar.h"
#include "xenia/base/debugging.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/host_metadata_writer.h"
#include "xenia/base/logging.h"
#include "xenia/base/native_system_ui_trace.h"
#include "xenia/base/platform.h"
#include "xenia/base/profiling.h"
#include "xenia/base/system.h"
#include "xenia/base/threading.h"
#include "xenia/config.h"
#include "xenia/ui/advanced_settings_dialog_wx.h"
#include "xenia/ui/game_list_panel_wx.h"
#include "xenia/ui/game_scan_progress_dialog_wx.h"
#include "xenia/ui/imgui_audio_dialog.h"
#include "xenia/ui/imgui_confirm_dialog.h"
#include "xenia/ui/imgui_context_menu.h"
#include "xenia/ui/imgui_debug_dialog.h"
#include "xenia/ui/imgui_performance_dialog.h"
#include "xenia/ui/imgui_postprocessing_dialog.h"
#include "xenia/ui/install_progress_dialog_wx.h"
#include "xenia/ui/profile_dialogs.h"
#include "xenia/ui/profile_editor_dialog_wx.h"
#include "xenia/ui/quick_settings_dialog_wx.h"
#include "xenia/ui/system_files_installer_wx.h"
#include "xenia/ui/windowed_app_wx.h"
#include "xenia/vfs/devices/disc_zarchive_device.h"
#include "xenia/vfs/devices/xcontent_container_device.h"

#if XE_PLATFORM_WIN32
#include <uxtheme.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if XE_PLATFORM_LINUX
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
// X11 headers
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
// Undefine X11 macros that conflict with our code
#ifdef None
#undef None
#endif
#ifdef Success
#undef Success
#endif
#ifdef CursorShape
#undef CursorShape
#endif
#ifdef Status
#undef Status
#endif
#ifdef Bool
#undef Bool
#endif
// XI.h (transitively included by XTest) defines Absolute=1 which collides
// with wxLayoutConstraints::Absolute().
#ifdef Absolute
#undef Absolute
#endif
// Undefine X11 macros that conflict with wx event constants
#ifdef KeyPress
#undef KeyPress
#endif
#ifdef KeyRelease
#undef KeyRelease
#endif
#ifdef FocusIn
#undef FocusIn
#endif
#ifdef FocusOut
#undef FocusOut
#endif
#ifdef FontChange
#undef FontChange
#endif
#ifdef Expose
#undef Expose
#endif
#endif

#if XE_PLATFORM_MAC
#include <sys/sysctl.h>
#endif

#include <wx/aboutdlg.h>
#include <wx/arrstr.h>
#include <wx/aui/auibar.h>
#include <wx/aui/framemanager.h>
#include <wx/button.h>
#include <wx/choice.h>
#include <wx/config.h>
#include <wx/dcmemory.h>
#include <wx/dialog.h>
#include <wx/generic/aboutdlgg.h>
#include <wx/graphics.h>
#include <wx/hyperlink.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/log.h>
#include <wx/mstream.h>
#include <wx/wfstream.h>
#include <wx/panel.h>
#include <wx/progdlg.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/slider.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/textdlg.h>
#include "embedded_app_icon.h"
#include "embedded_icons.h"
#include "xenia/apu/apu_flags.h"
#include "xenia/apu/audio_system.h"
#include "xenia/cpu/backend/backend.h"
#include "xenia/cpu/processor.h"
#include "xenia/emulator.h"
#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/hid/input_system.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/kernel/xam/profile_manager.h"
#include "xenia/kernel/xam/stock_avatar_presets.h"
#include "xenia/kernel/xam/xam_launch_contract.h"
#include "xenia/kernel/xam/xam_module.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/ui/file_picker.h"
#include "xenia/ui/gamepad_ui_input.h"
#include "xenia/ui/graphics_provider.h"
#include "xenia/ui/imgui_dialog.h"
#include "xenia/ui/imgui_drawer.h"
#include "xenia/ui/imgui_host_notification.h"
#include "xenia/ui/immediate_drawer.h"
#include "xenia/ui/menu_item_wx.h"
#include "xenia/ui/presenter.h"
#include "xenia/ui/ui_event.h"
#include "xenia/ui/virtual_key.h"
#include "xenia/ui/window_wx.h"

// version.h is autogenerated by xenia-build.py into the CMake binary dir.
#include "version.h"

DECLARE_bool(debug);
DECLARE_path(target);
DECLARE_bool(native_system_ui);
DECLARE_bool(in_process_title_relaunch);
DECLARE_bool(discord);

DECLARE_string(hid);
DECLARE_string(gpu);
DECLARE_string(apu);

DECLARE_string(config);

DEFINE_transient_bool(return_to_ui, false,
                      "Return to UI process when game exits. Set automatically "
                      "when launching from UI.",
                      "General");

DEFINE_bool(boot_to_dashboard, false,
            "Start the installed dashboard after the boot animation instead of "
            "showing the game list, and go back to the dashboard when a title "
            "exits.",
            "General");

DEFINE_bool(fullscreen, false, "Whether to launch the emulator in fullscreen.",
            "Display");

DEFINE_bool(guide_button, true,
            "Allow Guide to open the legacy host context menu. Native Guide "
            "routing and its owned fallback are independent.", "UI");

DEFINE_string(
    postprocess_antialiasing, "",
    "Post-processing anti-aliasing effect to apply to the image output of the "
    "game.\n"
    "Using post-process anti-aliasing is heavily recommended when AMD "
    "FidelityFX Contrast Adaptive Sharpening or Super Resolution 1.0 is "
    "active.\n"
    "Use: [none, fxaa, fxaa_extreme]\n"
    " none (or any value not listed here):\n"
    "  Don't alter the original image.\n"
    " fxaa:\n"
    "  NVIDIA Fast Approximate Anti-Aliasing 3.11, normal quality preset (12)."
    "\n"
    " fxaa_extreme:\n"
    "  NVIDIA Fast Approximate Anti-Aliasing 3.11, extreme quality preset "
    "(39).",
    "Display");
DEFINE_string(
    postprocess_scaling_and_sharpening, "",
    "Post-processing effect to use for resampling and/or sharpening of the "
    "final display output.\n"
    "Use: [bilinear, cas, fsr]\n"
    " bilinear (or any value not listed here):\n"
    "  Original image at 1:1, simple bilinear stretching for resampling.\n"
    " cas:\n"
    "  Use AMD FidelityFX Contrast Adaptive Sharpening (CAS) for sharpening "
    "at scaling factors of up to 2x2, with additional bilinear stretching for "
    "larger factors.\n"
    " fsr:\n"
    "  Use AMD FidelityFX Super Resolution 1.0 (FSR) for highest-quality "
    "upscaling, or AMD FidelityFX Contrast Adaptive Sharpening for sharpening "
    "while not scaling or downsampling.\n"
    "  For scaling by factors of more than 2x2, multiple FSR passes are done.",
    "Display");
DEFINE_double(
    postprocess_ffx_cas_additional_sharpness,
    xe::ui::Presenter::GuestOutputPaintConfig::kCasAdditionalSharpnessDefault,
    "Additional sharpness for AMD FidelityFX Contrast Adaptive Sharpening "
    "(CAS), from 0 to 1.\n"
    "Higher is sharper.",
    "Display");
DEFINE_uint32(
    postprocess_ffx_fsr_max_upsampling_passes,
    xe::ui::Presenter::GuestOutputPaintConfig::kFsrMaxUpscalingPassesMax,
    "Maximum number of upsampling passes performed in AMD FidelityFX Super "
    "Resolution 1.0 (FSR) before falling back to bilinear stretching after the "
    "final pass.\n"
    "Each pass upscales only to up to 2x2 the previous size. If the game "
    "outputs a 1280x720 image, 1 pass will upscale it to up to 2560x1440 "
    "(below 4K), after 2 passes it will be upscaled to a maximum of 5120x2880 "
    "(including 3840x2160 for 4K), and so on.\n"
    "This variable has no effect if the display resolution isn't very high, "
    "but may be reduced on resolutions like 4K or 8K in case the performance "
    "impact of multiple FSR upsampling passes is too high, or if softer edges "
    "are desired.\n"
    "The default value is the maximum internally supported by Xenia.",
    "Display");
DEFINE_double(
    postprocess_ffx_fsr_sharpness_reduction,
    xe::ui::Presenter::GuestOutputPaintConfig::kFsrSharpnessReductionDefault,
    "Sharpness reduction for AMD FidelityFX Super Resolution 1.0 (FSR), in "
    "stops.\n"
    "Lower is sharper.",
    "Display");
// Dithering to 8bpc is enabled by default since the effect is minor, only
// effects what can't be shown normally by host displays, and nothing is changed
// by it for 8bpc source without resampling.
DEFINE_bool(
    postprocess_dither, true,
    "Dither the final image output from the internal precision to 8 bits per "
    "channel so gradients are smoother.\n"
    "On a 10bpc display, the lower 2 bits will still be kept, but noise will "
    "be added to them - disabling may be recommended for 10bpc, but it "
    "depends on the 10bpc displaying capabilities of the actual display used.",
    "Display");

#if XE_PLATFORM_LINUX
DEFINE_bool(
    use_mangohud, false,
    "Enable MangoHUD overlay when launching games in separate processes.\n"
    "MangoHUD must be installed on your system for this to work.",
    "Linux");
DEFINE_bool(use_gamemode, false,
            "Use Feral GameMode when launching games in separate processes.\n"
            "GameMode must be installed on your system for this to work.",
            "Linux");
#endif
#if XE_PLATFORM_MAC
DEFINE_bool(
    use_metal_hud, false,
    "Enable the Metal performance HUD (MTL_HUD_ENABLED=1) when launching "
    "games in separate processes.",
    "MacOS");
DEFINE_bool(
    use_rosetta, false,
    "Launch games under Rosetta 2 (x86_64) instead of native arm64.\n"
    "Only meaningful on Apple Silicon hosts running a universal app bundle.",
    "MacOS");
#endif
DEFINE_bool(disable_game_window_mouse, false,
            "Disables mouse interactions in the game window, including "
            "double-click to fullscreen and right-click context menu.",
            "General");

namespace xe {
namespace app {

struct WxToolbarState {
  ::wxAuiToolBar* toolbar = nullptr;
  wxBitmapBundle open_bundle;
  wxBitmapBundle back_bundle;
  wxBitmapBundle profile_default_bundle;
  wxBitmapBundle audio_no_bundle;
  wxBitmapBundle audio_low_bundle;
  wxBitmapBundle audio_mid_bundle;
  wxBitmapBundle audio_full_bundle;
  wxStaticBitmap* audio_icon = nullptr;
  wxSlider* audio_slider = nullptr;
  // Per-subtype controller icons; picked by RefreshControllerToolbar.
  wxBitmapBundle controller_empty_bundle;
  wxBitmapBundle controller_gamepad_bundle;
  wxBitmapBundle controller_wheel_bundle;
  wxBitmapBundle controller_guitar_bundle;
  wxBitmapBundle controller_drum_bundle;
  wxBitmapBundle controller_keyboard_bundle;
  wxBitmapBundle controller_arcade_stick_bundle;
  wxBitmapBundle controller_flight_stick_bundle;
  wxBitmapBundle controller_dance_pad_bundle;
  wxStaticText* profile_label = nullptr;
};

// wx invokes Enter/Exit at the actual ShowModal boundary, including native
// GTK file/dir choosers which do not set wxDialog::IsModal. This records only
// dialogs owned by this exact main frame; no process/global window walk.
class HostLifecycleModalHook final : public wxModalDialogHook {
 public:
  HostLifecycleModalHook(Emulator& emulator, wxFrame* frame,
                         std::function<void()> next)
      : emulator_(emulator), frame_(frame), next_(std::move(next)) {
    Register();
  }
  bool RequestCancelInnermost() {
    if (active_.empty()) {
      return false;
    }
    auto& last = active_.back();
    if (!last.cancel_requested) {
      auto* dialog = last.dialog;
      // A GTK file chooser may enter both its override and wxDialog's base
      // ShowModal. Mark every matching real scope before the one real cancel.
      for (auto& entry : active_) {
        if (entry.dialog == dialog) {
          entry.cancel_requested = true;
        }
      }
      dialog->EndModal(wxID_CANCEL);
    }
    return true;  // Active scope observed, not modal completion.
  }

 protected:
  int Enter(wxDialog* dialog) override {
    auto* parent = dialog ? dialog->GetParent() : nullptr;
    while (parent && parent != frame_) {
      parent = parent->GetParent();
    }
    if (parent != frame_) {
      return wxID_NONE;
    }
    if (emulator_.LifecycleClosing()) {
      return wxID_CANCEL;  // Before entry; retain nothing.
    }
    try {
      active_.push_back({dialog, false});
    } catch (...) {
      return wxID_CANCEL;
    }
    return wxID_NONE;
  }
  void Exit(wxDialog* dialog) override {
    const auto found = std::find_if(
        active_.rbegin(), active_.rend(),
        [dialog](const Entry& entry) { return entry.dialog == dialog; });
    if (found == active_.rend()) {
      return;
    }
    active_.erase(std::next(found).base());
    // Exit is the actual wx ShowModal return guard. Its stack dialog is still
    // alive. A deferred next cancellation does not retain that dialog pointer.
    if (emulator_.LifecycleClosing()) {
      next_();
    }
  }

 private:
  struct Entry {
    wxDialog* dialog;
    bool cancel_requested;
  };
  Emulator& emulator_;
  wxFrame* frame_;
  std::function<void()> next_;
  std::vector<Entry> active_;
};
class EmulatorWindow::HostPopupScope final {
 public:
  HostPopupScope(EmulatorWindow& owner, wxMenu& menu)
      : owner_(owner),
        previous_(owner.lifecycle_popup_),
        previous_cancel_(owner.lifecycle_popup_cancel_requested_) {
    owner_.lifecycle_popup_ = &menu;
    owner_.lifecycle_popup_cancel_requested_ = false;
  }
  ~HostPopupScope() {
    owner_.lifecycle_popup_ = previous_;
    owner_.lifecycle_popup_cancel_requested_ = previous_cancel_;
    if (owner_.emulator_->LifecycleClosing()) {
      owner_.ScheduleOwnedHostUiDismissal();
    }
  }

 private:
  EmulatorWindow& owner_;
  wxMenu* previous_;
  bool previous_cancel_;
};

namespace {

std::optional<kernel::xam::ProfileManager::ProfileCreationResult>
ShowLocalProfileCreation(wxWindow* parent, Emulator& emulator, bool migrate) {
  auto producer = emulator.AdmitLifecyclePreparation();
  if (!producer) {
    return {};
  }
  using namespace kernel::xam;
  auto* state = emulator.kernel_state();
  auto* manager = state && state->xam_state()
                      ? state->xam_state()->profile_manager() : nullptr;
  if (!manager) { return {}; }
  std::error_code resource_error;
  const auto& installed = emulator.installed_system_source();
  const auto presets = installed
      ? StockAvatarPresets::Capture(installed->snapshot(), resource_error)
      : nullptr;
  wxDialog dialog(parent, wxID_ANY, _("Create profile"));
  auto* layout = new wxBoxSizer(wxVERTICAL);
  layout->Add(new wxStaticText(&dialog, wxID_ANY, _("Gamertag")),
              0, wxLEFT | wxRIGHT | wxTOP, 12);
  auto* name = new wxTextCtrl(&dialog, wxID_ANY);
  name->SetMaxLength(15);
  layout->Add(name, 0, wxEXPAND | wxALL, 12);
  layout->Add(new wxStaticText(&dialog, wxID_ANY, _("Stock avatar")),
              0, wxLEFT | wxRIGHT, 12);
  auto* avatar = new wxChoice(&dialog, wxID_ANY);
  for (uint32_t i = 0; i != StockAvatarPresets::kCount; ++i) {
    const auto* preset = presets ? presets->Get(i) : nullptr;
    const wxString body = !preset ? wxString()
        : preset->body_type == AvatarBodyType::kMale ? _("Male") : _("Female");
    avatar->Append(wxString::Format(_("Preset %u"), i + 1) +
                     (body.empty() ? wxString() : " (" + body + ")"));
  }
  avatar->SetSelection(0);
  layout->Add(avatar, 0, wxEXPAND | wxALL, 12);
  auto* preview = new wxStaticBitmap(&dialog, wxID_ANY, wxNullBitmap,
                                      wxDefaultPosition, wxSize(64, 64));
  layout->Add(preview, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, 12);
  const auto update_preview = [presets, avatar, preview] {
    const auto* selected = presets ? presets->Get(avatar->GetSelection()) : nullptr;
    if (!selected) { return; }
    const auto& bytes = selected->preview_64_png;
    wxMemoryInputStream stream(bytes.data(), bytes.size());
    wxImage image;
    if (image.LoadFile(stream, wxBITMAP_TYPE_PNG)) {
      preview->SetBitmap(wxBitmap(image));
    }
  };
  update_preview();
  avatar->Bind(wxEVT_CHOICE, [update_preview](wxCommandEvent&) { update_preview(); });
  layout->Add(new wxStaticText(&dialog, wxID_ANY, _("Gamer picture")),
              0, wxLEFT | wxRIGHT | wxTOP, 12);
  auto* picture = new wxChoice(&dialog, wxID_ANY);
  for (uint32_t i = 0; i != 13; ++i) {
    picture->Append(wxString::Format(_("Stock picture %u"), i + 1));
  }
  picture->SetSelection(0);
  layout->Add(picture, 0, wxEXPAND | wxALL, 12);
  if (!presets) {
    layout->Add(new wxStaticText(&dialog, wxID_ANY,
        _("Stock avatars are unavailable. Check the installed system files.")),
        0, wxLEFT | wxRIGHT | wxBOTTOM, 12);
  }
  layout->Add(dialog.CreateStdDialogButtonSizer(wxOK | wxCANCEL),
              0, wxEXPAND | wxALL, 12);
  dialog.SetSizerAndFit(layout);
  dialog.SetMinSize(wxSize(380, dialog.GetSize().GetHeight()));
  dialog.CentreOnParent();
  std::optional<ProfileManager::ProfileCreationResult> created;
  dialog.Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
    const auto gamertag = name->GetValue().utf8_string();
    if (!ProfileManager::IsGamertagValid(gamertag)) {
      wxMessageBox(_("Enter a valid gamertag of up to 15 characters."),
                   _("Create profile"), wxOK | wxICON_ERROR, &dialog);
      return;
    }
    const auto result = manager->CreateProfileDetailed(
        gamertag, true, migrate, uint32_t(avatar->GetSelection()),
        uint32_t(picture->GetSelection()));
    if (!result.published) {
      wxMessageBox(_("Could not create the profile. Check installed system "
                     "files and available storage, then try again."),
                   _("Create profile"), wxOK | wxICON_ERROR, &dialog);
      return;
    }
    created = result;
    dialog.EndModal(wxID_OK);
  }, wxID_OK);
  name->SetFocus();
  if (dialog.ShowModal() != wxID_OK) { return {}; }
  if (created && !created->signed_in) {
    wxMessageBox(_("The profile was saved. Restart Afterdark to complete "
                   "sign-in before using it."),
                 _("Profile created"), wxOK | wxICON_INFORMATION, parent);
  }
  return created;
}

// Arguments that describe only the launch they were passed to, which a launch
// spawned from it doesn't inherit.
bool IsLaunchOnlyArg(std::string_view arg) {
  for (const std::string_view name :
       {"--target=", "--launch_module=", "--launch_flags=", "--launch_data=",
        "--launch_xbox_disc=", "--launch_package=",
        "--slot_bindings_passthrough=", "--boot_animation="}) {
    if (xe::utf8::starts_with(arg, name)) {
      return true;
    }
  }
  return false;
}

#if XE_PLATFORM_WIN32
// Quotes one argument the way CommandLineToArgvW reads it back, where
// backslashes before a quote escape it.
std::u16string QuoteCommandLineArg(std::u16string_view arg) {
  std::u16string quoted = u"\"";
  size_t backslashes = 0;
  for (char16_t c : arg) {
    if (c == u'\\') {
      ++backslashes;
      continue;
    }
    quoted.append(c == u'"' ? backslashes * 2 + 1 : backslashes, u'\\');
    backslashes = 0;
    quoted += c;
  }
  quoted.append(backslashes * 2, u'\\');
  quoted += u'"';
  return quoted;
}
#endif

#if XE_PLATFORM_MAC
// execv of a universal binary inherits the parent's arch; arch(1) is the
// only way to switch (e.g. Rosetta-running game spawning the native arm64
// UI back). Returns "-arm64" / "-x86_64" when a switch is needed, or null
// when default exec already picks the right slice.
const char* RosettaArchFlagIfSwitchNeeded(bool want_rosetta) {
  // arch -x86_64 fails outright on an arm64-only bundle.
  want_rosetta = want_rosetta && ExecutableHasX86_64Slice();
  int translated = 0;
  size_t sz = sizeof(translated);
  // Missing sysctl => assume native; only Rosetta children set this to 1.
  sysctlbyname("sysctl.proc_translated", &translated, &sz, nullptr, 0);
  const bool parent_rosetta = (translated != 0);
  if (parent_rosetta == want_rosetta) {
    return nullptr;
  }
  return want_rosetta ? "-x86_64" : "-arm64";
}
#endif

#if XE_PLATFORM_LINUX
// gamemoderun injects libgamemodeauto via LD_PRELOAD, which fork inherits.
// Strip it so a child spawned to drop GameMode isn't left wrapped.
void StripGameModeFromLdPreload() {
  const char* preload = getenv("LD_PRELOAD");
  if (!preload) {
    return;
  }
  std::string kept;
  std::string_view sv(preload);
  for (size_t i = 0; i < sv.size();) {
    size_t sep = sv.find_first_of(" :", i);
    size_t len = (sep == std::string_view::npos) ? sv.size() - i : sep - i;
    std::string_view tok = sv.substr(i, len);
    if (!tok.empty() && tok.find("gamemodeauto") == std::string_view::npos) {
      if (!kept.empty()) {
        kept += ':';
      }
      kept.append(tok);
    }
    i = (sep == std::string_view::npos) ? sv.size() : sep + 1;
  }
  if (kept.empty()) {
    unsetenv("LD_PRELOAD");
  } else {
    setenv("LD_PRELOAD", kept.c_str(), 1);
  }
}
#endif

// The first tool flips between "Open" (no title) and "Back" (title running).
constexpr int kToolIdOpenBack = 11000;
constexpr int kToolIdSettings = 11001;
constexpr int kToolIdProfile = 11002;
// Controller tools occupy 11010..11013 (one per guest slot).
constexpr int kToolIdControllerBase = 11010;
constexpr int kToolbarIconSize = 32;
// Smaller than the tool buttons — informative-only, paired with the slider.
constexpr int kAudioIconSize = 24;

// XINPUT_DEVSUBTYPE_* values offered as override choices. Games may check for a
// specific guitar variant, so all three are listed.
constexpr uint8_t kSelectableSubtypes[] = {0x01, 0x02, 0x03, 0x04, 0x05,
                                           0x06, 0x07, 0x0B, 0x08, 0x13};

wxString SubtypeName(uint8_t subtype) {
  switch (subtype) {
    case 0x01:
      return _("Gamepad");
    case 0x02:
      return _("Wheel");
    case 0x03:
      return _("Arcade Stick");
    case 0x04:
      return _("Flight Stick");
    case 0x05:
      return _("Dance Pad");
    case 0x06:
      return _("Guitar");
    case 0x07:
      return _("Alternate Guitar");
    case 0x0B:
      return _("Bass Guitar");
    case 0x08:
      return _("Drum Kit");
    case 0x13:
      return _("Arcade Pad");
    default:
      return _("Gamepad");
  }
}

// Subtype the guest sees for a bound device.
uint8_t EffectiveSubtype(uint8_t detected, uint8_t native_subtype,
                         const hid::InputSystem::SlotBinding& binding) {
  if (binding.subtype_override) {
    return binding.subtype_override;
  }
  return native_subtype ? native_subtype : detected;
}

// The connected devices in a slot, as "A + B".
wxString SlotDeviceNames(
    const std::vector<hid::InputSystem::SlotBinding>& bindings) {
  wxString names;
  for (const auto& binding : bindings) {
    if (!binding.driver) {
      continue;
    }
    if (!names.empty()) {
      names += wxT(" + ");
    }
    names += wxString::FromUTF8(binding.display_name);
  }
  return names;
}

// About dialog with clickable links, which the stock wxAboutBox
// (plain-text description only) cannot render.
class AboutDialog : public wxGenericAboutDialog {
 public:
  AboutDialog(const wxAboutDialogInfo& info, wxWindow* parent) {
    Create(info, parent);
  }

 protected:
  void DoAddCustomControls() override {
    auto* parent = GetCustomControlParent();
    AddControl(new wxHyperlinkCtrl(parent, wxID_ANY,
                                   "https://github.com/has207/xenia-edge",
                                   "https://github.com/has207/xenia-edge"));
    AddText(wxString::Format(_("Branch: %s\nCommit: %s\nBuild Date: %s"),
                             XE_BUILD_BRANCH, XE_BUILD_COMMIT_SHORT,
                             XE_BUILD_DATE));
    AddText("\n");
    AddLinkedLine(_("Xenia is distributed under the %s"),
                  _("BSD 3-Clause License"),
                  "https://github.com/has207/xenia-edge/blob/edge/LICENSE");
    AddText("\n");
    AddLinkedLine(_("UI font: %s (SIL Open Font License 1.1)"),
                  _("Inter by Rasmus Andersson"), "https://rsms.me/inter/");
    AddLinkedLine(_("Icons by %s"), _("Icons8"), "https://icons8.com");
  }

 private:
  // Adds a line of text where the segment marked by %s is a link to url. The
  // %s keeps the surrounding sentence one translatable phrase so translators
  // can place the link wherever grammar requires.
  void AddLinkedLine(const wxString& format, const wxString& link_label,
                     const wxString& url) {
    auto* parent = GetCustomControlParent();
    auto* row = new wxPanel(parent, wxID_ANY);
    row->SetBackgroundColour(parent->GetBackgroundColour());
    auto* sizer = new wxBoxSizer(wxHORIZONTAL);
    const int link_pos = format.Find("%s");
    const wxString prefix = format.Left(link_pos);
    const wxString suffix = format.Mid(link_pos + 2);
    const auto flags = wxSizerFlags().Centre();
    if (!prefix.empty()) {
      sizer->Add(new wxStaticText(row, wxID_ANY, prefix), flags);
    }
    sizer->Add(new wxHyperlinkCtrl(row, wxID_ANY, link_label, url), flags);
    if (!suffix.empty()) {
      sizer->Add(new wxStaticText(row, wxID_ANY, suffix), flags);
    }
    row->SetSizerAndFit(sizer);
    AddControl(row);
  }
};

// Shows a message over whatever the window holds. ImGui dialogs draw in the
// render pane, which the game list hides.
void ShowWindowMessage(ui::Window* window, const wxString& caption,
                       const wxString& message, long icon) {
  auto* wx_window = dynamic_cast<ui::WxWindow*>(window);
  wxMessageBox(message, caption, wxOK | icon,
               wx_window ? wx_window->frame() : nullptr);
}
}  // namespace

using xe::ui::FileDropEvent;
using xe::ui::KeyEvent;
using xe::ui::MenuItem;
using xe::ui::UIEvent;
using xe::ui::WxMenuItem;

using namespace xe::hid;
using namespace xe::gpu;

constexpr std::string_view kBaseTitle = "Xenia Edge Afterdark";

EmulatorWindow::EmulatorWindow(Emulator* emulator,
                               ui::WindowedAppContext& app_context,
                               uint32_t width, uint32_t height)
    : emulator_(emulator),
      app_context_(app_context),
      window_listener_(*this),
      window_(ui::Window::Create(app_context, kBaseTitle, width, height)),
      imgui_drawer_(
          std::make_unique<ui::ImGuiDrawer>(window_.get(), kZOrderImGui)) {
  base_title_ = std::string(kBaseTitle) +
#ifdef DEBUG
#if _NO_DEBUG_HEAP == 1
                " DEBUG"
#else
                " CHECKED"
#endif
#endif
                " ("
#ifdef XE_BUILD_IS_PR
                "PR#" XE_BUILD_PR_NUMBER " - "
#endif
                XE_BUILD_BRANCH "@" XE_BUILD_COMMIT_SHORT " on " XE_BUILD_DATE
                ")";
}

std::unique_ptr<EmulatorWindow> EmulatorWindow::Create(
    Emulator* emulator, ui::WindowedAppContext& app_context, uint32_t width,
    uint32_t height) {
  assert_true(app_context.IsInUIThread());
  std::unique_ptr<EmulatorWindow> emulator_window(
      new EmulatorWindow(emulator, app_context, width, height));
  if (!emulator_window->Initialize()) {
    return nullptr;
  }
  return emulator_window;
}

EmulatorWindow::~EmulatorWindow() {
  PrepareFinalProviderShutdown();
  lifecycle_modals_.reset();
  ShutdownGraphicsSystemPresenterPainting();
}
void EmulatorWindow::PrepareFinalProviderShutdown() {
  assert_true(app_context_.IsInUIThread());
  library_fill_alive_->store(false);
  if (library_metadata_thread_.joinable()) {
    library_metadata_thread_.join();
  }

  // Stop the gamepad poll thread and wait for it to exit; it touches members of
  // this window and Thread::reset() does not join.
  gamepad_poll_running_ = false;
  if (gamepad_poll_thread_) {
    xe::threading::Wait(gamepad_poll_thread_.get(), false);
    gamepad_poll_thread_.reset();
  }

  // Pending UI deliveries already consult library_fill_alive_ before touching
  // this window/input. InputSystem remains alive until this borrower is joined.
}

bool EmulatorWindow::ScheduleOwnedHostUiDismissal() {
  // Every delayed delivery holds the existing alive guard, not a late raw
  // dialog/menu pointer. The guard is withdrawn on the actual UI thread before
  // this Window can be destroyed; all scope registrations are UI-thread only.
  auto alive = library_fill_alive_;
  return app_context_.CallInUIThreadDeferred([this, alive] {
    if (!alive->load()) {
      return;
    }
    DismissOwnedHostUi();
  });
}
void EmulatorWindow::DismissOwnedHostUi() {
  assert_true(app_context_.IsInUIThread());
  if (!emulator_->LifecycleClosing()) {
    return;
  }
  if (lifecycle_modals_ && lifecycle_modals_->RequestCancelInnermost()) {
    return;
  }
  if (lifecycle_popup_ && !lifecycle_popup_cancel_requested_) {
    if (auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get())) {
      lifecycle_popup_cancel_requested_ =
          wx_window->DismissOwnedPopupMenu(lifecycle_popup_);
    }
  }
  // No owner/token is released here. Actual nested-loop return releases the
  // producer and wakes the worker, which still cannot Take while it is held.
}

ui::Presenter* EmulatorWindow::GetGraphicsSystemPresenter() const {
  gpu::GraphicsSystem* graphics_system = emulator_->graphics_system();
  return graphics_system ? graphics_system->presenter() : nullptr;
}

void EmulatorWindow::SetupGraphicsSystemPresenterPainting() {
  if (!window_) {
    return;
  }

  ui::Presenter* presenter = GetGraphicsSystemPresenter();
  // Skip if already wired — rebuilding mid-stream wedges Vulkan's swap chain.
  if (presenter && presenter_painting_ == presenter) {
    return;
  }

  ShutdownGraphicsSystemPresenterPainting();

  if (!presenter) {
    return;
  }

  ApplyDisplayConfigForCvars();

  window_->SetPresenter(presenter);
  presenter_painting_ = presenter;

  immediate_drawer_ =
      emulator_->graphics_system()->provider()->CreateImmediateDrawer();
  if (immediate_drawer_) {
    immediate_drawer_->SetPresenter(presenter);
    imgui_drawer_->SetPresenterAndImmediateDrawer(presenter,
                                                  immediate_drawer_.get());
    Profiler::SetUserIO(kZOrderProfiler, window_.get(), presenter,
                        immediate_drawer_.get());
  }
}

void EmulatorWindow::ShutdownGraphicsSystemPresenterPainting() {
  Profiler::SetUserIO(kZOrderProfiler, nullptr, nullptr, nullptr);
  imgui_drawer_->SetPresenterAndImmediateDrawer(nullptr, nullptr);
  immediate_drawer_.reset();
  if (window_) {
    window_->SetPresenter(nullptr);
  }
  presenter_painting_ = nullptr;
}

void EmulatorWindow::PublishLibraryTitles(bool schedule_scan) {
  if (!game_library_) {
    return;
  }
  if (schedule_scan) {
    ++library_metadata_generation_;
  }
  std::vector<Emulator::LibraryTitle> titles;
  for (const auto& entry : game_library_->entries()) {
    uint32_t family_id = 0;
    if (!IsSharedXbligHost(entry.title_id)) {
      if (const auto *family = GetTitleIdGroup(entry.title_id);
          family && family->size() > 1) {
        family_id = *std::min_element(family->begin(), family->end());
      }
    }
    const uint32_t mask = static_cast<uint32_t>(
        config::ResolveInt32GameConfig(entry.title_id, "license_mask")
            .value_or(0));
    for (const auto &path : entry.paths) {
      const auto known = physical_metadata_.find(path.path.generic_string());
      auto variant = ResolveCatalogVariant(
          entry, path,
          known == physical_metadata_.end() ? nullptr : &known->second, mask,
          family_id);
      if (variant.metadata_valid &&
          !CatalogVariantMatchesPhysicalFile(variant, path.path)) {
        variant.available = variant.metadata_valid = false;
        variant.presentation = {};
        variant.icon_path.clear();
        variant.embedded_artwork.reset();
      }
      if (variant.icon_path.empty() && variant.metadata_valid &&
          entry.paths.size() == 1) {
        variant.icon_path = game_library_->IconPath(entry.key());
      }
      titles.push_back(std::move(variant));
    }
  }
  emulator_->SetLibraryTitles(std::move(titles));
  if (schedule_scan) {
    ScheduleLibraryMetadataScan();
  }
}

void EmulatorWindow::ScheduleLibraryMetadataScan() {
  if (!game_library_ || library_metadata_running_) {
    return;
  }
  std::vector<std::filesystem::path> requests;
  std::unordered_set<std::string> seen;
  for (const auto &entry : game_library_->entries()) {
    for (const auto &path : entry.paths) {
      if (seen.insert(path.path.generic_string()).second) {
        requests.push_back(path.path);
      }
    }
  }
  if (requests.empty()) {
    physical_metadata_.clear();
    return;
  }
  library_metadata_running_ = true;
  const auto generation = library_metadata_generation_;
  const auto cache = emulator_->storage_root() / "library" / ".metadata";
  std::error_code cache_root_error;
  const auto requested_cache = std::filesystem::absolute(cache, cache_root_error).lexically_normal();
  if (!library_metadata_writer_ || (!cache_root_error &&
      library_metadata_writer_->path() != requested_cache)) {
    std::error_code error;
    library_metadata_writer_ = filesystem::HostMetadataWriter::Open(cache, error);
    if (error) XELOGW("Physical metadata cache authority: {}", error.message());
  }
  if (library_metadata_thread_.joinable()) {
    library_metadata_thread_.join();
  }
  library_metadata_thread_ = std::thread([requests = std::move(requests), cache,
                                          writer = library_metadata_writer_,
                                          generation,
                                          alive = library_fill_alive_,
                                          context = &app_context_, this]() {
    std::vector<std::pair<std::string, std::optional<PhysicalTitleMetadata>>>
        results;
    for (const auto &path : requests) {
      if (!alive->load(std::memory_order_relaxed)) {
        return;
      }
      auto metadata = ReadCachedPhysicalTitle(cache, path, writer);
      if (metadata) {
        // Immutable cache files own art; do not accumulate encoded images for
        // every installed title in the UI's metadata summary map.
        std::vector<uint8_t>().swap(metadata->info.icon);
        if (metadata->info.title_resources) {
          std::vector<uint8_t>().swap(metadata->info.title_resources->icon_png);
        }
      }
      results.emplace_back(path.generic_string(), std::move(metadata));
    }
    if (!alive->load(std::memory_order_relaxed)) {
      return;
    }
    context->CallInUIThread([alive, this, generation,
                             results = std::move(results)]() mutable {
      if (!alive->load(std::memory_order_relaxed)) {
        return;
      }
      library_metadata_running_ = false;
      if (generation != library_metadata_generation_) {
        ScheduleLibraryMetadataScan();
        return;
      }
      physical_metadata_.clear();
      for (auto &[path, metadata] : results) {
        if (metadata) {
          physical_metadata_.emplace(std::move(path), std::move(*metadata));
        }
      }
      // Preserve the older release-level cache for details/backward readers,
      // but derive it from the same single worker rather than decoding twice.
      library_metadata_publishing_ = true;
      for (const auto &entry : game_library_->entries()) {
        if (entry.paths.empty() ||
            (entry.metadata_revision == kLibraryMetadataRevision &&
             entry.content_type != XContentType::kInvalid)) {
          continue;
        }
        const auto metadata =
            physical_metadata_.find(entry.default_path().path.generic_string());
        if (metadata != physical_metadata_.end()) {
          game_library_->FillMissingFields(entry.key(), metadata->second.info);
        }
      }
      library_metadata_publishing_ = false;
      PublishLibraryTitles(false);
      if (game_list_panel_) {
        game_list_panel_->Reload();
      }
    });
  });
}

void EmulatorWindow::InitializeGameLibrary() {
  const auto library_root = emulator_->storage_root() / "library";

  game_library_ = std::make_unique<GameLibrary>(library_root);
  game_library_->set_changed_callback([this]() {
    if (!library_metadata_publishing_) {
      PublishLibraryTitles();
    }
  });
  game_library_->Load();
  PublishLibraryTitles();
  config::SetConfigSavedCallback(
      [alive = library_fill_alive_, context = &app_context_, this]() {
        if (!alive->load(std::memory_order_relaxed)) {
          return;
        }
        context->CallInUIThread([alive, this]() {
          if (alive->load(std::memory_order_relaxed)) {
            PublishLibraryTitles(false);
            if (game_list_panel_) {
              game_list_panel_->Reload();
            }
          }
        });
      });

  // Load() identifies releases the library recorded before media ids were
  // kept, which separates any title that turned out to hold more than one.
  // That changes what the user sees, so say so once.
  const auto& split = game_library_->split_titles();
  if (!split.empty()) {
    wxArrayString names;
    for (const auto& name : split) {
      names.Add(wxString::FromUTF8(name));
    }
    const wxString message = wxString::Format(
        _("These games were found in more than one version, and each "
          "version now has its own entry in the list. Saves and updates "
          "belong to a single version, so they are kept apart.\n\n%s"),
        wxJoin(names, '\n'));
    // Deferred: this runs partway through OnEmulatorInitialized, and a modal
    // would hold the rest of startup behind it.
    app_context_.CallInUIThreadDeferred([this, message]() {
      ShowWindowMessage(window_.get(), _("Library updated"), message,
                        wxICON_INFORMATION);
    });
  }
}

void EmulatorWindow::AddLaunchedTitleToLibrary(uint32_t title_id,
                                               const std::string& name) {
  if (!game_library_) {
    return;
  }
  // XeFu runs an original Xbox game, which is listed as itself, from the file
  // it was opened from, with its executable's title image.
  if (title_id == kXeFuTitleId) {
    const auto& game = emulator_->xbox_game();
    if (!game) {
      return;
    }
    const auto key = RecordLaunchedDisc(game->title_id, game->title_name,
                                        emulator_->xbox_disc_path());
    std::error_code ec;
    if (key && !game->icon_png.empty() &&
        !std::filesystem::exists(game_library_->IconPath(*key), ec)) {
      game_library_->SetIcon(*key, game->icon_png);
    }
    return;
  }
  // The disc's path belongs to the disc's own title, not the package's.
  if (!emulator_->last_launch_package().empty()) {
    return;
  }
  const auto key =
      RecordLaunchedDisc(title_id, name, emulator_->last_launch_path());
  if (!key) {
    return;
  }

  // Adopt the running title's icon if we have no art yet. The SPA writes it to
  // the per-title GPD on boot, so a signed-in profile has it by now.
  std::error_code ec;
  if (title_id == 0 ||
      std::filesystem::exists(game_library_->IconPath(*key), ec)) {
    return;
  }
  for (uint8_t slot = 0; slot < XUserMaxUserCount; ++slot) {
    std::error_code profile_error;
    const auto models = emulator_->CaptureProfileGpds(slot, profile_error);
    if (!models || profile_error) {
      continue;
    }
    const auto title = models->titles.find(title_id);
    if (title == models->titles.end()) {
      continue;
    }
    const auto raw = title->second.GetImage(kernel::xam::kXdbfIdTitle);
    std::vector<uint8_t> icon(raw.begin(), raw.end());
    if (!icon.empty()) {
      game_library_->SetIcon(*key, icon);
      break;
    }
  }
}

std::optional<LibraryKey> EmulatorWindow::RecordLaunchedDisc(
    uint32_t title_id, const std::string& name,
    const std::filesystem::path& path) {
  game_library_->AddDisc(title_id, name, path);

  // AddDisc placed it, so ask the library which release holds it rather than
  // guessing. Nothing to point art or a default at if it declined the file,
  // and a made-up key would have us write a folder no entry lives in.
  const auto* entry = game_library_->FindByPath(title_id, path);
  if (!entry) {
    return std::nullopt;
  }
  const LibraryKey key = entry->key();
  // The disc we just booted becomes the default for next launch.
  game_library_->SetDefaultPath(key, path);
  // A launch from outside the list is a play all the same, which the profile
  // can't record for a title with several releases or for one XeFu runs.
  game_library_->MarkPlayed(key, std::time(nullptr));
  return key;
}

void EmulatorWindow::OnEmulatorInitialized() {
  if (emulator_->LifecycleClosing()) {
    return;
  }
  // Initial menus are built before Setup creates the installed-source owner.
  UpdateStartDashboardMenuState();
  // Ahead of the no-profile prompt, which is modal and offers to import games
  // right there. The import needs the library.
  InitializeGameLibrary();

  std::error_code dashboard_target_error;
  const bool native_dashboard_owns_onboarding =
      cvars::native_system_ui &&
      (cvars::target.empty()
           ? !cvars::return_to_ui && !emulator_->is_title_open() &&
                 DashboardIsHome()
           : std::filesystem::equivalent(cvars::target,
                                         GetInstalledDashboardPath(),
                                         dashboard_target_error));
  // The modal host prompt runs before the lifecycle worker can launch a title.
  // Let a requested installed native Dashboard offer its own first profile.
  auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
  if (!native_dashboard_owns_onboarding && !profiles->GetAccountCount()) {
    ShowNoProfilePrompt();
  }
  if (emulator_->LifecycleClosing()) {
    return;
  }

  // When a title launches outside of RunTitle (e.g. --target on the command
  // line, or a relaunch from the kernel), ApplyContentVisibility wouldn't
  // otherwise rerun. Hook on_launch to keep the render/list visibility in
  // sync with title state.
  emulator_->on_launch.AddListener(
      [this](uint32_t title_id, const std::string_view title_name) {
        app_context_.CallInUIThread(
            [this, title_id, name = std::string(title_name)]() {
              AddLaunchedTitleToLibrary(title_id, name);
              UpdateTitle();
              ApplyContentVisibility();
            });
      });
  emulator_->on_relaunch_failed.AddListener([this]() {
    app_context_.CallInUIThread([this]() { OnLaunchFailed(); });
  });
  // The title's dialogs close while the threads waiting on them still run.
  emulator_->on_title_closing.AddListener([this]() {
    app_context_.CallInUIThreadSynchronous([this]() { ClearDialogs(); });
  });
  // The title's threads are gone, so it queues no notifications after this.
  // Its GPU is stopped too, which drops any shader report still to come.
  emulator_->on_before_shutdown.AddListener([this]() {
    app_context_.CallInUIThreadSynchronous([this]() {
      if (!emulator_->is_relaunching()) {
        PrepareFinalProviderShutdown();
      }
      imgui_drawer_->ClearNotifications();
      initializing_shader_storage_ = false;
      compiling_shaders_ = false;
      if (compiling_shaders_hide_timer_) {
        compiling_shaders_hide_timer_->Stop();
      }
      UpdateTitle();
    });
  });

  window_->SetCursorVisibility(ui::Window::CursorVisibility::kAutoHidden);

  emulator_initialized_ = true;
  window_->SetMainMenuEnabled(!emulator_->LifecycleClosing());
  RefreshProfileMenu();
  RefreshControllersMenu();
  // Live-refresh the Controllers menu on hotplug / auto-bind / detach.
  // Deferred — BindSlot fires this with input_system->lock_ held, and the
  // refresh path needs that lock to enumerate. CallInUIThread would run the
  // refresh synchronously from the same thread, deadlocking the spinlock.
  if (auto* is = emulator_->input_system()) {
    is->SetBindingsChangedCallback([this]() {
      if (window_) {
        window_->app_context().CallInUIThreadDeferred(
            [this]() { RefreshControllersMenu(); });
      }
    });
  }
  emulator_->set_disc_provider([this](uint32_t title_id) {
    std::vector<Emulator::TitleDisc> discs;
    if (game_library_) {
      // Every copy of the title: a swap prompt should offer the disc the user
      // has, not only the ones from the release that happens to be running.
      for (const auto& entry : game_library_->entries()) {
        if (entry.title_id != title_id) {
          continue;
        }
        for (const auto& p : entry.paths) {
          // The set's own numbering names each disc; nothing is stored.
          std::string label;
          if (p.disc_number) {
            label = fmt::format("Disc {}", p.disc_number);
          }
          discs.push_back({std::move(label), p.path});
        }
      }
    }
    return discs;
  });
  emulator_->set_disc_recorder(
      [this](uint32_t title_id, const std::filesystem::path& path) {
        if (game_library_) {
          game_library_->AddDisc(title_id, std::string(), path);
        }
      });
  // Now that the kernel is up and profiles are mounted, populate the list.
  if (game_list_panel_ && !emulator_->is_title_open()) {
    game_list_panel_->Reload();
  }
  // Skip when the game list is up — fullscreen is for the render surface.
  if (cvars::fullscreen &&
      (target_pending_launch_ || emulator_->is_title_open())) {
    SetFullscreen(true);
  }

  // Poll controllers for the guide button and game list navigation, which also
  // keeps SDL controller input pumped.
  if (cvars::hid == "sdl") {
    gamepad_poll_running_ = true;
    gamepad_poll_thread_ =
        threading::Thread::Create({}, [&] { PollGamepads(); });
    gamepad_poll_thread_->set_name("Gamepad Poll");
  }

  // Register callback for title-to-title launches from the kernel
  emulator_->set_on_launch_new_title(
      [this](const std::string& host_path, const std::string& launch_module,
             uint32_t launch_flags, const std::string& launch_data,
             const std::string& xbox_disc, const std::string& package) {
        XELOGI(
            "Launching new title: host_path={}, launch_module={}, flags={}, "
            "data_len={}, xbox_disc={}, package={}",
            xe::strip_pii(host_path), launch_module, launch_flags,
            launch_data.length(), xe::strip_pii(xbox_disc), package);

        std::vector<std::string> args;
        // Preserve return_to_ui through the title-to-title chain. The game list
        // gets it too, which keeps boot_to_dashboard from starting the
        // dashboard in its place.
        if (cvars::return_to_ui || host_path.empty()) {
          args.push_back("--return_to_ui=true");
        }
        if (!launch_module.empty()) {
          args.push_back("--launch_module=" + launch_module);
        }
        if (launch_flags != 0) {
          args.push_back(fmt::format("--launch_flags={}", launch_flags));
        }
        if (!launch_data.empty()) {
          args.push_back("--launch_data=" + launch_data);
        }
        if (!xbox_disc.empty()) {
          args.push_back("--launch_xbox_disc=" + xbox_disc);
        }
        if (!package.empty()) {
          args.push_back("--launch_package=" + package);
        }
        const auto generation =
            emulator_->title_execution_state().snapshot().generation;
        if (!QueueProcessReplacement(std::move(args), host_path, generation)) {
          XELOGE(
              "Process handoff was not accepted; current providers remain "
              "owned");
        }
      });

  emulator_->set_on_exit_to_dashboard(
      [this]() { return StopTitleAndReturnHome(/*explicit_dashboard=*/true); });
  emulator_->set_on_power_off([this]() { return StopTitleAndReturnToList(); });

  // Register callback for disc swap to update title bar
  emulator_->set_on_disc_swap([this](uint8_t) {
    app_context_.CallInUIThread([this]() { UpdateTitle(); });
  });

  // The dashboard's open tray asks for a disc the way File > Open asks for a
  // title.
  emulator_->set_disc_picker([this]() { return PickTitleFile(); });

  // File > Close of a title in its own process starts a new one for the list.
  if (cvars::target.empty() && !cvars::return_to_ui &&
      !emulator_->is_title_open() && DashboardIsHome()) {
    StartDashboard();
  }
}

void EmulatorWindow::EmulatorWindowListener::OnClosing(ui::UIEvent& e) {
  // A vetoable normal close was handled before focus/surface withdrawal.
  // Non-vetoable OS destruction is left to OnDestroy's truthful emergency path.
  emulator_window_.app_context_.QuitFromUIThread();
}

void EmulatorWindow::EmulatorWindowListener::OnFileDrop(ui::FileDropEvent& e) {
  emulator_window_.FileDrop(e.filename());
}

void EmulatorWindow::EmulatorWindowListener::OnResize(ui::UISetupEvent& e) {
  // Window size persistence is handled by wxWidgets' wxPersistenceManager in
  // window_wx.cc — no per-resize bookkeeping needed here.
}

void EmulatorWindow::EmulatorWindowListener::OnKeyDown(ui::KeyEvent& e) {
  emulator_window_.OnKeyDown(e);
}

void EmulatorWindow::EmulatorWindowListener::OnMouseDown(ui::MouseEvent& e) {
  emulator_window_.OnMouseDown(e);
}

void EmulatorWindow::EmulatorWindowListener::OnMouseUp(ui::MouseEvent& e) {
  emulator_window_.OnMouseUp(e);
}

void EmulatorWindow::EmulatorWindowListener::OnMouseDoubleClick(
    ui::MouseEvent& e) {
  emulator_window_.OnMouseDoubleClick(e);
}

void EmulatorWindow::EmulatorWindowListener::OnUsbDeviceChanged(
    bool is_arrival) {
  if (!emulator_window_.emulator_initialized_) {
    return;
  }
  if (!emulator_window_.emulator()) {
    return;
  }
  auto producer = emulator_window_.emulator()->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!emulator_window_.emulator()->input_system()) {
    return;
  }
  auto* portal = emulator_window_.emulator()->input_system()->GetPortal();
  if (!portal) {
    return;
  }
  if (is_arrival) {
    portal->OnDeviceArrival();
  } else {
    portal->OnDeviceRemoval();
  }
}

bool EmulatorWindow::Initialize() {
  window_->AddListener(&window_listener_);
  window_->AddInputListener(&window_listener_, kZOrderEmulatorWindowInput);

  // FIXME: This code is really messy.
  {
    if (auto* config = wxConfigBase::Get()) {
      bool persisted = true;
      if (config->Read("/ui/show_toolbar", &persisted)) {
        show_toolbar_ = persisted;
      }
    }

    auto main_menu = WxMenuItem::Create(MenuItem::Type::kNormal);

    auto file_menu = WxMenuItem::Create(MenuItem::Type::kPopup, _("&File"));
    {
      auto open_item =
          WxMenuItem::Create(MenuItem::Type::kString, _("&Open..."), "Ctrl+O",
                             std::bind(&EmulatorWindow::FileOpen, this));
      file_open_menu_item_ = open_item.get();
      file_menu->AddChild(std::move(open_item));
      auto start_dashboard_item =
          WxMenuItem::Create(MenuItem::Type::kString, _("Start Dashboard"),
                             std::bind(&EmulatorWindow::StartDashboard, this));
      file_start_dashboard_menu_item_ = start_dashboard_item.get();
      file_menu->AddChild(std::move(start_dashboard_item));
      auto add_games_item =
          WxMenuItem::Create(MenuItem::Type::kString, _("&Add Games..."),
                             std::bind(&EmulatorWindow::FileAddGames, this));
      file_add_games_menu_item_ = add_games_item.get();
      file_menu->AddChild(std::move(add_games_item));
      auto media_menu =
          WxMenuItem::Create(MenuItem::Type::kPopup, _("Media Sources"));
      media_menu->AddChild(WxMenuItem::Create(
          MenuItem::Type::kString, _("Add read-only folder..."),
          [this] { AddMediaReference(true); }));
      media_menu->AddChild(WxMenuItem::Create(
          MenuItem::Type::kString, _("Add read-only files..."),
          [this] { AddMediaReference(false); }));
      media_menu->AddChild(WxMenuItem::Create(
          MenuItem::Type::kString, _("Copy media folder..."),
          [this] { AddMediaReference(true, true); }));
      media_menu->AddChild(WxMenuItem::Create(
          MenuItem::Type::kString, _("Copy media files..."),
          [this] { AddMediaReference(false, true); }));
      media_menu->AddChild(WxMenuItem::Create(
          MenuItem::Type::kString, _("Manage saved sources..."),
          [this] { ManageMediaReferences(); }));
      file_menu->AddChild(std::move(media_menu));
      auto stop_item =
          WxMenuItem::Create(MenuItem::Type::kString, _("&Stop Game"),
                             std::bind(&EmulatorWindow::FileClose, this));
      file_stop_menu_item_ = stop_item.get();
      file_menu->AddChild(std::move(stop_item));
      file_menu->AddChild(WxMenuItem::Create(MenuItem::Type::kSeparator));
      file_menu->AddChild(WxMenuItem::Create(
          MenuItem::Type::kString, _("Show content directory..."),
          std::bind(&EmulatorWindow::ShowContentDirectory, this)));
      file_menu->AddChild(WxMenuItem::Create(MenuItem::Type::kSeparator));
      file_menu->AddChild(
          WxMenuItem::Create(MenuItem::Type::kString, _("E&xit"), "Alt+F4",
                             [this]() { window_->RequestClose(); }));
    }
    main_menu->AddChild(std::move(file_menu));

    // Profile Menu
    auto profile_menu =
        WxMenuItem::Create(MenuItem::Type::kPopup, _("&Profile"));
    profile_menu_ = profile_menu.get();
    main_menu->AddChild(std::move(profile_menu));

    // Configuration menu — built from the live cvar registry so platform-only
    // categories (D3D12, Linux, MacOS, …) only surface where their cvars are
    // actually compiled in.
    auto config_menu =
        WxMenuItem::Create(MenuItem::Type::kPopup, _("&Configuration"));
    config_menu->AddChild(
        WxMenuItem::Create(MenuItem::Type::kString, _("&Main"), "",
                           [this]() { ShowQuickSettings(); }));
    config_menu->AddChild(WxMenuItem::Create(MenuItem::Type::kSeparator));
    if (cvar::ConfigVars) {
      std::set<std::string> categories;
      for (const auto& [name, var] : *cvar::ConfigVars) {
        if (var->is_transient()) {
          continue;
        }
        if (var->category() == "Config") {
          continue;
        }
        if (!var->category().empty()) {
          categories.insert(var->category());
        }
      }
      for (const auto& category : categories) {
        std::string cat_copy = category;
        config_menu->AddChild(MenuItem::Create(
            MenuItem::Type::kString, category, "",
            [this, cat_copy]() { OpenConfigDialog(cat_copy); }));
      }
    }
    config_menu_ = config_menu.get();
    main_menu->AddChild(std::move(config_menu));

    // View menu — toggles for chrome the user can hide.
    auto view_menu = WxMenuItem::Create(MenuItem::Type::kPopup, _("&View"));
    {
      auto show_toolbar_item = WxMenuItem::CreateCheck(
          _("Show &Toolbar"), show_toolbar_,
          [this](bool checked) { SetToolbarVisible(checked); });
      view_show_toolbar_item_ = show_toolbar_item.get();
      view_menu->AddChild(std::move(show_toolbar_item));
    }
    main_menu->AddChild(std::move(view_menu));

    // In-game volume overlay; enabled only while a title is running.
    auto audio_menu = WxMenuItem::Create(MenuItem::Type::kPopup, _("&Audio"));
    {
      audio_menu->AddChild(
          WxMenuItem::Create(MenuItem::Type::kString, _("&Volume"), "",
                             [this]() { ToggleAudioDialog(); }));
    }
    audio_menu_ = audio_menu.get();
    main_menu->AddChild(std::move(audio_menu));

    // Controllers Menu
    auto controllers_menu =
        WxMenuItem::Create(MenuItem::Type::kPopup, _("C&ontrollers"));
    controllers_menu_ = controllers_menu.get();
    main_menu->AddChild(std::move(controllers_menu));

    // Tools menu.
    auto tools_menu = WxMenuItem::Create(MenuItem::Type::kPopup, _("&Tools"));
    {
      tools_menu->AddChild(
          WxMenuItem::Create(MenuItem::Type::kString, _("&Install Content..."),
                             std::bind(&EmulatorWindow::InstallContent, this)));
      tools_menu->AddChild(WxMenuItem::Create(
          MenuItem::Type::kString, _("Install System Files..."),
          std::bind(&EmulatorWindow::InstallSystemFiles, this, false)));
#if wxUSE_WEBREQUEST && !XE_PLATFORM_WIN32
      // The managed download stage requires the POSIX storage backend.
      tools_menu->AddChild(WxMenuItem::Create(
          MenuItem::Type::kString, _("Download and Install System Files..."),
          std::bind(&EmulatorWindow::InstallSystemFiles, this, true)));
      auto updates = WxMenuItem::Create(MenuItem::Type::kPopup,
                                        _("Download Console Updates"));
      const auto append = [&](const wxString &label, ui::ContentUpdate update) {
        updates->AddChild(
            WxMenuItem::Create(MenuItem::Type::kString, label, [this, update] {
              InstallDownloadedContentUpdate(update);
            }));
      };
      append(_("Optional Media Update..."), ui::ContentUpdate::kOptionalMedia);
      append(_("XNA Launcher 4.0 Update..."), ui::ContentUpdate::kXnaLauncher);
      append(_("XNA Creators Club TU2..."),
             ui::ContentUpdate::kXnaCreatorsClub);
      tools_menu->AddChild(std::move(updates));
#endif
    }
    tools_menu_ = tools_menu.get();
    main_menu->AddChild(std::move(tools_menu));

    // Help menu.
    auto help_menu = WxMenuItem::Create(MenuItem::Type::kPopup, _("&Help"));
    {
      help_menu->AddChild(
          WxMenuItem::Create(MenuItem::Type::kString, _("FA&Q..."),
                             std::bind(&EmulatorWindow::ShowFAQ, this)));
      help_menu->AddChild(WxMenuItem::Create(MenuItem::Type::kSeparator));
      help_menu->AddChild(WxMenuItem::Create(
          MenuItem::Type::kString, _("Game &compatibility..."),
          std::bind(&EmulatorWindow::ShowCompatibility, this)));
      help_menu->AddChild(WxMenuItem::Create(MenuItem::Type::kSeparator));
      help_menu->AddChild(
          WxMenuItem::Create(MenuItem::Type::kString, _("&About..."),
                             std::bind(&EmulatorWindow::ShowAbout, this)));
    }
    main_menu->AddChild(std::move(help_menu));

    window_->SetMainMenu(std::move(main_menu));

    window_->SetMainMenuEnabled(false);
  }

  UpdateTitle();

  if (emulator_->HasLifecycleDriver()) {
    window_->SetCloseRequestHandler([this] {
      const bool defer = emulator_->DeferLifecycleClose();
      if (defer) {
        window_->SetMainMenuEnabled(false);
        DismissOwnedHostUi();
      }
      return defer;  // Keep surface/pump alive until actual worker
                     // acknowledgment.
    });
  }
  if (!window_->Open()) {
    XELOGE("Failed to open the platform window");
    return false;
  }

  if (auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
      wx_window && wx_window->frame()) {
    lifecycle_modals_ = std::make_unique<HostLifecycleModalHook>(
        *emulator_, wx_window->frame(),
        [this] { ScheduleOwnedHostUiDismissal(); });
  }

  if (auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get())) {
    auto* frame = wx_window->frame();
    auto* aui = wx_window->aui_manager();
    if (frame && aui) {
      const bool light_theme = !wxSystemSettings::GetAppearance().IsDark();
      auto load_bundle = [light_theme](const unsigned char* data, size_t size,
                                       int target = kToolbarIconSize) {
        wxMemoryInputStream stream(data, size);
        wxImage image(stream);
        if (light_theme && image.IsOk()) {
          // Toolbar icons are designed for dark backgrounds — invert RGB so
          // they read against a light system theme.
          unsigned char* rgb = image.GetData();
          const size_t pixels =
              static_cast<size_t>(image.GetWidth()) * image.GetHeight();
          for (size_t i = 0; i < pixels * 3; ++i) {
            rgb[i] = static_cast<unsigned char>(255 - rgb[i]);
          }
        }
        if (image.IsOk() &&
            (image.GetWidth() != target || image.GetHeight() != target)) {
          image.Rescale(target, target, wxIMAGE_QUALITY_HIGH);
        }
        return wxBitmapBundle::FromBitmap(wxBitmap(image));
      };
      auto* toolbar =
          new wxAuiToolBar(frame, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                           wxAUI_TB_HORIZONTAL | wxAUI_TB_PLAIN_BACKGROUND);
      toolbar->SetToolBitmapSize(wxSize(kToolbarIconSize, kToolbarIconSize));
      toolbar->SetGripperVisible(false);
      toolbar->SetOverflowVisible(false);
      wx_toolbar_state_ = std::make_unique<WxToolbarState>();
      wx_toolbar_state_->open_bundle =
          load_bundle(ui::embedded_icons::icons8_opened_folder_96_png_data,
                      ui::embedded_icons::icons8_opened_folder_96_png_size);
      wx_toolbar_state_->back_bundle =
          load_bundle(ui::embedded_icons::icons8_back_96_png_data,
                      ui::embedded_icons::icons8_back_96_png_size);
      toolbar->AddTool(kToolIdOpenBack, _("Open"),
                       wx_toolbar_state_->open_bundle, _("Open a title"));
      auto settings_bundle =
          load_bundle(ui::embedded_icons::icons8_settings_96_png_data,
                      ui::embedded_icons::icons8_settings_96_png_size);
      toolbar->AddTool(kToolIdSettings, _("Settings"), settings_bundle,
                       _("Settings"));
      wx_toolbar_state_->audio_no_bundle = load_bundle(
          ui::embedded_icons::icons8_no_audio_96_png_data,
          ui::embedded_icons::icons8_no_audio_96_png_size, kAudioIconSize);
      wx_toolbar_state_->audio_low_bundle = load_bundle(
          ui::embedded_icons::icons8_low_audio_96_png_data,
          ui::embedded_icons::icons8_low_audio_96_png_size, kAudioIconSize);
      wx_toolbar_state_->audio_mid_bundle = load_bundle(
          ui::embedded_icons::icons8_mid_audio_96_png_data,
          ui::embedded_icons::icons8_mid_audio_96_png_size, kAudioIconSize);
      wx_toolbar_state_->audio_full_bundle = load_bundle(
          ui::embedded_icons::icons8_audio_96_png_data,
          ui::embedded_icons::icons8_audio_96_png_size, kAudioIconSize);
      // Group the icon + slider so they read as one volume control;
      // wxAuiToolBar's per-item packing would otherwise space them too far
      // apart. wxControl (not wxPanel) since AddControl wants a wxControl.
      auto* audio_group = new wxControl(toolbar, wxID_ANY, wxDefaultPosition,
                                        wxDefaultSize, wxBORDER_NONE);
      // Own the background paint to avoid the default white erase flashing
      // during toolbar relayouts.
      audio_group->SetBackgroundColour(toolbar->GetBackgroundColour());
      audio_group->SetBackgroundStyle(wxBG_STYLE_PAINT);
      audio_group->Bind(wxEVT_ERASE_BACKGROUND, [](wxEraseEvent&) {});
      audio_group->Bind(wxEVT_PAINT, [audio_group](wxPaintEvent&) {
        wxPaintDC dc(audio_group);
        dc.SetBackground(wxBrush(audio_group->GetBackgroundColour()));
        dc.Clear();
      });
      audio_group->SetDoubleBuffered(true);
      auto* audio_sizer = new wxBoxSizer(wxHORIZONTAL);
      wx_toolbar_state_->audio_icon = new wxStaticBitmap(
          audio_group, wxID_ANY, wx_toolbar_state_->audio_no_bundle);
      wx_toolbar_state_->audio_icon->SetToolTip(_("Mute"));
      wx_toolbar_state_->audio_icon->SetCursor(wxCursor(wxCURSOR_HAND));
      wx_toolbar_state_->audio_icon->Bind(
          wxEVT_LEFT_DOWN, [this](wxMouseEvent&) { ToggleMute(); });
      audio_sizer->Add(wx_toolbar_state_->audio_icon, 0,
                       wxALIGN_CENTER_VERTICAL);
      wx_toolbar_state_->audio_slider = new wxSlider(
          audio_group, wxID_ANY,
          static_cast<int>(cvars::volume > 100 ? 100 : cvars::volume), 0, 100,
          wxDefaultPosition, wxSize(120, -1));
      wx_toolbar_state_->audio_slider->SetToolTip(_("Volume"));
#if XE_PLATFORM_WIN32
      // Strip Win10+ theming — the blue accent fill clashes with the flat
      // toolbar palette; classic gray track fits better.
      SetWindowTheme(
          static_cast<HWND>(wx_toolbar_state_->audio_slider->GetHandle()), L"",
          L"");
#endif
      audio_sizer->Add(wx_toolbar_state_->audio_slider, 0,
                       wxALIGN_CENTER_VERTICAL);
      audio_group->SetSizerAndFit(audio_sizer);
      toolbar->AddControl(audio_group);
      wx_toolbar_state_->controller_gamepad_bundle =
          load_bundle(ui::embedded_icons::icons8_game_controller_96_png_data,
                      ui::embedded_icons::icons8_game_controller_96_png_size);
      wx_toolbar_state_->controller_wheel_bundle =
          load_bundle(ui::embedded_icons::icons8_steering_wheel_96_png_data,
                      ui::embedded_icons::icons8_steering_wheel_96_png_size);
      wx_toolbar_state_->controller_guitar_bundle =
          load_bundle(ui::embedded_icons::icons8_guitar_96_png_data,
                      ui::embedded_icons::icons8_guitar_96_png_size);
      wx_toolbar_state_->controller_drum_bundle =
          load_bundle(ui::embedded_icons::icons8_drum_set_96_png_data,
                      ui::embedded_icons::icons8_drum_set_96_png_size);
      wx_toolbar_state_->controller_keyboard_bundle =
          load_bundle(ui::embedded_icons::icons8_keyboard_96_png_data,
                      ui::embedded_icons::icons8_keyboard_96_png_size);
      wx_toolbar_state_->controller_arcade_stick_bundle =
          load_bundle(ui::embedded_icons::arcade_stick_png_data,
                      ui::embedded_icons::arcade_stick_png_size);
      wx_toolbar_state_->controller_flight_stick_bundle =
          load_bundle(ui::embedded_icons::flight_stick_png_data,
                      ui::embedded_icons::flight_stick_png_size);
      wx_toolbar_state_->controller_dance_pad_bundle =
          load_bundle(ui::embedded_icons::dance_pad_png_data,
                      ui::embedded_icons::dance_pad_png_size);
      // A fully-transparent placeholder so empty slots reserve space but
      // don't draw an icon.
      {
        wxImage empty(kToolbarIconSize, kToolbarIconSize);
        empty.InitAlpha();
        std::memset(empty.GetAlpha(), 0, kToolbarIconSize * kToolbarIconSize);
        wx_toolbar_state_->controller_empty_bundle =
            wxBitmapBundle::FromBitmap(wxBitmap(empty));
      }
      // Reserve four controller slots between Audio and the stretch spacer.
      // They start disabled (and invisible via the transparent bundle) until
      // RefreshControllerToolbar enables the bound ones.
      for (int slot = 0; slot < XUserMaxUserCount; ++slot) {
        toolbar->AddTool(kToolIdControllerBase + slot, wxEmptyString,
                         wx_toolbar_state_->controller_empty_bundle,
                         wxEmptyString);
        toolbar->EnableTool(kToolIdControllerBase + slot, false);
      }
      toolbar->AddStretchSpacer(1);
      wx_toolbar_state_->profile_default_bundle =
          load_bundle(ui::embedded_icons::icons8_user_96_png_data,
                      ui::embedded_icons::icons8_user_96_png_size);
      wx_toolbar_state_->profile_label = new wxStaticText(
          toolbar, wxID_ANY, _("Not logged in"), wxDefaultPosition,
          wxSize(160, -1), wxALIGN_RIGHT | wxST_NO_AUTORESIZE);
      toolbar->AddControl(wx_toolbar_state_->profile_label);
      toolbar->AddTool(kToolIdProfile, _("Profile"),
                       wx_toolbar_state_->profile_default_bundle, _("Profile"));
      toolbar->Realize();
      wx_toolbar_state_->toolbar = toolbar;
      aui->AddPane(toolbar, wxAuiPaneInfo()
                                .Name("toolbar")
                                .Top()
                                .ToolbarPane()
                                .PaneBorder(false)
                                .CaptionVisible(false)
                                .Gripper(false)
                                .CloseButton(false)
                                .DockFixed()
                                .Show(show_toolbar_));
      frame->Bind(
          wxEVT_TOOL,
          [this](wxCommandEvent&) {
            if (emulator_->is_title_open()) {
              FileClose();
            } else {
              FileOpen();
            }
          },
          kToolIdOpenBack);
      frame->Bind(
          wxEVT_TOOL,
          [this](wxCommandEvent&) {
            // Editing global cvars while a title is running can't take effect
            // until relaunch, so during gameplay the button doubles as the
            // guide button (in-game context menu).
            if (emulator_->is_title_open()) {
              ToggleContextMenu(false);
            } else {
              ShowQuickSettings();
            }
          },
          kToolIdSettings);
      wx_toolbar_state_->audio_slider->Bind(
          wxEVT_SLIDER, [this](wxCommandEvent&) {
            if (!wx_toolbar_state_ || !wx_toolbar_state_->audio_slider) {
              return;
            }
            apu::SetVolumePersistent(static_cast<uint32_t>(
                wx_toolbar_state_->audio_slider->GetValue()));
            RefreshAudioIcon();
          });
      // Save on settle, not every drag tick; THUMBRELEASE covers mouse,
      // SCROLL_CHANGED covers keyboard + track-click on Windows.
      auto save_volume = [](wxScrollEvent&) { config::SaveConfig(); };
      wx_toolbar_state_->audio_slider->Bind(wxEVT_SCROLL_THUMBRELEASE,
                                            save_volume);
      wx_toolbar_state_->audio_slider->Bind(wxEVT_SCROLL_CHANGED, save_volume);
      frame->Bind(
          wxEVT_TOOL, [this](wxCommandEvent&) { ShowProfilePopupMenu(); },
          kToolIdProfile);
      toolbar->Bind(
          wxEVT_AUITOOLBAR_RIGHT_CLICK,
          [this](wxAuiToolBarEvent&) { ShowProfilePopupMenu(); },
          kToolIdProfile);
      // Any controller-icon click pops the same menu as the bar entry.
      for (int slot = 0; slot < XUserMaxUserCount; ++slot) {
        frame->Bind(
            wxEVT_TOOL, [this](wxCommandEvent&) { ShowControllersPopupMenu(); },
            kToolIdControllerBase + slot);
        toolbar->Bind(
            wxEVT_AUITOOLBAR_RIGHT_CLICK,
            [this](wxAuiToolBarEvent&) { ShowControllersPopupMenu(); },
            kToolIdControllerBase + slot);
      }

      // Frame-level Ctrl+O catches the shortcut even when a child control
      // (game list, search box) has focus and would otherwise eat the key.
      frame->Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& event) {
        if (event.GetKeyCode() == 'O' && event.ControlDown() &&
            !event.AltDown() && !emulator_->is_title_open()) {
          FileOpen();
          return;
        }
        event.Skip();
      });

      // Lock the frame to the correct size before introducing the second
      // center pane (game list); render is the only center pane right now,
      // so its measured size is accurate for the grow calculation.
      aui->Update();
      wx_window->EnsureInitialRenderSurfaceSize();

      // Game list shares the center area with the render surface; only one is
      // visible at a time, controlled by ApplyContentVisibility().
      game_list_panel_ = new GameListPanel(frame, this);
      game_list_panel_->SetLaunchCallback(
          [this](const std::filesystem::path& path) { RunTitle(path); });
      aui->AddPane(game_list_panel_,
                   wxAuiPaneInfo().Name("game_list").CenterPane());
      aui->Update();
      wx_window->SetContentVisibilityCallback(
          [this]() { ApplyContentVisibility(); });
      target_pending_launch_ = !cvars::target.empty();
      default_logical_width_ = window_->GetDesiredLogicalWidth();
      default_logical_height_ = window_->GetDesiredLogicalHeight();
      ApplyContentVisibility();
    }
  }

  Profiler::SetUserIO(kZOrderProfiler, window_.get(), nullptr, nullptr);

  return true;
}

const char* EmulatorWindow::GetCvarValueForSwapPostEffect(
    gpu::CommandProcessor::SwapPostEffect effect) {
  switch (effect) {
    case gpu::CommandProcessor::SwapPostEffect::kFxaa:
      return "fxaa";
    case gpu::CommandProcessor::SwapPostEffect::kFxaaExtreme:
      return "fxaa_extreme";
    default:
      return "";
  }
}

gpu::CommandProcessor::SwapPostEffect
EmulatorWindow::GetSwapPostEffectForCvarValue(const std::string& cvar_value) {
  if (cvar_value == GetCvarValueForSwapPostEffect(
                        gpu::CommandProcessor::SwapPostEffect::kFxaa)) {
    return gpu::CommandProcessor::SwapPostEffect::kFxaa;
  }
  if (cvar_value == GetCvarValueForSwapPostEffect(
                        gpu::CommandProcessor::SwapPostEffect::kFxaaExtreme)) {
    return gpu::CommandProcessor::SwapPostEffect::kFxaaExtreme;
  }
  return gpu::CommandProcessor::SwapPostEffect::kNone;
}

const char* EmulatorWindow::GetCvarValueForGuestOutputPaintEffect(
    ui::Presenter::GuestOutputPaintConfig::Effect effect) {
  switch (effect) {
    case ui::Presenter::GuestOutputPaintConfig::Effect::kCas:
      return "cas";
    case ui::Presenter::GuestOutputPaintConfig::Effect::kFsr:
      return "fsr";
    default:
      return "";
  }
}

ui::Presenter::GuestOutputPaintConfig::Effect
EmulatorWindow::GetGuestOutputPaintEffectForCvarValue(
    const std::string& cvar_value) {
  if (cvar_value == GetCvarValueForGuestOutputPaintEffect(
                        ui::Presenter::GuestOutputPaintConfig::Effect::kCas)) {
    return ui::Presenter::GuestOutputPaintConfig::Effect::kCas;
  }
  if (cvar_value == GetCvarValueForGuestOutputPaintEffect(
                        ui::Presenter::GuestOutputPaintConfig::Effect::kFsr)) {
    return ui::Presenter::GuestOutputPaintConfig::Effect::kFsr;
  }
  return ui::Presenter::GuestOutputPaintConfig::Effect::kBilinear;
}

ui::Presenter::GuestOutputPaintConfig
EmulatorWindow::GetGuestOutputPaintConfigForCvars() {
  ui::Presenter::GuestOutputPaintConfig paint_config;
  paint_config.SetAllowOverscanCutoff(true);
  paint_config.SetEffect(GetGuestOutputPaintEffectForCvarValue(
      cvars::postprocess_scaling_and_sharpening));
  paint_config.SetCasAdditionalSharpness(
      float(cvars::postprocess_ffx_cas_additional_sharpness));
  paint_config.SetFsrMaxUpsamplingPasses(
      cvars::postprocess_ffx_fsr_max_upsampling_passes);
  paint_config.SetFsrSharpnessReduction(
      float(cvars::postprocess_ffx_fsr_sharpness_reduction));
  paint_config.SetDither(cvars::postprocess_dither);
  return paint_config;
}

void EmulatorWindow::ApplyDisplayConfigForCvars() {
  gpu::GraphicsSystem* graphics_system = emulator_->graphics_system();
  if (!graphics_system) {
    return;
  }

  gpu::CommandProcessor* command_processor =
      graphics_system->command_processor();
  if (command_processor) {
    command_processor->SetDesiredSwapPostEffect(
        GetSwapPostEffectForCvarValue(cvars::postprocess_antialiasing));
  }

  ui::Presenter* presenter = graphics_system->presenter();
  if (presenter) {
    presenter->SetGuestOutputPaintConfigFromUIThread(
        GetGuestOutputPaintConfigForCvars());
  }
}

void EmulatorWindow::UpdateAntiAliasingCvar(
    gpu::CommandProcessor::SwapPostEffect effect) {
  if (GetSwapPostEffectForCvarValue(cvars::postprocess_antialiasing) !=
      effect) {
    OVERRIDE_PERSIST_string(postprocess_antialiasing,
                            GetCvarValueForSwapPostEffect(effect));
  }
}

void EmulatorWindow::UpdateScalingAndSharpeningCvar(
    ui::Presenter::GuestOutputPaintConfig::Effect effect) {
  auto cvars_config = GetGuestOutputPaintConfigForCvars();
  if (cvars_config.GetEffect() != effect) {
    OVERRIDE_PERSIST_string(postprocess_scaling_and_sharpening,
                            GetCvarValueForGuestOutputPaintEffect(effect));
  }
}

void EmulatorWindow::UpdateFsrSharpnessCvar(float value) {
  auto cvars_config = GetGuestOutputPaintConfigForCvars();
  if (cvars_config.GetFsrSharpnessReduction() != value) {
    OVERRIDE_PERSIST_double(postprocess_ffx_fsr_sharpness_reduction, value);
  }
}

void EmulatorWindow::UpdateCasSharpnessCvar(float value) {
  auto cvars_config = GetGuestOutputPaintConfigForCvars();
  if (cvars_config.GetCasAdditionalSharpness() != value) {
    OVERRIDE_PERSIST_double(postprocess_ffx_cas_additional_sharpness, value);
  }
}

void EmulatorWindow::UpdateDitherCvar(bool value) {
  auto cvars_config = GetGuestOutputPaintConfigForCvars();
  if (cvars_config.GetDither() != value) {
    OVERRIDE_PERSIST_bool(postprocess_dither, value);
  }
}

void EmulatorWindow::UpdateFsrMaxUpsamplingPassesCvar(uint32_t value) {
  auto cvars_config = GetGuestOutputPaintConfigForCvars();
  if (cvars_config.GetFsrMaxUpsamplingPasses() != value) {
    OVERRIDE_PERSIST_uint32(postprocess_ffx_fsr_max_upsampling_passes, value);
  }
}

void EmulatorWindow::OnKeyDown(ui::KeyEvent& e) {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!emulator_initialized_) {
    return;
  }

  // A held hotkey acts once and its repeats are swallowed with it.
  if (e.prev_state()) {
    if (hotkeys_down_.count(e.virtual_key())) {
      e.set_handled(true);
    }
    return;
  }
  hotkeys_down_.erase(e.virtual_key());

  switch (e.virtual_key()) {
    case ui::VirtualKey::kO: {
      if (!e.is_ctrl_pressed() || emulator_->is_title_open()) {
        return;
      }
      FileOpen();
    } break;
    case ui::VirtualKey::kMultiply: {
      CpuTimeScalarReset();
    } break;
    case ui::VirtualKey::kSubtract: {
      CpuTimeScalarSetHalf();
    } break;
    case ui::VirtualKey::kAdd: {
      CpuTimeScalarSetDouble();
    } break;

    case ui::VirtualKey::kF3: {
      Profiler::ToggleDisplay();
    } break;

    case ui::VirtualKey::kF4: {
      GpuTraceFrame();
    } break;
    case ui::VirtualKey::kF5: {
      GpuClearCaches();
    } break;

    case ui::VirtualKey::kF6: {
      ToggleDisplayConfigDialog();
    } break;
    case ui::VirtualKey::kF7: {
      TogglePerformanceTuningDialog();
    } break;
    case ui::VirtualKey::kF8: {
      ToggleDebugSettingsDialog();
    } break;
    case ui::VirtualKey::kF11: {
      ToggleFullscreen();
    } break;
    case ui::VirtualKey::kF12: {
      TakeScreenshot();
    } break;

    case ui::VirtualKey::kEscape: {
      // In game Esc toggles the context menu, which offers leaving fullscreen.
      // Other open dialogs keep Esc to cancel.
      if (emulator_->is_title_open()) {
        if (!context_menu_ && imgui_drawer() &&
            imgui_drawer()->HasOpenDialogs()) {
          return;
        }
        ToggleContextMenu(false);
        break;
      }
      // Allow users to escape fullscreen (but not enter it).
      if (!window_->IsFullscreen()) {
        return;
      }
      SetFullscreen(false);
    } break;

    case ui::VirtualKey::kPause: {
      CpuBreakIntoDebugger();
    } break;
    case ui::VirtualKey::kCancel: {
      CpuBreakIntoHostDebugger();
    } break;

    default:
      return;
  }

  hotkeys_down_.insert(e.virtual_key());
  e.set_handled(true);
}

void EmulatorWindow::OnMouseDown(const ui::MouseEvent& e) {
  if (e.button() == ui::MouseEvent::Button::kRight) {
    if (cvars::disable_game_window_mouse) {
      return;
    }
    // Don't show context menu if a dialog (other than context menu) is open
    if (!context_menu_ && imgui_drawer() && imgui_drawer()->HasOpenDialogs()) {
      return;
    }
    ToggleContextMenu();
  }
}

void EmulatorWindow::ToggleContextMenu(
    bool use_cursor_position,
    std::shared_ptr<NativeUiBackendRoute::HostLease> host_route) {
  auto producer = host_route ? EmulatorLifecycle::Producer{}
                             : emulator_->AdmitLifecyclePreparation();
  if (!host_route && !producer) {
    return;
  }
  auto route_entry = host_route ? host_route->TryEnter() : nullptr;
  if (host_route && !route_entry) {
    return;
  }
  // If menu is already open, close it instead of opening a new one
  if (context_menu_) {
    context_menu_->CloseMenu();
    return;
  }

  // Get input system for gamepad navigation support
  auto input_sys = emulator()->input_system();

  // Construct the owner callback before allocating a registered dialog. Any
  // allocation failure leaves no unowned partially-created fallback menu.
  std::function<void(bool)> visibility;
  if (host_route) {
    visibility = [host_route](bool visible) {
      host_route->SetVisible(visible);
    };
  }
  auto* context_menu = new ui::ImGuiContextMenu(
      imgui_drawer(), input_sys, !gamepad_poll_running_.load(), host_route,
      std::move(visibility));
  context_menu_ = context_menu;
  context_menu_generation_.fetch_add(1);

  context_menu->SetInputOwnershipCallback([this]() {
    auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
    return !wx_window || !wx_window->frame() || wx_window->frame()->IsEnabled();
  });

  // Set callback to clear our pointer when menu closes
  context_menu->SetOnCloseCallback([this, context_menu]() {
    if (context_menu_ == context_menu) {
      context_menu_ = nullptr;
      context_menu_generation_.fetch_add(1);
    }
  });

  context_menu->AddAction(
      window_->IsFullscreen() ? "Exit Fullscreen" : "Fullscreen",
      [this]() { ToggleFullscreen(); }, "F11");

  // Get current vibration state
  bool vibration_enabled = false;
  if (input_sys) {
    vibration_enabled = input_sys->GetVibrationCvar();
  }

  std::string vibration_text =
      std::string("Vibration: ") + (vibration_enabled ? "On" : "Off");
  context_menu->AddAction(vibration_text,
                          [this]() { ToggleControllerVibration(); });

  context_menu->AddAction(
      "Take Screenshot", [this]() { TakeScreenshot(); }, "F12");

  context_menu->AddSeparator();

  context_menu->AddAction(
      "Post-Processing", [this]() { ToggleDisplayConfigDialog(); }, "F6");

  context_menu->AddAction(
      "Performance Settings", [this]() { TogglePerformanceTuningDialog(); },
      "F7");

  context_menu->AddAction(
      "Debug Settings", [this]() { ToggleDebugSettingsDialog(); }, "F8");

  context_menu->AddSeparator();

  context_menu->AddAction("Profiles Menu",
                          [this]() { ToggleProfilesConfigDialog(); });

  context_menu->AddAction("Audio", [this]() { ToggleAudioDialog(); });

  context_menu->AddSeparator();

  const char* return_label =
      DashboardIsHome() ? "Return to Dashboard" : "Return to Game List";
  context_menu->AddAction(return_label, [this, input_sys, return_label]() {
    new ui::ImGuiConfirmDialog(
        imgui_drawer(), return_label,
        "Really stop title? Unsaved progress will be lost.",
        [this](bool confirmed) {
          if (confirmed) {
            StopTitleAndReturnHome();
          }
        },
        input_sys);
  });

  context_menu->AddAction("Quit Xenia", [this, input_sys]() {
    new ui::ImGuiConfirmDialog(
        imgui_drawer(), "Quit Xenia",
        "Really quit Xenia? Unsaved progress will be lost.",
        [this](bool confirmed) {
          if (!confirmed) {
            return;
          }
          app_context_.CallInUIThreadDeferred(
              [this]() { window_->RequestClose(); });
        },
        input_sys);
  });

  // Show menu centered (ImGui handles positioning)
  context_menu->Show();
}

void EmulatorWindow::OnMouseUp(const ui::MouseEvent& e) {
  last_mouse_up = steady_clock::now();
}

void EmulatorWindow::TakeScreenshot() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  xe::ui::RawImage image;

  imgui_drawer_->EnableNotifications(false);

  if (!GetGraphicsSystemPresenter()->CaptureGuestOutput(image) ||
      GetGraphicsSystemPresenter() == nullptr) {
    XELOGE("Failed to capture guest output for screenshot");
    return;
  }

  imgui_drawer_->EnableNotifications(true);
  ExportScreenshot(image);
}

void EmulatorWindow::ExportScreenshot(const xe::ui::RawImage& image) {
  auto t = std::time(nullptr);

  // The format is: Year-Month-DayTHours-Minutes-Seconds based off ISO 8601
  std::string datetime =
      fmt::format("{:%Y-%m-%dT%H-%M-%S}", *std::localtime(&t));

  // Get the title id of the game because some titles contain characters that
  // cannot be used as a directory
  std::string title_id;
  if (emulator()->title_id()) {
    title_id = fmt::format("{:08X}", emulator()->title_id());
  } else {
    XELOGE("Failed to get the current title id");
    return;
  }

  // Find where xenia.exe or xenia_edge.exe is located and create a
  // screenshots folder
  auto screenshot_path =
      (xe::filesystem::GetExecutableFolder() / "screenshots" / title_id);

  if (!std::filesystem::exists(screenshot_path)) {
    std::filesystem::create_directories(screenshot_path);
  }

  std::string filename = fmt::format("{} - {}.png", title_id, datetime);
  SaveImage(screenshot_path / filename, image);

  const std::string notification_text =
      fmt::format("Screenshot saved: {}", filename);

  app_context_.CallInUIThread([this, notification_text]() {
    if (imgui_drawer()) {
      new ui::HostNotificationWindow(imgui_drawer(), "Screenshot Created!",
                                     notification_text, 0);
    }
  });
}

// Converts a RawImage into a PNG file
void EmulatorWindow::SaveImage(const std::filesystem::path& filepath,
                               const xe::ui::RawImage& image) {
  auto file = std::ofstream(filepath, std::ios::binary);
  if (!file.is_open()) {
    XELOGE("Failed to open file for writing: {}",
           xe::strip_pii(xe::path_to_utf8(filepath)));
    return;
  }

  auto result = stbi_write_png_to_func(
      [](void* context, void* data, int size) {
        auto file = reinterpret_cast<std::ofstream*>(context);
        file->write(reinterpret_cast<const char*>(data), size);
      },
      &file, image.width, image.height, 4, image.data.data(),
      (int)image.stride);
  if (result == 0) {
    XELOGE("Failed to write PNG to file: {}",
           xe::strip_pii(xe::path_to_utf8(filepath)));
    return;
  }
}

void EmulatorWindow::OnMouseDoubleClick(const ui::MouseEvent& e) {
  if (cvars::disable_game_window_mouse) {
    return;
  }
  // Don't toggle fullscreen if any ImGui dialogs are open
  // This allows users to double-click to select text in dialog input fields
  if (imgui_drawer_ && imgui_drawer_->HasOpenDialogs()) {
    return;
  }

  // Only toggle fullscreen on left button double-click
  if (e.button() == ui::MouseEvent::Button::kLeft) {
    ToggleFullscreen();
  }
}

void EmulatorWindow::FileDrop(const std::filesystem::path& path) {
  if (!emulator_initialized_) {
    return;
  }

  RunTitle(path);
}

void EmulatorWindow::FileOpen() {
  if (!emulator_initialized_) {
    return;
  }
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  const std::filesystem::path path = PickTitleFile();
  if (!path.empty()) {
    RunTitle(path);
  }
}

std::filesystem::path EmulatorWindow::PickTitleFile() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return {};
  }
  auto file_picker = xe::ui::FilePicker::Create();
  file_picker->set_mode(ui::FilePicker::Mode::kOpen);
  file_picker->set_type(ui::FilePicker::Type::kFile);
  file_picker->set_multi_selection(false);
  file_picker->set_title("Select Content Package");

  auto initial_dir = GetFilePickerInitialDirectory();
  if (!initial_dir.empty()) {
    file_picker->set_initial_directory(initial_dir);
  }

  // The first pattern of the first filter must be '*' (no extension) so
  // wxFileDialog passes an empty default extension to the native MSW dialog.
  // Otherwise the native dialog appends the first pattern's extension (e.g.
  // .iso) to extensionless filenames like GOD content packages.
  file_picker->set_extensions({
      {"Supported Files", "*;*.iso;*.xex;*.zar"},
      {"Disc Image (*.iso)", "*.iso"},
      {"Disc Archive (*.zar)", "*.zar"},
      {"Xbox Executable (*.xex)", "*.xex"},
      //{"Content Package (*.xcp)", "*.xcp" },
      {"All Files", "*"},
  });
  if (!file_picker->Show(window_.get()) ||
      file_picker->selected_files().empty()) {
    return {};
  }
  return file_picker->selected_files().front();
}

void EmulatorWindow::StartDashboard() {
  RunTitle(GetInstalledDashboardPath(), /*boot_animation=*/true);
}

std::filesystem::path EmulatorWindow::GetInstalledDashboardPath() const {
  return emulator_->GetInstalledDashboardPath();
}

bool EmulatorWindow::DashboardIsHome() const {
  std::error_code ec;
  return cvars::boot_to_dashboard &&
         std::filesystem::exists(GetInstalledDashboardPath(), ec);
}

void EmulatorWindow::AddMediaReference(bool folder, bool managed_copy) {
  if (!emulator_initialized_) {
    return;
  }
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  auto* kernel = emulator_->kernel_state();
  if (!kernel) {
    return;
  }
  // Keep the actual Producer through the picker, synchronous native IO,
  // notifications and result modal. Main close cancels the real owned picker;
  // a cancellation request never substitutes for its actual return.
  auto picker = ui::FilePicker::Create();
  picker->set_mode(ui::FilePicker::Mode::kOpen);
  picker->set_type(folder ? ui::FilePicker::Type::kDirectory
                          : ui::FilePicker::Type::kFile);
  picker->set_multi_selection(!folder);
  if (managed_copy) {
    picker->set_title(folder ? "Select a media folder to copy"
                             : "Select media files to copy");
  } else {
    picker->set_title(folder ? "Select a read-only media folder"
                             : "Select read-only media files");
  }
  if (!picker->Show(window_.get()) || emulator_->LifecycleClosing()) {
    return;
  }
  const auto paths = picker->selected_files();
  if (paths.empty()) {
    return;
  }
  auto* manager = kernel->xam_state()->content_manager();
  auto& fs = *kernel->file_system();
  if (managed_copy) {
    auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
    wxDialog copying(wx_window ? wx_window->frame() : nullptr, wxID_ANY,
                     _("Copy Media"));
    auto* layout = new wxBoxSizer(wxVERTICAL);
    auto* status = new wxStaticText(&copying, wxID_ANY, _("Copying selected media…"));
    auto* cancel_button = new wxButton(&copying, wxID_CANCEL, _("Cancel"));
    layout->Add(status, 0, wxEXPAND | wxALL, 12);
    layout->Add(cancel_button, 0, wxALIGN_RIGHT | wxALL, 12);
    copying.SetSizerAndFit(layout);
    copying.CentreOnParent();
    std::atomic<bool> canceled{false};
    xe::kernel::xam::ContentManager::MediaReferenceResult result;
    auto complete = std::make_unique<wxThreadEvent>(wxEVT_THREAD);
    std::thread worker;
    const auto cancel = [&] {
      canceled.store(true, std::memory_order_release);
      status->SetLabel(_("Finishing cancellation…"));
      cancel_button->Disable();
    };
    copying.Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { cancel(); }, wxID_CANCEL);
    copying.Bind(wxEVT_CLOSE_WINDOW, [&](wxCloseEvent& event) {
      cancel();
      if (event.CanVeto()) {
        event.Veto();
      } else if (copying.IsModal()) {
        copying.EndModal(wxID_CANCEL);
      }
    });
    copying.Bind(wxEVT_THREAD, [&](wxThreadEvent&) {
      if (copying.IsModal()) {
        copying.EndModal(wxID_OK);
      }
    });
    copying.Bind(wxEVT_SHOW, [&](wxShowEvent& event) {
      if (event.IsShown() && complete) {
        try {
          worker = std::thread([&, completion = std::move(complete)]() mutable {
            result = manager->AddMediaCopy(paths, folder, fs, &canceled);
            wxQueueEvent(&copying, completion.release());
          });
        } catch (const std::system_error& error) {
          result.error = error.code();
          copying.CallAfter([&] {
            if (copying.IsModal()) {
              copying.EndModal(wxID_CANCEL);
            }
          });
        }
      }
      event.Skip();
    });
    copying.ShowModal();
    canceled.store(true, std::memory_order_release);
    // The real lifecycle Producer above and this window outlive the worker.
    // A queued completion owns no emulator data and cannot outlive this dialog.
    if (worker.joinable()) {
      worker.join();
    }
    if (emulator_->LifecycleClosing()) {
      return;
    }
    if (result.active) {
      ShowWindowMessage(window_.get(), _("Media Sources"),
                        _("The copy is available as a read-only media source."),
                        wxICON_INFORMATION);
    } else if (result.error) {
      if (result.error == std::errc::operation_canceled && !result.persisted) {
        return;
      }
      ShowWindowMessage(
          window_.get(), _("Media Sources"),
          (result.pending && result.durable
               ? _("Copy recovery is pending. ")
               : (result.durable ? _("The copy was saved but is not active. ")
                                 : _("The copy did not finish. "))) +
              wxString::FromUTF8(result.error.message()),
          wxICON_WARNING);
    }
    return;
  }
  const auto result = manager->AddMediaReference(paths, folder, fs);
  if (result.error) {
    ShowWindowMessage(
        window_.get(), _("Media Sources"),
        (result.persisted ? _("The selection was saved but is not active: ")
                          : _("The selection could not be saved: ")) +
            wxString::FromUTF8(result.error.message()),
        wxICON_WARNING);
  } else {
    ShowWindowMessage(window_.get(), _("Media Sources"),
                      _("The selection was saved as a read-only media source."),
                      wxICON_INFORMATION);
  }
}
void EmulatorWindow::ManageMediaReferences() {
  if (!emulator_initialized_) {
    return;
  }
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  auto* kernel = emulator_->kernel_state();
  if (!kernel) {
    return;
  }
  auto* manager = kernel->xam_state()->content_manager();
  std::error_code error;
  const auto rows =
      manager->RestoreMediaReferences(*kernel->file_system(), error);
  if (error) {
    ShowWindowMessage(window_.get(), _("Media Sources"),
                      wxString::FromUTF8(error.message()), wxICON_WARNING);
    return;
  }
  if (rows.empty()) {
    ShowWindowMessage(window_.get(), _("Media Sources"),
                      _("No media sources have been saved."),
                      wxICON_INFORMATION);
    return;
  }
  wxArrayString choices;
  for (const auto& row : rows) {
    auto label = wxString::FromUTF8(row.name);
    if (row.managed_copy) {
      label += _(" (copy)");
    }
    if (!row.active) {
      label += _(" (inactive)");
    }
    choices.Add(label);
  }
  auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
  wxSingleChoiceDialog dialog(
      wx_window ? wx_window->frame() : nullptr,
      _("Choose a media source to remove. Original files are kept."),
      _("Media Sources"), choices);
  if (dialog.ShowModal() != wxID_OK || emulator_->LifecycleClosing()) {
    return;
  }
  const auto selected = dialog.GetSelection();
  if (selected < 0 || size_t(selected) >= rows.size()) {
    return;
  }
  const auto& chosen = rows[size_t(selected)];
  auto& fs = *kernel->file_system();
  const auto result = chosen.managed_copy
      ? manager->RemoveMediaCopy(chosen.id, fs)
      : manager->RemoveMediaReference(chosen.id, fs);
  if (result.error) {
    ShowWindowMessage(
        window_.get(), _("Media Sources"),
        (result.pending && result.durable
             ? _("Copy removal is pending. ")
             : (result.removed ? _("The source was removed with an incomplete operation. ")
                               : _("The source could not be removed. "))) +
            wxString::FromUTF8(result.error.message()),
        wxICON_WARNING);
  }
}

void EmulatorWindow::FileAddGames() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  auto file_picker = xe::ui::FilePicker::Create();
  file_picker->set_mode(ui::FilePicker::Mode::kOpen);
  file_picker->set_type(ui::FilePicker::Type::kDirectory);
  file_picker->set_title("Select directory to scan for games");

  auto initial_dir = GetFilePickerInitialDirectory();
  if (!initial_dir.empty()) {
    file_picker->set_initial_directory(initial_dir);
  }

  if (!file_picker->Show(window_.get())) {
    return;
  }
  auto selected = file_picker->selected_files();
  if (selected.empty()) {
    return;
  }
  std::filesystem::path root = selected[0];

  ui::GameScanProgressDialog::InstalledTitleMap already_installed;
  if (auto* library = game_library()) {
    for (const auto& g : library->entries()) {
      auto& discs = already_installed[g.title_id];
      for (const auto& p : g.paths) {
        discs.push_back({p.path});
      }
    }
  }

  using PendingImport = ui::GameScanProgressDialog::PendingImport;
  auto import_cb =
      [this](std::vector<std::vector<PendingImport>> groups) -> bool {
    auto* library = game_library();
    if (!library) {
      XELOGE("FileAddGames: game library not initialized");
      wxMessageBox(_("Xenia is not fully initialized yet. Try again "
                     "after the app finishes starting up."),
                   _("Import failed"), wxOK | wxICON_ERROR);
      return false;
    }
    size_t imported = 0;
    for (const auto& group : groups) {
      if (group.empty()) {
        continue;
      }
      const auto& primary = group.front().game;
      const std::string name = ResolveImportName(primary);
      bool changed = false;
      for (const auto& pi : group) {
        changed |= library->AddDisc(primary.title_id, name, pi.game.path);
      }
      if (!changed) {
        continue;
      }
      // A row can span releases, so each is pruned and given its own art
      // rather than the row's first source standing in for all of them.
      // AddDisc decided where each source landed, so ask for the key instead
      // of rebuilding it: a disc of a set is filed under its first disc's.
      std::set<uint32_t> pruned;
      std::set<uint32_t> arted;
      for (const auto& pi : group) {
        const auto* entry = library->FindByPath(primary.title_id, pi.game.path);
        if (!entry) {
          continue;
        }
        const LibraryKey key = entry->key();
        // A moved file reimports at its new path, so drop now-missing ones.
        if (pruned.insert(key.version).second) {
          library->PruneMissingPaths(key);
        }
        // STFS provides an icon; XEX/ISO don't. Only set when we have one,
        // and only from the first source of the release that carries one.
        if (!pi.game.icon_png.empty() && arted.insert(key.version).second) {
          library->SetIcon(key, pi.game.icon_png);
        }
      }
      ++imported;
    }
    XELOGI("FileAddGames: imported {} title(s)", imported);
    if (game_list_panel_ && !emulator_->is_title_open()) {
      game_list_panel_->Reload();
    }
    return true;
  };

  auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
  ui::GameScanProgressDialog dlg(wx_window ? wx_window->frame() : nullptr, root,
                                 std::move(already_installed),
                                 std::move(import_cb), wxString());
  dlg.ShowModal();
}

void EmulatorWindow::FileClose() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!emulator_->is_title_open()) {
    return;
  }
  // Render the confirmation through ImGui so it stacks correctly with any
  // open ImGui dialogs and doesn't deadlock the render panel's paint loop.
  new ui::ImGuiConfirmDialog(
      imgui_drawer(), "Stop title",
      "Really stop title? Unsaved progress will be lost.",
      [this](bool confirmed) {
        if (confirmed) {
          StopTitleAndReturnToList();
        }
      },
      emulator_->input_system());
}

bool EmulatorWindow::StopTitleAndReturnToList() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return false;
  }
  if (!emulator_->is_title_open()) {
    return false;
  }
  // Tear down Discord presence as the game stops, before we return to the list.
  if (cvars::discord) {
    discord::DiscordPresence::Shutdown();
  }
  target_pending_launch_ = false;
  // When in-process relaunch is off, spawn a fresh process with no target.
  // macOS always spawns (see XamLoaderLaunchTitle).
#if XE_PLATFORM_MAC
  const bool in_process = false;
#else
  const bool in_process = cvars::in_process_title_relaunch;
#endif
  if (!in_process) {
    if (auto cb = emulator_->on_launch_new_title()) {
      cb(/*host_path=*/{}, /*launch_module=*/{}, /*launch_flags=*/0,
         /*launch_data=*/{}, /*xbox_disc=*/{}, /*package=*/{});
    }
    return false;
  }
  // The installed lifecycle worker owns every teardown and its UI completion.
  const auto generation =
      emulator_->title_execution_state().snapshot().generation;
  return emulator_->SubmitLifecycleWork(
      EmulatorLifecycle::Kind::kReset, generation, [this] {
        emulator_->ResetTitle();
        app_context_.CallInUIThreadSynchronous([this] {
          RestoreListWindow();
          if (const std::string file = emulator_->TakeMissingXeFuFile();
              !file.empty()) {
            ShowMissingXeFuFile(file);
          }
        });
      });
}

bool EmulatorWindow::StopTitleAndReturnHome(bool explicit_dashboard) {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return false;
  }
  if (!explicit_dashboard && !DashboardIsHome()) {
    return StopTitleAndReturnToList();
  }
  if (!emulator_->is_title_open()) {
    return false;
  }
  const auto dashboard_path = GetInstalledDashboardPath();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(dashboard_path, ec)) {
    XELOGW("Dashboard is not installed; returning to the game list");
    return StopTitleAndReturnToList();
  }
  uint32_t launch_flags = 0;
  std::vector<uint8_t> launch_data;
  if (auto xam = emulator_->kernel_state()
                     ->GetKernelModule<kernel::xam::XamModule>("xam.xex")) {
    const auto& data = xam->loader_data();
    launch_flags = data.launch_flags;
    if (data.launch_data_present) {
      launch_data = data.launch_data;
    }
  }
  // Deferred, since the context menu asks from inside a draw. The dashboard's
  // launch clears the file XeFu found missing, so it's taken first. This also
  // lets a native HUD callback unwind before the old UI owner is drained.
  const auto generation =
      emulator_->title_execution_state().snapshot().generation;
  return app_context_.CallInUIThreadDeferred(
      [this, generation, dashboard_path, launch_flags,
       launch_data = std::move(launch_data),
       missing_xefu_file = emulator_->TakeMissingXeFuFile()]() mutable {
        RunTitle(dashboard_path, /*boot_animation=*/false, launch_flags,
                 std::move(launch_data), generation);
        if (!missing_xefu_file.empty()) {
          ShowMissingXeFuFile(missing_xefu_file);
        }
      });
}

void EmulatorWindow::OnLaunchFailed() {
  // Presence still shows the title a failed relaunch replaced.
  if (cvars::discord) {
    discord::DiscordPresence::Shutdown();
  }
  RestoreListWindow();
  if (const std::string missing_xefu_file = emulator_->TakeMissingXeFuFile();
      !missing_xefu_file.empty()) {
    ShowMissingXeFuFile(missing_xefu_file);
  } else {
    ShowWindowMessage(window_.get(), _("Title Launch Failed!"),
                      _("Failed to launch title.\n\nCheck xenia.log for "
                        "technical details."),
                      wxICON_ERROR);
  }
}

void EmulatorWindow::ShowMissingXeFuFile(const std::string& file) {
  const wxString message = wxString::Format(
      _("Original Xbox games run through XeFu, the Xbox 360's backward "
        "compatibility emulator, and %s is missing from its folder:\n\n%s\n\n"
        "Copy xbox.xex and the xefu*.xex files there from the Compatibility "
        "folder of an Xbox 360 hard drive."),
      wxString::FromUTF8(file),
      wxString::FromUTF8(xe::path_to_utf8(emulator_->xefu_path())));
  ShowWindowMessage(window_.get(), _("XeFu not found"), message,
                    wxICON_WARNING);
}

void EmulatorWindow::RestoreListWindow() {
  if (game_list_panel_) {
    game_list_panel_->Reload();
  }
  UpdateTitle();
  window_->ResetIcon();
  // The game list only shows windowed.
  if (window_->IsFullscreen()) {
    SetFullscreen(false);
  }
  window_->SetDesiredLogicalSize(default_logical_width_,
                                 default_logical_height_);
  // Render must be the visible center pane while we measure.
  target_pending_launch_ = true;
  ApplyContentVisibility();
  if (auto* wx = dynamic_cast<ui::WxWindow*>(window_.get())) {
    wx->EnsureInitialRenderSurfaceSize();
  }
  target_pending_launch_ = false;
  ApplyContentVisibility();
}

void EmulatorWindow::ApplyContentVisibility() {
  auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
  if (!wx_window) {
    return;
  }
  auto* aui = wx_window->aui_manager();
  auto* render_pane = wx_window->render_panel();
  if (!aui || !render_pane || !game_list_panel_) {
    return;
  }

  bool fullscreen = window_->IsFullscreen();
  bool title_open = emulator_ && emulator_->is_title_open();
  bool render_active = title_open || target_pending_launch_;
  bool show_render = fullscreen || render_active;
  bool show_list = !fullscreen && !render_active;

  auto& render_info = aui->GetPane(render_pane);
  auto& list_info = aui->GetPane(game_list_panel_);
  if (render_info.IsOk()) {
    render_info.Show(show_render);
  }
  if (list_info.IsOk()) {
    list_info.Show(show_list);
  }
  // Hide the toolbar in fullscreen so only the render surface is visible;
  // outside fullscreen, honor the user's View > Show Toolbar preference.
  wxWindow* toolbar_window =
      wx_toolbar_state_ ? wx_toolbar_state_->toolbar : nullptr;
  for (size_t i = 0; i < aui->GetAllPanes().GetCount(); ++i) {
    auto& pane = aui->GetAllPanes().Item(i);
    if (pane.window == render_pane || pane.window == game_list_panel_) {
      continue;
    }
    bool visible = !fullscreen;
    if (pane.window == toolbar_window) {
      visible = visible && show_toolbar_;
    }
    pane.Show(visible);
  }
  aui->Update();
  // AUI's pane.Show() doesn't always hide the underlying wxWindow.
  render_pane->Show(show_render);
  game_list_panel_->Show(show_list);
  if (show_render) {
    render_pane->Raise();
    render_pane->SetFocus();
  } else if (show_list) {
    game_list_panel_->Raise();
    game_list_panel_->FocusSearch();
  }

  if (wx_toolbar_state_ && wx_toolbar_state_->toolbar) {
    auto* tb = wx_toolbar_state_->toolbar;
    if (title_open) {
      tb->SetToolBitmap(kToolIdOpenBack, wx_toolbar_state_->back_bundle);
      tb->SetToolShortHelp(kToolIdOpenBack,
                           _("Stop the running title and return to the list"));
    } else {
      tb->SetToolBitmap(kToolIdOpenBack, wx_toolbar_state_->open_bundle);
      tb->SetToolShortHelp(kToolIdOpenBack, _("Open a title"));
    }
    // Settings tool stays visible during gameplay; its click handler
    // dispatches to the guide-button context menu when a title is running.
    if (auto* settings_item = tb->FindTool(kToolIdSettings)) {
      tb->SetToolShortHelp(kToolIdSettings,
                           title_open ? _("Guide") : _("Settings"));
    }
    RefreshAudioIcon();
    tb->Refresh();
  }

  if (file_open_menu_item_) {
    file_open_menu_item_->SetEnabled(!title_open);
  }
  if (file_stop_menu_item_) {
    file_stop_menu_item_->SetEnabled(title_open);
  }
  UpdateAddGamesMenuState();
  UpdateStartDashboardMenuState();
  // Subsystem-affecting cvars and tools (install/zar) only make sense between
  // launches.
  if (config_menu_) {
    config_menu_->SetEnabled(!title_open);
  }
  if (tools_menu_) {
    tools_menu_->SetEnabled(!title_open && !target_pending_launch_ &&
                            !emulator_->system_installation_pending());
  }
  if (audio_menu_) {
    audio_menu_->SetEnabled(title_open);
  }
}

void EmulatorWindow::ShowQuickSettings() {
  if (!emulator_initialized_) {
    return;
  }
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
  int rc;
  {
    QuickSettingsDialog dlg(wx_window ? wx_window->frame() : nullptr, this);
    rc = dlg.ShowModal();
  }
  if (rc == QuickSettingsDialog::kReturnAdvancedRequested) {
    config::ReloadConfig();
    ToggleConfigDialog();
  }
}

void EmulatorWindow::SetToolbarVisible(bool visible) {
  show_toolbar_ = visible;
  if (auto* config = wxConfigBase::Get()) {
    config->Write("/ui/show_toolbar", visible);
    config->Flush();
  }
  if (view_show_toolbar_item_) {
    view_show_toolbar_item_->SetChecked(visible);
  }

  // Shrink/grow the frame by the toolbar height so the render surface keeps
  // its size — otherwise the swap chain letterboxes in the freed band.
  auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
  wxFrame* frame = wx_window ? wx_window->frame() : nullptr;
  wxWindow* render_panel = wx_window ? wx_window->render_panel() : nullptr;
  const bool can_resize_frame = frame && render_panel &&
                                render_panel->IsShown() &&
                                !frame->IsMaximized() && !frame->IsFullScreen();
  wxSize preserved_render_size =
      can_resize_frame ? render_panel->GetClientSize() : wxSize(-1, -1);

  ApplyContentVisibility();

  if (can_resize_frame) {
    wxSize client_size = frame->GetClientSize();
    wxSize render_size_now = render_panel->GetClientSize();
    int target_w =
        preserved_render_size.x + (client_size.x - render_size_now.x);
    int target_h =
        preserved_render_size.y + (client_size.y - render_size_now.y);
    if (target_w != client_size.x || target_h != client_size.y) {
      frame->SetClientSize(target_w, target_h);
    }
  }
}

void EmulatorWindow::InstallContent() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  std::vector<std::filesystem::path> paths;

  auto file_picker = xe::ui::FilePicker::Create();
  file_picker->set_mode(ui::FilePicker::Mode::kOpen);
  file_picker->set_type(ui::FilePicker::Type::kFile);
  file_picker->set_multi_selection(true);
  file_picker->set_title("Select Content Package(s)");

  auto initial_dir = GetFilePickerInitialDirectory();
  if (!initial_dir.empty()) {
    file_picker->set_initial_directory(initial_dir);
  }

  file_picker->set_extensions({
      {"All Files", "*"},
  });
  if (file_picker->Show(window_.get())) {
    paths = file_picker->selected_files();
  }

  if (paths.empty()) {
    return;
  }

  InstallContentPackages(paths);
}

bool EmulatorWindow::InstallContentPackages(
    const std::vector<std::filesystem::path>& paths,
    const std::optional<ContentInstallTarget>& target) {
  return InstallContentPackagesImpl(paths, target, {}) ==
         ContentInstallOutcome::kInstalled;
}

EmulatorWindow::ContentInstallOutcome EmulatorWindow::InstallContentPackagesImpl(
    const std::vector<std::filesystem::path>& paths,
    const std::optional<ContentInstallTarget>& target,
    filesystem::RetainedFileInput retained) {
  if (!emulator_ || paths.empty() || (retained.file && paths.size() != 1)) {
    return ContentInstallOutcome::kFailed;
  }
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return ContentInstallOutcome::kCancelled;
  }
  std::error_code admission_error;
  auto operation = emulator_->TryBeginHostContentImport(admission_error);
  if (!operation) {
    ShowWindowMessage(window_.get(), _("Install Content"),
        _("Content installation is unavailable while a title or another "
          "storage operation is active. Stop the title and try again."),
        wxICON_INFORMATION);
    return ContentInstallOutcome::kFailed;
  }
  // One thread-neutral idle admission owns every prepared input/destination.
  // UI rows contain presentation bytes and numeric job IDs only.
  auto entries = std::make_shared<std::vector<Emulator::ContentInstallEntry>>();
  entries->reserve(paths.size());
  for (const auto& path : paths) {
    entries->emplace_back(path);
    entries->back().name_ = xe::path_to_utf8(path.filename());
  }
  const auto alive = library_fill_alive_;
  auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
  ui::InstallProgressDialog dialog(wx_window ? wx_window->frame() : nullptr,
                                  entries);
  const std::weak_ptr<Emulator::HostContentImport> weak_operation = operation;
  dialog.SetCancellationCallback([weak_operation] {
    if (const auto operation = weak_operation.lock()) { operation->Cancel(); }
  });
  struct JoinedWorker {
    std::thread thread;
    ~JoinedWorker() { if (thread.joinable()) { thread.join(); } }
  } worker;
  dialog.StartWhenShown([&worker, &retained, entries, target, weak_operation] {
    const auto operation = weak_operation.lock();
    if (!operation) { return; }
    auto install = [entries, target, operation,
                    input = std::move(retained)]() mutable {
      for (auto& entry : *entries) {
        try {
          // The backend validates the SAME opened header used for the job;
          // neither title/type/version checks nor path reconstruction live UI-side.
          if (XFAILED(operation->Prepare(entry.path_, entry, target,
                                         std::move(input)))) {
            continue;
          }
          operation->Install(entry);
        } catch (const std::exception& error) {
          std::lock_guard lock(*entry.mutex_);
          entry.installation_state_ = Emulator::InstallState::failed;
          entry.installation_result_ = X_STATUS_UNSUCCESSFUL;
          entry.installation_error_message_ = error.what();
        }
      }
    };
    try {
      worker.thread = std::thread(std::move(install));
    } catch (const std::exception& error) {
      operation->Cancel();
      for (auto& entry : *entries) {
        std::lock_guard lock(*entry.mutex_);
        entry.installation_state_ = Emulator::InstallState::failed;
        entry.installation_result_ = X_STATUS_UNSUCCESSFUL;
        entry.installation_error_message_ = error.what();
      }
    }
  });
  dialog.ShowModal();
  // Covers cancellation, X/window close, and closing before kickoff. A queued
  // kickoff owns only a weak token and can never extend native job authority.
  operation->Cancel();
  if (worker.thread.joinable()) { worker.thread.join(); }
  operation.reset();  // Dispose prepared native owners before another action.
  if (alive->load() && game_list_panel_) { game_list_panel_->RefreshContent(); }
  bool failed = false;
  for (const auto& entry : *entries) {
    std::lock_guard lock(*entry.mutex_);
    if (entry.installation_state_ == Emulator::InstallState::installed) {
      return ContentInstallOutcome::kInstalled;
    }
    failed |= entry.installation_state_ == Emulator::InstallState::failed &&
              entry.installation_result_ != X_STATUS_CANCELLED;
  }
  return failed ? ContentInstallOutcome::kFailed
                : ContentInstallOutcome::kCancelled;
}

void EmulatorWindow::InstallDownloadedContentUpdate(ui::ContentUpdate update) {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (target_pending_launch_ || emulator_->is_title_open()) {
    ShowWindowMessage(window_.get(), _("Download Xbox 360 Update"),
                      _("Close the running title before installing an update."),
                      wxICON_INFORMATION);
    return;
  }
  auto *wx_window = dynamic_cast<ui::WxWindow *>(window_.get());
  auto *parent = wx_window ? wx_window->frame() : nullptr;
  using Result = ui::UpdateDownloadResult;
  const auto result = ui::WithContentUpdate(
      parent, emulator_->system_files_path(), update,
      [&](const std::filesystem::path& package,
          filesystem::RetainedFileInput retained, uint32_t title,
          XContentType type, uint32_t version) {
        if (emulator_->LifecycleClosing()) {
          return Result::kCancelled;
        }
        ContentInstallTarget target;
        target.title_id = title;
        target.content_types = {type};
        if (version) {
          target.expected_title_version = version;
        }
        const auto installed =
            InstallContentPackagesImpl({package}, target, std::move(retained));
        if (installed == ContentInstallOutcome::kInstalled) {
          return Result::kSuccess;
        }
        return installed == ContentInstallOutcome::kCancelled
                   ? Result::kCancelled
                   : Result::kInstallFailed;
      });

  wxString error;
  switch (result) {
  case Result::kSuccess:
  case Result::kCancelled:
  case Result::kInstallFailed:
    return;
  case Result::kUnavailable:
    error = _("Couldn't download the update from Digiex. You can use "
              "Install Content with the package from a local copy.");
    break;
  case Result::kVerificationFailed:
    error = _("The downloaded archive didn't match the verified update.");
    break;
  case Result::kInsufficientSpace:
    error = _("There isn't enough space to download and stage the update.");
    break;
  case Result::kWriteFailed:
    error = _("Couldn't write the temporary update files.");
    break;
  }
  if (!emulator_->LifecycleClosing()) {
    ShowWindowMessage(window_.get(), _("Download Xbox 360 Update"), error,
                      wxICON_ERROR);
  }
}

void EmulatorWindow::InstallSystemFiles(bool download_official) {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (target_pending_launch_) {
    ShowWindowMessage(window_.get(), _("Install System Files"),
                      _("Wait for the pending title launch to finish."),
                      wxICON_INFORMATION);
    return;
  }
  auto installation = emulator_->TryBeginSystemInstallation();
  if (!installation) {
    ShowWindowMessage(
        window_.get(), _("Install System Files"),
        _("Close the running title before installing system files."),
        wxICON_INFORMATION);
    return;
  }
  auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
  auto* parent = wx_window ? wx_window->frame() : nullptr;
  auto result = ui::SystemFilesResult::kCancelled;
  const auto install = [&](wxInputStream& zip,
                           const std::function<bool()>& verify_archive) {
    if (emulator_->LifecycleClosing()) {
      return ui::SystemFilesResult::kCancelled;
    }
    ui::SystemFilesInstallOptions options;
    options.verify_archive = verify_archive;
    const auto install_with_options = [&] {
      wxProgressDialog progress(
          _("Install System Files"), _("Installing the system files..."), 100,
          parent, wxPD_APP_MODAL | wxPD_CAN_ABORT | wxPD_AUTO_HIDE);
      return ui::InstallSystemFiles(
          zip, emulator_->system_files_path(),
          [&progress](size_t done, size_t total) {
            return progress.Update(int(done * 100 / total));
          },
          options);
    };
    result = install_with_options();
    if (result != ui::SystemFilesResult::kMissingBaseFont) {
      return result;
    }
    if (download_official) {
      const auto font_download = ui::WithDownloadedSystemBaseFont(
          parent, emulator_->system_files_path(),
          [&](std::span<const uint8_t> font) {
            if (emulator_->LifecycleClosing()) {
              return ui::SystemFilesResult::kCancelled;
            }
            options.downloaded_base_font = font;
            result = install_with_options();
            options.downloaded_base_font = {};
            return result;
          });
      if (font_download == ui::UpdateDownloadResult::kCancelled ||
          emulator_->LifecycleClosing()) {
        result = ui::SystemFilesResult::kCancelled;
      }
      if (result != ui::SystemFilesResult::kMissingBaseFont) {
        return result;
      }
    }
    ShowWindowMessage(
        window_.get(), _("Install System Files"),
        _("This update includes a patch for XenonJKLatin.xtt. Select the "
          "compatible base XenonJKLatin.xtt from your system files."),
        wxICON_INFORMATION);
    auto font_picker = xe::ui::FilePicker::Create();
    font_picker->set_mode(ui::FilePicker::Mode::kOpen);
    font_picker->set_type(ui::FilePicker::Type::kFile);
    font_picker->set_multi_selection(false);
    font_picker->set_title(_("Select a Base System Font").utf8_string());
    font_picker->set_extensions({
        {"System Fonts (*.xtt)", "*.xtt"},
        {"All Files", "*"},
    });
    if (!font_picker->Show(window_.get()) || emulator_->LifecycleClosing() ||
        font_picker->selected_files().empty()) {
      result = ui::SystemFilesResult::kCancelled;
    } else {
      options.base_font = font_picker->selected_files().front();
      result = install_with_options();
    }
    return result;
  };
  if (download_official) {
    using DownloadResult = ui::UpdateDownloadResult;
    const auto download = ui::WithOfficialSystemUpdate(
        parent, emulator_->system_files_path(), install);
    wxString error;
    switch (download) {
      case DownloadResult::kSuccess:
      case DownloadResult::kCancelled:
      case DownloadResult::kInstallFailed:
        break;
      case DownloadResult::kUnavailable:
        error =
            _("Couldn't download the update from Microsoft. You can use "
              "Install System Files with a local ZIP.");
        break;
      case DownloadResult::kVerificationFailed:
        error =
            _("The downloaded file didn't match the verified Xbox 360 "
              "2.0.17559.0 update.");
        break;
      case DownloadResult::kInsufficientSpace:
        error =
            _("There isn't enough space to download and stage the system "
              "update.");
        break;
      case DownloadResult::kWriteFailed:
        error = _("Couldn't write the temporary system update file.");
        break;
    }
    if (!error.empty() && !emulator_->LifecycleClosing()) {
      ShowWindowMessage(window_.get(), _("Download Xbox 360 System Update"),
                        error, wxICON_ERROR);
    }
  } else {
    auto file_picker = xe::ui::FilePicker::Create();
    file_picker->set_mode(ui::FilePicker::Mode::kOpen);
    file_picker->set_type(ui::FilePicker::Type::kFile);
    file_picker->set_title(_("Select a USB System Update").utf8_string());
    file_picker->set_extensions({
        {"Zip Archives (*.zip)", "*.zip"},
        {"All Files", "*"},
    });
    if (file_picker->Show(window_.get()) &&
        !file_picker->selected_files().empty()) {
      const auto filename = file_picker->selected_files().front();
      wxLogNull no_wx_log;
      wxFFileInputStream input(wxString::FromUTF8(path_to_utf8(filename)));
      result = install(input, {});
    }
  }
  if (result == ui::SystemFilesResult::kSuccess &&
      !emulator_->RefreshInstalledSystemSource(true)) {
    XELOGW(
        "System files installed locally; read source refresh is unavailable");
  }
  installation.reset();
  UpdateStartDashboardMenuState();

  switch (result) {
    case ui::SystemFilesResult::kSuccess:
      ShowWindowMessage(
          window_.get(), _("System files installed"),
          wxString::Format(_("The system files are installed in:\n%s"),
                           wxString::FromUTF8(xe::path_to_utf8(
                               emulator_->system_files_path()))),
          wxICON_INFORMATION);
      break;
    case ui::SystemFilesResult::kCancelled:
      break;
    case ui::SystemFilesResult::kNotSystemUpdate:
      ShowWindowMessage(window_.get(), _("Install System Files"),
                        _("This file isn't a USB system update."),
                        wxICON_WARNING);
      break;
    case ui::SystemFilesResult::kReadFailed:
      ShowWindowMessage(window_.get(), _("Install System Files"),
                        _("Failed to read the system update."), wxICON_ERROR);
      break;
    case ui::SystemFilesResult::kWriteFailed:
      ShowWindowMessage(window_.get(), _("Install System Files"),
                        _("Failed to write the system files."), wxICON_ERROR);
      break;
    case ui::SystemFilesResult::kMissingBaseFont:
      ShowWindowMessage(window_.get(), _("Install System Files"),
                        _("A compatible base system font (.xtt) is required "
                          "for this update."),
                        wxICON_WARNING);
      break;
    case ui::SystemFilesResult::kInvalidBaseFont:
      ShowWindowMessage(window_.get(), _("Install System Files"),
                        _("The base system font is invalid or unsupported."),
                        wxICON_WARNING);
      break;
    case ui::SystemFilesResult::kBaseFontMismatch:
      ShowWindowMessage(window_.get(), _("Install System Files"),
                        _("The base system font does not match this update."),
                        wxICON_WARNING);
      break;
    case ui::SystemFilesResult::kBackupFailed:
      ShowWindowMessage(window_.get(), _("Install System Files"),
                        _("Failed to back up the existing system files."),
                        wxICON_ERROR);
      break;
    case ui::SystemFilesResult::kRestoreFailed:
      ShowWindowMessage(
          window_.get(), _("Install System Files"),
          wxString::Format(
              _("The previous system files couldn't be put back in place. "
                "Move their folders back or delete them to install again. "
                "They are in:\n%s"),
              wxString::FromUTF8(
                  xe::path_to_utf8(ui::GetUnrestoredSystemFilesPath(
                      emulator_->system_files_path())))),
          wxICON_ERROR);
      break;
  }
}

void EmulatorWindow::ShowContentDirectory() {
  auto content_root = emulator_->content_root();

  if (!std::filesystem::exists(content_root)) {
    std::filesystem::create_directories(content_root);
  }

  LaunchFileExplorer(content_root);
}

void EmulatorWindow::CpuTimeScalarReset() {
  Clock::set_guest_time_scalar(1.0);
  UpdateTitle();
}

void EmulatorWindow::CpuTimeScalarSetHalf() {
  Clock::set_guest_time_scalar(Clock::guest_time_scalar() / 2.0);
  UpdateTitle();
}

void EmulatorWindow::CpuTimeScalarSetDouble() {
  Clock::set_guest_time_scalar(Clock::guest_time_scalar() * 2.0);
  UpdateTitle();
}

void EmulatorWindow::CpuBreakIntoDebugger() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!cvars::debug) {
    xe::ui::ImGuiDialog::ShowMessageBox(imgui_drawer_.get(), "Xenia Debugger",
                                        "Xenia must be launched with the "
                                        "--debug flag in order to enable "
                                        "debugging.");
    return;
  }
  auto processor = emulator()->processor();
  if (!processor) {
    return;
  }
  if (processor->execution_state() == cpu::ExecutionState::kRunning) {
    // Currently running, so interrupt (and show the debugger).
    processor->Pause();
  } else {
    // Not running, so just bring the debugger into focus.
    processor->ShowDebugger();
  }
}

void EmulatorWindow::CpuBreakIntoHostDebugger() { xe::debugging::Break(); }

void EmulatorWindow::GpuTraceFrame() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (auto* graphics = emulator()->graphics_system()) {
    graphics->RequestFrameTrace();
  }
}

void EmulatorWindow::GpuClearCaches() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  auto graphics_system = emulator()->graphics_system();
  if (!graphics_system) {
    return;
  }
  graphics_system->ClearCaches();
  graphics_system->InvalidateGpuMemory();

  graphics_system->command_processor()->CallInThread([graphics_system]() {
    graphics_system->command_processor()->ClearReadbackBuffers();
  });
}

void EmulatorWindow::SetFullscreen(bool fullscreen) {
  if (window_->IsFullscreen() == fullscreen) {
    return;
  }
  window_->SetFullscreen(fullscreen);
}

void EmulatorWindow::ToggleFullscreen() {
  SetFullscreen(!window_->IsFullscreen());
}

void EmulatorWindow::ToggleDisplayConfigDialog() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (postprocessing_dialog_) {
    postprocessing_dialog_->CloseDialog();
    postprocessing_dialog_ = nullptr;
    return;
  }

  postprocessing_dialog_ = new ui::ImGuiPostProcessingDialog(
      imgui_drawer(), this, emulator()->input_system());
  postprocessing_dialog_->SetOnCloseCallback(
      [this]() { postprocessing_dialog_ = nullptr; });
}

void EmulatorWindow::TogglePerformanceTuningDialog() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (performance_dialog_) {
    performance_dialog_->CloseDialog();
    performance_dialog_ = nullptr;
    return;
  }

  performance_dialog_ = new ui::ImGuiPerformanceDialog(
      imgui_drawer(), this, emulator()->input_system());
  performance_dialog_->SetOnCloseCallback(
      [this]() { performance_dialog_ = nullptr; });
}

void EmulatorWindow::ToggleDebugSettingsDialog() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (debug_dialog_) {
    debug_dialog_->CloseDialog();
    debug_dialog_ = nullptr;
    return;
  }

  debug_dialog_ = new ui::ImGuiDebugDialog(imgui_drawer(), this,
                                           emulator()->input_system());
  debug_dialog_->SetOnCloseCallback([this]() { debug_dialog_ = nullptr; });
}

void EmulatorWindow::RefreshProfileMenu() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!profile_menu_) {
    return;
  }
  while (profile_menu_->child_count() > 0) {
    profile_menu_->RemoveChild(profile_menu_->child(0));
  }
  PopulateProfileMenu(profile_menu_);
  window_->CompleteMainMenuItemsUpdate();
  RefreshProfileIcon();
  UpdateAddGamesMenuState();
}

void EmulatorWindow::UpdateAddGamesMenuState() {
  if (!file_add_games_menu_item_) {
    return;
  }
  const bool title_open = emulator_ && emulator_->is_title_open();
  file_add_games_menu_item_->SetEnabled(!title_open);
}

void EmulatorWindow::UpdateStartDashboardMenuState() {
  if (!file_start_dashboard_menu_item_ || !emulator_) {
    return;
  }
  std::error_code ec;
  file_start_dashboard_menu_item_->SetEnabled(
      !emulator_->is_title_open() &&
      std::filesystem::exists(GetInstalledDashboardPath(), ec));
}

void EmulatorWindow::PopulateProfileMenu(ui::MenuItem* parent) {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!parent) {
    return;
  }
  auto* kernel_state = emulator_->kernel_state();
  auto* xam_state = kernel_state ? kernel_state->xam_state() : nullptr;
  auto* pm = xam_state ? xam_state->profile_manager() : nullptr;
  if (pm) {
    const auto* accounts = pm->GetAccounts();
    if (accounts) {
      for (const auto& [xuid, account_info] : *accounts) {
        std::string gamertag = account_info.GetGamertagString();
        if (gamertag.empty()) {
          gamertag = fmt::format("{:016X}", xuid);
        }
        uint8_t logged_slot = pm->GetUserIndexAssignedToProfile(xuid);
        bool signed_in = logged_slot < 4;
        wxString entry_label =
            signed_in ? wxString::Format(_("%s (Slot %d)"),
                                         wxString::FromUTF8(gamertag),
                                         logged_slot + 1)
                      : wxString::FromUTF8(gamertag);
        auto entry =
            ui::WxMenuItem::Create(ui::MenuItem::Type::kPopup, entry_label);

        auto login =
            ui::WxMenuItem::Create(ui::MenuItem::Type::kPopup, _("Login"));
        for (uint8_t slot = 0; slot < 4; ++slot) {
          uint64_t this_xuid = xuid;
          uint8_t this_slot = slot;
          wxString slot_label = wxString::Format(_("Slot %d"), slot + 1);
          if (signed_in && slot == logged_slot) {
            slot_label = wxT("✓ ") + slot_label;
          }
          login->AddChild(ui::WxMenuItem::Create(
              ui::MenuItem::Type::kString, slot_label, "",
              [this, this_xuid, this_slot]() {
                auto producer = emulator_->AdmitLifecyclePreparation();
                if (!producer) {
                  return;
                }
                if (auto* xs = emulator_->kernel_state()
                                   ? emulator_->kernel_state()->xam_state()
                                   : nullptr) {
                  if (auto* m = xs->profile_manager()) {
                    m->Login(this_xuid, this_slot);
                  }
                }
                if (game_list_panel_ && !emulator_->is_title_open()) {
                  game_list_panel_->Reload();
                }
                RefreshProfileMenu();
              }));
        }
        entry->AddChild(std::move(login));

        uint64_t this_xuid = xuid;
        auto logout = ui::WxMenuItem::Create(
            ui::MenuItem::Type::kString, _("Logout"), "", [this, this_xuid]() {
              auto producer = emulator_->AdmitLifecyclePreparation();
              if (!producer) {
                return;
              }
              if (auto* xs = emulator_->kernel_state()
                                 ? emulator_->kernel_state()->xam_state()
                                 : nullptr) {
                if (auto* m = xs->profile_manager()) {
                  uint8_t s = m->GetUserIndexAssignedToProfile(this_xuid);
                  if (s < 4) {
                    m->Logout(s);
                  }
                }
              }
              if (game_list_panel_ && !emulator_->is_title_open()) {
                game_list_panel_->Reload();
              }
              RefreshProfileMenu();
            });
        auto* logout_ptr = logout.get();
        entry->AddChild(std::move(logout));
        logout_ptr->SetEnabled(signed_in);

        uint64_t edit_xuid = xuid;
        auto edit_item = ui::WxMenuItem::Create(
            ui::MenuItem::Type::kString, _("Edit..."), "", [this, edit_xuid]() {
              auto producer = emulator_->AdmitLifecyclePreparation();
              if (!producer) {
                return;
              }
              auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
              ProfileEditorDialog dlg(wx_window ? wx_window->frame() : nullptr,
                                      this, edit_xuid);
              if (dlg.ShowModal() == wxID_OK) {
                RefreshProfileMenu();
              }
            });
        auto* edit_ptr = edit_item.get();
        entry->AddChild(std::move(edit_item));
        edit_ptr->SetEnabled(signed_in);

        parent->AddChild(std::move(entry));
      }
    }
  }

  parent->AddChild(ui::WxMenuItem::Create(ui::MenuItem::Type::kSeparator));
  parent->AddChild(ui::WxMenuItem::Create(
      ui::MenuItem::Type::kString, _("Create new..."), "", [this]() {
        auto producer = emulator_->AdmitLifecyclePreparation();
        if (!producer) {
          return;
        }
        auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
        if (!ShowLocalProfileCreation(
                wx_window ? wx_window->frame() : nullptr, *emulator_, false)) {
          return;
        }
        RefreshProfileMenu();
      }));
}

void EmulatorWindow::ShowProfilePopupMenu() {
  if (!emulator_initialized_) {
    return;
  }
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!wx_toolbar_state_ || !wx_toolbar_state_->toolbar) {
    return;
  }
  // Build a fresh, detached menu — wxWidgets forbids popping up a wxMenu
  // while it's attached to the menu bar.
  auto popup = ui::MenuItem::Create(ui::MenuItem::Type::kPopup, "");
  PopulateProfileMenu(popup.get());
  auto* wx_popup = dynamic_cast<ui::WxMenuItem*>(popup.get());
  if (!wx_popup) {
    return;
  }
  auto* menu = wx_popup->GetMenu();
  if (!menu) {
    return;
  }
  auto* tb = wx_toolbar_state_->toolbar;
  auto rect = tb->GetToolRect(kToolIdProfile);
  HostPopupScope active_popup(*this, *menu);
  tb->PopupMenu(menu, rect.GetLeft(), rect.GetBottom());
}

void EmulatorWindow::RefreshControllersMenu() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!controllers_menu_) {
    return;
  }
  while (controllers_menu_->child_count() > 0) {
    controllers_menu_->RemoveChild(controllers_menu_->child(0));
  }
  PopulateControllersMenu(controllers_menu_);
  window_->CompleteMainMenuItemsUpdate();
  RefreshControllerToolbar();
}

void EmulatorWindow::RefreshControllerToolbar() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!wx_toolbar_state_ || !wx_toolbar_state_->toolbar) {
    return;
  }
  auto* tb = wx_toolbar_state_->toolbar;
  auto& s = *wx_toolbar_state_;

  // Fetch current bindings.
  std::vector<InputSystem::EnumeratedDevice> devices;
  std::array<std::vector<InputSystem::SlotBinding>, XUserMaxUserCount> bindings;
  if (auto* is = emulator_ ? emulator_->input_system() : nullptr) {
    auto lock = is->lock();
    devices = is->EnumerateDevices();
    for (uint32_t slot = 0; slot < XUserMaxUserCount; ++slot) {
      bindings[slot] = is->GetSlotBindings(slot);
    }
  }

  // Update each fixed controller slot's bitmap — bound slot gets the
  // appropriate type icon, empty slot keeps a transparent placeholder so the
  // toolbar geometry never changes.
  for (uint32_t slot = 0; slot < XUserMaxUserCount; ++slot) {
    const int id = kToolIdControllerBase + static_cast<int>(slot);
    const wxString names = SlotDeviceNames(bindings[slot]);
    if (names.empty()) {
      tb->SetToolBitmap(id, s.controller_empty_bundle);
      tb->SetToolShortHelp(id, wxEmptyString);
      tb->EnableTool(id, false);
      continue;
    }
    // The icon shows the type the guest sees, which the first device that
    // isn't a plain gamepad sets, and the keyboard only when it's alone.
    bool keyboard_only = true;
    uint8_t effective = 0x01;
    for (const auto& binding : bindings[slot]) {
      if (!binding.driver) {
        continue;
      }
      auto d =
          std::find_if(devices.begin(), devices.end(), [&](const auto& dev) {
            return dev.driver == binding.driver &&
                   dev.info.driver_slot == binding.driver_slot;
          });
      if (d == devices.end() || d->info.stable_id == "keyboard") {
        continue;
      }
      keyboard_only = false;
      if (effective == 0x01) {
        // User override takes precedence over the device's detected subtype.
        effective =
            EffectiveSubtype(d->info.subtype, d->info.native_subtype, binding);
      }
    }
    const wxBitmapBundle* bundle = &s.controller_gamepad_bundle;
    if (keyboard_only) {
      bundle = &s.controller_keyboard_bundle;
    } else {
      switch (effective) {
        case 0x02:  // WHEEL
          bundle = &s.controller_wheel_bundle;
          break;
        case 0x03:  // ARCADE_STICK
          bundle = &s.controller_arcade_stick_bundle;
          break;
        case 0x04:  // FLIGHT_STICK
          bundle = &s.controller_flight_stick_bundle;
          break;
        case 0x05:  // DANCE_PAD
          bundle = &s.controller_dance_pad_bundle;
          break;
        case 0x06:  // GUITAR
        case 0x07:  // GUITAR_ALTERNATE
        case 0x0B:  // GUITAR_BASS
          bundle = &s.controller_guitar_bundle;
          break;
        case 0x08:  // DRUM_KIT
          bundle = &s.controller_drum_bundle;
          break;
        default:
          break;
      }
    }
    tb->SetToolBitmap(id, *bundle);
    tb->SetToolShortHelp(
        id, wxString::Format(_("Slot %d"), slot + 1) + ": " + names);
    tb->EnableTool(id, true);
  }
  tb->Refresh();
}

void EmulatorWindow::ShowControllersPopupMenu() {
  if (!emulator_initialized_) {
    return;
  }
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!wx_toolbar_state_ || !wx_toolbar_state_->toolbar) {
    return;
  }
  // Detached menu like ShowProfilePopupMenu — wx forbids popping up a wxMenu
  // that's currently attached to the menu bar.
  auto popup = ui::MenuItem::Create(ui::MenuItem::Type::kPopup, "");
  PopulateControllersMenu(popup.get());
  auto* wx_popup = dynamic_cast<ui::WxMenuItem*>(popup.get());
  if (!wx_popup) {
    return;
  }
  auto* menu = wx_popup->GetMenu();
  if (!menu) {
    return;
  }
  auto* tb = wx_toolbar_state_->toolbar;
  // Anchor on slot 0's tool (always present).
  auto rect = tb->GetToolRect(kToolIdControllerBase);
  HostPopupScope active_popup(*this, *menu);
  tb->PopupMenu(menu, rect.GetLeft(), rect.GetBottom());
}

void EmulatorWindow::PopulateControllersMenu(ui::MenuItem* parent) {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!parent) {
    return;
  }
  auto* input_sys = emulator_ ? emulator_->input_system() : nullptr;
  if (!input_sys) {
    return;
  }

  auto lock = input_sys->lock();
  auto devices = input_sys->EnumerateDevices();

  // A bound device's "Disconnect" action and type override.
  auto add_device_items = [this, &devices](
                              ui::MenuItem* menu,
                              const InputSystem::SlotBinding& binding) {
    InputDriver* driver = binding.driver;
    uint8_t driver_slot = binding.driver_slot;
    menu->AddChild(ui::WxMenuItem::Create(
        ui::MenuItem::Type::kString, _("Disconnect"), "",
        [this, driver, driver_slot]() {
          auto producer = emulator_->AdmitLifecyclePreparation();
          if (!producer) {
            return;
          }
          auto* is = emulator_ ? emulator_->input_system() : nullptr;
          if (!is) {
            return;
          }
          auto l = is->lock();
          is->UnbindDevice(driver, driver_slot);
        }));

    // "Type: <effective>" submenu lets the user override the subtype the
    // guest sees (e.g. expose a regular pad as a wheel or drum kit).
    uint8_t detected = 0x01;
    uint8_t native_subtype = 0;
    for (const auto& dev : devices) {
      if (dev.driver == driver && dev.info.driver_slot == driver_slot) {
        detected = dev.info.subtype;
        native_subtype = dev.info.native_subtype;
        break;
      }
    }
    wxString type_label = wxString::Format(
        _("Type: %s"),
        SubtypeName(EffectiveSubtype(detected, native_subtype, binding)));
    auto type_entry =
        ui::WxMenuItem::Create(ui::MenuItem::Type::kPopup, type_label);

    // Auto reads a device with a native mode through XInput, an override
    // through SDL's mapping.
    wxString auto_label = wxString::Format(
        _("Auto (%s)"),
        native_subtype ? wxString(wxT("XInput")) : SubtypeName(detected));
    if (binding.subtype_override == 0) {
      auto_label = wxT("✓ ") + auto_label;
    }
    type_entry->AddChild(ui::WxMenuItem::Create(
        ui::MenuItem::Type::kString, auto_label, "",
        [this, driver, driver_slot]() {
          auto producer = emulator_->AdmitLifecyclePreparation();
          if (!producer) {
            return;
          }
          auto* is = emulator_ ? emulator_->input_system() : nullptr;
          if (!is) {
            return;
          }
          auto l = is->lock();
          is->SetSubtypeOverride(driver, driver_slot, 0);
        }));
    for (uint8_t st : kSelectableSubtypes) {
      const bool active = binding.subtype_override == st;
      wxString item_label =
          active ? wxT("✓ ") + SubtypeName(st) : SubtypeName(st);
      uint8_t captured = st;
      type_entry->AddChild(ui::WxMenuItem::Create(
          ui::MenuItem::Type::kString, item_label, "",
          [this, driver, driver_slot, captured]() {
            auto producer = emulator_->AdmitLifecyclePreparation();
            if (!producer) {
              return;
            }
            auto* is = emulator_ ? emulator_->input_system() : nullptr;
            if (!is) {
              return;
            }
            auto l = is->lock();
            is->SetSubtypeOverride(driver, driver_slot, captured);
          }));
    }
    menu->AddChild(std::move(type_entry));
  };

  for (uint32_t slot = 0; slot < XUserMaxUserCount; ++slot) {
    const auto& bindings = input_sys->GetSlotBindings(slot);
    wxString slot_label = wxString::Format(_("Slot %d"), slot + 1);
    const wxString names = SlotDeviceNames(bindings);
    if (!names.empty()) {
      slot_label += ": " + names;
    }
    auto slot_entry =
        ui::WxMenuItem::Create(ui::MenuItem::Type::kPopup, slot_label);

    // A slot with one device lists its actions directly, one with several
    // gets a submenu per device, and an empty slot goes straight to the
    // device list.
    std::vector<const InputSystem::SlotBinding*> bound;
    for (const auto& binding : bindings) {
      if (binding.driver) {
        bound.push_back(&binding);
      }
    }
    if (bound.size() == 1) {
      add_device_items(slot_entry.get(), *bound[0]);
    } else {
      for (const auto* binding : bound) {
        auto device_entry =
            ui::WxMenuItem::Create(ui::MenuItem::Type::kPopup,
                                   wxString::FromUTF8(binding->display_name));
        add_device_items(device_entry.get(), *binding);
        slot_entry->AddChild(std::move(device_entry));
      }
    }

    // One entry per enumerated device, which picking adds to the slot.
    for (const auto& dev : devices) {
      const bool here = dev.bound_slot == static_cast<int>(slot);
      wxString device_label =
          here ? wxT("✓ ") + wxString::FromUTF8(dev.info.display_name)
               : wxString::FromUTF8(dev.info.display_name);
      InputDriver* driver = dev.driver;
      uint8_t driver_slot = dev.info.driver_slot;
      std::string stable_id = dev.info.stable_id;
      std::string display_name = dev.info.display_name;
      slot_entry->AddChild(ui::WxMenuItem::Create(
          ui::MenuItem::Type::kString, device_label, "",
          [this, slot, driver, driver_slot, stable_id, display_name]() {
            auto producer = emulator_->AdmitLifecyclePreparation();
            if (!producer) {
              return;
            }
            auto* is = emulator_ ? emulator_->input_system() : nullptr;
            if (!is) {
              return;
            }
            auto l = is->lock();
            is->BindSlot(slot, driver, driver_slot, stable_id, display_name);
          }));
    }

    parent->AddChild(std::move(slot_entry));
  }
}

void EmulatorWindow::RefreshProfileIcon() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (!wx_toolbar_state_ || !wx_toolbar_state_->toolbar) {
    return;
  }
  auto* tb = wx_toolbar_state_->toolbar;

  auto* kernel_state = emulator_->kernel_state();
  auto* xs = kernel_state ? kernel_state->xam_state() : nullptr;
  auto* pm = xs ? xs->profile_manager() : nullptr;
  kernel::xam::UserProfile* signed_in = nullptr;
  if (pm) {
    for (uint8_t i = 0; i < XUserMaxUserCount; ++i) {
      if (auto* p = pm->GetProfile(i)) {
        signed_in = p;
        break;
      }
    }
  }

  auto decode_to_bundle = [](std::span<const uint8_t> data) -> wxBitmapBundle {
    if (data.empty()) {
      return {};
    }
    wxMemoryInputStream stream(data.data(), data.size());
    wxImage img;
    if (!img.LoadFile(stream, wxBITMAP_TYPE_ANY)) {
      return {};
    }
    if (img.GetWidth() != kToolbarIconSize ||
        img.GetHeight() != kToolbarIconSize) {
      img.Rescale(kToolbarIconSize, kToolbarIconSize, wxIMAGE_QUALITY_HIGH);
    }
    return wxBitmapBundle::FromBitmap(wxBitmap(img));
  };

  wxBitmapBundle bundle;
  if (signed_in) {
    // Try the 64-px tile first, fall back to the 32-px tile (decode_to_bundle
    // upscales as needed) so a profile that only has a small icon still
    // shows something instead of the default user art.
    for (auto tile : {kernel::xam::XTileType::kPersonalGamerTile,
                      kernel::xam::XTileType::kGamerTile,
                      kernel::xam::XTileType::kPersonalGamerTileSmall,
                      kernel::xam::XTileType::kGamerTileSmall}) {
      bundle = decode_to_bundle(signed_in->GetProfileIcon(tile));
      if (bundle.IsOk()) {
        break;
      }
    }
  }
  if (!bundle.IsOk()) {
    bundle = wx_toolbar_state_->profile_default_bundle;
  }
  tb->SetToolBitmap(kToolIdProfile, bundle);

  if (wx_toolbar_state_->profile_label) {
    wxString text = _("Not logged in");
    if (signed_in && pm) {
      auto* accounts = pm->GetAccounts();
      auto it = accounts ? accounts->find(signed_in->xuid())
                         : decltype(accounts->end())();
      if (accounts && it != accounts->end()) {
        std::string gt = it->second.GetGamertagString();
        if (!gt.empty()) {
          text = wxString::FromUTF8(gt);
        }
      }
    }
    wx_toolbar_state_->profile_label->SetLabel(text);
  }
  tb->Refresh();
}

void EmulatorWindow::ShowNoProfilePrompt() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
  wxWindow* parent = wx_window ? wx_window->frame() : nullptr;

  const bool offer_migration = emulator_->HasDataToMigrate();

  wxMessageDialog prompt(
      parent,
      _("There is no profile available. You will not be able to save "
        "without one.\n\nWould you like to create one now?"),
      _("No Profiles Found"), wxYES_NO | wxICON_QUESTION);
  // wxWidgets treats `&` as a mnemonic; `&&` renders as a single `&`.
  prompt.SetYesNoLabels(offer_migration ? _("Create profile && migrate data")
                                        : _("Create profile"),
                        _("Not now"));
  if (prompt.ShowModal() != wxID_YES) {
    return;
  }

  const auto result = ShowLocalProfileCreation(parent, *emulator_, offer_migration);
  if (!result) { return; }
  const bool created = result->published;
  if (created && offer_migration) {
    const uint32_t failures = emulator_->DataMigration(0xB13EBABEBABEBABE);
    ShowWindowMessage(
        window_.get(), _("Data migration"),
        failures ? wxString::Format(
                       _("Some of your existing data couldn't be migrated to "
                         "the new profile. Items that failed: %u\n\nCheck "
                         "xenia.log for technical details."),
                       failures)
                 : _("Your existing data was migrated to the new profile."),
        failures ? wxICON_WARNING : wxICON_INFORMATION);
  }
  RefreshProfileMenu();

  wxMessageDialog add_games_prompt(
      parent,
      _("Would you like to add games now?\n\nYou can also do this later "
        "from File -> Add games."),
      _("Add Games"), wxYES_NO | wxICON_QUESTION);
  add_games_prompt.SetYesNoLabels(_("Add games"), _("Not now"));
  if (add_games_prompt.ShowModal() == wxID_YES) {
    FileAddGames();
  }
}

void EmulatorWindow::ToggleProfilesConfigDialog() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (profile_dialog_) {
    profile_dialog_->CloseDialog();
    return;
  }

  profile_dialog_ =
      new ProfileConfigDialog(imgui_drawer(), this, emulator()->input_system());
  profile_dialog_->SetOnCloseCallback([this]() { profile_dialog_ = nullptr; });
}

void EmulatorWindow::ToggleConfigDialog() { OpenConfigDialog(""); }

void EmulatorWindow::OpenConfigDialog(const std::string& category) {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
  AdvancedSettingsDialog dlg(wx_window ? wx_window->frame() : nullptr, this);
  if (!category.empty()) {
    dlg.SelectCategory(category);
  }
  dlg.ShowModal();
}

void EmulatorWindow::ToggleAudioDialog() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  if (audio_dialog_) {
    audio_dialog_->CloseDialog();
    audio_dialog_ = nullptr;
    return;
  }

  audio_dialog_ =
      new ui::ImGuiAudioDialog(imgui_drawer(), emulator()->input_system());
  audio_dialog_->SetOnCloseCallback([this]() {
    audio_dialog_ = nullptr;
    RefreshAudioIcon();
  });
  // The dialog draws on the UI thread, so refresh the icon directly (live).
  audio_dialog_->SetOnChangeCallback([this]() { RefreshAudioIcon(); });
}

void EmulatorWindow::ToggleMute() {
  uint32_t current = cvars::volume > 100 ? 100 : cvars::volume;
  if (current > 0) {
    pre_mute_volume_ = current;
    apu::SetVolume(0);
  } else {
    apu::SetVolume(pre_mute_volume_ > 0 ? pre_mute_volume_ : 100);
  }
  RefreshAudioIcon();
}

void EmulatorWindow::RefreshAudioIcon() {
  if (!wx_toolbar_state_ || !wx_toolbar_state_->toolbar) {
    return;
  }

  int percent = cvars::volume > 100 ? 100 : static_cast<int>(cvars::volume);

  // 0 = mute, 1 = low, 2 = mid, 3 = full.
  int bucket = 0;
  if (percent > 0) {
    bucket = percent <= 33 ? 1 : (percent <= 67 ? 2 : 3);
  }

  if (bucket != audio_icon_key_ && wx_toolbar_state_->audio_icon) {
    audio_icon_key_ = bucket;
    const wxBitmapBundle* bundle = &wx_toolbar_state_->audio_no_bundle;
    switch (bucket) {
      case 1:
        bundle = &wx_toolbar_state_->audio_low_bundle;
        break;
      case 2:
        bundle = &wx_toolbar_state_->audio_mid_bundle;
        break;
      case 3:
        bundle = &wx_toolbar_state_->audio_full_bundle;
        break;
      default:
        break;
    }
    wx_toolbar_state_->audio_icon->SetBitmap(*bundle);
    wx_toolbar_state_->audio_icon->SetToolTip(bucket == 0 ? _("Unmute")
                                                          : _("Mute"));
  }

  // HasFocus filters out the user-drag case: the slider already shows the
  // right value, and re-painting per drag tick lags noticeably.
  if (wx_toolbar_state_->audio_slider) {
    auto* slider = wx_toolbar_state_->audio_slider;
    if (!slider->HasFocus() && slider->GetValue() != percent) {
      slider->SetValue(percent);
    }
  }
}

void EmulatorWindow::ToggleControllerVibration() {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  auto input_sys = emulator()->input_system();
  if (input_sys) {
    auto input_lock = input_sys->lock();

    input_sys->ToggleVibration();

    if (emulator_->kernel_state()) {
      emulator_->kernel_state()->BroadcastNotification(
          kXNotificationSystemProfileSettingChanged,
          static_cast<uint32_t>(input_sys->GetConnectedSlots().count()));
    }

    // Save the config to disk
    config::SaveConfig();

    // Show notification
    bool vibration_enabled = input_sys->GetVibrationCvar();
    std::string status = vibration_enabled ? "On" : "Off";

    app_context_.CallInUIThread([this, status]() {
      if (imgui_drawer()) {
        new ui::HostNotificationWindow(
            imgui_drawer(), "Controller Vibration",
            fmt::format("Vibration is now {}", status), 0);
      }
    });
  }
}

void EmulatorWindow::ShowCompatibility() {
  const std::string_view base_url =
      "https://github.com/xenia-canary/game-compatibility/issues";
  std::string url;
  // Avoid searching for a title ID of "00000000".
  uint32_t title_id = emulator_->title_id();
  if (!title_id) {
    url = base_url;
  } else {
    url = fmt::format("{}?q=is%3Aissue+is%3Aopen+{}", base_url,
                      CompatSearchQuery(title_id));
  }
  LaunchWebBrowser(url);
}

void EmulatorWindow::ShowFAQ() {
  LaunchWebBrowser("https://github.com/xenia-canary/xenia-canary/wiki/FAQ");
}

void EmulatorWindow::ShowBuildCommit() {
#ifdef XE_BUILD_IS_PR
  LaunchWebBrowser(
      "https://github.com/has207/xenia-edge/pull/" XE_BUILD_PR_NUMBER);
#else
  LaunchWebBrowser(
      "https://github.com/has207/xenia-edge/commit/" XE_BUILD_COMMIT);
#endif
}

void EmulatorWindow::ShowAbout() {
  wxAboutDialogInfo info;
  {
    wxMemoryInputStream stream(ui::embedded_app_icon::_256_png_data,
                               ui::embedded_app_icon::_256_png_size);
    wxImage image(stream);
    if (image.IsOk()) {
      wxIcon icon;
      icon.CopyFromBitmap(wxBitmap(image));
      info.SetIcon(icon);
    }
  }
  info.SetName("Xenia Edge Afterdark");
  info.SetVersion(wxString::Format("%s@%s (%s)", XE_BUILD_BRANCH,
                                   XE_BUILD_COMMIT_SHORT, XE_BUILD_DATE));
  info.SetDescription(_("Independent fork of Xenia Edge, based on Xenia Canary."));

  auto* wx_window = static_cast<ui::WxWindow*>(window_.get());
  wxWindow* parent = wx_window ? wx_window->frame() : nullptr;
#if wxUSE_MODAL_ABOUT_DIALOG
  AboutDialog dlg(info, parent);
  dlg.ShowModal();
#else
  (new AboutDialog(info, parent))->Show();
#endif
}

void EmulatorWindow::UpdateTitle() {
  if (!emulator_initialized_) {
    window_->SetTitle(base_title_);
    return;
  }
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return;
  }
  xe::StringBuffer sb;
  sb.Append(base_title_);

  // Title information, if available
  if (emulator()->is_title_open()) {
    uint32_t title_id = emulator()->title_id();
    std::string title_version = emulator()->title_version();
    // XeFu shows the original Xbox game it runs, its build as the module. A
    // title update of the game shows its own version. Another executable keeps
    // the game's title id, which its per-game config is kept under.
    if (title_id == kXeFuTitleId) {
      const auto& game = emulator()->xbox_game();
      const auto running = emulator()->running_xbe();
      const vfs::XbeMetadata* shown = game ? &*game : nullptr;
      if (running && (!game || running->title_id == game->title_id)) {
        shown = &*running;
      }
      if (shown) {
        title_id = shown->title_id;
        title_version = shown->version ? VersionToString(shown->version) : "";
      }
    }
    sb.AppendFormat(" | [{:08X}", title_id);
    if (!title_version.empty()) {
      sb.Append(" v");
      sb.Append(title_version);
    }

    // Show disc number for multi-disc titles and non-default XEX name
    auto executable_module = emulator()->kernel_state()->GetExecutableModule();
    if (executable_module) {
      if (executable_module->is_multi_disc_title()) {
        sb.AppendFormat(" Disc {}", emulator()->current_disc_number());
      }

      // Show XEX name if it's not default.xex
      auto module_name = executable_module->name();
      auto module_name_lower = xe::utf8::lower_ascii(module_name);
      if (!module_name.empty() && module_name_lower != "default") {
        sb.Append(" ");
        sb.Append(module_name);
      }
    }

    sb.Append("]");

    auto title_name = emulator()->title_name();
    if (!title_name.empty()) {
      sb.Append(" ");
      sb.Append(title_name);
    }
  }

  std::string graphics_name;
  std::string graphics_suffix;
  auto graphics_system = emulator()->graphics_system();
  if (graphics_system) {
    graphics_name = graphics_system->name();
    auto command_processor = graphics_system->command_processor();
    if (command_processor) {
      graphics_suffix = command_processor->GetTitleStateSuffix();
    }
  }
  std::string audio_name;
  auto audio_system = emulator()->audio_system();
  if (audio_system) {
    audio_name = audio_system->name();
  }
  std::string cpu_name;
  auto processor = emulator()->processor();
  if (processor && processor->backend()) {
    cpu_name = processor->backend()->name();
  }
  if (!graphics_name.empty() || !cpu_name.empty()) {
    sb.Append(" <");
    if (!graphics_name.empty()) {
      sb.Append(graphics_name);
      sb.Append(graphics_suffix);
      if (!audio_name.empty()) {
        sb.Append(" - ");
        sb.Append(audio_name);
      }
    }
    if (!cpu_name.empty()) {
      if (!graphics_name.empty()) {
        sb.Append(" - ");
      }
      sb.Append(cpu_name);
    }
    sb.Append(">");
  }

  if (Clock::guest_time_scalar() != 1.0) {
    sb.AppendFormat(" (@{:.2f}x)", Clock::guest_time_scalar());
  }

  if (initializing_shader_storage_) {
    sb.Append(" (Preloading shaders\u2026)");
  } else if (compiling_shaders_) {
    sb.Append(" (Compiling shaders\u2026)");
  }

  patcher::Patcher* patcher = emulator()->patcher();
  if (patcher && patcher->IsAnyPatchApplied()) {
    sb.Append(" [Patches Applied]");
  }

  patcher::PluginLoader* pluginloader = emulator()->plugin_loader();
  if (pluginloader && pluginloader->IsAnyPluginLoaded()) {
    sb.Append(" [Plugins Loaded]");
  }

  window_->SetTitle(sb.to_string_view());
}

void EmulatorWindow::SetInitializingShaderStorage(bool initializing) {
  if (initializing_shader_storage_ == initializing) {
    return;
  }
  initializing_shader_storage_ = initializing;
  UpdateTitle();
}

void EmulatorWindow::SetCompilingShaders(bool compiling) {
  if (!compiling_shaders_hide_timer_) {
    compiling_shaders_hide_timer_ = std::make_unique<wxTimer>();
    compiling_shaders_hide_timer_->Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
      compiling_shaders_ = false;
      UpdateTitle();
    });
  }
  if (!compiling) {
    // Held a moment, a game drawing new shaders every frame drains the queue
    // in between.
    if (compiling_shaders_) {
      constexpr int kHoldMs = 500;
      compiling_shaders_hide_timer_->StartOnce(kHoldMs);
    }
    return;
  }
  compiling_shaders_hide_timer_->Stop();
  if (!compiling_shaders_) {
    compiling_shaders_ = true;
    UpdateTitle();
  }
}

void EmulatorWindow::PollGamepads() {
  X_INPUT_STATE state{};

  // Dismissal is independent of drawing, but should still observe ordinary
  // short button taps at roughly the same cadence as a rendered UI frame.
  constexpr std::chrono::milliseconds thread_delay(16);

  auto input_sys = emulator_->input_system();

  // Last-seen button mask per user, for rising-edge detection of the guide and
  // activate buttons (which must never repeat).
  std::array<uint16_t, XUserMaxUserCount> previous_buttons{};
  std::array<uint16_t, XUserMaxUserCount> native_previous_guide{};
  std::array<xe::NativeSystemUiTraceLimiter, XUserMaxUserCount> input_traces;
  std::array<uint16_t, XUserMaxUserCount> trace_previous{};

  // A held direction repeats like a key: one move, a pause, then a steady
  // stream, so crossing a long list doesn't mean tapping. Timed rather than
  // counted in ticks so the rate holds if thread_delay changes.
  constexpr std::chrono::milliseconds nav_repeat_delay(400);
  constexpr std::chrono::milliseconds nav_repeat_interval(120);
  std::array<uint16_t, XUserMaxUserCount> nav_held{};
  std::array<std::chrono::steady_clock::time_point, XUserMaxUserCount>
      nav_repeat_at{};

  if (input_sys) {
    while (gamepad_poll_running_) {
      const uint64_t menu_generation = context_menu_generation_.load();
      const uint64_t capture_generation =
          imgui_drawer_->input_capture_generation();
      // Collect controller states while holding the lock
      std::array<std::pair<bool, X_INPUT_STATE>, XUserMaxUserCount>
          controller_states;
      uint64_t native_generation = 0;
      std::array<uint16_t, XUserMaxUserCount> native_guide_buttons{};
      std::array<uint16_t, XUserMaxUserCount> trace_filtered_buttons{};
      bool trace_host_modal = false;
      {
        auto input_lock = input_sys->lock();
        native_generation = input_sys->native_guide_generation();
        if (cvars::native_system_ui_trace) {
          trace_host_modal = input_sys->IsUIInputBlocked();
        }
        for (uint32_t user_index = 0; user_index < XUserMaxUserCount;
             ++user_index) {
          // This poller belongs to the host UI. Guest state is neutralized
          // while a dialog owns input, including the Guide needed to close it.
          X_RESULT result = input_sys->GetStateForUI(
              user_index, X_INPUT_FLAG::X_INPUT_FLAG_GAMEPAD, &state);
          controller_states[user_index] = {result == X_ERROR_SUCCESS, state};
          if (result == X_ERROR_SUCCESS) {
            auto native_sample = state;
            input_sys->ApplyNativeHostModalSuppression(user_index,
                                                       &native_sample);
            native_guide_buttons[user_index] =
                native_sample.gamepad.buttons & X_INPUT_GAMEPAD_GUIDE;
            trace_filtered_buttons[user_index] =
                native_sample.gamepad.buttons &
                (X_INPUT_GAMEPAD_GUIDE | X_INPUT_GAMEPAD_B);
          }
        }
      }  // Lock is released here when input_lock goes out of scope

      std::array<std::shared_ptr<const hid::NativeGuideButtonEdge>,
                 XUserMaxUserCount>
          native_guide_edges{};
      std::array<bool, XUserMaxUserCount> native_guide_pressed{};
      // Make one UI decision for the whole sample. Multiple controllers or
      // two dismissal paths must not close and reopen the menu on one press.
      std::array<ui::GamepadUiControllerInput, XUserMaxUserCount> ui_inputs{};
      bool has_ui_input = false;
      for (uint32_t user_index = 0; user_index < XUserMaxUserCount;
           ++user_index) {
        if (controller_states[user_index].first) {
          uint16_t buttons =
              controller_states[user_index].second.gamepad.buttons;
          if (cvars::native_system_ui_trace) {
            constexpr uint16_t mask = X_INPUT_GAMEPAD_GUIDE | X_INPUT_GAMEPAD_B;
            const uint16_t raw = buttons & mask;
            const uint64_t key =
                uint64_t(raw) |
                (uint64_t(trace_filtered_buttons[user_index]) << 16) |
                (uint64_t(trace_host_modal) << 32) | (native_generation << 33);
            input_traces[user_index].EmitTransition(
                key, "input", "physical_button_sample",
                {{"source_slot", user_index},
                 {"input_generation", native_generation},
                 {"raw_buttons", raw},
                 {"filtered_buttons", trace_filtered_buttons[user_index]},
                 {"previous_raw_buttons", trace_previous[user_index]},
                 {"host_modal", trace_host_modal},
                 {"packet", controller_states[user_index].second.packet_number},
                 {"menu_generation", menu_generation},
                 {"capture_generation", capture_generation}});
            trace_previous[user_index] = raw;
          }
          auto& ui_input = ui_inputs[user_index];
          ui_input.buttons = buttons;
          ui_input.pressed_buttons = buttons & ~previous_buttons[user_index];
          has_ui_input |= (ui_input.pressed_buttons &
                           (X_INPUT_GAMEPAD_GUIDE | X_INPUT_GAMEPAD_B |
                            X_INPUT_GAMEPAD_BACK)) != 0;

          // Keep menu edges/repeats independent of rendering. Library commands
          // retain their source eligibility so a queued in-game A cannot
          // become a library launch after the title exits.
          {
            constexpr uint16_t kNavigationDirections =
                X_INPUT_GAMEPAD_DPAD_UP | X_INPUT_GAMEPAD_DPAD_DOWN |
                X_INPUT_GAMEPAD_DPAD_LEFT | X_INPUT_GAMEPAD_DPAD_RIGHT;

            const uint16_t held = buttons & kNavigationDirections;
            const auto now = std::chrono::steady_clock::now();
            uint16_t navigate = 0;
            if (!held) {
              nav_held[user_index] = 0;
            } else if (held != nav_held[user_index]) {
              // A new direction moves at once, then waits out the delay.
              nav_held[user_index] = held;
              nav_repeat_at[user_index] = now + nav_repeat_delay;
              navigate = held;
            } else if (now >= nav_repeat_at[user_index]) {
              nav_repeat_at[user_index] = now + nav_repeat_interval;
              navigate = held;
            }

            // Launching is edge-triggered: repeating it would relaunch.
            ui_input.navigate = navigate;
            ui_input.menu_navigation = navigate & (X_INPUT_GAMEPAD_DPAD_UP |
                                                   X_INPUT_GAMEPAD_DPAD_DOWN);
            if (!emulator_->is_title_open() && game_list_panel_) {
              ui_input.activate =
                  (ui_input.pressed_buttons & X_INPUT_GAMEPAD_A) != 0;
            } else {
              ui_input.navigate = 0;
            }
            has_ui_input |= ui_input.navigate || ui_input.menu_navigation ||
                            (ui_input.pressed_buttons & X_INPUT_GAMEPAD_A);
          }
          native_guide_pressed[user_index] =
              (native_guide_buttons[user_index] &
               ~native_previous_guide[user_index] & X_INPUT_GAMEPAD_GUIDE) != 0;
          if (native_generation && native_guide_pressed[user_index]) {
            has_ui_input = true;
            native_guide_edges[user_index] =
                input_sys->CaptureNativeGuideButtonEdge(user_index,
                                                        native_generation);
          }
          previous_buttons[user_index] = buttons;
          native_previous_guide[user_index] = native_guide_buttons[user_index];
        } else {
          native_previous_guide[user_index] = 0;
          previous_buttons[user_index] = 0;
          nav_held[user_index] = 0;
        }
      }

      if (has_ui_input) {
        app_context_.CallInUIThread([this, ui_inputs, native_guide_edges,
                                     native_guide_pressed, native_generation,
                                     menu_generation, capture_generation,
                                     alive = library_fill_alive_]() mutable {
          if (!alive->load()) {
            return;
          }
          imgui_drawer_->RefreshInputCaptureState();
          if (menu_generation != context_menu_generation_.load() ||
              capture_generation != imgui_drawer_->input_capture_generation()) {
            static xe::NativeSystemUiTraceLimiter trace;
            if (std::any_of(native_guide_pressed.begin(),
                            native_guide_pressed.end(),
                            [](bool v) { return v; })) {
              trace.Emit("input", "ui_delivery_generation_rejected",
                         {{"input_generation", native_generation},
                          {"menu_generation", menu_generation},
                          {"capture_generation", capture_generation}});
            }
            return;
          }
          // Recheck capture ownership here: a dialog or title may have opened
          // while this sample was waiting for the UI thread.
          const bool menu_open = context_menu_ != nullptr;
          auto* wx_window = dynamic_cast<ui::WxWindow*>(window_.get());
          const bool native_modal = wx_window && wx_window->frame() &&
                                    !wx_window->frame()->IsEnabled();
          auto* current_input = emulator_->input_system();
          const bool other_dialog =
              native_modal ||
              (imgui_drawer_->HasOpenDialogs() &&
               !imgui_drawer_->IsOnlyDialog(context_menu_)) ||
              (!menu_open && current_input &&
               current_input->IsUIInputBlocked());
          if (native_generation && !menu_open && !other_dialog &&
              current_input) {
            for (uint32_t slot = 0; slot < XUserMaxUserCount; ++slot) {
              auto& sampled = ui_inputs[slot];
              if (native_guide_pressed[slot]) {
                const auto dispatched =
                    current_input->DispatchNativeGuideButtonEdge(
                        native_guide_edges[slot], native_generation);
                static xe::NativeSystemUiTraceLimiter trace;
                trace.Emit(
                    "input", "ui_guide_dispatch",
                    {{"input_generation", native_generation},
                     {"source_slot", slot},
                     {"disposition", uint32_t(dispatched.disposition)},
                     {"host_lease_serial",
                      dispatched.host ? dispatched.host->serial() : 0}},
                    native_guide_edges[slot] &&
                            native_guide_edges[slot]->trace_id()
                        ? std::initializer_list<
                              xe::NativeSystemUiTraceLimiter::
                                  Field>{{"input_trace_id",
                                          native_guide_edges[slot]->trace_id()}}
                        : std::initializer_list<
                              xe::NativeSystemUiTraceLimiter::Field>{});
                if (dispatched.disposition ==
                        hid::NativeGuideDisposition::kHostFallback &&
                    dispatched.host) {
                  ToggleContextMenu(false, dispatched.host);
                }
              }
              // Raw host-modal dismissal is separate. Once native owns the
              // edge channel, even a consumed/denied raw Guide cannot fall
              // through into a second host menu after the modal closes.
              sampled.pressed_buttons &= ~X_INPUT_GAMEPAD_GUIDE;
              sampled.buttons &= ~X_INPUT_GAMEPAD_GUIDE;
            }
          }
          if (native_generation && (menu_open || other_dialog)) {
            static xe::NativeSystemUiTraceLimiter trace;
            if (std::any_of(native_guide_pressed.begin(),
                            native_guide_pressed.end(),
                            [](bool v) { return v; })) {
              trace.Emit("input", "ui_guide_host_modal_priority",
                         {{"input_generation", native_generation},
                          {"menu_open", menu_open},
                          {"other_dialog", other_dialog},
                          {"native_modal", native_modal}});
            }
          }
          const ui::GamepadUiState ui_state{menu_open, other_dialog,
                                            emulator_->is_title_open(),
                                            cvars::guide_button};
          switch (ui::GetGamepadUiAction(ui_state, ui_inputs)) {
            case ui::GamepadUiAction::kOpenContextMenu:
              ToggleContextMenu(false);
              break;
            case ui::GamepadUiAction::kCloseContextMenu:
              // Tear down the menu and its input blocker now, even if the
              // guest isn't producing another frame. The menu's draw loop
              // does not separately consume these SDL dismissal buttons.
              context_menu_->CloseMenu();
              if (emulator_->is_title_open()) {
                window_->Focus();
              }
              break;
            case ui::GamepadUiAction::kContextMenuInput:
              context_menu_->HandleGamepadInput(ui_inputs);
              // Activation can destroy the menu immediately.
              break;
            case ui::GamepadUiAction::kLibraryInput:
              for (const auto& input : ui_inputs) {
                // Launching hides the list before the title becomes open.
                if (!game_list_panel_ || !game_list_panel_->IsShownOnScreen()) {
                  break;
                }
                using Direction = GameListPanel::Direction;
                if (input.navigate & X_INPUT_GAMEPAD_DPAD_UP) {
                  game_list_panel_->MoveSelection(Direction::kUp);
                } else if (input.navigate & X_INPUT_GAMEPAD_DPAD_DOWN) {
                  game_list_panel_->MoveSelection(Direction::kDown);
                } else if (input.navigate & X_INPUT_GAMEPAD_DPAD_LEFT) {
                  game_list_panel_->MoveSelection(Direction::kLeft);
                } else if (input.navigate & X_INPUT_GAMEPAD_DPAD_RIGHT) {
                  game_list_panel_->MoveSelection(Direction::kRight);
                }
                if (input.activate) {
                  game_list_panel_->ActivateSelected();
                }
              }
              break;
            case ui::GamepadUiAction::kNone:
              if (context_menu_) {
                // Observe blocked samples too, so held buttons from another
                // dialog cannot become new input when ownership returns.
                context_menu_->HandleGamepadInput(ui_inputs);
              }
              break;
          }
        });
      }

      xe::threading::Sleep(thread_delay);
    }
  }
}

std::string EmulatorWindow::CanonicalizeFileExtension(
    const std::filesystem::path& path) {
  return xe::utf8::lower_ascii(xe::path_to_utf8(path.extension()));
}

bool EmulatorWindow::SpawnEmulatorProcess(const std::vector<std::string>& args,
                                          const std::string& target) {
  std::filesystem::path executable_path = xe::filesystem::GetExecutablePath();

  // The new process continues this session: it takes this one's options and
  // appends to the log rather than truncating it. Positional arguments are the
  // game file, which |target| replaces.
  std::vector<std::string> child_args;
  auto forward_arg = [&](std::string arg) {
    if (!IsLaunchOnlyArg(arg)) {
      child_args.push_back(std::move(arg));
    }
  };
#if XE_PLATFORM_WIN32
  int parent_argc = 0;
  wchar_t** parent_argv = CommandLineToArgvW(GetCommandLineW(), &parent_argc);
  if (parent_argv) {
    for (int i = 1; i < parent_argc; ++i) {
      if (parent_argv[i][0] == L'-') {
        forward_arg(
            xe::to_utf8(reinterpret_cast<const char16_t*>(parent_argv[i])));
      }
    }
    LocalFree(parent_argv);
  }
#else
  for (int i = 1; i < xe::ui::g_argc; ++i) {
    if (xe::ui::g_argv[i][0] == '-') {
      forward_arg(xe::ui::g_argv[i]);
    }
  }
#endif
  child_args.push_back("--log_append=true");
  child_args.insert(child_args.end(), args.begin(), args.end());
  if (auto* input_system = emulator_ ? emulator_->input_system() : nullptr) {
    auto lock = input_system->lock();
    std::string slot_bindings =
        input_system->SerializeSlotBindingsForPassthrough();
    if (!slot_bindings.empty()) {
      child_args.push_back("--slot_bindings_passthrough=" + slot_bindings);
    }
  }
  if (!target.empty()) {
    child_args.push_back(target);
  }

#if XE_PLATFORM_WIN32
  std::u16string command_line =
      QuoteCommandLineArg(xe::path_to_utf16(executable_path));
  for (const std::string& arg : child_args) {
    command_line += u' ';
    command_line += QuoteCommandLineArg(xe::to_utf16(arg));
  }
  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessW(nullptr, reinterpret_cast<wchar_t*>(command_line.data()),
                      nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr,
                      nullptr, &si, &pi)) {
    XELOGE("Failed to launch new process: {}", GetLastError());
    return false;
  }
  // Allow the new process to bring itself to the foreground
  AllowSetForegroundWindow(pi.dwProcessId);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
#else
  std::string gamemode_cmd;
#if XE_PLATFORM_LINUX
  if (cvars::use_gamemode) {
    gamemode_cmd = "gamemoderun";
  }
#endif
#if XE_PLATFORM_MAC
  // Returning to the game list, the per-title rosetta override shouldn't follow
  // back, so use native there.
  const char* arch_flag =
      RosettaArchFlagIfSwitchNeeded(!target.empty() && cvars::use_rosetta);
#else
  const char* arch_flag = nullptr;
#endif
  // Built before the fork, so the child only adjusts its environment and
  // execs.
  std::string executable = executable_path.string();
  std::vector<const char*> argv;
  if (!gamemode_cmd.empty()) {
    argv.push_back(gamemode_cmd.c_str());
  }
  if (arch_flag) {
    argv.push_back("arch");
    argv.push_back(arch_flag);
  }
  argv.push_back(executable.c_str());
  for (const std::string& arg : child_args) {
    argv.push_back(arg.c_str());
  }
  argv.push_back(nullptr);

  setenv("XENIA_WAIT_FOR_PID",
         std::to_string(static_cast<long>(getpid())).c_str(), 1);
  pid_t pid = fork();
  if (pid == 0) {
#if XE_PLATFORM_LINUX
    // unsetenv on the false branch: the env var is inherited across the
    // UI <-> title spawn chain, so a stale "1" from a previous launch would
    // otherwise outlive the unchecked cvar.
    if (cvars::use_mangohud) {
      setenv("MANGOHUD", "1", 1);
    } else {
      unsetenv("MANGOHUD");
    }
    if (!cvars::use_gamemode) {
      StripGameModeFromLdPreload();  // GameMode off → drop any inherited wrap
    }
#endif
#if XE_PLATFORM_MAC
    if (cvars::use_metal_hud) {
      setenv("MTL_HUD_ENABLED", "1", 1);
    } else {
      unsetenv("MTL_HUD_ENABLED");
    }
#endif
    if (!gamemode_cmd.empty()) {
      execvp(gamemode_cmd.c_str(), const_cast<char**>(argv.data()));
    } else if (arch_flag) {
      execvp("arch", const_cast<char**>(argv.data()));
    } else {
      execv(executable.c_str(), const_cast<char**>(argv.data()));
    }
    _exit(1);
  }
  if (pid < 0) {
    XELOGE("Failed to fork process");
    return false;
  }
#endif
  return true;
}

bool EmulatorWindow::QueueProcessReplacement(std::vector<std::string> args,
                                             std::string target,
                                             uint64_t expected_generation) {
  // The copied payload outlives the guest callback. Provider-dependent UI
  // values are copied by the live pump before the worker stops providers.
  struct Payload {
    std::vector<std::string> args;
    std::string target;
  };
  try {
    auto payload =
        std::make_shared<Payload>(Payload{std::move(args), std::move(target)});
    EmulatorLifecycle::Request request;
    request.kind = EmulatorLifecycle::Kind::kReplaceProcess;
    request.expected_generation = expected_generation;
    request.prepare_ui = [this, payload] {
      if (window_->IsFullscreen() && !payload->target.empty()) {
        payload->args.push_back("--fullscreen=true");
      }
      if (auto* input = emulator_->input_system()) {
        auto lock = input->lock();
        auto bindings = input->SerializeSlotBindingsForPassthrough();
        if (!bindings.empty()) {
          payload->args.push_back("--slot_bindings_passthrough=" + bindings);
        }
      }
    };
    request.after_shutdown_ui = [this, payload] {
      return SpawnEmulatorProcess(payload->args, payload->target);
    };
    return emulator_->SubmitLifecycle(std::move(request));
  } catch (...) {
    return false;
  }
}

void EmulatorWindow::LaunchTitleInNewProcess(
    const std::filesystem::path& path_to_file, bool boot_animation,
    uint32_t launch_flags, std::vector<uint8_t> launch_data) {
  // Verify the file exists
  if (!path_to_file.empty() && !std::filesystem::exists(path_to_file)) {
    XELOGE("Cannot launch title - file not found: {}",
           xe::strip_pii(xe::path_to_utf8(path_to_file)));
    return;
  }

  // Tell game process to return to UI when it exits
  std::vector<std::string> args = {"--return_to_ui=true"};
  if (boot_animation) {
    args.push_back("--boot_animation=true");
  }
  if (launch_flags) {
    args.push_back(fmt::format("--launch_flags={}", launch_flags));
  }
  if (!launch_data.empty()) {
    args.push_back("--launch_data=" + kernel::xam::EncodeLaunchData(launch_data));
  }
  if (!QueueProcessReplacement(std::move(args),
                               xe::path_to_utf8(path_to_file))) {
    XELOGE(
        "Fresh-process launch was not accepted; current providers remain "
        "owned");
  }
}

xe::X_STATUS EmulatorWindow::RunTitle(const std::filesystem::path& path_to_file,
                                      bool boot_animation,
                                      uint32_t launch_flags,
                                      std::vector<uint8_t> launch_data,
                                      uint64_t expected_generation) {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer ||
      (expected_generation &&
       expected_generation !=
           emulator_->title_execution_state().snapshot().generation)) {
    return X_STATUS_UNSUCCESSFUL;
  }
  // The worker cannot start provider teardown until this UI preparation exits.
  // The accepted command retains its independent launch reservation.
  auto launch_reservation = emulator_->TryBeginTitleLaunch();
  if (!launch_reservation) {
    XELOGW("RunTitle: system installation is in progress");
    return X_STATUS_UNSUCCESSFUL;
  }
  std::error_code ec = {};
  bool titleExists = std::filesystem::exists(path_to_file, ec);

  if (path_to_file.empty() || !titleExists) {
    std::string log_msg =
        fmt::format("Failed to launch title path is {}.",
                    path_to_file.empty() ? "empty" : "invalid");

    if (!path_to_file.empty() && !titleExists) {
      log_msg.append(fmt::format("\nProvided Path: {}", path_to_file));
    }

    if (ec) {
      log_msg.append(fmt::format("\nExtended message info: {} ({:08X})",
                                 ec.message(), ec.value()));
    }

    XELOGE("{}", log_msg);

    ShowWindowMessage(
        window_.get(), _("Title not found"),
        path_to_file.empty()
            ? _("No file path is set for this title.")
            : wxString::Format(
                  _("File not found:\n%s"),
                  wxString::FromUTF8(xe::path_to_utf8(path_to_file))),
        wxICON_WARNING);

    return X_STATUS_NO_SUCH_FILE;
  }

  // Launching now would race the relaunch or reset under way.
  if (emulator_->is_relaunching()) {
    XELOGW("RunTitle: relaunch or reset in progress, ignoring");
    return X_STATUS_UNSUCCESSFUL;
  }

  if (emulator_->is_title_open()) {
    auto abs_path = std::filesystem::absolute(path_to_file);
    config::ReloadConfig();
    config::LoadGameConfigForFile(abs_path);
    {
      auto res = xe::gpu::GraphicsSystem::GetInternalDisplayResolution();
      window_->SetDesiredLogicalSize(res.first, res.second);
      if (auto* wx = dynamic_cast<ui::WxWindow*>(window_.get())) {
        wx->EnsureInitialRenderSurfaceSize();
      }
    }
    auto host_path = xe::path_to_utf8(abs_path);
    // macOS always relaunches out-of-process (see XamLoaderLaunchTitle).
#if !XE_PLATFORM_MAC
    if (cvars::in_process_title_relaunch) {
      auto* emulator = emulator_;
      const auto generation =
          emulator->title_execution_state().snapshot().generation;
      const bool accepted = emulator->SubmitLifecycleWork(
          EmulatorLifecycle::Kind::kReplace, generation,
          [emulator, host_path = std::move(host_path), launch_flags,
           launch_data = std::move(launch_data),
           reservation = std::move(launch_reservation)]() mutable {
            (void)reservation;
            emulator->RelaunchTitle(host_path, {}, launch_flags,
                                    std::move(launch_data), false);
          });
      return accepted ? X_STATUS_SUCCESS : X_STATUS_UNSUCCESSFUL;
    }
#endif  // !XE_PLATFORM_MAC
    // Otherwise spawn a fresh process (same path as the kernel relaunch).
    auto cb = emulator_->on_launch_new_title();
    if (cb) {
      cb(host_path, /*launch_module=*/{}, launch_flags,
         kernel::xam::EncodeLaunchData(launch_data), /*xbox_disc=*/{},
         /*package=*/{});
    }
    return X_STATUS_UNSUCCESSFUL;
  }

  // Guard against re-entry — a rapid double-click would otherwise spawn
  // two pending LaunchPath commands.
  if (target_pending_launch_) {
    XELOGW("RunTitle: launch already in progress, ignoring");
    return X_STATUS_UNSUCCESSFUL;
  }

  // Prevent crashing the emulator by not loading a game if a game is already
  // loaded.
  auto abs_path = std::filesystem::absolute(path_to_file);

  auto extension = CanonicalizeFileExtension(abs_path);

  if (extension == ".7z" || extension == ".zip" || extension == ".rar" ||
      extension == ".tar" || extension == ".gz") {
    xe::ShowSimpleMessageBox(
        xe::SimpleMessageBoxType::Error,
        fmt::format(
            "Unsupported format!\n"
            "Xenia does not support running software in an archived format."));

    return X_STATUS_UNSUCCESSFUL;
  }

  // macOS always relaunches out-of-process (see XamLoaderLaunchTitle).
#if XE_PLATFORM_MAC
  bool spawn_fresh = true;
#else
  bool spawn_fresh = !cvars::in_process_title_relaunch;
#endif
#if XE_PLATFORM_LINUX
  // gamemoderun wraps the process via LD_PRELOAD (which fork inherits) and an
  // in-process launch can't add or drop it. Like the gpu/apu respawn below,
  // spawn when the desired state (cvar) differs from the actual (already
  // wrapped?), so toggling GameMode takes effect on the next launch.
  const char* ld_preload = std::getenv("LD_PRELOAD");
  const bool already_under_gamemode =
      ld_preload && std::strstr(ld_preload, "gamemodeauto");
  spawn_fresh |= cvars::use_gamemode != already_under_gamemode;
  // MangoHud reads MANGOHUD at Vulkan init, so an in-process launch can't turn
  // it on. Spawn when the cvar wants it but it's not already in the environment
  // (inherited from an earlier launch, or set externally).
  const char* mangohud = std::getenv("MANGOHUD");
  const bool mangohud_active = mangohud && mangohud[0] != '0';
  spawn_fresh |= cvars::use_mangohud && !mangohud_active;
#endif
#if XE_PLATFORM_MAC
  // The Metal HUD reads MTL_HUD_ENABLED at Metal init, so an in-process launch
  // can't turn it on. Spawn when the cvar wants it but it's not already set
  // (inherited from an earlier launch, or set externally).
  const char* mtl_hud = std::getenv("MTL_HUD_ENABLED");
  const bool mtl_hud_active = mtl_hud && mtl_hud[0] != '0';
  spawn_fresh |= cvars::use_metal_hud && !mtl_hud_active;
#endif
  if (spawn_fresh) {
    // Per-game overrides first — the spawned child inherits the resulting
    // cvars.
    config::ReloadConfig();
    config::LoadGameConfigForFile(abs_path);
    LaunchTitleInNewProcess(abs_path, boot_animation, launch_flags,
                            std::move(launch_data));
    return X_STATUS_SUCCESS;
  }

  // Drop the previous title's subsystems (if any) and pick up current cvars
  // — including per-game gpu/apu overrides applied by LoadGameConfigForFile —
  // before bringing graphics/audio back up.
  ShutdownGraphicsSystemPresenterPainting();
  emulator_->ShutdownSubsystems();
  config::ReloadConfig();
  config::LoadGameConfigForFile(abs_path);
  // Backend switches in-process leave residual driver/loader state behind, so
  // when the gpu/apu cvar (after per-game overrides) doesn't match the live
  // backend, restart the process cleanly via the spawn path.
  const auto& last_gpu = emulator_->active_gpu_backend();
  const auto& last_apu = emulator_->active_apu_backend();
  if ((!last_gpu.empty() && last_gpu != cvars::gpu) ||
      (!last_apu.empty() && last_apu != cvars::apu)) {
    XELOGI("RunTitle: backend changed (gpu {} -> {}, apu {} -> {}); respawning",
           last_gpu, cvars::gpu, last_apu, cvars::apu);
    LaunchTitleInNewProcess(abs_path, boot_animation, launch_flags,
                            std::move(launch_data));
    return X_STATUS_SUCCESS;
  }
  if (auto status = emulator_->SetupSubsystems(); XFAILED(status)) {
    XELOGE("Failed to setup subsystems: {:08X}", status);
    OnLaunchFailed();
    return status;
  }
  // Toggle before swap chain creation so it picks up the right size.
  if (cvars::fullscreen && !window_->IsFullscreen()) {
    SetFullscreen(true);
  }
  {
    auto res = xe::gpu::GraphicsSystem::GetInternalDisplayResolution();
    window_->SetDesiredLogicalSize(res.first, res.second);
    // Render must be the visible center pane before swap chain creation —
    // otherwise the surface has zero area and vkCreateSwapchainKHR fails.
    target_pending_launch_ = true;
    ApplyContentVisibility();
    if (auto* wx = dynamic_cast<ui::WxWindow*>(window_.get())) {
      wx->EnsureInitialRenderSurfaceSize();
    }
  }
  SetupGraphicsSystemPresenterPainting();
  // LaunchPath blocks for seconds; run it off the UI thread so the
  // toolbar/render transition paints immediately. Post-launch work goes
  // back to the UI thread via CallAfter.
  auto* emulator = emulator_;
  if (boot_animation) {
    emulator->RequestBootAnimation();
  }
  const bool accepted = emulator->SubmitLifecycleWork(
      EmulatorLifecycle::Kind::kLaunch, 0,
      [this, emulator, abs_path, launch_flags,
       launch_data = std::move(launch_data),
       launch_reservation = std::move(launch_reservation)]() mutable {
        // The captured lease remains alive through LaunchPath and its failure
        // unwind.
        (void)launch_reservation;
        if (launch_flags || !launch_data.empty()) {
          if (auto xam =
                  emulator->kernel_state()
                      ->GetKernelModule<kernel::xam::XamModule>("xam.xex")) {
            auto& data = xam->loader_data();
            data.launch_flags = launch_flags;
            data.launch_data = std::move(launch_data);
            data.launch_data_present = !data.launch_data.empty();
          }
        }
        auto result = emulator->LaunchPath(abs_path);
        if (result) {
          XELOGE("Failed to launch target: {:08X}", result);
          // Whatever of the title loaded goes, as when one stops.
          emulator->ResetTitle();
        }
        app_context_.CallInUIThreadSynchronous([this, result, abs_path]() {
          if (result) {
            OnLaunchFailed();
          } else {
            auto xam = emulator_->kernel_state()
                           ->GetKernelModule<kernel::xam::XamModule>("xam.xex");
            xam->loader_data().host_path = xe::path_to_utf8(abs_path);
            ApplyContentVisibility();
          }
        });
      });
  if (!accepted) {
    target_pending_launch_ = false;
    ApplyContentVisibility();
  }
  return accepted ? X_STATUS_SUCCESS : X_STATUS_UNSUCCESSFUL;
}

std::filesystem::path EmulatorWindow::GetFilePickerInitialDirectory() const {
  auto producer = emulator_->AdmitLifecyclePreparation();
  if (!producer) {
    return {};
  }
  auto kernel_state = emulator_->kernel_state();
  auto xam_state = kernel_state ? kernel_state->xam_state() : nullptr;
  auto profile_manager = xam_state ? xam_state->profile_manager() : nullptr;
  if (!profile_manager || !game_library_) {
    return {};
  }

  // Recency from play data (newest first); the launch path from the library.
  for (const auto& title : profile_manager->ScanAllProfilesForTitles()) {
    auto* entry = game_library_->FindByTitle(title.title_id);
    if (!entry || entry->paths.empty()) {
      continue;
    }
    const auto& path = entry->default_path().path;
    std::error_code ec;
    if (!path.empty() && std::filesystem::exists(path, ec)) {
      auto parent_dir = path.parent_path();
      if (!parent_dir.empty() && std::filesystem::exists(parent_dir, ec)) {
        return parent_dir;
      }
    }
  }

  return {};
}

void EmulatorWindow::ClearDialogs() {
  if (postprocessing_dialog_) {
    postprocessing_dialog_->CloseDialog();
    postprocessing_dialog_ = nullptr;
  }
  if (performance_dialog_) {
    performance_dialog_->CloseDialog();
    performance_dialog_ = nullptr;
  }
  if (debug_dialog_) {
    debug_dialog_->CloseDialog();
    debug_dialog_ = nullptr;
  }
  if (profile_dialog_) {
    profile_dialog_->CloseDialog();
    profile_dialog_ = nullptr;
  }
  if (audio_dialog_) {
    audio_dialog_->CloseDialog();
    audio_dialog_ = nullptr;
  }

  imgui_drawer_.get()->ClearDialogs();
  emulator_->kernel_state()->xam_state()->is_xam_dialog_present_.store(false);
}

}  // namespace app
}  // namespace xe
