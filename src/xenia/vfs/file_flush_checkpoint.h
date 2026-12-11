/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#pragma once
#include <memory>
#include "xenia/xbox.h"
namespace xe::vfs {
class File;
// Worker-local actual Flush use. The genuine native family owns source/Task/
// File/epoch admission; these interfaces grant none of those permissions.
class FileFlushCheckpointUse {
 public:
  virtual ~FileFlushCheckpointUse()=default;
  // SAME existing XFile blocking-IO closure, AFTER actual File::Flush returned
  // and its File lock/byte-operation receipt ended. Native guest own-return
  // has not occurred. Returning failure cannot undo already durable bytes.
  virtual X_STATUS AfterBackendFlush(File&,X_STATUS actual_backend_status) noexcept=0;
};
class FileFlushCheckpointAuthority {
 public:
  virtual ~FileFlushCheckpointAuthority()=default;
  // One-shot source-owned handoff BEFORE backend entry. Move real resources
  // into the worker Use; retained authority is metadata only after this cut.
  // The Use ends outside File/metadata locks BEFORE host done/event publication.
  virtual std::unique_ptr<FileFlushCheckpointUse> AcquireForActualFlush(
      File&,X_STATUS& refusal) const noexcept=0;
  // Actual outer host carrier rejected/escaped. Preserve real backend/PIS
  // outcomes and unresolved duties; no replay, cancellation or guest success.
  virtual void OriginalCarrierDidNotReturn(X_STATUS actual_failure) noexcept=0;
};
} // namespace xe::vfs
