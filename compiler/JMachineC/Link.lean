module

public import JMachineC.Lower
public import JMachineC.Runtime

public section

namespace JMachineC
open MDP

private def regionOf (applicationRange : Nat × Nat) (index : Nat) : Nat :=
  if index < applicationRange.1 then 0
  else if index < applicationRange.2 then 1
  else 2

private def relaxShortBranchesOnce (state : GeneratorState) (applicationRange : Nat × Nat)
    (minIndex : Nat := 0) :
    GeneratorState × (Nat × Nat) × Bool := Id.run do
  let items := state.items
  let addressOf := linkedAddress applicationRange
  let mut newItems : Array CodeWord := Array.mkEmpty items.size
  let mut newIndexOf : Array Nat := Array.mkEmpty (items.size + 1)
  let mut changed := false
  let mut i := 0
  while i < items.size do
    newIndexOf := newIndexOf.push newItems.size
    let canCollapse :=
      if i >= minIndex && i + 1 < items.size then
        match items[i]!.pending, items[i + 1]!.pending with
        | .branchDisplacement target, .branchInstruction opcode condReg target2 =>
            if target == target2 then
              match lookupByName? state.labels target with
              | some targetIndex =>
                  if regionOf applicationRange i == regionOf applicationRange targetIndex then
                    let disp := Int.ofNat (addressOf targetIndex) - Int.ofNat (addressOf i + 1)
                    if disp >= -64 && disp <= 63 then
                      some (opcode, condReg, target)
                    else none
                  else none
              | none => none
            else none
        | _, _ => none
      else none
    match canCollapse with
    | some (opcode, condReg, target) =>
        newItems := newItems.push {
          pending := .inlineBranch opcode condReg target
          annotation := items[i + 1]!.annotation }
        newIndexOf := newIndexOf.push newItems.size
        changed := true
        i := i + 2
    | none =>
        newItems := newItems.push items[i]!
        i := i + 1
  newIndexOf := newIndexOf.push newItems.size
  if !changed then
    return (state, applicationRange, false)
  let remap (idx : Nat) : Nat := newIndexOf[idx]?.getD newItems.size
  let newLabels := state.labels.map fun entry => (entry.1, remap entry.2)
  let newRange := (remap applicationRange.1, remap applicationRange.2)
  return ({ state with items := newItems, labels := newLabels }, newRange, true)

def relaxShortBranches (state : GeneratorState) (applicationRange : Nat × Nat)
    (minIndex : Nat := 0) :
    GeneratorState × (Nat × Nat) := Id.run do
  let mut currentState := state
  let mut currentRange := applicationRange
  for _ in [0:4] do
    let (nextState, nextRange, changed) :=
      relaxShortBranchesOnce currentState currentRange minIndex
    currentState := nextState
    currentRange := nextRange
    if !changed then break
  return (currentState, currentRange)

def resolveWord (state : GeneratorState) (applicationRange : Nat × Nat)
    (index : Nat) (word : CodeWord) :
    Except CompileError ImageWord := do
  let addressOf := linkedAddress applicationRange
  let value ← match word.pending with
    | .literal value => pure value
    | .branchDisplacement target =>
        let targetIndex ← match lookupByName? state.labels target with
          | some found => pure found
          | none => throw {
              file := state.file
              pos := default
              message := s!"internal error: unresolved label '{target}'" }
        let displacement := Int.ofNat (addressOf targetIndex) -
          Int.ofNat (addressOf (index + 1) + 1)
        pure (integer displacement)
    | .branchInstruction opcode conditionRegister _ =>
        pure (instructionPair (instruction opcode 0 conditionRegister (operandR 0)))
    | .inlineBranch opcode conditionRegister target =>
        let targetIndex ← match lookupByName? state.labels target with
          | some found => pure found
          | none => throw {
              file := state.file
              pos := default
              message := s!"internal error: unresolved inline branch label '{target}'" }
        let displacement := Int.ofNat (addressOf targetIndex) -
          Int.ofNat (addressOf index + 1)
        if displacement < -64 || displacement > 63 then
          throw {
            file := state.file
            pos := default
            message := s!"inline branch to '{target}' is out of signed 7-bit range ({displacement})" }
        let encoded := intData displacement &&& 0x7f
        let op2 := (encoded >>> 5) &&& 0x3
        let op0 := 0x20 ||| (encoded &&& 0x1f)
        pure (instructionPair (instruction opcode op2 conditionRegister op0))
    | .messageHeader target length unchecked =>
        let targetIndex ← match lookupByName? state.labels target with
          | some found => pure found
          | none => throw {
              file := state.file
              pos := default
              message := s!"internal error: unresolved message handler '{target}'" }
        pure (message unchecked false (addressOf targetIndex) length)
  pure { address := addressOf index, value := value, annotation := word.annotation }

def buildListing (symbols : List (String × Nat)) (words : Array ImageWord) : String :=
  let symbolLines := symbols.reverse.map fun entry =>
    s!"{entry.1} = 0x{toHex 5 entry.2}\n"
  let wordLines := words.toList.map fun word =>
    s!"{toHex 5 word.address}  {toHex 9 word.value}  {word.annotation}\n"
  String.join (symbolLines ++ ["\n"] ++ wordLines)

private def functionInfoForTranslationUnit? (functions : Array FunctionInfo)
    (name : String) (translationUnit : Nat) : Option FunctionInfo :=
  match functions.toList.find? fun info =>
      info.function.name == name && info.function.linkage == .internal &&
        info.function.translationUnit == translationUnit with
  | some info => some info
  | none => functions.toList.find? fun info =>
      info.function.name == name && info.function.linkage == .external &&
        !info.inlineDefinition

private def globalInfoForTranslationUnit? (globals : Array GlobalInfo)
    (name : String) (translationUnit : Nat) : Option GlobalInfo :=
  match globals.toList.find? fun info =>
      info.global.name == name && info.global.linkage == .internal &&
        info.global.translationUnit == translationUnit with
  | some info => some info
  | none => globals.toList.find? fun info =>
      info.global.name == name && info.global.linkage == .external

private def zeroInitializerWord (type : CType) : Word :=
  if type.toRValue.isFunctionPointer then integer 0
  else match type.toRValue with
    | .pointer _ => address false true 0 0
    | _ => integer 0

private partial def typeMayContainObjectPointer (aggregates : Array Aggregate)
    (type : CType) : Bool :=
  match type.stripTopQualifiers with
  | .pointer pointee => !pointee.stripTopQualifiers.isFunction
  | .array element _ => typeMayContainObjectPointer aggregates element
  | .structType name _ =>
      match aggregates.find? fun a => a.kind == .structKind && a.name == name with
      | some agg => agg.members.any fun m => typeMayContainObjectPointer aggregates m.type
      | none => false
  | .unionType name _ =>
      match aggregates.find? fun a => a.kind == .unionKind && a.name == name with
      | some agg => agg.members.any fun m => typeMayContainObjectPointer aggregates m.type
      | none => false
  | _ => false

def resolveGlobalInitializers (state : GeneratorState) (info : GlobalInfo) :
    Except CompileError (Array Word) := do
  let wordSize := info.global.type.wordSize
  let err (pos : Pos) (message : String) : CompileError :=
    { file := effectiveErrorFile state.file pos, pos := pos, message := message }
  let ((resolution : InitializerResolution ConstantInitializer), _) ← (match info.global.initializer with
    | some initializer =>
        resolveInitializer (fun _ => pure none)
          (fun value _ => ConstantInitializer.integer value)
          (fun name pos => ConstantInitializer.objectDesignator name true pos)
          { type := info.global.type, offset := 0 } initializer
    | none => pure ({
        zeroRegions := #[{ type := info.global.type, offset := 0 }] } :
        InitializerResolution ConstantInitializer)).run state
  let mut actionsByOffset : Array (Array (ResolvedInitializerAction ConstantInitializer)) :=
    Array.replicate wordSize #[]
  for action in resolution.actions do
    if action.target.offset < wordSize then
      actionsByOffset := actionsByOffset.modify action.target.offset (·.push action)
  let mayHaveObjectPointers := typeMayContainObjectPointer state.aggregates info.global.type
  let mut result : Array Word := Array.mkEmpty wordSize
  for offset in [0:wordSize] do
    let wordActions := actionsByOffset[offset]!
    let mergeableIntegerActions := !wordActions.isEmpty && wordActions.all fun action =>
      action.target.type.wordSize == 1 && action.target.type.toRValue.isInteger &&
        match action.value with
        | .integer _ => true
        | _ => false
    if mergeableIntegerActions &&
        (wordActions.size > 1 || wordActions.any fun action =>
          action.target.bitWidth.isSome) then
      let mut data : Nat := 0
      for action in wordActions do
        let value := match action.value with
          | .integer value => value
          | _ => 0
        match action.target.bitWidth with
        | none =>
            let converted :=
              if action.target.type.toRValue.isBool then
                if value == 0 then 0 else 1
              else Int.emod value 0x100000000
            data := converted.toNat
        | some width =>
            let lowMask : Nat :=
              if width == 32 then 0xffffffff else (1 <<< width) - 1
            let fieldMask := lowMask <<< action.target.bitOffset
            let converted :=
              if action.target.type.toRValue.isBool then
                if value == 0 then 0 else 1
              else Int.emod value (Int.ofNat (1 <<< width))
            data := (data &&& (0xffffffff - fieldMask)) |||
              ((converted.toNat &&& lowMask) <<< action.target.bitOffset)
      result := result.push (integer (Int.ofNat data))
      continue
    let action? := wordActions.back?
    let word ← match action? with
      | none =>
          if !mayHaveObjectPointers then
            pure (integer 0)
          else
            let zeroRegions : Array InitializerSubobject := resolution.zeroRegions
            let findZeroType : GenM (Option CType) := do
              let mut found : Option CType := none
              for region in zeroRegions do
                if offset >= region.offset && offset < region.offset + region.type.wordSize then
                  match ← initializerObjectTypeAt? region.type (offset - region.offset) with
                  | some regionType => found := some regionType
                  | none => pure ()
              pure found
            let (zeroType?, _) ← findZeroType.run state
            pure (zeroInitializerWord (zeroType?.map CType.toRValue |>.getD .int))
      | some action =>
          let objectType := action.target.type.toRValue
          match action.value with
          | ConstantInitializer.integer value =>
              if objectType.isBool then pure (integer (if value == 0 then 0 else 1))
              else if objectType.isInteger then pure (integer value)
              else match objectType with
                | .pointer _ =>
                    if value == 0 then pure (zeroInitializerWord objectType)
                    else throw (err info.global.pos
                      "a pointer constant initializer must be null or a function designator")
                | _ => throw (err info.global.pos
                    "integer constant is incompatible with initialized object")
          | .functionDesignator name pos =>
              let functionInfo ← match functionInfoForTranslationUnit? state.functions name
                  info.global.translationUnit with
                | some found => pure found
                | none => throw (err pos s!"initializer refers to undefined function '{name}'")
              let (sourceType, _) ← (normalizeType (.pointer (functionType functionInfo))).run state
              if objectType.isBool then
                pure (integer 1)
              else match objectType.pointerPointee?, sourceType.pointerPointee? with
              | some targetPointee, some sourcePointee =>
                  unless targetPointee.isFunction &&
                      pointerValueCompatible targetPointee sourcePointee do
                    throw (err pos s!"function '{name}' has an incompatible initializer type")
                  pure (integer (Int.ofNat (functionInfo.id + 1)))
              | _, _ => throw (err pos
                  "a function designator requires a function-pointer object")
          | .objectDesignator name decay pos =>
              let sourceInfo ← match globalInfoForTranslationUnit? state.globals name
                  info.global.translationUnit with
                | some found => pure found
                | none => throw (err pos s!"initializer refers to undefined object '{name}'")
              let (sourceObjectType, _) ← (normalizeType sourceInfo.global.type).run state
              let sourcePointee ←
                if decay then
                  match sourceObjectType.stripTopQualifiers with
                  | .array element _ => pure element
                  | _ => throw (err pos s!"object '{name}' is not an array designator")
                else pure sourceObjectType
              if objectType.isBool then pure (integer 1)
              else match objectType.pointerPointee? with
              | some targetPointee =>
                  unless pointerValueCompatible targetPointee sourcePointee do
                    throw (err pos
                      s!"object '{name}' has an incompatible address initializer type")
                  pure (address false false (globalBase + sourceInfo.slot)
                    sourceInfo.global.type.wordSize)
              | none => throw (err pos
                  "an object address constant requires an object-pointer or _Bool initializer")
    result := result.push word
  pure result

def compileProgramWithOptions (program : Program) (file : String)
    (options : CompilerOptions) : Except CompileError Compilation := do
  if options.nodeCount == 0 || options.nodeCount > 65536 then
    throw { file := file, pos := default, message := "node count must be in 1..65536" }
  let options ← normalizeTopology file options
  let (functions, globals, main, hasRemoteCalls) ← validateProgram program file
  let initial : GeneratorState := {
    file, options, hasRemoteCalls, functions, globals, sourceGlobals := program.globals,
    aggregates := program.aggregates }
  let (rawAppRange, rawAppGenerated) ← (do
    emitBootstrap main
    let applicationStartIndex := (← get).items.size
    for info in functions do emitFunction info
    let applicationEndIndex := (← get).items.size
    for info in functions do
      if info.remotelyCallable && runtimeFrameSize + info.frameSize > processStackWords then
        codegenError info.function.pos
          s!"remotely callable function '{info.function.name}' requires {runtimeFrameSize + info.frameSize} stack words, exceeding the {processStackWords}-word MDC process stack"
    pure (applicationStartIndex, applicationEndIndex)).run initial
  let (relaxedAppState, applicationRange) := relaxShortBranches rawAppGenerated rawAppRange
  let applicationWords := applicationRange.2 - applicationRange.1
  let (_, withRuntime) ← (emitRuntimeHandlers applicationWords).run relaxedAppState
  let (generated, applicationRange) :=
    relaxShortBranches withRuntime applicationRange applicationRange.2
  let applicationWords := applicationRange.2 - applicationRange.1
  let residentWords := generated.items.size - applicationWords
  if codeBase + residentWords > 0x2000 then
    throw {
      file := file
      pos := default
      message := "compiler runtime exceeds the MDP's 0x1000-word protected code region" }
  if codeCacheBase + applicationWords > 1 <<< 20 then
    throw {
      file := file
      pos := default
      message := "compiled application code exceeds the MDP external code region" }
  let mut localWords := #[]
  for info in functions do
    let functionIndex ← match lookupByName? generated.labels info.linkName with
      | some found => pure found
      | none => throw {
          file := effectiveErrorFile file info.function.pos
          pos := info.function.pos
          message := "internal error: missing function label" }
    localWords := localWords.push {
      address := 0x80 + info.id
      value := instructionPointer false false
        (linkedAddress applicationRange functionIndex) false true
      annotation := s!"CALL vector for {info.function.name}" }
  let futureFaultIndex ← match lookupByName? generated.labels futureFaultHandlerLabel with
    | some found => pure found
    | none => throw {
        file := file
        pos := default
        message := "internal error: missing MDC FUT fault handler" }
  localWords := localWords.push {
    address := 0x4d
    value := instructionPointer false false
      (linkedAddress applicationRange futureFaultIndex) false true
    annotation := "priority-0 FUT fault vector" }
  let sendFaultIndex ← match lookupByName? generated.labels sendFaultHandlerLabel with
    | some found => pure found
    | none => throw {
        file := file
        pos := default
        message := "internal error: missing MDC SEND fault handler" }
  for (address, priority) in [(0x43, 0), (0x63, 1)] do
    localWords := localWords.push {
      address
      value := instructionPointer true false
        (linkedAddress applicationRange sendFaultIndex) false true
      annotation := s!"priority-{priority} SEND fault vector" }
  localWords := localWords.push {
    address := resultBase
    value := tagged .sym 0
    annotation := "main result mailbox" }
  for info in globals do
    let globalWords ← resolveGlobalInitializers generated info
    for offset in [0:globalWords.size] do
      localWords := localWords.push {
        address := globalBase + info.slot + offset
        value := globalWords[offset]!
        annotation := s!"global {info.global.name}[{offset}]" }
  for index in [0:generated.items.size] do
    localWords := localWords.push
      (← resolveWord generated applicationRange index generated.items[index]!)
  localWords := localWords.push {
    address := heapPointerAddress
    value := integer (Int.ofNat heapBase)
    annotation := "MDC node-local heap bump pointer" }
  localWords := localWords.push {
    address := processFreeHeadAddress
    value := integer 0
    annotation := "MDC process-block free-list head" }
  localWords := localWords.push {
    address := bulkFreeHeadAddress
    value := integer 0
    annotation := "MDC bulk-block free-list head" }
  localWords := localWords.push {
    address := codeRequestCountAddress
    value := integer 0
    annotation := "application-code transport request count" }
  localWords := localWords.push {
    address := codeInstallCountAddress
    value := integer 0
    annotation := "application-code installed-chunk count" }
  localWords := localWords.push {
    address := codeAckCountAddress
    value := integer 0
    annotation := "application-code acknowledged-chunk count" }
  localWords := localWords.push {
    address := futureFaultCountAddress
    value := integer 0
    annotation := "architectural FUT-fault count" }
  localWords := localWords.push {
    address := sendFaultCountAddress
    value := integer 0
    annotation := "architectural SEND-fault count" }
  localWords := localWords.push {
    address := mdcArgumentErrorAddress
    value := integer 0
    annotation := "MDC argument-envelope runtime error" }
  for (address, context) in
      [(sendRetryBackgroundBase, "background"),
       (sendRetryPriority0Base, "priority-0"),
       (sendRetryPriority1Base, "priority-1")] do
    localWords := localWords.push {
      address
      value := integer 0
      annotation := s!"inactive {context} SEND retry frame" }
  let mut words := #[]
  let mut nodeSpecificWords := Array.mkEmpty (options.nodeCount * 2)
  for node in [0:options.nodeCount] do
    if options.materializeWords then
      for word in localWords do words := words.push { word with node := node }
    let identityWord : ImageWord := {
      node := node
      address := nodeIdentityAddress
      value := integer (Int.ofNat (nnrForRank options node))
      annotation := "image-assigned packed X/Y/Z architectural NNR" }
    if options.materializeWords then words := words.push identityWord
    nodeSpecificWords := nodeSpecificWords.push identityWord
    let cacheReadyWord : ImageWord := {
      node := node
      address := codeCacheReadyAddress
      value := integer
        (if options.codePlacement == .replicated || node == 0 then 1 else 0)
      annotation :=
        if options.codePlacement == .replicated then "replicated application code is ready"
        else if node == 0 then "application code home is ready"
        else "application code cache starts empty" }
    if options.materializeWords then words := words.push cacheReadyWord
    nodeSpecificWords := nodeSpecificWords.push cacheReadyWord
  let symbols := generated.labels.map fun entry =>
    (entry.1, linkedAddress applicationRange entry.2)
  pure {
    words := words
    broadcastWords := localWords
    nodeSpecificWords := nodeSpecificWords
    symbols := symbols
    listing := buildListing symbols localWords
    resultAddress := resultBase
    applicationStart := codeCacheBase
    applicationEnd := codeCacheBase + applicationWords }

def compileProgram (program : Program) (file : String) : Except CompileError Compilation :=
  compileProgramWithOptions program file {}

private def aggregateLayoutEqual (lhs rhs : Aggregate) : Bool :=
  lhs.kind == rhs.kind && lhs.name == rhs.name && lhs.size == rhs.size &&
    lhs.containsFlexibleArray == rhs.containsFlexibleArray &&
    lhs.members.size == rhs.members.size &&
    (List.zip lhs.members.toList rhs.members.toList).all fun pair =>
      pair.1.name == pair.2.name && pair.1.type == pair.2.type &&
        pair.1.offset == pair.2.offset && pair.1.bitWidth == pair.2.bitWidth &&
        pair.1.bitOffset == pair.2.bitOffset

def mergePrograms (programs : Array Program) (file : String := "<link>") :
    Except CompileError Program := do
  let mut merged : Program := {}
  for translationUnit in [0:programs.size] do
    let sourceProgram := programs[translationUnit]!
    let program : Program := { sourceProgram with
      functions := sourceProgram.functions.map fun function =>
        { function with translationUnit := translationUnit }
      declarations := sourceProgram.declarations.map fun declaration =>
        { declaration with translationUnit := translationUnit }
      globals := sourceProgram.globals.map fun global =>
        { global with translationUnit := translationUnit } }
    for aggregate in program.aggregates do
      match merged.aggregates.toList.find? fun prior =>
          prior.kind == aggregate.kind && prior.name == aggregate.name with
      | some prior =>
          if prior.size == 0 then
            merged := { merged with aggregates := merged.aggregates.map fun item =>
              if item.kind == aggregate.kind && item.name == aggregate.name then aggregate
              else item }
          else if aggregate.size != 0 && !aggregateLayoutEqual prior aggregate then
            throw {
              file := effectiveErrorFile file aggregate.pos
              pos := aggregate.pos
              message := s!"conflicting cross-file definition of aggregate '{aggregate.name}'" }
      | none => merged := { merged with aggregates := merged.aggregates.push aggregate }
    merged := { merged with
      functions := merged.functions ++ program.functions
      declarations := merged.declarations ++ program.declarations
      globals := merged.globals ++ program.globals }
  pure merged

def compileCSourcesWithOptions (sources : Array (String × String))
    (options : CompilerOptions) : Except CompileError Compilation := do
  if sources.isEmpty then
    throw { file := "<link>", pos := default, message := "no C input files" }
  let mut programs := #[]
  for source in sources do
    programs := programs.push (← parseC source.1 source.2)
  compileProgramWithOptions (← mergePrograms programs) "<link>" options

def compileCWithOptions (source file : String) (options : CompilerOptions) :
    Except CompileError Compilation := do
  compileProgramWithOptions (← parseC source file) file options

def compileC (source file : String) : Except CompileError Compilation := do
  compileCWithOptions source file {}

def imageText (compilation : Compilation) : String :=
  let header := "# NODE  ADDRESS  36-BIT-WORD\n"
  header ++ String.join (compilation.words.toList.map fun word =>
    s!"{word.node}  {toHex 5 word.address}  {toHex 9 word.value}  # {word.annotation}\n")

def broadcastImageText (compilation : Compilation) : String :=
  let header := "# NODE (* = broadcast)  ADDRESS  36-BIT-WORD\n"
  let common := String.join (compilation.broadcastWords.toList.map fun word =>
    s!"*  {toHex 5 word.address}  {toHex 9 word.value}  # {word.annotation}\n")
  let specific := String.join (compilation.nodeSpecificWords.toList.map fun word =>
    s!"{word.node}  {toHex 5 word.address}  {toHex 9 word.value}  # {word.annotation}\n")
  header ++ common ++ specific

def distributedCodeImageText (compilation : Compilation) : String :=
  let header := "# NODE (* = broadcast)  ADDRESS  36-BIT-WORD\n"
  let isApplication (word : ImageWord) :=
    word.address >= compilation.applicationStart &&
      word.address < compilation.applicationEnd
  let common := String.join
    ((compilation.broadcastWords.filter fun word => !isApplication word).toList.map fun word =>
      s!"*  {toHex 5 word.address}  {toHex 9 word.value}  # {word.annotation}\n")
  let homeCode := String.join
    ((compilation.broadcastWords.filter isApplication).toList.map fun word =>
      s!"0  {toHex 5 word.address}  {toHex 9 word.value}  # code-home {word.annotation}\n")
  let specific := String.join (compilation.nodeSpecificWords.toList.map fun word =>
    s!"{word.node}  {toHex 5 word.address}  {toHex 9 word.value}  # {word.annotation}\n")
  header ++ common ++ homeCode ++ specific

end JMachineC
