module

public import JMachineC.MDP
public import JMachineC.Parser

public section

namespace JMachineC
open MDP

inductive CodePlacement where
  | replicated
  | distributedHome
deriving Repr, BEq, Inhabited

structure CompilerOptions where
  nodeCount : Nat := 1
  meshX : Nat := 0
  meshY : Nat := 0
  meshZ : Nat := 0
  codePlacement : CodePlacement := .replicated
  sourceMap : Bool := false
  materializeWords : Bool := true
deriving Repr, Inhabited

structure ImageWord where
  node : Nat := 0
  address : Nat
  value : Word
  annotation : String := ""
deriving Repr, Inhabited

structure Compilation where
  words : Array ImageWord
  broadcastWords : Array ImageWord := #[]
  nodeSpecificWords : Array ImageWord := #[]
  applicationStart : Nat := 0
  applicationEnd : Nat := 0
  symbols : List (String × Nat)
  listing : String
  resultAddress : Nat := 0x300
deriving Repr, Inhabited

def codeBase : Nat := 0x1000
def resultBase : Nat := 0x300
def globalBase : Nat := 0x800
def stackBase : Nat := 0x4000
def heapPointerAddress : Nat := 0x700
def nodeIdentityAddress : Nat := 0x701
def processFreeHeadAddress : Nat := 0x702
def bulkFreeHeadAddress : Nat := 0x703
def codeCacheReadyAddress : Nat := 0x704
def codeRequestCountAddress : Nat := 0x705
def codeInstallCountAddress : Nat := 0x706
def codeAckCountAddress : Nat := 0x707
def futureFaultCountAddress : Nat := 0x708
def sendFaultCountAddress : Nat := 0x709
def aggregateSetBaseAddress : Nat := 0x70a
def aggregateSetCountAddress : Nat := 0x70b
def aggregateSetIndexAddress : Nat := 0x70c
def mdcArgumentErrorAddress : Nat := 0x70d
def sendRetryBackgroundBase : Nat := 0x720
def sendRetryPriority0Base : Nat := 0x740
def sendRetryPriority1Base : Nat := 0x760
def heapBase : Nat := 0x10000
def queue0Base : Nat := 0x20000
def queue1Base : Nat := 0x21000
def queueMask : Nat := 0x3ff
def runtimeFrameSize : Nat := 64
def processStackWords : Nat := 512
def bulkBlockWords : Nat := 1024
def codeCacheBase : Nat := 0x30000
-- QHL exposes ten occupancy bits (max aligned capacity 1020 words), and the
-- architectural Queue-Full fault fires when occupancy reaches 1020.  Use 1012
-- payload words so each four-word-header chunk occupies 1016 words (< 1020).
def codeChunkWords : Nat := 1012
def spawnHandlerLabel : String := "__mdc_spawn"
def responseHandlerLabel : String := "__mdc_set"
def aggregateResponseHandlerLabel : String := "__mdc_set_aggregate"
def futureFaultHandlerLabel : String := "__mdc_future_fault"
def sendFaultHandlerLabel : String := "__mdc_send_fault"
def wakeHandlerLabel : String := "__mdc_wakeup"
def codeRequestHandlerLabel : String := "__mdc_code_request"
def codeInstallHandlerLabel : String := "__mdc_code_install"
def codeAckHandlerLabel : String := "__mdc_code_ack"
def mdcArgumentErrorHandlerLabel : String := "__mdc_argument_error"

def processMessageSlot : Nat := 7
def processResumeIpSlot : Nat := 32
def processR0Slot : Nat := 33
def processR1Slot : Nat := 34
def processR2Slot : Nat := 35
def processR3Slot : Nat := 36
def processA0Slot : Nat := 37
def processA2Slot : Nat := 38
def processA3Slot : Nat := 39
def processFutureAddressSlot : Nat := 40
def processNextWaiterSlot : Nat := 41
def processBulkCountSlot : Nat := 42
def processBulkListSlot : Nat := 43

structure ParameterLayout where
  slots : Array Nat := #[]
  words : Nat := 0

def parameterLayout (aggregates : Array Aggregate) (returnType : CType)
    (parameters : Array CType) : ParameterLayout := Id.run do
  let base := 1 + if returnType.toRValue.isAggregate then 1 else 0
  let mut cursor := base
  let mut slots := #[]
  for type in parameters do
    cursor := alignUp cursor (typeAlignmentFrom aggregates type)
    slots := slots.push cursor
    cursor := cursor + type.wordSize
  return { slots := slots, words := cursor - base }

def parameterSlotFromTypes (aggregates : Array Aggregate) (returnType : CType)
    (parameters : Array CType) (index : Nat) : Nat :=
  let layout := parameterLayout aggregates returnType parameters
  layout.slots[index]?.getD (1 + if returnType.toRValue.isAggregate then 1 else 0)

def parameterStorageWords (parameters : Array Parameter) : Nat :=
  parameters.foldl (fun total parameter => total + parameter.type.wordSize) 0

def parameterTypeStorageWords (parameters : Array CType) : Nat :=
  parameters.foldl (fun total type => total + type.wordSize) 0

def aggregateResultWords (returnType : CType) : Nat :=
  if returnType.toRValue.isAggregate then returnType.wordSize else 0

def localCallTemporaryWords (returnType : CType) (parameters : Array CType) : Nat :=
  parameterTypeStorageWords parameters + aggregateResultWords returnType

def isBulkPointerType : CType → Bool
  | type =>
      match type.toRValue.pointerPointee? with
      | some pointee => pointee.toRValue.isInt
      | none => false

def isBulkPairAt (parameters : Array Parameter) (index : Nat) : Bool :=
  index + 1 < parameters.size && parameters[index]!.type.toRValue.isInt &&
    isBulkPointerType parameters[index + 1]!.type

def remoteLogicalArgumentCount (parameters : Array Parameter) : Nat := Id.run do
  let mut count := 0
  let mut index := 0
  while index < parameters.size do
    count := count + 1
    index := index + if isBulkPairAt parameters index then 2 else 1
  return count

inductive AtomicBuiltin where
  | init
  | killDependency
  | threadFence
  | signalFence
  | isLockFree
  | store (explicit : Bool)
  | load (explicit : Bool)
  | exchange (explicit : Bool)
  | compareExchange (weak explicit : Bool)
  | fetch (op : BinaryOp) (explicit : Bool)
  | flagTestAndSet (explicit : Bool)
  | flagClear (explicit : Bool)
deriving Repr, BEq

def atomicBuiltin? : String → Option AtomicBuiltin
  | "atomic_init" => some .init
  | "kill_dependency" => some .killDependency
  | "atomic_thread_fence" => some .threadFence
  | "atomic_signal_fence" => some .signalFence
  | "atomic_is_lock_free" => some .isLockFree
  | "atomic_store" => some (.store false)
  | "atomic_store_explicit" => some (.store true)
  | "atomic_load" => some (.load false)
  | "atomic_load_explicit" => some (.load true)
  | "atomic_exchange" => some (.exchange false)
  | "atomic_exchange_explicit" => some (.exchange true)
  | "atomic_compare_exchange_strong" => some (.compareExchange false false)
  | "atomic_compare_exchange_strong_explicit" => some (.compareExchange false true)
  | "atomic_compare_exchange_weak" => some (.compareExchange true false)
  | "atomic_compare_exchange_weak_explicit" => some (.compareExchange true true)
  | "atomic_fetch_add" => some (.fetch .add false)
  | "atomic_fetch_add_explicit" => some (.fetch .add true)
  | "atomic_fetch_sub" => some (.fetch .sub false)
  | "atomic_fetch_sub_explicit" => some (.fetch .sub true)
  | "atomic_fetch_or" => some (.fetch .bitOr false)
  | "atomic_fetch_or_explicit" => some (.fetch .bitOr true)
  | "atomic_fetch_xor" => some (.fetch .bitXor false)
  | "atomic_fetch_xor_explicit" => some (.fetch .bitXor true)
  | "atomic_fetch_and" => some (.fetch .bitAnd false)
  | "atomic_fetch_and_explicit" => some (.fetch .bitAnd true)
  | "atomic_flag_test_and_set" => some (.flagTestAndSet false)
  | "atomic_flag_test_and_set_explicit" => some (.flagTestAndSet true)
  | "atomic_flag_clear" => some (.flagClear false)
  | "atomic_flag_clear_explicit" => some (.flagClear true)
  | _ => none

structure FunctionInfo where
  function : Function
  linkName : String
  inlineDefinition : Bool := false
  effectiveNoreturn : Bool := false
  remotelyCallable : Bool := false
  id : Nat
  parameterSlots : Array Nat
  parameterStorageWords : Nat
  localCount : Nat
  spillCount : Nat
  frameSize : Nat
deriving Repr, Inhabited

def FunctionInfo.hasAggregateResult (info : FunctionInfo) : Bool :=
  info.function.returnType.toRValue.isAggregate

def FunctionInfo.parameterBase (info : FunctionInfo) : Nat :=
  1 + if info.hasAggregateResult then 1 else 0

def FunctionInfo.parameterWords (info : FunctionInfo) : Nat :=
  info.parameterStorageWords

def FunctionInfo.parameterSlot (info : FunctionInfo) (index : Nat) : Nat :=
  info.parameterSlots[index]?.getD info.parameterBase

def FunctionInfo.localBase (info : FunctionInfo) : Nat :=
  info.parameterBase + info.parameterWords

def FunctionInfo.scratchBase (info : FunctionInfo) : Nat :=
  info.localBase + info.localCount

structure GlobalInfo where
  global : Global
  slot : Nat
deriving Repr, Inhabited

inductive PendingWord where
  | literal (value : Word)
  | branchDisplacement (target : String)
  | branchInstruction (opcode : Opcode) (conditionRegister : Nat) (target : String)
  | inlineBranch (opcode : Opcode) (conditionRegister : Nat) (target : String)
  | messageHeader (target : String) (length : Nat) (unchecked : Bool := false)
deriving Repr, Inhabited

structure CodeWord where
  pending : PendingWord
  annotation : String
deriving Repr, Inhabited

inductive Storage where
  | local (slot : Nat) (type : CType) (isRegister : Bool := false)
  | global (slot : Nat) (type : CType)
  | externObject (name : String) (type : CType) (pos : Pos)
  | function (name : String) (type : CType)
deriving Repr, Inhabited

def Storage.type : Storage → CType
  | .local _ type _ | .global _ type | .externObject _ type _ | .function _ type => type

structure GeneratorState where
  file : String
  options : CompilerOptions
  hasRemoteCalls : Bool := false
  items : Array CodeWord := #[]
  labels : List (String × Nat) := []
  nextLabel : Nat := 0
  functions : Array FunctionInfo
  globals : Array GlobalInfo
  sourceGlobals : Array Global
  aggregates : Array Aggregate
  currentFunction : Option FunctionInfo := none
  scopes : List (List (String × Storage)) := [[]]
  nextLocal : Nat := 1
  breakTarget : Option String := none
  continueTarget : Option String := none
  switchCaseLabels : List (Pos × String) := []
  futureTarget : Option Expr := none
  sourcePos : Option Pos := none
deriving Inhabited

abbrev GenM := StateT GeneratorState (Except CompileError)

def lookupByName? (entries : List (String × α)) (name : String) : Option α :=
  entries.findSome? fun entry => if entry.1 == name then some entry.2 else none

def sameLinkedIdentity (lhsName : String) (lhsLinkage : Linkage)
    (lhsUnit : Nat) (rhsName : String) (rhsLinkage : Linkage)
    (rhsUnit : Nat) : Bool :=
  lhsName == rhsName && lhsLinkage == rhsLinkage &&
    (lhsLinkage == .external || lhsUnit == rhsUnit)

def functionDeclarationIdentity (lhs rhs : FunctionDeclaration) : Bool :=
  sameLinkedIdentity lhs.name lhs.linkage lhs.translationUnit
    rhs.name rhs.linkage rhs.translationUnit

def declarationFunctionIdentity (declaration : FunctionDeclaration)
    (function : Function) : Bool :=
  sameLinkedIdentity declaration.name declaration.linkage declaration.translationUnit
    function.name function.linkage function.translationUnit

def functionIdentity (lhs rhs : Function) : Bool :=
  sameLinkedIdentity lhs.name lhs.linkage lhs.translationUnit
    rhs.name rhs.linkage rhs.translationUnit

def globalIdentity (lhs rhs : Global) : Bool :=
  sameLinkedIdentity lhs.name lhs.linkage lhs.translationUnit
    rhs.name rhs.linkage rhs.translationUnit

def linkedAddress (applicationRange : Nat × Nat) (index : Nat) : Nat :=
  if index < applicationRange.1 then codeBase + index
  else if index < applicationRange.2 then codeCacheBase + index - applicationRange.1
  else codeBase + index - (applicationRange.2 - applicationRange.1)

def normalizeTopology (file : String) (options : CompilerOptions) :
    Except CompileError CompilerOptions := do
  let meshSpecified := options.meshX != 0 || options.meshY != 0 || options.meshZ != 0
  if !meshSpecified then
    if options.nodeCount > 32 then
      throw {
        file := file
        pos := default
        message := "node counts above 32 require an explicit --mesh XxYxZ topology" }
    pure { options with meshX := options.nodeCount, meshY := 1, meshZ := 1 }
  else
    if options.meshX == 0 || options.meshY == 0 || options.meshZ == 0 then
      throw {
        file := file
        pos := default
        message := "mesh dimensions must all be nonzero" }
    if options.meshX > 32 || options.meshY > 32 || options.meshZ > 64 then
      throw {
        file := file
        pos := default
        message := "mesh dimensions exceed the MDP NNR limits X<=32, Y<=32, Z<=64" }
    if options.meshX * options.meshY * options.meshZ != options.nodeCount then
      throw {
        file := file
        pos := default
        message := s!"mesh {options.meshX}x{options.meshY}x{options.meshZ} does not contain {options.nodeCount} nodes" }
    pure options

def nnrForRank (options : CompilerOptions) (rank : Nat) : Nat :=
  let x := rank % options.meshX
  let planeRank := rank / options.meshX
  let y := planeRank % options.meshY
  let z := planeRank / options.meshY
  x ||| (y <<< 5) ||| (z <<< 10)

end JMachineC
