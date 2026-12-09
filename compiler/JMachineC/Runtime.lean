module

public import JMachineC.Emitter

public section

namespace JMachineC
open MDP

def emitRecordBulkAllocation : GenM Unit := do
  -- Entry is the allocated physical block base in R0. The process header owns
  -- a compact vector of blocks so suspension can retain them and terminal
  -- completion can return every block to the node-local free list.
  emitStoreLocal 10 0
  emitLoadLocal 10 1
  emitLoadLocal processBulkCountSlot 0
  emitMove 2 0
  emitInteger (Int.ofNat processBulkListSlot) "MDC bulk-list base slot"
  emitInstruction .add 0 2 (operandR 0) "MDC bulk-list slot"
  emitInstruction .add 0 3 (operandR 0) "MDC bulk-list frame offset"
  emitInstruction .write 0 1 (operandMemoryRegister 0 1)
    "record MDC bulk allocation"
  emitLoadLocal processBulkCountSlot 0
  emitInstruction .add 0 0 (operandImmediate 1) "increment MDC bulk allocation count"
  emitStoreLocal processBulkCountSlot 0
  emitLoadLocal 10 0

def emitAllocateBulkBlock (stem purpose : String) : GenM Unit := do
  -- Allocate a fixed-size 1024-word block from the node-local bulk free list
  -- or bump-allocate from the heap, record ownership in the process header,
  -- and return the physical base in R0.
  let freshLabelName ← freshLabel s!"{stem}.fresh"
  let allocatedLabel ← freshLabel s!"{stem}.allocated"
  emitSetAddressRegisterConstant 2 bulkFreeHeadAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    s!"load {purpose} free-list head"
  emitConditionalBranch .branchZero freshLabelName
  emitStoreLocal 10 1
  emitLoadLocal 10 0
  emitAddressWordFromInteger 1
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    s!"reused {purpose} block := A2"
  emitInstruction .read 2 0 (operandMemoryImmediate 0 2)
    s!"pop {purpose} free-list link"
  emitSetAddressRegisterConstant 2 bulkFreeHeadAddress 1
  emitInstruction .write 0 2 (operandMemoryImmediate 0 2)
    s!"commit {purpose} free-list pop"
  emitLoadLocal 10 0
  emitMove 1 0
  emitBranch .branch 0 allocatedLabel
  defineLabel freshLabelName
  emitSetAddressRegisterConstant 2 heapPointerAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    s!"load {purpose} heap pointer"
  emitMove 2 0
  emitMove 1 0
  emitInteger (Int.ofNat bulkBlockWords) s!"{purpose} block words"
  emitInstruction .add 0 1 (operandR 0) s!"reserve {purpose} block"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    s!"commit {purpose} heap pointer"
  emitMove 0 2
  emitMove 1 0
  defineLabel allocatedLabel
  emitMove 0 1
  emitRecordBulkAllocation

def emitReclaimMdcAllocations : GenM Unit := do
  -- Recycle fixed 1024-word payload blocks first. Slot 10 is the current block
  -- base and slot 11 is the reclaim-loop index; argument unmarshalling no
  -- longer needs either scratch location after the C function returns.
  emitInteger 0 "first MDC bulk allocation to reclaim"
  emitStoreLocal 11 0
  let loopLabel ← freshLabel "mdc.reclaim.bulk.loop"
  let bulkDoneLabel ← freshLabel "mdc.reclaim.bulk.done"
  defineLabel loopLabel
  emitLoadLocal processBulkCountSlot 1
  emitLoadLocal 11 0
  emitInstruction .less 0 0 (operandR 1) "bulk reclaim index < count"
  emitRetagInt
  emitConditionalBranch .branchZero bulkDoneLabel
  emitLoadLocal 11 0
  emitMove 2 0
  emitInteger (Int.ofNat processBulkListSlot) "MDC bulk-list base slot"
  emitInstruction .add 0 2 (operandR 0) "MDC bulk-list slot"
  emitInstruction .add 0 3 (operandR 0) "MDC bulk-list frame offset"
  emitInstruction .read 0 0 (operandMemoryRegister 0 1)
    "load reclaimed MDC bulk block"
  emitStoreLocal 10 0
  emitSetAddressRegisterConstant 2 bulkFreeHeadAddress 1
  emitInstruction .read 2 0 (operandMemoryImmediate 0 2)
    "load MDC bulk free-list head"
  emitLoadLocal 10 0
  emitAddressWordFromInteger 1
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "reclaimed MDC bulk block := A2"
  emitInstruction .write 0 2 (operandMemoryImmediate 0 2)
    "link reclaimed MDC bulk block"
  emitLoadLocal 10 1
  emitSetAddressRegisterConstant 2 bulkFreeHeadAddress 1
  emitInstruction .write 0 1 (operandMemoryImmediate 0 2)
    "publish MDC bulk free-list head"
  emitLoadLocal 11 0
  emitInstruction .add 0 0 (operandImmediate 1) "next MDC bulk allocation"
  emitStoreLocal 11 0
  emitBranch .branch 0 loopLabel
  defineLabel bulkDoneLabel

  -- The process block is fixed-size and can therefore use an independent
  -- intrusive free list. After block[0] is overwritten no further A1-relative
  -- access is permitted on this path.
  emitAddressRegisterBaseAsInteger 1
  emitStoreLocal 10 0
  emitSetAddressRegisterConstant 2 processFreeHeadAddress 1
  emitInstruction .read 2 0 (operandMemoryImmediate 0 2)
    "load MDC process free-list head"
  emitLoadLocal 10 0
  emitAddressWordFromInteger 1
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "reclaimed MDC process block := A2"
  emitInstruction .write 0 2 (operandMemoryImmediate 0 2)
    "link reclaimed MDC process block"
  emitLoadLocal 10 1
  emitSetAddressRegisterConstant 2 processFreeHeadAddress 1
  emitInstruction .write 0 1 (operandMemoryImmediate 0 2)
    "publish MDC process free-list head"

def emitSendScratchLoad (slot destination : Nat) : GenM Unit := do
  -- R3 is the selected execution context's retry-frame base. A0 addressing is
  -- absolute throughout compiler-generated code, so its architectural value
  -- can safely park the pre-fault R0 while these accesses use register offsets.
  let addressRegister := if destination == 0 then 2 else 0
  emitMove addressRegister 3
  if slot != 0 then
    emitAluImmediate .add addressRegister addressRegister
      (Int.ofNat slot) s!"SEND retry-frame slot {slot}"
  emitInstruction .read destination 0
    (operandMemoryRegister addressRegister 0)
    s!"load SEND retry frame[{slot}], r{destination}"

def emitSendScratchStore (slot source : Nat) : GenM Unit := do
  let addressRegister := if source == 0 then 2 else 0
  emitMove addressRegister 3
  if slot != 0 then
    emitAluImmediate .add addressRegister addressRegister
      (Int.ofNat slot) s!"SEND retry-frame slot {slot}"
  emitInstruction .write 0 source
    (operandMemoryRegister addressRegister 0)
    s!"store r{source}, SEND retry frame[{slot}]"

def emitSendContextEntry (base : Nat) (commonLabel : String) : GenM Unit := do
  -- The inline context-selection branches reach this code without touching
  -- R1-R3. Save them into entry-only slots before using any of them as scratch.
  for (source, slot) in [(1, 13), (2, 14), (3, 15)] do
    emitInteger (Int.ofNat (base + slot)) s!"SEND entry slot {slot}"
    emitInstruction .write 0 source (operandMemoryRegister 0 0)
      s!"save entry r{source}"
  emitInstruction .readR 1 0 (registerOperand false false 0x04)
    "recover entry R0 parked in A0"
  emitInteger (Int.ofNat (base + 12)) "SEND entry slot 12"
  emitInstruction .write 0 1 (operandMemoryRegister 0 0) "save entry r0"
  emitInteger (Int.ofNat base) "selected SEND retry-frame base"
  emitMove 3 0
  emitBranch .branch 0 commonLabel

def emitSendFaultRegisters (backgroundRelative : Bool) : GenM Unit := do
  emitInstruction .readR 1 0 (registerOperand backgroundRelative false 0x0e)
    "save faulting SEND operand 0"
  emitSendScratchStore 9 1
  emitInstruction .readR 1 0 (registerOperand backgroundRelative false 0x0f)
    "save faulting SEND operand 1"
  emitSendScratchStore 10 1
  emitInstruction .readR 1 0 (registerOperand backgroundRelative false 0x0d)
    "save faulting SEND instruction"
  emitSendScratchStore 11 1

def emitSendFirBitBranch (mask : Nat) (target : String) : GenM Unit := do
  emitSendScratchLoad 11 1
  emitInteger (Int.ofNat mask) s!"SEND FIR mask 0x{toHex 4 mask}"
  emitInstruction .and 0 1 (operandR 0) "test SEND FIR bit"
  emitConditionalBranch .branchNotZero target

def emitSendRetry (opcode : Opcode) (priority : Nat)
    (twoWords : Bool) (cleanupLabel : String) : GenM Unit := do
  if twoWords then emitSendScratchLoad 10 1
  emitSendScratchLoad 9 0
  emitInstruction opcode priority (if twoWords then 1 else 0) (operandR 0)
    s!"retry faulting {repr opcode}, priority {priority}"
  emitBranch .branch 0 cleanupLabel

def emitSendFaultHandler : GenM Unit := do
  defineLabel sendFaultHandlerLabel
  let backgroundEntry ← freshLabel "send.fault.background"
  let priority1Entry ← freshLabel "send.fault.priority1"
  let commonEntry ← freshLabel "send.fault.common"
  let saveBackgroundFault ← freshLabel "send.fault.save.background"
  let faultSaved ← freshLabel "send.fault.saved"
  let countFault ← freshLabel "send.fault.count"
  let retryTwo ← freshLabel "send.fault.retry.two"
  let retrySingleEnd ← freshLabel "send.fault.retry.single.end"
  let retrySinglePriority1 ← freshLabel "send.fault.retry.single.p1"
  let retrySingleEndPriority1 ← freshLabel "send.fault.retry.single.end.p1"
  let retryTwoEnd ← freshLabel "send.fault.retry.two.end"
  let retryTwoPriority1 ← freshLabel "send.fault.retry.two.p1"
  let retryTwoEndPriority1 ← freshLabel "send.fault.retry.two.end.p1"
  let retrySendPriority0 ← freshLabel "send.fault.instruction.send.p0"
  let retrySendPriority1 ← freshLabel "send.fault.instruction.send.p1"
  let retrySendEndPriority0 ← freshLabel "send.fault.instruction.sende.p0"
  let retrySendEndPriority1 ← freshLabel "send.fault.instruction.sende.p1"
  let retrySend2Priority0 ← freshLabel "send.fault.instruction.send2.p0"
  let retrySend2Priority1 ← freshLabel "send.fault.instruction.send2.p1"
  let retrySend2EndPriority0 ← freshLabel "send.fault.instruction.send2e.p0"
  let retrySend2EndPriority1 ← freshLabel "send.fault.instruction.send2e.p1"
  let cleanup ← freshLabel "send.fault.cleanup"

  -- The vector is unchecked, permitting A0 to hold any tagged R0 value. Set I
  -- before touching shared state, then choose one of three disjoint frames.
  emitInstruction .writeR 0 0 (registerOperand false false 0x04)
    "park fault-context R0 in reserved A0"
  emitConstantWord (boolean true) "mask dispatch during SEND recovery"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1a) "I := true"
  emitInstruction .readR 0 0 (registerOperand false false 0x19)
    "select background SEND retry frame"
  emitInlineBranch .branchNotZero 0 backgroundEntry
  emitInstruction .readR 0 0 (registerOperand false false 0x18)
    "select priority SEND retry frame"
  emitInlineBranch .branchNotZero 0 priority1Entry

  emitSendContextEntry sendRetryPriority0Base commonEntry
  defineLabel priority1Entry
  emitSendContextEntry sendRetryPriority1Base commonEntry
  defineLabel backgroundEntry
  emitSendContextEntry sendRetryBackgroundBase commonEntry

  defineLabel commonEntry
  emitSendScratchLoad 0 0
  emitConditionalBranch .branchNotZero countFault

  -- First entry owns the continuation and complete register image. Re-entry
  -- after another full-buffer fault leaves these slots untouched.
  for register in [0:4] do
    emitSendScratchLoad (12 + register) 1
    emitSendScratchStore (1 + register) 1
  for (register, slot) in [(5, 5), (6, 6), (7, 7)] do
    emitInstruction .readR 1 0 (registerOperand false false register)
      s!"save A{register - 4} for SEND retry"
    emitSendScratchStore slot 1
  emitInstruction .readR 1 0 (registerOperand false false 0x0c)
    "save original SEND continuation FIP"
  emitSendScratchStore 8 1
  emitInstruction .readR 0 0 (registerOperand false false 0x19)
    "background fault-register bank selection"
  emitInlineBranch .branchNotZero 0 saveBackgroundFault
  emitSendFaultRegisters false
  emitBranch .branch 0 faultSaved
  defineLabel saveBackgroundFault
  -- FIR/FOP exist per priority, not for the background context. A background-
  -- relative register operand selects the current priority bank only here.
  emitSendFaultRegisters true
  defineLabel faultSaved
  emitInteger 1 "mark SEND retry frame active"
  emitSendScratchStore 0 0

  defineLabel countFault
  emitSetAddressRegisterConstant 2 sendFaultCountAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "load architectural SEND-fault count"
  emitInstruction .add 0 0 (operandImmediate 1) "count architectural SEND fault"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "store architectural SEND-fault count"

  -- FIR low bits are the 17-bit instruction: opcode[1] selects SEND2, opcode[0]
  -- selects end-of-message, and op2[0] is the output priority.
  emitSendFirBitBranch 0x1000 retryTwo
  emitSendFirBitBranch 0x0800 retrySingleEnd
  emitSendFirBitBranch 0x0200 retrySinglePriority1
  emitBranch .branch 0 retrySendPriority0
  defineLabel retrySinglePriority1
  emitBranch .branch 0 retrySendPriority1
  defineLabel retrySingleEnd
  emitSendFirBitBranch 0x0200 retrySingleEndPriority1
  emitBranch .branch 0 retrySendEndPriority0
  defineLabel retrySingleEndPriority1
  emitBranch .branch 0 retrySendEndPriority1

  defineLabel retryTwo
  emitSendFirBitBranch 0x0800 retryTwoEnd
  emitSendFirBitBranch 0x0200 retryTwoPriority1
  emitBranch .branch 0 retrySend2Priority0
  defineLabel retryTwoPriority1
  emitBranch .branch 0 retrySend2Priority1
  defineLabel retryTwoEnd
  emitSendFirBitBranch 0x0200 retryTwoEndPriority1
  emitBranch .branch 0 retrySend2EndPriority0
  defineLabel retryTwoEndPriority1
  emitBranch .branch 0 retrySend2EndPriority1

  defineLabel retrySendPriority0
  emitSendRetry .send 0 false cleanup
  defineLabel retrySendPriority1
  emitSendRetry .send 1 false cleanup
  defineLabel retrySendEndPriority0
  emitSendRetry .sendEnd 0 false cleanup
  defineLabel retrySendEndPriority1
  emitSendRetry .sendEnd 1 false cleanup
  defineLabel retrySend2Priority0
  emitSendRetry .send2 0 true cleanup
  defineLabel retrySend2Priority1
  emitSendRetry .send2 1 true cleanup
  defineLabel retrySend2EndPriority0
  emitSendRetry .send2End 0 true cleanup
  defineLabel retrySend2EndPriority1
  emitSendRetry .send2End 1 true cleanup

  defineLabel cleanup
  emitInteger 0 "release SEND retry frame"
  emitSendScratchStore 0 0
  for (register, slot) in [(5, 5), (6, 6), (7, 7)] do
    emitSendScratchLoad slot 0
    emitInstruction .writeR 0 0 (registerOperand false false register)
      s!"restore A{register - 4} after SEND retry"
  emitSendScratchLoad 8 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x0c)
    "restore original SEND continuation FIP"
  emitSendScratchLoad 1 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x04)
    "park restored R0 in reserved A0"
  emitSendScratchLoad 2 1
  emitSendScratchLoad 3 2
  emitSendScratchLoad 4 3
  emitInstruction .readR 0 0 (registerOperand false false 0x04)
    "restore R0 from reserved A0"
  emitInstruction .loadIpR 0 0 (registerOperand false false 0x0c)
    "resume after faulting SEND"

def emitRuntimeHandlers (applicationWords : Nat) : GenM Unit := do
  defineLabel spawnHandlerLabel
  let freshProcessLabel ← freshLabel "mdc.process.fresh"
  let processAllocatedLabel ← freshLabel "mdc.process.allocated"
  emitSetAddressRegisterConstant 2 processFreeHeadAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "load MDC process free-list head"
  emitConditionalBranch .branchZero freshProcessLabel
  emitMove 3 1
  emitMove 0 3
  emitAddressWordFromInteger 1
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "reused MDC process block := A2"
  emitInstruction .read 2 0 (operandMemoryImmediate 0 2)
    "pop MDC process free-list link"
  emitSetAddressRegisterConstant 2 processFreeHeadAddress 1
  emitInstruction .write 0 2 (operandMemoryImmediate 0 2)
    "commit MDC process free-list pop"
  emitMove 0 3
  emitMove 1 0
  emitBranch .branch 0 processAllocatedLabel
  defineLabel freshProcessLabel
  emitSetAddressRegisterConstant 2 heapPointerAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "allocate fresh MDC process stack"
  emitMove 2 0
  emitMove 1 0
  emitInteger (Int.ofNat processStackWords) "MDC process stack words"
  emitInstruction .add 0 1 (operandR 0) "advance MDC process heap"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "commit fresh MDC process stack allocation"
  emitMove 0 2
  emitMove 1 0
  defineLabel processAllocatedLabel
  emitMove 0 1
  emitAddressWordFromInteger processStackWords
  emitInstruction .writeR 0 0 (registerOperand false false 0x05)
    "MDC process stack := A1"
  emitInteger 0 "MDC handler frame offset"
  emitMove 3 0
  emitInstruction .readR 0 0 (registerOperand false false 0x07)
    "save message A3"
  emitStoreLocal processMessageSlot 0
  emitInteger 0 "no owned MDC bulk blocks"
  emitStoreLocal processBulkCountSlot 0

  -- Application code is software-cached independently on every node. Node 0
  -- is the code home. A priority-0 miss keeps this spawn context live while a
  -- priority-1 installer can preempt it, write chunks, and publish readiness.
  let codeReadyLabel ← freshLabel "mdc.code.ready"
  let codeWaitLabel ← freshLabel "mdc.code.wait"
  emitSetAddressRegisterConstant 2 codeCacheReadyAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2) "load application-code cache state"
  emitConditionalBranch .branchNotZero codeReadyLabel
  emitInteger 0 "application-code home node"
  emitInstruction .send 0 0 (operandR 0) "route application-code request"
  emitMessageHeader codeRequestHandlerLabel 2
  emitInstruction .send 0 0 (operandR 0) "application-code request header"
  emitInstruction .readR 0 0 (registerOperand false false 0x14)
    "application-code requester node"
  emitInstruction .sendEnd 0 0 (operandR 0) "finish application-code request"
  defineLabel codeWaitLabel
  emitSetAddressRegisterConstant 2 codeCacheReadyAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2) "poll application-code cache state"
  emitConditionalBranch .branchZero codeWaitLabel
  defineLabel codeReadyLabel

  emitLoadMessage 1 0
  emitStoreLocal 4 0
  emitLoadMessage 3 0
  emitStoreLocal 1 0
  emitLoadMessage 4 0
  emitStoreLocal 2 0
  emitLoadMessage 5 0
  emitStoreLocal 3 0
  emitLoadMessage 6 0
  emitStoreLocal 6 0

  -- The wire-level count is the number of logical arguments. A scalar is
  -- [1,value]. An MDC (int length, int *data) source pair is one logical
  -- [length,data...] argument and is expanded back into two C parameters.
  -- Bulk payloads are copied out of the circular hardware queue into the
  -- node-local heap before the queue message is released.
  -- Emit dispatch arms only for functions that can actually be remotely
  -- invoked so resident ROM stays compact for large multi-function programs.
  let remoteFunctions := (← get).functions.filter FunctionInfo.remotelyCallable
  let invokeLabel ← freshLabel "mdc.invoke"
  let malformedLabel ← freshLabel "mdc.malformed"
  let mut argumentLabels := #[]
  for info in remoteFunctions do
    let label ← freshLabel s!"mdc.args.{info.id}"
    argumentLabels := argumentLabels.push label
    emitLoadLocal 4 0
    emitAluImmediate .sub 0 0 (Int.ofNat info.id) s!"MDC function id == {info.id}"
    emitConditionalBranch .branchZero label
  emitBranch .branch 0 malformedLabel

  for functionIndex in [0:remoteFunctions.size] do
    let info := remoteFunctions[functionIndex]!
    defineLabel argumentLabels[functionIndex]!
    if info.hasAggregateResult then
      emitLoadLocal 1 0
      emitAluImmediate .sub 0 0 (Int.ofNat info.function.returnType.wordSize)
        "validate aggregate MDC return envelope width"
      emitConditionalBranch .branchNotZero malformedLabel
      emitAllocateBulkBlock "mdc.result" "aggregate-result"
      emitStoreLocal 12 0
      emitInteger (Int.ofNat info.function.returnType.wordSize)
        "aggregate-result width"
      emitMove 1 0
      emitLoadLocal 12 0
      emitAddressWordFromBaseAndLength
      emitStoreLocal (runtimeFrameSize + 1) 0
      emitInteger 1 "aggregate MDC result kind"
      emitStoreLocal 14 0
    else
      emitInteger 0 "scalar or void MDC result kind"
      emitStoreLocal 14 0
    emitLoadLocal 6 0
    emitAluImmediate .sub 0 0
      (Int.ofNat (remoteLogicalArgumentCount info.function.parameters))
      "validate MDC logical argument count"
    emitConditionalBranch .branchNotZero malformedLabel
    emitInteger 7 "first MDC logical argument"
    emitStoreLocal 8 0
    let mut parameterIndex := 0
    while parameterIndex < info.function.parameters.size do
      emitLoadMessageDynamic 8 0
      emitStoreLocal 9 0
      emitLoadLocal 8 0
      emitInstruction .add 0 0 (operandImmediate 1) "advance past MDC length"
      emitStoreLocal 8 0
      if isBulkPairAt info.function.parameters parameterIndex then
        -- Reconstruct the source-level length argument.
        emitLoadLocal 9 0
        emitStoreLocal (runtimeFrameSize + info.parameterSlot parameterIndex) 0

        -- Allocate a fixed-size bulk block so it can be reclaimed without
        -- fragmentation even when suspended processes finish out of order.
        emitAllocateBulkBlock "mdc.bulk" "MDC bulk"
        emitStoreLocal 10 0
        emitLoadLocal 9 1
        emitLoadLocal 10 0
        emitAddressWordFromBaseAndLength
        emitStoreLocal (runtimeFrameSize + info.parameterSlot (parameterIndex + 1)) 0
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "receiving MDC bulk destination := A2"

        emitInteger 0 "receiving MDC bulk index"
        emitStoreLocal 11 0
        let copyLoopLabel ← freshLabel "mdc.copy.loop"
        let copyDoneLabel ← freshLabel "mdc.copy.done"
        defineLabel copyLoopLabel
        emitLoadLocal 9 1
        emitLoadLocal 11 0
        emitInstruction .less 0 0 (operandR 1) "MDC copy index < length"
        emitRetagInt
        emitConditionalBranch .branchZero copyDoneLabel
        emitLoadLocal 8 1
        emitLoadLocal 11 0
        emitInstruction .add 0 0 (operandR 1) "MDC source message offset"
        emitInstruction .read 1 0 (operandMemoryRegister 0 3)
          "read MDC bulk payload from queue"
        emitLoadLocal 11 0
        emitInstruction .write 0 1 (operandMemoryRegister 0 2)
          "copy MDC bulk payload to heap"
        emitLoadLocal 11 0
        emitInstruction .add 0 0 (operandImmediate 1) "advance MDC copy index"
        emitStoreLocal 11 0
        emitBranch .branch 0 copyLoopLabel
        defineLabel copyDoneLabel
        emitLoadLocal 9 1
        emitLoadLocal 8 0
        emitInstruction .add 0 0 (operandR 1) "advance past MDC bulk payload"
        emitStoreLocal 8 0
        parameterIndex := parameterIndex + 2
      else
        let parameterType := info.function.parameters[parameterIndex]!.type
        if parameterType.toRValue.isAggregate then
          emitLoadLocal 9 0
          emitAluImmediate .sub 0 0 (Int.ofNat parameterType.wordSize)
            "aggregate MDC length matches parameter width"
          emitConditionalBranch .branchNotZero malformedLabel
          for offset in [0:parameterType.wordSize] do
            emitLoadMessageDynamic 8 0
            emitStoreLocal (runtimeFrameSize + info.parameterSlot parameterIndex + offset) 0
            emitLoadLocal 8 0
            emitInstruction .add 0 0 (operandImmediate 1)
              "advance through MDC aggregate payload"
            emitStoreLocal 8 0
        else
          emitLoadLocal 9 0
          emitInstruction .sub 0 0 (operandImmediate 1) "scalar MDC length == 1"
          emitConditionalBranch .branchNotZero malformedLabel
          emitLoadMessageDynamic 8 0
          emitTargetConversion parameterType .int
          emitStoreLocal (runtimeFrameSize + info.parameterSlot parameterIndex) 0
          emitLoadLocal 8 0
          emitInstruction .add 0 0 (operandImmediate 1) "advance past MDC scalar"
          emitStoreLocal 8 0
        parameterIndex := parameterIndex + 1
    emitBranch .branch 0 invokeLabel

  defineLabel malformedLabel
  emitReclaimMdcAllocations
  emitInstruction .suspend 0 0 (operandR 0) "discard malformed MDC spawn message"

  defineLabel invokeLabel

  emitLoadLocal 4 2
  emitInteger (Int.ofNat runtimeFrameSize) "advance MDC runtime frame"
  emitInstruction .add 3 3 (operandR 0) "MDC sp += runtime frame"
  emitConstantWord (boolean false) "disable queue-relative A3 for C globals"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1d)
    "Q := false"
  emitSetAddressRegisterConstant 3 globalBase
  emitInstruction .call 0 0 (operandR 2) "invoke MDC function id"
  emitMove 1 0
  emitInteger (-Int.ofNat runtimeFrameSize) "restore MDC runtime frame"
  emitInstruction .add 3 3 (operandR 0) "MDC sp -= runtime frame"
  emitMove 0 1
  emitStoreLocal 5 0

  let noResponseLabel ← freshLabel "mdc.no.response"
  let aggregateResponseLabel ← freshLabel "mdc.aggregate.response"
  let responseFinishedLabel ← freshLabel "mdc.response.finished"
  emitLoadLocal 1 0
  emitAluImmediate .sub 0 0 (-1) "MDC return length == -1"
  emitConditionalBranch .branchZero noResponseLabel
  emitLoadLocal 14 0
  emitConditionalBranch .branchNotZero aggregateResponseLabel
  emitLoadLocal 2 0
  emitInstruction .send 1 0 (operandR 0) "MDC response routing word"
  emitMessageHeader responseHandlerLabel 3 true
  emitInstruction .send 1 0 (operandR 0) "MDC SET header"
  emitLoadLocal 3 0
  emitInstruction .send 1 0 (operandR 0) "MDC return address"
  emitLoadLocal 5 0
  emitInstruction .sendEnd 1 0 (operandR 0) "MDC return value"
  emitBranch .branch 0 responseFinishedLabel

  defineLabel aggregateResponseLabel
  emitLoadLocal 1 0
  emitInstruction .add 0 0 (operandImmediate 3)
    "aggregate SET header, address, count, and data length"
  emitStoreLocal 13 0
  emitLoadLocal 2 0
  emitInstruction .send 1 0 (operandR 0) "aggregate MDC response routing word"
  emitDynamicMessageHeader aggregateResponseHandlerLabel 13
  emitInstruction .send 1 0 (operandR 0) "aggregate MDC SET header"
  emitLoadLocal 3 0
  emitInstruction .send 1 0 (operandR 0) "aggregate MDC return address"
  emitLoadLocal 1 0
  emitInstruction .send 1 0 (operandR 0) "aggregate MDC return word count"
  emitInteger 0 "first aggregate MDC return word"
  emitStoreLocal 11 0
  let aggregateSendLoopLabel ← freshLabel "mdc.aggregate.response.loop"
  let aggregateSendLastLabel ← freshLabel "mdc.aggregate.response.last"
  defineLabel aggregateSendLoopLabel
  emitLoadLocal 1 1
  emitLoadLocal 12 0
  emitAddressWordFromBaseAndLength
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "aggregate MDC return source := A2"
  emitLoadLocal 11 0
  emitInstruction .read 1 0 (operandMemoryRegister 0 2)
    "load aggregate MDC return word"
  emitStoreLocal 10 1
  emitLoadLocal 1 1
  emitLoadLocal 11 0
  emitInstruction .add 0 0 (operandImmediate 1) "next aggregate return index"
  emitInstruction .equalData 0 0 (operandR 1) "last aggregate return word"
  emitRetagInt
  emitConditionalBranch .branchNotZero aggregateSendLastLabel
  emitLoadLocal 10 0
  emitInstruction .send 1 0 (operandR 0) "send aggregate MDC return word"
  emitLoadLocal 11 0
  emitInstruction .add 0 0 (operandImmediate 1) "advance aggregate return index"
  emitStoreLocal 11 0
  emitBranch .branch 0 aggregateSendLoopLabel
  defineLabel aggregateSendLastLabel
  emitLoadLocal 10 0
  emitInstruction .sendEnd 1 0 (operandR 0) "send final aggregate MDC return word"
  defineLabel responseFinishedLabel
  defineLabel noResponseLabel
  emitLoadLocal processMessageSlot 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x07)
    "restore message A3"
  emitReclaimMdcAllocations
  emitConstantWord (boolean true) "restore queue-relative A3"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1d)
    "Q := true"
  emitInstruction .suspend 0 0 (operandR 0) "release MDC spawn message"

  defineLabel responseHandlerLabel
  emitLoadMessage 2 2
  emitLoadMessage 1 0
  emitSetAddressRegisterFromInteger 1
  emitConstantWord (boolean true) "inspect FUT waiter list unchecked"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := true"
  emitInstruction .read 0 0 (operandMemoryImmediate 0 1)
    "load FUT waiter-list head"
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.int.encoding))
    "extract FUT waiter-list head"
  emitMove 3 0
  emitConstantWord (boolean false) "finish FUT waiter-list inspection"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := false"
  emitInstruction .write 0 2 (operandMemoryImmediate 0 1)
    "resolve MDC result future"
  let wakeLoopLabel ← freshLabel "mdc.wake.loop"
  let wakeDoneLabel ← freshLabel "mdc.wake.done"
  defineLabel wakeLoopLabel
  emitMove 0 3
  emitConditionalBranch .branchZero wakeDoneLabel
  emitInstruction .readR 0 0 (registerOperand false false 0x14)
    "wake routing computer"
  emitInstruction .send 0 0 (operandR 0) "MDC wake routing word"
  emitMessageHeader wakeHandlerLabel 2
  emitInstruction .send 0 0 (operandR 0) "MDC wake header"
  emitInstruction .sendEnd 0 0 (operandR 3) "MDC suspended-process address"
  emitMove 0 3
  emitSetAddressRegisterFromInteger 2 processStackWords
  emitInstruction .read 3 (processNextWaiterSlot / 16)
    (operandMemoryImmediate processNextWaiterSlot 2) "next FUT waiter"
  emitBranch .branch 0 wakeLoopLabel
  defineLabel wakeDoneLabel
  emitInstruction .suspend 0 0 (operandR 0) "release MDC SET message"

  defineLabel aggregateResponseHandlerLabel
  emitLoadMessage 1 1
  emitSetAddressRegisterConstant 2 aggregateSetBaseAddress 1
  emitInstruction .write 0 1 (operandMemoryImmediate 0 2)
    "save aggregate SET destination base"
  emitLoadMessage 2 1
  emitSetAddressRegisterConstant 2 aggregateSetCountAddress 1
  emitInstruction .write 0 1 (operandMemoryImmediate 0 2)
    "save aggregate SET word count"
  emitSetAddressRegisterConstant 2 aggregateSetIndexAddress 1
  emitInteger 0 "first aggregate SET word"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "initialize aggregate SET index"
  let aggregateSetLoopLabel ← freshLabel "mdc.aggregate.set.loop"
  let aggregateSetDoneLabel ← freshLabel "mdc.aggregate.set.done"
  let aggregateWakeLoopLabel ← freshLabel "mdc.aggregate.wake.loop"
  let aggregateWakeDoneLabel ← freshLabel "mdc.aggregate.wake.done"
  defineLabel aggregateSetLoopLabel
  emitSetAddressRegisterConstant 2 aggregateSetCountAddress 1
  emitInstruction .read 1 0 (operandMemoryImmediate 0 2)
    "load aggregate SET word count"
  emitSetAddressRegisterConstant 2 aggregateSetIndexAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "load aggregate SET index"
  emitInstruction .less 0 0 (operandR 1) "aggregate SET index < count"
  emitRetagInt
  emitConditionalBranch .branchZero aggregateSetDoneLabel

  emitSetAddressRegisterConstant 2 aggregateSetBaseAddress 1
  emitInstruction .read 1 0 (operandMemoryImmediate 0 2)
    "load aggregate SET destination base"
  emitSetAddressRegisterConstant 2 aggregateSetIndexAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "load aggregate SET destination index"
  emitInstruction .add 0 0 (operandR 1) "aggregate SET destination word"
  emitSetAddressRegisterFromInteger 1
  emitConstantWord (boolean true) "inspect aggregate FUT waiter list unchecked"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := true"
  emitInstruction .read 0 0 (operandMemoryImmediate 0 1)
    "load aggregate FUT waiter-list head"
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.int.encoding))
    "extract aggregate FUT waiter-list head"
  emitMove 3 0
  emitConstantWord (boolean false) "finish aggregate FUT waiter-list inspection"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := false"

  emitSetAddressRegisterConstant 2 aggregateSetIndexAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "load aggregate SET source index"
  emitInstruction .add 0 0 (operandImmediate 3)
    "aggregate SET message data offset"
  emitInstruction .read 2 0 (operandMemoryRegister 0 3)
    "load aggregate SET data word"
  emitInstruction .write 0 2 (operandMemoryImmediate 0 1)
    "resolve aggregate MDC result future"

  defineLabel aggregateWakeLoopLabel
  emitMove 0 3
  emitConditionalBranch .branchZero aggregateWakeDoneLabel
  emitInstruction .readR 0 0 (registerOperand false false 0x14)
    "aggregate wake routing computer"
  emitInstruction .send 0 0 (operandR 0) "aggregate MDC wake routing word"
  emitMessageHeader wakeHandlerLabel 2
  emitInstruction .send 0 0 (operandR 0) "aggregate MDC wake header"
  emitInstruction .sendEnd 0 0 (operandR 3) "aggregate MDC suspended-process address"
  emitMove 0 3
  emitSetAddressRegisterFromInteger 2 processStackWords
  emitInstruction .read 3 (processNextWaiterSlot / 16)
    (operandMemoryImmediate processNextWaiterSlot 2) "next aggregate FUT waiter"
  emitBranch .branch 0 aggregateWakeLoopLabel
  defineLabel aggregateWakeDoneLabel
  emitSetAddressRegisterConstant 2 aggregateSetIndexAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "reload aggregate SET index"
  emitInstruction .add 0 0 (operandImmediate 1) "advance aggregate SET index"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "commit aggregate SET index"
  emitBranch .branch 0 aggregateSetLoopLabel
  defineLabel aggregateSetDoneLabel
  emitInstruction .suspend 0 0 (operandR 0) "release aggregate MDC SET message"

  defineLabel wakeHandlerLabel
  emitLoadMessage 1 0
  emitAddressWordFromInteger processStackWords
  emitInstruction .writeR 0 0 (registerOperand false false 0x05)
    "restore suspended process A1"
  emitInstruction .readR 0 0 (registerOperand false false 0x07)
    "capture wake-message A3"
  emitStoreProcessSlot processMessageSlot 0
  emitConstantWord (boolean false) "leave queue-relative wake-message addressing"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1d) "Q := false"
  emitLoadProcessSlot processA0Slot 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x04) "restore A0"
  emitLoadProcessSlot processA2Slot 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x06) "restore A2"
  emitLoadProcessSlot processA3Slot 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x07) "restore A3"
  emitLoadProcessSlot processR1Slot 1
  emitLoadProcessSlot processR2Slot 2
  emitLoadProcessSlot processR3Slot 3
  emitLoadProcessSlot processR0Slot 0
  emitInstruction .loadIp (processResumeIpSlot / 16) 0
    (operandMemoryImmediate processResumeIpSlot 1) "resume suspended process"

  defineLabel futureFaultHandlerLabel
  -- Mask priority-1 dispatch before mutating waiter-list state so a racing
  -- __mdc_set cannot resolve the future cell between inspection and enqueue
  -- (which would otherwise overwrite the resolved value and lose the wakeup).
  -- Constant fetch and WRITER I do not touch MAR, FOP0, FIP, R1..R3, or A0..A3.
  emitConstantWord (boolean true) "mask dispatch during future-fault handling"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1a) "I := true"
  -- MAR is the only architectural record of the memory cell whose FUT was
  -- moved before the forcing EQ.  Capture it before *any* process-header
  -- access changes MAR.  The compiler always forces with EQ R0,R0, so FOP0
  -- supplies the displaced R0 value after the address has been secured.
  emitInstruction .readR 0 0 (registerOperand false false 0x15)
    "capture future-fault memory address before changing MAR"
  emitStoreProcessSlot processFutureAddressSlot 0
  emitInstruction .readR 0 0 (registerOperand false false 0x0e)
    "recover faulting R0 from FOP0"
  emitStoreProcessSlot processR0Slot 0
  -- Direct stores preserve the remaining complete register set before scratch.
  emitStoreProcessSlot processR1Slot 1
  emitStoreProcessSlot processR2Slot 2
  emitStoreProcessSlot processR3Slot 3
  emitInstruction .readR 0 0 (registerOperand false false 0x0c)
    "read future-fault FIP"
  emitStoreProcessSlot processResumeIpSlot 0
  emitInstruction .readR 0 0 (registerOperand false false 0x04) "save A0"
  emitStoreProcessSlot processA0Slot 0
  emitInstruction .readR 0 0 (registerOperand false false 0x06) "save A2"
  emitStoreProcessSlot processA2Slot 0
  emitInstruction .readR 0 0 (registerOperand false false 0x07) "save A3"
  emitStoreProcessSlot processA3Slot 0

  -- Re-check the future cell under I := true. If priority-1 __mdc_set resolved
  -- the cell before we masked dispatch, resume immediately at FIP instead of
  -- clobbering the resolved value with a waiter-list pointer.
  let alreadyResolvedLabel ← freshLabel "mdc.future.already.resolved"
  emitLoadProcessSlot processFutureAddressSlot 0
  emitSetAddressRegisterFromInteger 2
  emitInstruction .readTag 0 0 (operandMemoryImmediate 0 2)
    "re-check future cell tag under I := true"
  emitInstruction .sub 0 0 (operandImmediate (Int.ofNat Tag.future.encoding))
    "future cell still FUT"
  emitConditionalBranch .branchNotZero alreadyResolvedLabel

  emitSetAddressRegisterConstant 2 futureFaultCountAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "load architectural FUT-fault count"
  emitInstruction .add 0 0 (operandImmediate 1) "count architectural FUT fault"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "store architectural FUT-fault count"
  emitLoadProcessSlot processFutureAddressSlot 0
  emitSetAddressRegisterFromInteger 2

  emitConstantWord (boolean true) "read unresolved FUT data unchecked"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := true"
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2) "load prior FUT waiter"
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.int.encoding))
    "extract prior FUT waiter"
  emitMove 1 0
  emitConstantWord (boolean false) "finish unresolved FUT data read"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := false"
  emitMove 0 1
  emitStoreProcessSlot processNextWaiterSlot 0

  emitAddressRegisterBaseAsInteger 1
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.future.encoding))
    "link process into FUT waiter list"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "commit FUT waiter-list head"
  emitLoadProcessSlot processMessageSlot 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x07)
    "restore active process message A3"
  emitConstantWord (boolean true) "restore queue-relative process message"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1d) "Q := true"
  emitConstantWord (boolean false) "unmask dispatch before suspending on FUT"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1a) "I := false"
  emitInstruction .suspend 0 0 (operandR 0) "suspend process on unresolved FUT"

  defineLabel alreadyResolvedLabel
  emitLoadProcessSlot processA0Slot 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x04) "restore A0 after resolved FUT"
  emitLoadProcessSlot processA2Slot 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x06) "restore A2 after resolved FUT"
  emitLoadProcessSlot processA3Slot 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x07) "restore A3 after resolved FUT"
  emitLoadProcessSlot processR1Slot 1
  emitLoadProcessSlot processR2Slot 2
  emitLoadProcessSlot processR3Slot 3
  emitConstantWord (boolean false) "unmask dispatch before resuming resolved FUT"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1a) "I := false"
  emitLoadProcessSlot processR0Slot 0
  emitInstruction .loadIp (processResumeIpSlot / 16) 0
    (operandMemoryImmediate processResumeIpSlot 1) "resume after already-resolved FUT"

  defineLabel codeRequestHandlerLabel
  emitSetAddressRegisterConstant 2 codeRequestCountAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "load application-code request count"
  emitInstruction .add 0 0 (operandImmediate 1) "count application-code request"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "store application-code request count"
  emitSetAddressRegisterConstant 2 codeAckCountAddress 1
  emitInteger 0 "reset application-code chunk acknowledgement count"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "reset application-code chunk acknowledgement count"
  let chunkCount := (applicationWords + codeChunkWords - 1) / codeChunkWords
  for chunkIndex in [0:chunkCount] do
    let chunkOffset := chunkIndex * codeChunkWords
    let chunkLength := min codeChunkWords (applicationWords - chunkOffset)
    emitLoadMessage 1 0
    emitInstruction .send 1 0 (operandR 0) "route application-code chunk"
    emitMessageHeader codeInstallHandlerLabel (4 + chunkLength) true
    emitInstruction .send 1 0 (operandR 0) "application-code chunk header"
    emitInteger (Int.ofNat chunkOffset) "application-code cache offset"
    emitInstruction .send 1 0 (operandR 0) "send application-code cache offset"
    emitInteger (Int.ofNat chunkLength) "application-code chunk length"
    emitInstruction .send 1 0 (operandR 0) "send application-code chunk length"
    emitInteger (if chunkIndex + 1 == chunkCount then 1 else 0)
      "application-code final chunk flag"
    emitInstruction .send 1 0 (operandR 0) "send application-code final flag"
    emitSetAddressRegisterConstant 2
      (codeCacheBase + chunkOffset) chunkLength
    emitInteger 0 "application-code source index"
    emitMove 2 0
    emitInteger (Int.ofNat (chunkLength - 1)) "last application-code source index"
    emitMove 3 0
    let copyLoopLabel ← freshLabel "mdc.code.send.loop"
    let copyLastLabel ← freshLabel "mdc.code.send.last"
    defineLabel copyLoopLabel
    emitInstruction .equalData 0 2 (operandR 3) "last application-code word"
    emitRetagInt
    emitConditionalBranch .branchNotZero copyLastLabel
    emitInstruction .read 0 0 (operandMemoryRegister 2 2)
      "load application-code word"
    emitInstruction .send 1 0 (operandR 0) "send application-code word"
    emitInstruction .add 2 2 (operandImmediate 1) "next application-code word"
    emitBranch .branch 0 copyLoopLabel
    defineLabel copyLastLabel
    emitInstruction .read 0 0 (operandMemoryRegister 2 2)
      "load final application-code word"
    emitInstruction .sendEnd 1 0 (operandR 0) "finish application-code chunk"
    -- The MDP output unit owns a single tail-delimited message stream.  Wait
    -- until the destination has consumed this chunk before beginning another
    -- message; otherwise the next routing word architecturally raises SEND.
    let ackWaitLabel ← freshLabel "mdc.code.ack.wait"
    defineLabel ackWaitLabel
    emitSetAddressRegisterConstant 2 codeAckCountAddress 1
    emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
      "load application-code chunk acknowledgement count"
    emitAluImmediate .sub 0 0 (Int.ofNat (chunkIndex + 1))
      "await application-code chunk acknowledgement"
    emitConditionalBranch .branchNotZero ackWaitLabel
  emitInstruction .suspend 0 0 (operandR 0) "release application-code request"

  defineLabel codeInstallHandlerLabel
  emitSetAddressRegisterConstant 2 codeInstallCountAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "load application-code installed-chunk count"
  emitInstruction .add 0 0 (operandImmediate 1)
    "count installed application-code chunk"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "store application-code installed-chunk count"
  -- Dispatch is wormhole: the four-word header can make a message runnable
  -- while the body is still arriving.  Do not touch a not-yet-committed queue
  -- row; an architectural EARLY fault there would recursively fault because
  -- this priority-1 runtime handler has no process frame to suspend.  QHL's
  -- low ten bits are the committed queue occupancy, including this message.
  let chunkArrivedLabel ← freshLabel "mdc.code.install.arrived"
  defineLabel chunkArrivedLabel
  emitInstruction .readR 0 0 (registerOperand false false 0x11)
    "load current-priority queue head/length"
  emitRetagInt
  emitInstruction .and 2 0 operandConstTenBitMask "extract committed queue occupancy"
  emitLoadMessage 2 0
  emitInstruction .add 0 0 (operandImmediate 7)
    "application-code aligned message length bias"
  emitAluImmediate .and 0 0 (-4) "application-code aligned message length"
  emitMove 1 0
  emitInstruction .less 0 2 (operandR 1)
    "committed queue occupancy < application-code message length"
  emitRetagInt
  emitConditionalBranch .branchNotZero chunkArrivedLabel

  emitLoadMessage 1 1
  emitInteger (Int.ofNat codeCacheBase) "application-code cache base"
  emitInstruction .add 0 0 (operandR 1) "application-code chunk destination"
  emitAddressWordFromInteger 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "application-code chunk destination := A2"
  emitLoadMessage 2 3
  emitInteger 0 "application-code install index"
  emitMove 2 0
  let installLoopLabel ← freshLabel "mdc.code.install.loop"
  let installDoneLabel ← freshLabel "mdc.code.install.done"
  defineLabel installLoopLabel
  emitInstruction .less 0 2 (operandR 3) "application-code install index < length"
  emitRetagInt
  emitConditionalBranch .branchZero installDoneLabel
  emitMove 0 2
  emitInstruction .add 0 0 (operandImmediate 4) "application-code message offset"
  emitInstruction .read 1 0 (operandMemoryRegister 0 3)
    "load transported application-code word"
  emitInstruction .write 0 1 (operandMemoryRegister 2 2)
    "install application-code word"
  emitInstruction .add 2 2 (operandImmediate 1) "next installed application-code word"
  emitBranch .branch 0 installLoopLabel
  defineLabel installDoneLabel
  emitLoadMessage 3 0
  let installCompleteLabel ← freshLabel "mdc.code.install.complete"
  emitConditionalBranch .branchZero installCompleteLabel
  -- Application functions are linked at codeCacheBase on every node. CALL
  -- vectors can therefore be installed with the common image and become live
  -- atomically when the final transported chunk publishes cache readiness.
  emitSetAddressRegisterConstant 2 codeCacheReadyAddress 1
  emitInteger 1 "application-code cache ready"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "publish application-code cache readiness"
  defineLabel installCompleteLabel
  emitInteger 0 "application-code home node"
  emitInstruction .send 1 0 (operandR 0)
    "route application-code chunk acknowledgement"
  emitMessageHeader codeAckHandlerLabel 2 true
  emitInstruction .send 1 0 (operandR 0)
    "application-code chunk acknowledgement header"
  emitLoadMessage 1 0
  emitInstruction .sendEnd 1 0 (operandR 0)
    "finish application-code chunk acknowledgement"
  emitInstruction .suspend 0 0 (operandR 0) "release application-code chunk"

  defineLabel codeAckHandlerLabel
  emitSetAddressRegisterConstant 2 codeAckCountAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2)
    "load application-code chunk acknowledgement count"
  emitInstruction .add 0 0 (operandImmediate 1)
    "count application-code chunk acknowledgement"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "store application-code chunk acknowledgement count"
  emitInstruction .suspend 0 0 (operandR 0)
    "release application-code chunk acknowledgement"

  -- Dynamic bulk lengths are known only at the call site. Abort the node
  -- before sending any routing word or truncated ten-bit MSG length if the
  -- logical envelope is negative or exceeds the 1020-word committed-message
  -- limit. The status word makes this fail-stop state observable to a host or
  -- future FPGA supervisor.
  defineLabel mdcArgumentErrorHandlerLabel
  emitSetAddressRegisterConstant 2 mdcArgumentErrorAddress 1
  emitInteger 1 "MDC argument envelope runtime error"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2)
    "publish MDC argument envelope runtime error"
  let mdcArgumentErrorHalt ← freshLabel "mdc.argument.error.halt"
  defineLabel mdcArgumentErrorHalt
  emitBranch .branch 0 mdcArgumentErrorHalt

  emitSendFaultHandler

def emitBootstrap (main : FunctionInfo) : GenM Unit := do
  emitConstantWord (boolean false) "checked execution"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := false"
  emitSetAddressRegisterConstant 2 nodeIdentityAddress 1
  emitInstruction .read 0 0 (operandMemoryImmediate 0 2) "load image node identity"
  emitInstruction .writeR 0 0 (registerOperand false false 0x14) "NNR := node identity"
  emitInteger 0 "initial stack offset"
  emitMove 3 0
  emitConstantWord (address false false stackBase 0) "stack base"
  emitInstruction .writeR 0 0 (registerOperand false false 0x05) "A1 := stack"
  emitConstantWord (address false false resultBase 1) "result base"
  emitInstruction .writeR 0 0 (registerOperand false false 0x06) "A2 := result"
  emitConstantWord (address false false globalBase 0) "global base"
  emitInstruction .writeR 0 0 (registerOperand false false 0x07) "A3 := globals"
  emitConstantWord (address false false queue0Base queueMask) "priority-0 queue base/mask"
  emitInstruction .writeR 0 0 (registerOperand false false 0x10) "QBM0 := queue 0"
  emitConstantWord (address false false queue0Base 0) "priority-0 queue head/length"
  emitInstruction .writeR 0 0 (registerOperand false false 0x11) "QHL0 := empty"
  emitConstantWord (address false false queue1Base queueMask) "priority-1 queue base/mask"
  emitInstruction .writeR 0 0 (registerOperand false true 0x10) "QBM1 := queue 1"
  emitConstantWord (address false false queue1Base 0) "priority-1 queue head/length"
  emitInstruction .writeR 0 0 (registerOperand false true 0x11) "QHL1 := empty"
  emitConstantWord (boolean false) "enable message dispatch"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1a) "I := false"
  let halt ← freshLabel "halt"
  emitInstruction .readR 0 0 (registerOperand false false 0x14) "read node number"
  emitConditionalBranch .branchNotZero halt
  emitDirectCall main.id "call main"
  emitInstruction .write 0 0 (operandMemoryImmediate 0 2) "store main result"
  defineLabel halt
  emitBranch .branch 0 halt

end JMachineC
