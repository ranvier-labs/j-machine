module

public import JMachineC.ABI
public import JMachineC.Sema

public section

namespace JMachineC
open MDP

def sourceCodeLabel (name : String) : GenM String := do
  let info ← currentFunction
  pure s!".user-label.{info.id}.{name}"

def switchCaseCodeLabel? (pos : Pos) : GenM (Option String) := do
  pure <| (← get).switchCaseLabels.findSome? fun entry =>
    if entry.1 == pos then some entry.2 else none

def emitPending (pending : PendingWord) (annotation : String) : GenM Unit :=
  modify fun state =>
    let annotation := match if state.options.sourceMap then state.sourcePos else none with
      | some pos =>
          if !pos.file.isEmpty && pos.file != state.file then
            s!"{annotation} | @source {pos.file}:{pos.line}:{pos.column}"
          else
            s!"{annotation} | @source {pos.line}:{pos.column}"
      | none => annotation
    { state with items := state.items.push { pending, annotation } }

def emitConstantWord (value : Word) (annotation : String) : GenM Unit :=
  emitPending (.literal value) annotation

def emitInteger (value : Int) (annotation : String := "constant") : GenM Unit :=
  emitConstantWord (integer value) annotation

def emitMessageHeader (target : String) (length : Nat)
    (unchecked : Bool := false) : GenM Unit :=
  emitPending (.messageHeader target length unchecked)
    s!"message header for {target}, length {length}"

def emitInstruction (opcode : Opcode) (op2 op1 op0 : Nat)
    (annotation : String) : GenM Unit :=
  emitPending (.literal (instructionPair (instruction opcode op2 op1 op0))) annotation

def emitMove (destination source : Nat) : GenM Unit :=
  emitInstruction .read destination 0 (operandR source)
    s!"move r{source}, r{destination}"

def emitAluImmediate (opcode : Opcode) (dst src : Nat) (value : Int)
    (annotation : String) (scratch : Nat := 1) : GenM Unit := do
  if 0 <= value && value <= 31 then
    emitInstruction opcode dst src (operandImmediate value) annotation
  else if value == -2147483648 || value == 0x80000000 then
    emitInstruction opcode dst src operandConstSignBit annotation
  else if value == 0xff then
    emitInstruction opcode dst src operandConstByteMask annotation
  else if value == 0x3ff then
    emitInstruction opcode dst src operandConstTenBitMask annotation
  else if value == 0xffff then
    emitInstruction opcode dst src operandConstHalfMask annotation
  else if value == 0xfffff then
    emitInstruction opcode dst src operandConstAddressMask annotation
  else if src == 0 then
    emitMove scratch 0
    emitInteger value s!"{annotation} immediate"
    emitInstruction opcode dst scratch (operandR 0) annotation
  else
    emitInteger value s!"{annotation} immediate"
    emitInstruction opcode dst src (operandR 0) annotation

def emitDirectCall (id : Nat) (annotation : String) : GenM Unit :=
  emitInstruction .call (id / 32) 0 (operandImmediate (Int.ofNat (id % 32))) annotation

def freshLabel (stem : String) : GenM String := do
  let state ← get
  modify fun current => { current with nextLabel := current.nextLabel + 1 }
  pure s!".{stem}.{state.nextLabel}"

def defineLabel (name : String) (pos : Pos := default) : GenM Unit := do
  let state ← get
  if (lookupByName? state.labels name).isSome then
    codegenError pos s!"duplicate code label '{name}'"
  modify fun current => { current with labels := (name, current.items.size) :: current.labels }

def emitBranch (opcode : Opcode) (conditionRegister : Nat)
    (target : String) : GenM Unit := do
  emitPending (.branchDisplacement target) s!"displacement to {target}"
  emitPending (.branchInstruction opcode conditionRegister target) s!"branch {target}"

def emitInlineBranch (opcode : Opcode) (conditionRegister : Nat)
    (target : String) : GenM Unit :=
  emitPending (.inlineBranch opcode conditionRegister target)
    s!"inline branch {target}"

def emitConditionalBranch (opcode : Opcode) (target : String) : GenM Unit := do
  emitMove 1 0
  emitBranch opcode 1 target

def emitLoadLocal (slot destination : Nat) : GenM Unit := do
  emitInteger (Int.ofNat slot) s!"frame slot {slot}"
  emitInstruction .add 0 3 (operandR 0) "frame offset"
  emitInstruction .read destination 0 (operandMemoryRegister 0 1)
    s!"load frame[{slot}], r{destination}"

def emitStoreLocal (slot source : Nat) : GenM Unit := do
  if source != 1 then emitMove 1 source
  emitInteger (Int.ofNat slot) s!"frame slot {slot}"
  emitInstruction .add 0 3 (operandR 0) "frame offset"
  emitInstruction .write 0 1 (operandMemoryRegister 0 1)
    s!"store r1, frame[{slot}]"
  if source == 0 then emitMove 0 1

def emitLoadGlobal (slot destination : Nat) : GenM Unit := do
  if slot < 64 then
    emitInstruction .read destination (slot / 16) (operandMemoryImmediate slot 3)
      s!"load global[{slot}], r{destination}"
  else
    emitInteger (Int.ofNat slot) s!"global slot {slot}"
    emitInstruction .read destination 0 (operandMemoryRegister 0 3)
      s!"load global[{slot}], r{destination}"

def emitStoreGlobal (slot source : Nat) : GenM Unit := do
  if slot < 64 then
    emitInstruction .write (slot / 16) source (operandMemoryImmediate slot 3)
      s!"store r{source}, global[{slot}]"
  else
    if source != 1 then emitMove 1 source
    emitInteger (Int.ofNat slot) s!"global slot {slot}"
    emitInstruction .write 0 1 (operandMemoryRegister 0 3)
      s!"store r1, global[{slot}]"
    if source == 0 then emitMove 0 1

def emitSetAddressRegisterConstant (register base : Nat)
    (length : Nat := 0) : GenM Unit := do
  emitConstantWord (address false false base length)
    s!"address 0x{toHex 5 base}, length {length}"
  emitInstruction .writeR 0 0 (registerOperand false false (4 + register))
    s!"set A{register}"

def emitAddressWordFromInteger (length : Nat := 1) : GenM Unit := do
  emitInstruction .logicalShift 0 0 (operandImmediate 10) "address base << 10"
  emitAluImmediate .or 0 0 (Int.ofNat length) s!"combine address base and length {length}"
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.addr.encoding))
    "construct dynamic ADDR"

def emitAddressWordFromBaseAndLength : GenM Unit := do
  -- Entry is R0=integer base and R1=integer length. The ADDR format is
  -- base[19:0] in bits 29:10 and a ten-bit bounds field in bits 9:0.
  emitInstruction .logicalShift 0 0 (operandImmediate 10) "address base << 10"
  emitInstruction .or 0 0 (operandR 1) "combine dynamic address length"
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.addr.encoding))
    "construct dynamic ADDR"

def emitDynamicMessageHeader (target : String) (lengthSlot : Nat) : GenM Unit := do
  -- Relocation resolves the handler portion. Retagging it as INT permits the
  -- run-time message length to be inserted without unchecked arithmetic.
  emitLoadLocal lengthSlot 1
  emitMessageHeader target 0
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.int.encoding))
    "retag relocatable message base as INT"
  emitInstruction .or 0 0 (operandR 1) "insert dynamic MDC message length"
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.msg.encoding))
    "construct dynamic MSG header"

def emitSetAddressRegisterFromInteger (register : Nat)
    (length : Nat := 1) : GenM Unit := do
  emitAddressWordFromInteger length
  emitInstruction .writeR 0 0 (registerOperand false false (4 + register))
    s!"set dynamic A{register}"

def emitAddressRegisterBaseAsInteger (register : Nat) : GenM Unit := do
  emitConstantWord (boolean true) "enter pointer-field extraction"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := true"
  emitInstruction .readR 0 0 (registerOperand false false (4 + register))
    s!"read A{register}"
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.int.encoding))
    "retag address data as INT"
  emitMove 1 0
  emitInteger (-10) "address base right-shift count"
  emitInstruction .logicalShift 0 1 (operandR 0) "extract address base"
  -- Relocation and invalidity live above the twenty-bit base field. They must
  -- not leak into C pointer-to-integer conversion or null comparison.
  emitInstruction .and 1 0 operandConstAddressMask "mask address base field"
  emitConstantWord (boolean false) "leave pointer-field extraction"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := false"
  emitMove 0 1

def emitPhysicalAddressFromA2R2 : GenM Unit := do
  -- Entry is A2=bounds-tagged lvalue base and R2=word offset.
  emitAddressRegisterBaseAsInteger 2
  emitInstruction .add 0 0 (operandR 2) "add lvalue word offset"

def emitForceMemoryRegister (offsetRegister addressRegister destination : Nat)
    (annotation : String) : GenM Unit := do
  if !(← get).hasRemoteCalls then
    emitInstruction .read destination 0
      (operandMemoryRegister offsetRegister addressRegister) s!"load {annotation}"
    return
  let inspectLabel ← freshLabel "future.inspect"
  let resolvedLabel ← freshLabel "future.resolved"
  defineLabel inspectLabel
  emitInstruction .readTag 0 0
    (operandMemoryRegister offsetRegister addressRegister) s!"inspect {annotation} tag"
  emitInstruction .sub 0 0 (operandImmediate (Int.ofNat Tag.future.encoding))
    s!"{annotation} still FUT"
  emitConditionalBranch .branchNotZero resolvedLabel
  emitInstruction .readR 0 0 (registerOperand false false 0x19)
    "future consumer is background context"
  emitConditionalBranch .branchTrue inspectLabel
  -- READ is deliberately legal on FUT (but not CFUT) in the MDP v11 ISA: it
  -- moves the tagged future without consuming it.  Move the FUT into the
  -- requested register, then use exact EQ as the forcing primitive.  EQ faults
  -- on FUT/CFUT while remaining harmless if the producer wins the race between
  -- the tag inspection and READ.  The fault FIP identifies the following
  -- branch, so a woken process returns through tag inspection and reloads the
  -- now-resolved value.
  emitInstruction .read destination 0
    (operandMemoryRegister offsetRegister addressRegister)
    s!"move unresolved {annotation} FUT"
  if destination != 0 then emitMove 0 destination
  emitInstruction .equal 0 0 (operandR 0)
    s!"force unresolved {annotation} with exact EQ"
  emitBranch .branch 0 inspectLabel
  defineLabel resolvedLabel
  emitInstruction .read destination 0
    (operandMemoryRegister offsetRegister addressRegister) s!"force {annotation}"

def emitForceLocal (slot destination : Nat) : GenM Unit := do
  if !(← get).hasRemoteCalls then
    emitLoadLocal slot destination
    return
  emitInteger (Int.ofNat slot) s!"future-aware frame slot {slot}"
  emitInstruction .add 2 3 (operandR 0) "future-aware frame offset"
  emitForceMemoryRegister 2 1 destination s!"frame[{slot}]"

def emitForceGlobal (slot destination : Nat) : GenM Unit := do
  if !(← get).hasRemoteCalls then
    emitLoadGlobal slot destination
    return
  emitInteger (Int.ofNat slot) s!"future-aware global slot {slot}"
  emitMove 2 0
  emitForceMemoryRegister 2 3 destination s!"global[{slot}]"

def emitLoadMessage (offset destination : Nat) : GenM Unit := do
  if offset < 64 then
    emitInstruction .read destination (offset / 16) (operandMemoryImmediate offset 3)
      s!"load message[{offset}], r{destination}"
  else
    emitInteger (Int.ofNat offset) s!"message offset {offset}"
    emitInstruction .read destination 0 (operandMemoryRegister 0 3)
      s!"load message[{offset}], r{destination}"

def emitLoadMessageDynamic (offsetSlot destination : Nat) : GenM Unit := do
  emitLoadLocal offsetSlot 0
  emitInstruction .read destination 0 (operandMemoryRegister 0 3)
    s!"load message[frame[{offsetSlot}]], r{destination}"

def emitLoadProcessSlot (slot destination : Nat) : GenM Unit := do
  emitInstruction .read destination (slot / 16) (operandMemoryImmediate slot 1)
    s!"load process header[{slot}], r{destination}"

def emitStoreProcessSlot (slot source : Nat) : GenM Unit := do
  emitInstruction .write (slot / 16) source (operandMemoryImmediate slot 1)
    s!"store r{source}, process header[{slot}]"

def emitRetagUnchecked (tag : Tag) (annotation : String) : GenM Unit := do
  emitMove 1 0
  emitConstantWord (boolean true) s!"enter unchecked {annotation}"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := true"
  emitInstruction .writeTag 0 1 (operandImmediate (Int.ofNat tag.encoding)) annotation
  emitMove 1 0
  emitConstantWord (boolean false) s!"leave unchecked {annotation}"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := false"
  emitMove 0 1

def emitRetagInt : GenM Unit :=
  emitInstruction .writeTag 0 0 (operandImmediate 1) "C boolean to INT tag"

def emitLogicalRightShift (amount : Nat) (annotation : String) : GenM Unit := do
  emitMove 1 0
  emitInteger (-Int.ofNat amount) s!"negative logical shift count -{amount}"
  emitInstruction .logicalShift 0 1 (operandR 0) annotation

def emitPointerBaseAsInteger : GenM Unit := do
  -- Entry is a bounds-tagged pointer in R0. Address-register writes enforce
  -- the ADDR tag before the architectural base field is decoded.
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "pointer base extraction := A2"
  emitAddressRegisterBaseAsInteger 2

def emitPointerOffset (elementWords : Nat) (subtract : Bool := false) (scratch : Nat) : GenM Unit := do
  -- Entry is R0=ADDR pointer and R1=INT element displacement. Update the
  -- 20-bit physical base and adjust the 10-bit remaining capability length
  -- (marking out-of-bounds/one-past-end pointers invalid while allowing
  -- valid backward movement back into bounds).
  emitMove 2 0
  emitStoreLocal (scratch + 1) 1
  emitStoreLocal scratch 2
  emitLoadLocal (scratch + 1) 0
  if elementWords != 1 then
    emitMove 1 0
    emitInteger (Int.ofNat elementWords) "pointer element width"
    emitInstruction .mul 0 1 (operandR 0) "scale pointer displacement"
  if subtract then
    emitInstruction .negate 0 0 (operandR 0) "negate pointer displacement"
  emitStoreLocal (scratch + 1) 0
  emitLoadLocal scratch 0
  emitRetagUnchecked .int "extract ADDR payload"
  emitStoreLocal scratch 0
  emitLogicalRightShift 10 "extract ADDR base"
  emitInstruction .and 0 0 operandConstAddressMask "mask ADDR base"
  emitStoreLocal (scratch + 2) 0
  emitLoadLocal (scratch + 1) 1
  emitLoadLocal (scratch + 2) 0
  emitInstruction .add 0 0 (operandR 1) "advance pointer base"
  emitInstruction .and 0 0 operandConstAddressMask "mask new ADDR base"
  emitStoreLocal (scratch + 3) 0
  let zeroLenLabel ← freshLabel "ptr.offset.zerolen"
  let checkRecoverLabel ← freshLabel "ptr.offset.recover"
  let makeInvalidLabel ← freshLabel "ptr.offset.invalid"
  let makeValidLabel ← freshLabel "ptr.offset.valid"
  let doneLabel ← freshLabel "ptr.offset.done"
  emitLoadLocal scratch 0
  emitInstruction .and 0 0 operandConstTenBitMask "extract ADDR length"
  emitConditionalBranch .branchZero zeroLenLabel
  emitLoadLocal (scratch + 1) 0
  emitInstruction .sub 0 1 (operandR 0) "remaining capability length"
  emitMove 2 0
  emitInstruction .lessEqual 0 2 (operandImmediate 0) "pointer moved past capability bound"
  emitRetagInt
  emitConditionalBranch .branchNotZero makeInvalidLabel
  emitInstruction .greater 0 2 operandConstTenBitMask "remaining capability length > 1023"
  emitRetagInt
  emitConditionalBranch .branchZero makeValidLabel
  emitInteger 1023 "clamp capability length to 1023"
  emitMove 2 0
  emitBranch .branch 0 makeValidLabel
  defineLabel zeroLenLabel
  emitLoadLocal scratch 0
  emitLogicalRightShift 30 "extract ADDR invalid bit"
  emitInstruction .and 0 0 (operandImmediate 1) "mask ADDR invalid bit"
  emitConditionalBranch .branchNotZero checkRecoverLabel
  emitInteger 0 "preserve unbounded ADDR length"
  emitMove 2 0
  emitBranch .branch 0 makeValidLabel
  defineLabel checkRecoverLabel
  emitLoadLocal (scratch + 2) 0
  emitConditionalBranch .branchZero makeInvalidLabel
  emitLoadLocal (scratch + 1) 0
  emitInstruction .less 0 0 (operandImmediate 0) "backward offset from one-past-end"
  emitRetagInt
  emitConditionalBranch .branchZero makeInvalidLabel
  emitLoadLocal (scratch + 1) 0
  emitInstruction .negate 0 0 (operandR 0) "recovered capability length"
  emitMove 2 0
  emitInstruction .greater 0 2 operandConstTenBitMask "recovered capability length > 1023"
  emitRetagInt
  emitConditionalBranch .branchZero makeValidLabel
  emitInteger 1023 "clamp recovered capability length to 1023"
  emitMove 2 0
  emitBranch .branch 0 makeValidLabel
  defineLabel makeInvalidLabel
  emitLoadLocal (scratch + 3) 0
  emitInstruction .logicalShift 0 0 (operandImmediate 10) "invalid ADDR base << 10"
  emitMove 1 0
  emitInteger 0x40000000 "invalid ADDR bit"
  emitInstruction .or 0 1 (operandR 0) "set invalid ADDR bit"
  emitInstruction .writeTag 0 0 (operandImmediate (Int.ofNat Tag.addr.encoding))
    "construct invalid ADDR"
  emitMove 1 0
  emitBranch .branch 0 doneLabel
  defineLabel makeValidLabel
  emitLoadLocal (scratch + 3) 0
  emitMove 1 2
  emitAddressWordFromBaseAndLength
  emitMove 1 0
  defineLabel doneLabel
  emitMove 0 1

def emitIntegerToPointer : GenM Unit := do
  let null ← freshLabel "cast.pointer.null"
  let done ← freshLabel "cast.pointer.done"
  -- Conditional branches consume R0 for their displacement but retain the
  -- tested integer in R1. Preserve the resulting pointer across the one
  -- unconditional branch in the non-null path for the same reason.
  emitConditionalBranch .branchZero null
  emitMove 0 1
  emitAddressWordFromInteger 0
  emitMove 1 0
  emitBranch .branch 0 done
  defineLabel null
  emitConstantWord (address false true 0 0) "null C pointer (invalid ADDR)"
  emitMove 1 0
  defineLabel done
  emitMove 0 1

def emitFunctionDesignator (info : FunctionInfo) : GenM Unit :=
  -- A C null function pointer must not alias CALL-vector entry zero. Stored
  -- function pointers therefore use index+1 and are decoded only at an
  -- indirect invocation boundary.
  emitInteger (Int.ofNat (info.id + 1))
    s!"encoded CALL vector index for {info.function.name}"

def emitAddressOfStorage (storage : Storage) : GenM Unit := do
  match storage with
  | .local slot type _ =>
      emitAddressRegisterBaseAsInteger 1
      emitInstruction .add 0 0 (operandR 3) "current frame base"
      emitAluImmediate .add 0 0 (Int.ofNat slot) s!"physical frame slot {slot}"
      emitAddressWordFromInteger type.wordSize
  | .global slot type =>
      emitConstantWord (address false false (globalBase + slot) type.wordSize)
        s!"address of global[{slot}]"
  | .externObject name _ pos =>
      codegenError pos s!"undefined external global '{name}'"
  | .function name _ =>
      match ← functionInfo? name with
      | some info => emitFunctionDesignator info
      | none => codegenError default s!"use of undefined function '{name}'"

def emitLoadVariable (name : String) (pos : Pos) : GenM Unit := do
  match ← lookupStorage name pos with
  | storage@(.local slot type _) =>
      if type.isArray then emitAddressOfStorage storage
      else if type.toRValue.isInteger then emitForceLocal slot 0
      else emitLoadLocal slot 0
  | storage@(.global slot type) =>
      if type.isArray then emitAddressOfStorage storage
      else if type.toRValue.isInteger then emitForceGlobal slot 0
      else emitLoadGlobal slot 0
  | storage@(.function ..) => emitAddressOfStorage storage
  | .externObject name _ _ => codegenError pos s!"undefined external global '{name}'"

def emitStoreVariable (name : String) (pos : Pos) : GenM Unit := do
  match ← lookupStorage name pos with
  | .local slot type _ =>
      if type.isArray then codegenError pos "array objects are not assignable"
      if type.isConstQualified then codegenError pos "assignment to a const-qualified object"
      else emitStoreLocal slot 0
  | .global slot type =>
      if type.isArray then codegenError pos "array objects are not assignable"
      if type.isConstQualified then codegenError pos "assignment to a const-qualified object"
      else emitStoreGlobal slot 0
  | .function name _ => codegenError pos s!"function '{name}' is not assignable"
  | .externObject name _ _ => codegenError pos s!"undefined external global '{name}'"

def emitNormalizeBoolValue (sourceType : CType) : GenM Unit := do
  let sourceType := sourceType.toRValue
  if sourceType.isPointer && !sourceType.isFunctionPointer then
    emitPointerBaseAsInteger
  emitInstruction .notEqualData 0 0 (operandImmediate 0) "normalize scalar to _Bool"
  emitRetagInt

def emitTargetConversion (targetType sourceType : CType) : GenM Unit := do
  let targetType := targetType.toRValue
  let sourceType := sourceType.toRValue
  if targetType.isBool then
    emitNormalizeBoolValue sourceType
  else if targetType.isFunctionPointer && sourceType.isPointer &&
      !sourceType.isFunctionPointer then
    -- Null pointer constants like (void *)0 are represented as an invalid ADDR
    -- with base 0. Convert them to INT(0) for function-pointer targets.
    emitPointerBaseAsInteger
  else if targetType.isPointer && sourceType.isInteger && !targetType.isFunctionPointer then
    -- requireValueCompatible has already established that this is a C null
    -- pointer constant.  Object pointers use the MDP ADDR tag, so retaining
    -- the integer representation would fault as soon as the value is used as
    -- an address or scalar condition.
    emitIntegerToPointer

def emitLValueRegistersAsAddress (type : CType) : GenM Unit := do
  -- Entry is A2=object base capability and R2=word offset, as produced by
  -- emitLValueLocation. Rebuild a capability whose bounds describe exactly
  -- the selected aggregate value.
  emitInstruction .readR 0 0 (registerOperand false false 0x06)
    "aggregate lvalue base"
  emitPointerBaseAsInteger
  emitInstruction .add 0 0 (operandR 2) "aggregate lvalue word offset"
  emitAddressWordFromInteger type.wordSize

def emitCopyAggregateAddressToLocal (type : CType) (destinationSlot : Nat) : GenM Unit := do
  -- Entry is an ADDR for the complete source aggregate in R0. A2 retains the
  -- source capability while frame stores use A1, so every word can be copied
  -- without an unbounded host-side temporary.
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "aggregate argument source := A2"
  for offset in [0:type.wordSize] do
    emitInteger (Int.ofNat offset) "aggregate argument word offset"
    emitInstruction .read 1 0 (operandMemoryRegister 0 2)
      "load aggregate argument word"
    emitStoreLocal (destinationSlot + offset) 1

def emitEnterUnchecked : GenM Unit := do
  emitConstantWord (boolean true) "enter unchecked C unsigned operation"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := true"

def emitLeaveUnchecked : GenM Unit := do
  emitConstantWord (boolean false) "leave unchecked C unsigned operation"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := false"

def emitEnterAtomic (savedInterruptSlot : Nat) : GenM Unit := do
  emitInstruction .readR 0 0 (registerOperand false false 0x1a)
    "save message-dispatch mask for seq_cst atomic operation"
  emitStoreLocal savedInterruptSlot 0
  emitConstantWord (boolean true) "enter seq_cst atomic critical section"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1a) "I := true"

def emitLeaveAtomic (savedInterruptSlot : Nat) : GenM Unit := do
  emitLoadLocal savedInterruptSlot 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x1a)
    "restore message-dispatch mask after seq_cst atomic operation"

def emitAtomicAggregateLoad (objectType : CType) (depth : Nat) : GenM Unit := do
  let valueType := objectType.toRValue
  unless objectType.isAtomicQualified && valueType.isAggregate do
    codegenError default "internal error: aggregate atomic load requires an atomic aggregate lvalue"
  let info ← currentFunction
  let snapshotSlot := info.scratchBase + depth
  -- Convert the selected lvalue into an exact capability before masking
  -- dispatch. A2 then remains the source base while A1 addresses the frame
  -- snapshot and saved I-mask word.
  emitLValueRegistersAsAddress valueType
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "atomic aggregate source := A2"
  emitEnterAtomic (snapshotSlot + valueType.wordSize)
  for offset in [0:valueType.wordSize] do
    emitInteger (Int.ofNat offset) "atomic aggregate source word offset"
    emitInstruction .read 1 0 (operandMemoryRegister 0 2)
      "load atomic aggregate snapshot word"
    emitStoreLocal (snapshotSlot + offset) 1
  emitLeaveAtomic (snapshotSlot + valueType.wordSize)
  emitAddressOfStorage (.local snapshotSlot valueType false)

def emitLogicalShiftR0 (amount : Int) (annotation : String) : GenM Unit := do
  if amount != 0 then
    if amount > 0 && amount <= 31 then
      emitInstruction .logicalShift 0 0 (operandImmediate amount) annotation
    else
      emitMove 1 0
      emitInteger amount s!"{annotation} count"
      emitInstruction .logicalShift 1 1 (operandR 0) annotation
      emitMove 0 1

def emitMaskLowBits (width : Nat) (annotation : String) : GenM Unit := do
  if width < 32 then
    let mask := (1 <<< width) - 1
    emitAluImmediate .and 0 0 (Int.ofNat mask) annotation

def emitExtractBitFieldValue (width bitOffset : Nat) (signed : Bool)
    (annotation : String) : GenM Unit := do
  if bitOffset != 0 then
    emitLogicalShiftR0 (-Int.ofNat bitOffset) s!"{annotation} align"
  emitMaskLowBits width s!"{annotation} truncate"
  if signed && width < 32 then
    let signBit := 1 <<< (width - 1)
    emitAluImmediate .xor 0 0 (Int.ofNat signBit) s!"{annotation} bias sign bit"
    emitAluImmediate .sub 0 0 (Int.ofNat signBit) s!"{annotation} sign extend"

def emitExtractBitField (member : Member) : GenM Unit := do
  match member.bitWidth with
  | some width =>
      if width == 0 then
        codegenError member.pos "an unnamed zero-width bit-field has no value"
      emitExtractBitFieldValue width member.bitOffset
        (member.type.toRValue.isSignedInteger && !member.type.toRValue.isBool)
        s!"extract bit-field {member.name}"
  | none => codegenError member.pos "internal error: member is not a bit-field"

def emitStoreBitField (member : Member) (scratch : Nat)
    (annotation : String) : GenM Unit := do
  let width ← match member.bitWidth with
    | some width => pure width
    | none => codegenError member.pos "internal error: member is not a bit-field"
  if width == 0 then
    codegenError member.pos "an unnamed zero-width bit-field is not assignable"
  let lowMask := if width == 32 then 0xffffffff else (1 <<< width) - 1
  let fieldMask := lowMask <<< member.bitOffset
  let clearMask := 0xffffffff - fieldMask
  emitStoreLocal scratch 1
  emitForceMemoryRegister 2 2 0 s!"{annotation} containing word"
  emitStoreLocal (scratch + 1) 0
  emitLoadLocal scratch 0
  if member.type.toRValue.isBool then
    emitNormalizeBoolValue member.type.toRValue
  emitMaskLowBits width s!"{annotation} stored value"
  emitStoreLocal (scratch + 2) 0
  if member.bitOffset != 0 then
    emitInstruction .readR 0 0 (registerOperand false false 0x1c)
      s!"{annotation} save unchecked mask"
    emitStoreLocal (scratch + 3) 0
    emitConstantWord (boolean true) s!"{annotation} enter unchecked placement"
    emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := true"
    emitLoadLocal (scratch + 2) 0
    emitLogicalShiftR0 (Int.ofNat member.bitOffset) s!"{annotation} place value"
    emitStoreLocal (scratch + 4) 0
    emitLoadLocal (scratch + 3) 0
    emitInstruction .writeR 0 0 (registerOperand false false 0x1c)
      s!"{annotation} restore unchecked mask"
  else
    emitLoadLocal (scratch + 2) 0
    emitStoreLocal (scratch + 4) 0
  emitLoadLocal (scratch + 1) 1
  emitInteger (Int.ofNat clearMask) s!"{annotation} clear mask"
  emitInstruction .and 0 0 (operandR 1) s!"{annotation} clear prior field"
  emitMove 1 0
  emitLoadLocal (scratch + 4) 0
  emitInstruction .or 0 0 (operandR 1) s!"{annotation} merge field"
  emitMove 1 0
  emitInstruction .write 0 1 (operandMemoryRegister 2 2) annotation
  emitLoadLocal (scratch + 2) 0
  emitExtractBitFieldValue width 0
    (member.type.toRValue.isSignedInteger && !member.type.toRValue.isBool)
    s!"{annotation} result"

def emitUncheckedIntegerBinary (opcode : Opcode) (scratch : Nat)
    (annotation : String) : GenM Unit := do
  -- Entry is R0=lhs and R1=rhs. Save both operands explicitly so callers do
  -- not have to pre-populate `scratch`. Unchecked MDP arithmetic implements
  -- C's modulo-2^32 unsigned operations while preserving the INT tag from lhs.
  emitMove 2 0
  emitStoreLocal (scratch + 1) 1
  emitStoreLocal scratch 2
  emitEnterUnchecked
  emitLoadLocal (scratch + 1) 1
  emitLoadLocal scratch 0
  emitInstruction opcode 0 0 (operandR 1) annotation
  emitStoreLocal (scratch + 2) 0
  emitLeaveUnchecked
  emitLoadLocal (scratch + 2) 0

def emitUncheckedIntegerUnary (opcode : Opcode) (scratch : Nat)
    (annotation : String) : GenM Unit := do
  emitStoreLocal scratch 0
  emitEnterUnchecked
  emitLoadLocal scratch 0
  emitInstruction opcode 0 0 (operandR 0) annotation
  emitStoreLocal (scratch + 1) 0
  emitLeaveUnchecked
  emitLoadLocal (scratch + 1) 0

def emitUnsignedComparison (opcode : Opcode) (scratch : Nat)
    (annotation : String) : GenM Unit := do
  -- Flipping bit 31 maps unsigned order to signed order.  This allows the
  -- published signed comparison instructions to implement all four unsigned
  -- relations without changing the architectural model.
  emitStoreLocal (scratch + 1) 1
  emitLoadLocal scratch 0
  emitInstruction .xor 0 0 operandConstSignBit "bias unsigned lhs"
  emitStoreLocal (scratch + 2) 0
  emitLoadLocal (scratch + 1) 0
  emitInstruction .xor 1 0 operandConstSignBit "bias unsigned rhs"
  emitLoadLocal (scratch + 2) 0
  emitInstruction opcode 0 0 (operandR 1) annotation
  emitRetagInt

def emitSignedDivision (op : BinaryOp) (scratch : Nat) : GenM Unit := do
  -- Entry is R0=dividend, R1=divisor. Eight compiler spill words hold the
  -- magnitudes, quotient, remainder, bit index, signs, and one temporary.
  emitStoreLocal (scratch + 1) 1
  emitLoadLocal scratch 0
  emitInstruction .less 0 0 (operandImmediate 0) "dividend is negative"
  emitRetagInt
  emitStoreLocal (scratch + 6) 0
  emitLoadLocal (scratch + 1) 0
  emitInstruction .less 0 0 (operandImmediate 0) "divisor is negative"
  emitRetagInt
  emitStoreLocal (scratch + 7) 0
  emitLoadLocal (scratch + 7) 1
  emitLoadLocal (scratch + 6) 0
  emitInstruction .xor 0 0 (operandR 1) "quotient sign"
  emitStoreLocal (scratch + 5) 0

  -- Magnitude arithmetic is intentionally unchecked: abs(INT_MIN) is the
  -- unsigned magnitude 0x80000000. The generated C operation remains checked
  -- before and after this bounded runtime sequence.
  emitConstantWord (boolean true) "enter unchecked divider runtime"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := true"

  let dividendPositive ← freshLabel "div.dividend.positive"
  emitLoadLocal (scratch + 6) 0
  emitConditionalBranch .branchZero dividendPositive
  emitLoadLocal scratch 0
  emitInstruction .negate 0 0 (operandR 0) "absolute dividend"
  emitStoreLocal scratch 0
  defineLabel dividendPositive

  let divisorPositive ← freshLabel "div.divisor.positive"
  emitLoadLocal (scratch + 7) 0
  emitConditionalBranch .branchZero divisorPositive
  emitLoadLocal (scratch + 1) 0
  emitInstruction .negate 0 0 (operandR 0) "absolute divisor"
  emitStoreLocal (scratch + 1) 0
  defineLabel divisorPositive

  emitInteger 0 "initial quotient"
  emitStoreLocal (scratch + 2) 0
  emitInteger 0 "initial remainder"
  emitStoreLocal (scratch + 3) 0
  emitInteger 31 "initial divide bit"
  emitStoreLocal (scratch + 4) 0

  let loopLabel ← freshLabel "div.loop"
  let loopEnd ← freshLabel "div.end"
  defineLabel loopLabel
  emitLoadLocal (scratch + 1) 0
  emitConditionalBranch .branchZero loopEnd
  emitLoadLocal (scratch + 4) 0
  emitInstruction .less 0 0 (operandImmediate 0) "divide bit exhausted"
  emitConditionalBranch .branchNotZero loopEnd

  -- remainder = (remainder << 1) | ((dividend >> bit) & 1)
  emitLoadLocal (scratch + 4) 0
  emitInstruction .negate 1 0 (operandR 0) "negative logical shift count"
  emitLoadLocal scratch 0
  emitInstruction .logicalShift 0 0 (operandR 1) "extract dividend bit"
  emitInstruction .and 0 0 (operandImmediate 1) "isolate dividend bit"
  emitStoreLocal (scratch + 7) 0
  emitLoadLocal (scratch + 3) 0
  emitInstruction .logicalShift 0 0 (operandImmediate 1) "shift remainder"
  emitStoreLocal (scratch + 3) 0
  emitLoadLocal (scratch + 7) 1
  emitLoadLocal (scratch + 3) 0
  emitInstruction .or 0 0 (operandR 1) "append dividend bit"
  emitStoreLocal (scratch + 3) 0

  -- Unsigned remainder >= divisor. Signed comparison is sufficient when the
  -- sign bits agree; otherwise a set sign bit denotes the larger unsigned word.
  let remainderNonnegative ← freshLabel "div.rem.nonnegative"
  let signedCompare ← freshLabel "div.unsigned.same.sign"
  let subtractLabel ← freshLabel "div.subtract"
  let noSubtract ← freshLabel "div.no.subtract"
  emitLoadLocal (scratch + 3) 0
  emitInstruction .less 0 0 (operandImmediate 0) "remainder sign bit"
  emitConditionalBranch .branchZero remainderNonnegative
  emitLoadLocal (scratch + 1) 0
  emitInstruction .less 0 0 (operandImmediate 0) "divisor sign bit"
  emitConditionalBranch .branchNotZero signedCompare
  emitBranch .branch 0 subtractLabel
  defineLabel remainderNonnegative
  emitLoadLocal (scratch + 1) 0
  emitInstruction .less 0 0 (operandImmediate 0) "divisor sign bit"
  emitConditionalBranch .branchNotZero noSubtract
  defineLabel signedCompare
  emitLoadLocal (scratch + 1) 1
  emitLoadLocal (scratch + 3) 0
  emitInstruction .greaterEqual 0 0 (operandR 1) "unsigned remainder >= divisor"
  emitConditionalBranch .branchZero noSubtract

  defineLabel subtractLabel
  emitLoadLocal (scratch + 1) 1
  emitLoadLocal (scratch + 3) 0
  emitInstruction .sub 0 0 (operandR 1) "subtract divisor"
  emitStoreLocal (scratch + 3) 0
  emitLoadLocal (scratch + 4) 1
  emitInteger 1 "quotient bit"
  emitInstruction .logicalShift 0 0 (operandR 1) "position quotient bit"
  emitStoreLocal (scratch + 7) 0
  emitLoadLocal (scratch + 7) 1
  emitLoadLocal (scratch + 2) 0
  emitInstruction .or 0 0 (operandR 1) "set quotient bit"
  emitStoreLocal (scratch + 2) 0

  defineLabel noSubtract
  emitLoadLocal (scratch + 4) 0
  emitInstruction .sub 0 0 (operandImmediate 1) "next divide bit"
  emitStoreLocal (scratch + 4) 0
  emitBranch .branch 0 loopLabel
  defineLabel loopEnd

  let signSlot := if op == .div then scratch + 5 else scratch + 6
  let valueSlot := if op == .div then scratch + 2 else scratch + 3
  let positiveResult ← freshLabel "div.result.positive"
  let resultReady ← freshLabel "div.result.ready"
  emitLoadLocal signSlot 0
  emitConditionalBranch .branchZero positiveResult
  emitLoadLocal valueSlot 0
  emitInstruction .negate 0 0 (operandR 0) "apply signed divide result"
  emitStoreLocal (scratch + 7) 0
  emitBranch .branch 0 resultReady
  defineLabel positiveResult
  emitLoadLocal valueSlot 0
  emitStoreLocal (scratch + 7) 0
  defineLabel resultReady
  emitConstantWord (boolean false) "leave unchecked divider runtime"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := false"
  emitLoadLocal (scratch + 7) 0

def emitUnsignedDivision (op : BinaryOp) (scratch : Nat) : GenM Unit := do
  -- Entry is R0=dividend and R1=divisor, with dividend already saved at
  -- `scratch`. Restoring division is performed on their raw 32-bit payloads;
  -- quotient and remainder therefore have exact C unsigned semantics,
  -- including values with bit 31 set.
  emitStoreLocal (scratch + 1) 1
  emitEnterUnchecked
  emitInteger 0 "initial unsigned quotient"
  emitStoreLocal (scratch + 2) 0
  emitInteger 0 "initial unsigned remainder"
  emitStoreLocal (scratch + 3) 0
  emitInteger 31 "initial unsigned divide bit"
  emitStoreLocal (scratch + 4) 0

  let loopLabel ← freshLabel "udiv.loop"
  let loopEnd ← freshLabel "udiv.end"
  defineLabel loopLabel
  emitLoadLocal (scratch + 1) 0
  emitConditionalBranch .branchZero loopEnd
  emitLoadLocal (scratch + 4) 0
  emitInstruction .less 0 0 (operandImmediate 0) "unsigned divide bit exhausted"
  emitConditionalBranch .branchNotZero loopEnd

  emitLoadLocal (scratch + 4) 0
  emitInstruction .negate 1 0 (operandR 0) "negative logical shift count"
  emitLoadLocal scratch 0
  emitInstruction .logicalShift 0 0 (operandR 1) "extract unsigned dividend bit"
  emitInstruction .and 0 0 (operandImmediate 1) "isolate unsigned dividend bit"
  emitStoreLocal (scratch + 7) 0
  emitLoadLocal (scratch + 3) 0
  emitInstruction .logicalShift 0 0 (operandImmediate 1) "shift unsigned remainder"
  emitStoreLocal (scratch + 3) 0
  emitLoadLocal (scratch + 7) 1
  emitLoadLocal (scratch + 3) 0
  emitInstruction .or 0 0 (operandR 1) "append unsigned dividend bit"
  emitStoreLocal (scratch + 3) 0

  let remainderNonnegative ← freshLabel "udiv.rem.nonnegative"
  let sameSign ← freshLabel "udiv.same.sign"
  let subtractLabel ← freshLabel "udiv.subtract"
  let noSubtract ← freshLabel "udiv.no.subtract"
  emitLoadLocal (scratch + 3) 0
  emitInstruction .less 0 0 (operandImmediate 0) "unsigned remainder sign bit"
  emitConditionalBranch .branchZero remainderNonnegative
  emitLoadLocal (scratch + 1) 0
  emitInstruction .less 0 0 (operandImmediate 0) "unsigned divisor sign bit"
  emitConditionalBranch .branchNotZero sameSign
  emitBranch .branch 0 subtractLabel
  defineLabel remainderNonnegative
  emitLoadLocal (scratch + 1) 0
  emitInstruction .less 0 0 (operandImmediate 0) "unsigned divisor sign bit"
  emitConditionalBranch .branchNotZero noSubtract
  defineLabel sameSign
  emitLoadLocal (scratch + 1) 1
  emitLoadLocal (scratch + 3) 0
  emitInstruction .greaterEqual 0 0 (operandR 1) "unsigned remainder >= divisor"
  emitConditionalBranch .branchZero noSubtract

  defineLabel subtractLabel
  emitLoadLocal (scratch + 1) 1
  emitLoadLocal (scratch + 3) 0
  emitInstruction .sub 0 0 (operandR 1) "subtract unsigned divisor"
  emitStoreLocal (scratch + 3) 0
  emitLoadLocal (scratch + 4) 1
  emitInteger 1 "unsigned quotient bit"
  emitInstruction .logicalShift 0 0 (operandR 1) "position unsigned quotient bit"
  emitStoreLocal (scratch + 7) 0
  emitLoadLocal (scratch + 7) 1
  emitLoadLocal (scratch + 2) 0
  emitInstruction .or 0 0 (operandR 1) "set unsigned quotient bit"
  emitStoreLocal (scratch + 2) 0

  defineLabel noSubtract
  emitLoadLocal (scratch + 4) 0
  emitInstruction .sub 0 0 (operandImmediate 1) "next unsigned divide bit"
  emitStoreLocal (scratch + 4) 0
  emitBranch .branch 0 loopLabel
  defineLabel loopEnd
  emitLeaveUnchecked
  emitLoadLocal (if op == .div then scratch + 2 else scratch + 3) 0

def positivePowerOfTwoConstant? (expression : Expr) : GenM (Option Nat) := do
  let candidate : Option Nat ← match expression with
    | .intLit value _ _ =>
        pure <| if value > 0 then some value.toNat else none
    | .call "computers" args none _ =>
        if args.isEmpty then pure (some (← get).options.nodeCount) else pure none
    | _ => pure none
  match candidate with
  | some value =>
      if value != 0 && (value &&& (value - 1)) == 0 then pure (some value)
      else pure none
  | none => pure none

def emitSignedPowerOfTwoRemainder (divisor scratch : Nat) : GenM Unit := do
  -- C signed remainder has the dividend's sign. For a positive power-of-two
  -- divisor, compute the magnitude with a mask and restore that sign. The
  -- negative path is briefly unchecked so -INT_MIN can be represented as the
  -- unsigned magnitude 0x80000000, exactly as in the general divider.
  let mask := divisor - 1
  let nonnegativeLabel ← freshLabel "mod.power2.nonnegative"
  let doneLabel ← freshLabel "mod.power2.done"
  emitStoreLocal scratch 0
  emitLoadLocal scratch 0
  emitInstruction .less 0 0 (operandImmediate 0) "power-of-two remainder dividend is negative"
  emitRetagInt
  emitConditionalBranch .branchZero nonnegativeLabel

  emitConstantWord (boolean true) "enter unchecked power-of-two remainder"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := true"
  emitLoadLocal scratch 0
  emitInstruction .negate 0 0 (operandR 0) "power-of-two remainder magnitude"
  emitMove 1 0
  emitInteger (Int.ofNat mask) "power-of-two remainder mask"
  emitInstruction .and 0 1 (operandR 0) "mask negative remainder magnitude"
  emitInstruction .negate 0 0 (operandR 0) "restore negative remainder sign"
  emitStoreLocal (scratch + 1) 0
  emitConstantWord (boolean false) "leave unchecked power-of-two remainder"
  emitInstruction .writeR 0 0 (registerOperand false false 0x1c) "U := false"
  emitLoadLocal (scratch + 1) 0
  -- Every branch displacement is materialized through R0. Preserve the
  -- negative result across the jump before converging with the nonnegative
  -- path; otherwise the displacement itself becomes the expression value.
  emitMove 2 0
  emitBranch .branch 0 doneLabel

  defineLabel nonnegativeLabel
  emitLoadLocal scratch 0
  emitMove 1 0
  emitInteger (Int.ofNat mask) "power-of-two remainder mask"
  emitInstruction .and 0 1 (operandR 0) "mask nonnegative remainder"
  emitMove 2 0
  defineLabel doneLabel
  emitMove 0 2

partial def exactPowerOfTwoShift? (value : Nat) : Option Nat :=
  if value == 0 then none
  else
    let rec loop (remaining shift : Nat) : Option Nat :=
      if remaining == 1 then some shift
      else if remaining % 2 != 0 then none
      else loop (remaining / 2) (shift + 1)
    loop value 0

def emitDivideByPositiveConstant (op : BinaryOp) (divisor scratch : Nat) : GenM Unit := do
  if divisor == 1 then
    if op == .mod then emitInteger 0 "remainder modulo one"
  else
    match exactPowerOfTwoShift? divisor with
    | some shift =>
        if op == .div then
          emitLogicalRightShift shift s!"divide nonnegative rank by {divisor}"
        else
          emitSignedPowerOfTwoRemainder divisor scratch
    | none =>
        emitStoreLocal scratch 0
        emitInteger (Int.ofNat divisor) s!"positive topology divisor {divisor}"
        emitMove 1 0
        emitLoadLocal scratch 0
        emitSignedDivision op scratch

def emitLogicalRankToNnr (scratch : Nat) : GenM Unit := do
  -- Entry and result are tagged INT values. The compiler's source language
  -- exposes dense logical ranks; the MDP router consumes packed X[4:0],
  -- Y[4:0], Z[5:0] coordinates in NNR and destination routing words.
  let options := (← get).options
  emitStoreLocal (scratch + 8) 0
  emitDivideByPositiveConstant .mod options.meshX scratch
  emitStoreLocal (scratch + 9) 0
  emitLoadLocal (scratch + 8) 0
  emitDivideByPositiveConstant .div options.meshX scratch
  emitStoreLocal (scratch + 8) 0
  emitDivideByPositiveConstant .mod options.meshY scratch
  emitStoreLocal (scratch + 10) 0
  emitLoadLocal (scratch + 8) 0
  emitDivideByPositiveConstant .div options.meshY scratch
  emitInstruction .logicalShift 0 0 (operandImmediate 10) "pack topology Z coordinate"
  emitStoreLocal (scratch + 8) 0
  emitLoadLocal (scratch + 10) 0
  emitInstruction .logicalShift 0 0 (operandImmediate 5) "pack topology Y coordinate"
  emitStoreLocal (scratch + 10) 0
  emitLoadLocal (scratch + 9) 1
  emitLoadLocal (scratch + 10) 0
  emitInstruction .or 0 0 (operandR 1) "combine topology X and Y coordinates"
  emitStoreLocal (scratch + 10) 0
  emitLoadLocal (scratch + 8) 1
  emitLoadLocal (scratch + 10) 0
  emitInstruction .or 0 0 (operandR 1) "construct packed MDP destination NNR"

def emitNnrToLogicalRank (scratch : Nat) : GenM Unit := do
  -- Inverse of emitLogicalRankToNnr for computer():
  -- rank = x + meshX * (y + meshY * z).
  let options := (← get).options
  emitStoreLocal scratch 0
  emitInstruction .and 0 0 (operandImmediate 31) "extract topology X coordinate"
  emitStoreLocal (scratch + 1) 0

  emitLoadLocal scratch 0
  emitLogicalRightShift 5 "extract topology Y coordinate"
  emitInstruction .and 0 0 (operandImmediate 31) "mask topology Y coordinate"
  emitStoreLocal (scratch + 2) 0
  emitInteger (Int.ofNat options.meshX) "topology X extent"
  emitMove 1 0
  emitLoadLocal (scratch + 2) 0
  emitInstruction .mul 0 0 (operandR 1) "scale topology Y coordinate"
  emitStoreLocal (scratch + 2) 0
  emitLoadLocal (scratch + 1) 1
  emitLoadLocal (scratch + 2) 0
  emitInstruction .add 0 0 (operandR 1) "accumulate topology X and Y"
  emitStoreLocal (scratch + 1) 0

  emitLoadLocal scratch 0
  emitLogicalRightShift 10 "extract topology Z coordinate"
  emitAluImmediate .and 0 0 63 "mask topology Z coordinate"
  emitStoreLocal (scratch + 2) 0
  emitInteger (Int.ofNat (options.meshX * options.meshY)) "topology XY plane size"
  emitMove 1 0
  emitLoadLocal (scratch + 2) 0
  emitInstruction .mul 0 0 (operandR 1) "scale topology Z coordinate"
  emitStoreLocal (scratch + 2) 0
  emitLoadLocal (scratch + 1) 1
  emitLoadLocal (scratch + 2) 0
  emitInstruction .add 0 0 (operandR 1) "construct dense logical node rank"

end JMachineC
