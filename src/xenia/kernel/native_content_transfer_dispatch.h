/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_DISPATCH_H_
#define XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_DISPATCH_H_

#include "xenia/kernel/native_content_transfer_contract.h"
#include "xenia/kernel/native_xmsg_provenance.h"

namespace xe::kernel {

// The owning family captures producer_packet before RequestEx and obtains the
// fact and worker packet at the same CurrentDispatch cut. Both Task and direct
// delivery must retain the same producer request. These detached values do not
// grant permission to read guest pointers or mutate content.
std::optional<NativeContentTransferRequest> ParseObservedNativeContentTransfer(
    const NativeXmsgProvenance::DispatchFact& dispatch,
    uint32_t worker_argument, std::span<const uint8_t> current_packet,
    std::span<const uint8_t> producer_packet,
    NativeContentTransferKind expected_kind) noexcept;

}  // namespace xe::kernel

#endif  // XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_DISPATCH_H_
