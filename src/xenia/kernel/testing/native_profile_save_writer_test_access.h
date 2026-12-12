/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_TESTING_NATIVE_PROFILE_SAVE_WRITER_TEST_ACCESS_H_
#define XENIA_KERNEL_TESTING_NATIVE_PROFILE_SAVE_WRITER_TEST_ACCESS_H_

#include "xenia/kernel/xam/profile_gpd_transaction.h"
#include "xenia/kernel/xam/profile_manager.h"
#include "xenia/kernel/xam/profile_roster.h"

namespace xe::kernel::xam::test {

// This fixture exercises the common row/writer component, not native getter
// authentication or PPC routing. Production constructors remain owner-only.
class NativeProfileSaveWriterTestAccess {
 public:
  static auto Capture(ProfileManager& profiles, const std::shared_ptr<const HostRoster>& selected,
      const std::shared_ptr<ProfileRosterIntent>& job, uint8_t slot, uint64_t getter_xuid, std::error_code& error) {
    return ProfileRosterNativeWriter::CaptureFromActualSelectedRow(profiles, selected, job, slot, getter_xuid, error);
  }
  static auto CaptureGetter(ProfileManager& profiles, const std::shared_ptr<const HostRoster>& current,
      const std::shared_ptr<ProfileRosterIntent>& job, uint8_t slot, uint64_t getter_xuid, std::error_code& error) {
    return ProfileRosterNativeWriter::CaptureFromActualGetter(profiles,current,job,slot,getter_xuid,error);
  }
  static bool Current(const std::shared_ptr<ProfileRosterNativeWriter>& token, std::error_code& error) {
    return token->Current(error);
  }
  static auto Writer(const std::shared_ptr<ProfileRosterNativeWriter>& token) { return token->writer(); }
  static auto Origin(const std::shared_ptr<ProfileRosterNativeWriter>& token) { return token->origin(); }
  static void Retry(ProfileManager& profiles) { profiles.RetryRosterSettlement(); }
};

}  // namespace xe::kernel::xam::test

#endif  // XENIA_KERNEL_TESTING_NATIVE_PROFILE_SAVE_WRITER_TEST_ACCESS_H_
