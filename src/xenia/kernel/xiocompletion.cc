/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xiocompletion.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "xenia/base/clock.h"
#include "xenia/kernel/guest_scheduler.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/xthread.h"

namespace xe {
namespace kernel {

namespace {

uint64_t TimeoutMilliseconds(int64_t timeout_ticks) {
  uint64_t remaining_ticks;
  if (timeout_ticks < 0) {
    // Unsigned subtraction also handles the longest relative timeout.
    remaining_ticks = uint64_t(0) - uint64_t(timeout_ticks);
  } else if (timeout_ticks > 0) {
    const uint64_t due = uint64_t(timeout_ticks);
    const uint64_t now = Clock::QueryGuestSystemTime();
    remaining_ticks = due - std::min(due, now);
  } else {
    return 0;
  }
  const double scale =
      cvars::clock_no_scaling ? 1.0 : Clock::guest_time_scalar();
  const double milliseconds = std::ceil(double(remaining_ticks) * scale / 10000);
  return uint64_t(std::min(milliseconds, double(uint64_t(1) << 62)));
}

}  // namespace

XIOCompletion::XIOCompletion(KernelState* kernel_state)
    : XObject(kernel_state, kObjectType) {
  notification_semaphore_ = threading::Semaphore::Create(0, kMaxNotifications);
  assert_not_null(notification_semaphore_);
}

XIOCompletion::~XIOCompletion() = default;

void XIOCompletion::QueueNotification(IONotification& notification) {
  {
    std::unique_lock<std::mutex> lock(notification_lock_);
    notifications_.push(notification);
    notification_semaphore_->Release(1, nullptr);
  }
  kernel_state()->guest_scheduler()->WakeAll();
}

bool XIOCompletion::WaitForNotification(std::optional<int64_t> timeout_ticks,
                                         IONotification* notify) {
  using std::chrono::milliseconds;
  const uint64_t deadline_ms = timeout_ticks
                                   ? Clock::QueryHostUptimeMillis() +
                                         TimeoutMilliseconds(*timeout_ticks)
                                   : 0;

  if (GuestScheduler::enabled() && XThread::GetCurrentFiberThread()) {
    // Acquire at zero timeout and yield between polls, rather than blocking
    // the dispatch host thread.
    auto* scheduler = kernel_state()->guest_scheduler();
    while (true) {
      auto poll = threading::Wait(notification_semaphore_.get(), false,
                                  milliseconds(0));
      if (poll == threading::WaitResult::kSuccess) {
        break;
      }
      if (timeout_ticks && Clock::QueryHostUptimeMillis() >= deadline_ms) {
        return false;
      }
      scheduler->BlockCurrentThread(deadline_ms);
    }
  } else {
    while (true) {
      // Win32 represents an infinite wait with the largest DWORD. Keep finite
      // intervals within that API's range and preserve longer guest deadlines.
      constexpr uint64_t kLargestFiniteWait =
          std::numeric_limits<uint32_t>::max() - 1;
      const uint64_t now = Clock::QueryHostUptimeMillis();
      const auto duration = timeout_ticks
                                ? milliseconds(std::min(
                                      deadline_ms - std::min(deadline_ms, now),
                                      kLargestFiniteWait))
                                : milliseconds::max();
      const auto result =
          threading::Wait(notification_semaphore_.get(), false, duration);
      if (result == threading::WaitResult::kSuccess) {
        break;
      }
      if (result != threading::WaitResult::kTimeout || !timeout_ticks ||
          Clock::QueryHostUptimeMillis() >= deadline_ms) {
        return false;
      }
    }
  }

  std::unique_lock<std::mutex> lock(notification_lock_);
  assert_false(notifications_.empty());

  std::memcpy(notify, &notifications_.front(), sizeof(IONotification));
  notifications_.pop();

  return true;
}

}  // namespace kernel
}  // namespace xe
