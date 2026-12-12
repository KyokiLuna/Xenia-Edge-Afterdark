/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_PPC_PPC_FRONTEND_H_
#define XENIA_CPU_PPC_PPC_FRONTEND_H_

#include <memory>

#include "xenia/base/type_pool.h"
#include "xenia/cpu/function.h"
#include "xenia/memory.h"

namespace xe {
namespace cpu {
class Processor;
}  // namespace cpu
}  // namespace xe

namespace xe {
namespace cpu {
namespace ppc {

class PPCTranslator;

struct PPCBuiltins {
  int32_t global_lock_count;
  Function* check_global_lock;
  Function* enter_global_lock;
  Function* leave_global_lock;
  Function* syscall_handler;
  Function* log_lr_handler;
  // Fixed native Complete publication observation; no guest export/API.
  Function* native_avatar_completion_publication;
  Function* native_identity_render_iteration_end;
  Function* native_identity_task_diagnostic[12];
  // Fixed native Task and held-context reference cuts, shared by backends.
  Function* native_identity_task_execution[10];
  // Seven exact native image loaded-operand/call-return observations.
  Function* native_identity_image_observation[20];
  Function* native_xmsg_instruction;
  Function* native_xmsg_dash_terminal[36];
  Function* native_media_dash_return[2];
  Function* native_media_dash_read[5];
  Function* native_media_stock_video[15];
  Function* native_profile_storage_return;
  Function* native_profile_status_free;
  Function* native_content_resolve_producer;
  Function* native_avatar_cache[7];
  Function* select_native_avatar_settings;
  Function* native_profile_settings_instruction;
  Function* native_avatar_mip_job[4];
};

class PPCFrontend {
 public:
  explicit PPCFrontend(Processor* processor);
  ~PPCFrontend();

  bool Initialize();

  Processor* processor() const { return processor_; }
  PPCBuiltins* builtins() { return &builtins_; }

  bool DeclareFunction(GuestFunction* function);
  bool DefineFunction(GuestFunction* function, uint32_t debug_info_flags);

 private:
  Processor* processor_;
  PPCBuiltins builtins_ = {0};
  TypePool<PPCTranslator, PPCFrontend*> translator_pool_;
};
// Checks the state of the global lock and sets scratch to the current MSR
// value.
void CheckGlobalLock(PPCContext* ppc_context, void* arg0, void* arg1);
}  // namespace ppc
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_PPC_PPC_FRONTEND_H_
