/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_DISPATCH_H_
#define XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_DISPATCH_H_

#include "xenia/kernel/native_content_transfer_contract.h"
#include "xenia/kernel/native_xmsg_provenance.h"

namespace xe::kernel {

// Parser for the observed Task route only. The owning family must obtain the
// fact through CurrentDispatch, read current_packet at that same provider cut,
// and bind expected_kind to its authenticated public invocation. This check
// returns detached values, never a current Task or permission to mutate files.
std::optional<NativeContentTransferRequest> ParseObservedNativeContentTransfer(
    const NativeXmsgProvenance::DispatchFact& dispatch,
    std::span<const uint8_t> current_packet,
    NativeContentTransferKind expected_kind) noexcept;

}  // namespace xe::kernel

#endif  // XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_DISPATCH_H_
