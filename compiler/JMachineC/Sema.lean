module

public import JMachineC.ABI

public section

namespace JMachineC
open MDP

def codegenError (pos : Pos) (message : String) : GenM α := do
  let state ← get
  throw { file := effectiveErrorFile state.file pos, pos := pos, message := message }

def functionInfo? (name : String) : GenM (Option FunctionInfo) := do
  let state ← get
  let unit := state.currentFunction.map (fun info => info.function.translationUnit)
  match unit with
  | some translationUnit =>
      match state.functions.toList.find? fun info =>
          info.function.name == name && info.function.linkage == .internal &&
            info.function.translationUnit == translationUnit with
      | some info =>
          if state.currentFunction.any FunctionInfo.inlineDefinition then
            codegenError state.currentFunction.get!.function.pos
              s!"external inline definition may not reference internal-linkage function '{name}'"
          pure (some info)
      | none => pure <| state.functions.toList.find? fun info =>
          info.function.name == name && info.function.linkage == .external &&
            !info.inlineDefinition
  | none => pure <| state.functions.toList.find? fun info =>
      info.function.name == name && info.function.linkage == .external &&
        !info.inlineDefinition

def globalInfo? (name : String) : GenM (Option GlobalInfo) := do
  let state ← get
  let unit := state.currentFunction.map (fun info => info.function.translationUnit)
  match unit with
  | some translationUnit =>
      match state.globals.toList.find? fun info =>
          info.global.name == name && info.global.linkage == .internal &&
            info.global.translationUnit == translationUnit with
      | some info => pure (some info)
      | none => pure <| state.globals.toList.find? fun info =>
          info.global.name == name && info.global.linkage == .external
  | none => pure <| state.globals.toList.find? fun info =>
      info.global.name == name && info.global.linkage == .external

def sourceGlobal? (name : String) : GenM (Option Global) := do
  let state ← get
  let unit := state.currentFunction.map (fun info => info.function.translationUnit)
  match unit with
  | some translationUnit =>
      match state.sourceGlobals.toList.find? fun global =>
          global.name == name && global.linkage == .internal &&
            global.translationUnit == translationUnit with
      | some global => pure (some global)
      | none => pure <| state.sourceGlobals.toList.find? fun global =>
          global.name == name && global.linkage == .external
  | none => pure <| state.sourceGlobals.toList.find? fun global =>
      global.name == name && global.linkage == .external

def aggregateInfo? (kind : AggregateKind) (name : String) : GenM (Option Aggregate) := do
  pure <| (← get).aggregates.toList.find? fun info =>
    info.kind == kind && info.name == name

partial def normalizeType (type : CType) : GenM CType := do
  match type with
  | .pointer pointee => pure (.pointer (← normalizeType pointee))
  | .array element length => pure (.array (← normalizeType element) length)
  | .function returnType parameters =>
      pure (.function (← normalizeType returnType)
        (← parameters.mapM normalizeType))
  | .qualified base qualifiers =>
      pure ((← normalizeType base).withQualifiers qualifiers)
  | .structType name _ =>
      pure (.structType name
        ((← aggregateInfo? .structKind name).map (fun info => info.size) |>.getD 0))
  | .unionType name _ =>
      pure (.unionType name
        ((← aggregateInfo? .unionKind name).map (fun info => info.size) |>.getD 0))
  | other => pure other

def typeAlignment (type : CType) : GenM Nat := do
  pure (typeAlignmentFrom (← get).aggregates type)

def memberInfo (aggregateType : CType) (name : String) (pos : Pos) : GenM Member := do
  let aggregate ← match aggregateType.stripTopQualifiers with
    | .structType tag _ => aggregateInfo? .structKind tag
    | .unionType tag _ => aggregateInfo? .unionKind tag
    | _ => pure none
  let aggregate ← match aggregate with
    | some info => pure info
    | none => codegenError pos "member access requires a complete struct or union type"
  match aggregate.members.toList.find? fun member => member.name == name with
  | some member => pure { member with type := ← normalizeType member.type }
  | none =>
      let kindName := match aggregate.kind with | .structKind => "struct" | .unionKind => "union"
      codegenError pos s!"{kindName} '{aggregate.name}' has no member '{name}'"

partial def requireRemoteAggregateWords (type : CType) (pos : Pos) : GenM Unit := do
  match type.stripTopQualifiers with
  | .int | .boolType | .plainChar | .integer .. | .enumType _ => pure ()
  | .array element _ => requireRemoteAggregateWords element pos
  | .structType name _ =>
      let aggregate ← match ← aggregateInfo? .structKind name with
        | some info => pure info
        | none => codegenError pos "remote aggregate has an incomplete member layout"
      for member in aggregate.members do
        requireRemoteAggregateWords member.type member.pos
  | .unionType name _ =>
      let aggregate ← match ← aggregateInfo? .unionKind name with
        | some info => pure info
        | none => codegenError pos "remote aggregate has an incomplete member layout"
      for member in aggregate.members do
        requireRemoteAggregateWords member.type member.pos
  | .pointer _ =>
      codegenError pos
        "remote aggregate contains a pointer; use an explicit length/pointer bulk parameter"
  | .void | .function .. =>
      codegenError pos "remote aggregate contains a non-object member"
  | .qualified base _ => requireRemoteAggregateWords base pos

partial def initializerObjectTypeAt? (type : CType) (offset : Nat) : GenM (Option CType) := do
  match type.stripTopQualifiers with
  | .array element length =>
      let width := element.wordSize
      if width == 0 || offset >= width * length then pure none
      else initializerObjectTypeAt? element (offset % width)
  | .structType name _ =>
      match ← aggregateInfo? .structKind name with
      | none => pure none
      | some aggregate =>
          match aggregate.members.toList.find? fun member =>
              offset >= member.offset && offset < member.offset + member.type.wordSize with
          | none => pure none
          | some member =>
              let qualifiers := type.topQualifiers
              let propagated : TypeQualifiers := {
                isConst := qualifiers.isConst, isVolatile := qualifiers.isVolatile }
              initializerObjectTypeAt? (member.type.withQualifiers propagated)
                (offset - member.offset)
  | .unionType name _ =>
      match ← aggregateInfo? .unionKind name with
      | some aggregate =>
          match aggregate.members[0]? with
          | some member => initializerObjectTypeAt? member.type offset
          | none => pure none
      | none => pure none
  | _ => pure (if offset == 0 then some type else none)

def currentFunction : GenM FunctionInfo := do
  match (← get).currentFunction with
  | some info => pure info
  | none => codegenError default "internal error: no current function"

def lookupStorage? (name : String) : GenM (Option Storage) := do
  let state ← get
  for scope in state.scopes do
    match lookupByName? scope name with
    | some storage => return some storage
    | none => pure ()
  match ← globalInfo? name with
  | some info =>
      if info.global.linkage == .internal && !info.global.isStringLiteral &&
          state.currentFunction.any FunctionInfo.inlineDefinition then
        codegenError state.currentFunction.get!.function.pos
          s!"external inline definition may not reference internal-linkage object '{name}'"
      pure (some (.global info.slot info.global.type))
  | none =>
      match ← sourceGlobal? name with
      | some global =>
          if global.linkage == .internal && !global.isStringLiteral &&
              state.currentFunction.any FunctionInfo.inlineDefinition then
            codegenError state.currentFunction.get!.function.pos
              s!"external inline definition may not reference internal-linkage object '{name}'"
          pure (some (.externObject name global.type global.pos))
      | none => pure none

def lookupStorage (name : String) (pos : Pos) : GenM Storage := do
  match ← lookupStorage? name with
  | some storage => pure storage
  | none => codegenError pos s!"use of undeclared identifier '{name}'"

def pushScope : GenM Unit :=
  modify fun state => { state with scopes := [] :: state.scopes }

def popScope : GenM Unit :=
  modify fun state => { state with scopes := state.scopes.drop 1 }

def declareLocal (type : CType) (name : String) (pos : Pos)
    (isRegister : Bool := false) (alignment : Nat := 1) : GenM Nat := do
  let state ← get
  let scope := state.scopes.head?.getD []
  if (lookupByName? scope name).isSome then
    codegenError pos s!"redeclaration of local variable '{name}'"
  let slot := alignUp state.nextLocal (max alignment (← typeAlignment type))
  let scopes := ((name, .local slot type isRegister) :: scope) :: state.scopes.drop 1
  modify fun current => {
    current with nextLocal := slot + type.wordSize, scopes := scopes }
  pure slot

def allocateAnonymousLocal (type : CType) : GenM Nat := do
  let slot := alignUp (← get).nextLocal (← typeAlignment type)
  modify fun current => { current with nextLocal := slot + type.wordSize }
  pure slot

def declareStaticLocal (type : CType) (name backingName : String)
    (pos : Pos) : GenM Unit := do
  let state ← get
  let scope := state.scopes.head?.getD []
  if (lookupByName? scope name).isSome then
    codegenError pos s!"redeclaration of local variable '{name}'"
  let info ← match ← globalInfo? backingName with
    | some found => pure found
    | none => codegenError pos s!"internal error: missing static storage for '{name}'"
  if info.global.type != type then
    codegenError pos s!"internal error: static storage type mismatch for '{name}'"
  let scopes := ((name, Storage.global info.slot type) :: scope) :: state.scopes.drop 1
  modify fun current => { current with scopes := scopes }

def declareExternObject (type : CType) (name : String) (pos : Pos) : GenM Unit := do
  let state ← get
  let scope := state.scopes.head?.getD []
  let storage ← match ← globalInfo? name with
    | some found => pure (Storage.global found.slot found.global.type)
    | none =>
        match ← sourceGlobal? name with
        | some declaration => pure (Storage.externObject name declaration.type pos)
        | none => codegenError pos s!"internal error: missing extern declaration for '{name}'"
  if storage.type != type then
    codegenError pos s!"extern declaration of '{name}' has a conflicting type"
  match lookupByName? scope name with
  | some prior =>
      if prior.type != type then
        codegenError pos s!"conflicting block-scope declaration of '{name}'"
  | none =>
      let scopes := ((name, storage) :: scope) :: state.scopes.drop 1
      modify fun current => { current with scopes := scopes }

def declareBlockFunction (type : CType) (name : String) (pos : Pos) : GenM Unit := do
  let state ← get
  let scope := state.scopes.head?.getD []
  match lookupByName? scope name with
  | some prior =>
      if prior.type != type then
        codegenError pos s!"conflicting block-scope declaration of '{name}'"
  | none =>
      let scopes := ((name, Storage.function name type) :: scope) :: state.scopes.drop 1
      modify fun current => { current with scopes := scopes }

def compatiblePointedTypes (lhs rhs : CType) : Bool :=
  lhs.stripTopQualifiers == rhs.stripTopQualifiers

def qualifiersInclude (target source : TypeQualifiers) : Bool :=
  (!source.isConst || target.isConst) &&
  (!source.isVolatile || target.isVolatile) &&
  (!source.isRestrict || target.isRestrict) &&
  (!source.isAtomic || target.isAtomic)

def pointerValueCompatible (targetPointee sourcePointee : CType) : Bool :=
  let targetBase := targetPointee.stripTopQualifiers
  let sourceBase := sourcePointee.stripTopQualifiers
  let functionInvolved := targetBase.isFunction || sourceBase.isFunction
  let baseCompatible :=
    if functionInvolved then targetBase == sourceBase
    else targetBase == sourceBase || targetBase.isVoid || sourceBase.isVoid
  baseCompatible && qualifiersInclude targetPointee.topQualifiers sourcePointee.topQualifiers

def isNullPointerConstant : Expr → Bool
  | .intLit value _ _ => value == 0
  | .cast type value _ =>
      let rvalue := type.toRValue
      (rvalue.isInteger || rvalue.pointerPointee?.any (fun p => p.stripTopQualifiers.isVoid)) &&
        isNullPointerConstant value
  | _ => false

def valueCompatible (targetType sourceType : CType) (source : Expr) : Bool :=
  let target := targetType.toRValue
  let sourceType := sourceType.toRValue
  if target.isBool && (sourceType.isInteger || sourceType.isPointer) then true
  else if target.isInteger && sourceType.isInteger then true
  else if target.isPointer && isNullPointerConstant source then true
  else
    match target.pointerPointee?, sourceType.pointerPointee? with
    | some targetPointee, some sourcePointee =>
        pointerValueCompatible targetPointee sourcePointee
    | some _, none => sourceType.isInteger && isNullPointerConstant source
    | none, none => target.stripTopQualifiers == sourceType.stripTopQualifiers
    | none, some _ => false

def conditionalPointerType? (lhs rhs : CType) : Option CType := do
  let lhsPointee ← lhs.toRValue.pointerPointee?
  let rhsPointee ← rhs.toRValue.pointerPointee?
  let lhsBase := lhsPointee.stripTopQualifiers
  let rhsBase := rhsPointee.stripTopQualifiers
  let functionInvolved := lhsBase.isFunction || rhsBase.isFunction
  if functionInvolved then
    if lhsBase != rhsBase then none
  else if lhsBase != rhsBase && !lhsBase.isVoid && !rhsBase.isVoid then none
  let qualifiers := lhsPointee.topQualifiers.merge rhsPointee.topQualifiers
  let resultBase :=
    if functionInvolved || (!lhsBase.isVoid && rhsBase.isVoid) then rhsBase
    else lhsBase
  pure (.pointer (resultBase.withQualifiers qualifiers))

def functionType (info : FunctionInfo) : CType :=
  .function info.function.returnType (info.function.parameters.map fun parameter => parameter.type)

def selectGenericAssociation (controlType : CType)
    (associations : Array (Option CType × Expr)) (pos : Pos) : GenM Expr := do
  let controlType := (← normalizeType controlType).toRValue.stripTopQualifiers
  let mut declaredTypes : Array CType := #[]
  let mut selected? : Option Expr := none
  let mut default? : Option Expr := none
  for association in associations do
    match association.1 with
    | none =>
        if default?.isSome then
          codegenError pos "a generic association list may contain only one default"
        default? := some association.2
    | some declaredType =>
        let declaredType := (← normalizeType declaredType).stripTopQualifiers
        unless declaredType.isObjectType do
          codegenError pos "a generic association type must be a complete object type"
        if declaredTypes.any fun prior => prior == declaredType then
          codegenError pos
            "a generic association list may not contain compatible duplicate types"
        declaredTypes := declaredTypes.push declaredType
        if declaredType == controlType then
          if selected?.isSome then
            codegenError pos "the controlling expression matches multiple generic associations"
          selected? := some association.2
  match selected?.orElse (fun _ => default?) with
  | some selected => return selected
  | none =>
      codegenError pos "the controlling expression type is not compatible with any generic association"

mutual
  partial def resolveSubscriptOperands (base index : Expr) (pos : Pos) :
      GenM (Expr × Expr × CType) := do
    let baseType ← inferExprType base
    let indexType ← inferExprType index
    match baseType.pointerPointee?, indexType.pointerPointee? with
    | some element, none =>
        unless indexType.isInteger do
          codegenError index.pos "array subscript is not an integer"
        pure (base, index, ← normalizeType element)
    | none, some element =>
        unless baseType.isInteger do
          codegenError base.pos "array subscript is not an integer"
        pure (index, base, ← normalizeType element)
    | _, _ => codegenError pos "subscripted value is not a pointer or array"

  partial def inferExprType (expression : Expr) : GenM CType := do
    match expression with
    | .intLit _ type _ => pure type
    | .compoundLiteral type _ _ _ => pure (← normalizeType type).toRValue
    | .sizeofExpr .. | .sizeofType .. | .alignofType .. =>
        pure (CType.cInteger .longRank false)
    | .variable name pos =>
        match ← lookupStorage? name with
        | some storage => pure (← normalizeType storage.type).toRValue
        | none =>
            match ← functionInfo? name with
            | some info => pure (.pointer (← normalizeType (functionType info)))
            | none => codegenError pos s!"use of undeclared identifier '{name}'"
    | .call name args destination pos =>
        match atomicBuiltin? name with
        | some builtin =>
            if destination.isSome then
              codegenError pos s!"atomic generic function '{name}' cannot be remotely invoked"
            let expectCount (count : Nat) : GenM Unit := do
              unless args.size == count do
                codegenError pos s!"'{name}' expects {count} arguments, got {args.size}"
            let atomicObjectType (index : Nat) : GenM CType := do
              let pointerType ← inferExprType args[index]!
              let pointee ← match pointerType.pointerPointee? with
                | some type => normalizeType type
                | none =>
                    codegenError args[index]!.pos
                      s!"argument {index + 1} of '{name}' must point to an atomic object"
              unless pointee.isAtomicQualified && pointee.isObjectType do
                codegenError args[index]!.pos
                  s!"argument {index + 1} of '{name}' must point to an atomic object"
              pure pointee
            let requireMutableAtomicObject (type : CType) (index : Nat) : GenM Unit := do
              if type.isConstQualified then
                codegenError args[index]!.pos
                  s!"argument {index + 1} of '{name}' points to a const-qualified atomic object"
            let checkAtomicValueCompatible (targetType : CType) (source : Expr) : GenM Unit := do
              let sourceType ← inferExprType source
              unless valueCompatible targetType sourceType source do
                codegenError source.pos s!"incompatible value type in '{name}'"
            let checkOrder (index : Nat) : GenM Unit := do
              unless (← inferExprType args[index]!).isInteger do
                codegenError args[index]!.pos "memory order must have integer or memory_order type"
            match builtin with
            | .killDependency =>
                expectCount 1
                inferExprType args[0]!
            | .threadFence | .signalFence =>
                expectCount 1
                checkOrder 0
                pure .void
            | .isLockFree =>
                expectCount 1
                discard <| atomicObjectType 0
                pure .boolType
            | .init =>
                expectCount 2
                let objectType ← atomicObjectType 0
                requireMutableAtomicObject objectType 0
                checkAtomicValueCompatible objectType args[1]!
                pure .void
            | .store explicit =>
                expectCount (if explicit then 3 else 2)
                let objectType ← atomicObjectType 0
                requireMutableAtomicObject objectType 0
                checkAtomicValueCompatible objectType args[1]!
                if explicit then checkOrder 2
                pure .void
            | .load explicit =>
                expectCount (if explicit then 2 else 1)
                let objectType ← atomicObjectType 0
                if explicit then checkOrder 1
                pure objectType.toRValue
            | .exchange explicit =>
                expectCount (if explicit then 3 else 2)
                let objectType ← atomicObjectType 0
                requireMutableAtomicObject objectType 0
                checkAtomicValueCompatible objectType args[1]!
                if explicit then checkOrder 2
                pure objectType.toRValue
            | .compareExchange _ explicit =>
                expectCount (if explicit then 5 else 3)
                let objectType ← atomicObjectType 0
                requireMutableAtomicObject objectType 0
                let expectedType ← match (← inferExprType args[1]!).pointerPointee? with
                  | some type => normalizeType type
                  | none =>
                      codegenError args[1]!.pos
                        s!"argument 2 of '{name}' must point to the non-atomic value type"
                unless expectedType.stripTopQualifiers == objectType.toRValue do
                  codegenError args[1]!.pos
                    s!"argument 2 of '{name}' has an incompatible pointed-to type"
                if expectedType.isConstQualified then
                  codegenError args[1]!.pos
                    s!"argument 2 of '{name}' points to a const-qualified expected value"
                checkAtomicValueCompatible objectType args[2]!
                if explicit then
                  checkOrder 3
                  checkOrder 4
                pure .boolType
            | .fetch op explicit =>
                expectCount (if explicit then 3 else 2)
                let objectType ← atomicObjectType 0
                requireMutableAtomicObject objectType 0
                let valueType := objectType.toRValue
                if valueType.isPointer then
                  unless op == .add || op == .sub do
                    codegenError pos "only atomic_fetch_add/sub apply to atomic pointer types"
                else
                  unless valueType.isInteger && !valueType.isBool do
                    codegenError pos "atomic fetch operations require a non-_Bool integer or pointer type"
                unless (← inferExprType args[1]!).isInteger do
                  codegenError args[1]!.pos "atomic fetch operand must have integer type"
                if explicit then checkOrder 2
                pure valueType
            | .flagTestAndSet explicit | .flagClear explicit =>
                expectCount (if explicit then 2 else 1)
                let objectType ← atomicObjectType 0
                requireMutableAtomicObject objectType 0
                unless objectType.toRValue.isBool do
                  codegenError args[0]!.pos "atomic flag operation requires atomic_flag *"
                if explicit then checkOrder 1
                pure (if let .flagClear _ := builtin then .void else .boolType)
        | none =>
            match ← lookupStorage? name with
            | some (.function _ type) =>
                match (← normalizeType type).toRValue.functionPointerSignature? with
                | some (returnType, _) => pure (← normalizeType returnType).toRValue
                | none => codegenError pos s!"internal error: '{name}' has a non-function declaration"
            | some storage =>
                match (← normalizeType storage.type).toRValue.functionPointerSignature? with
                | some (returnType, _) => pure (← normalizeType returnType).toRValue
                | none => codegenError pos s!"called object '{name}' is not a function pointer"
            | none =>
                if name == "computer" || name == "computers" then pure .int
                else match ← functionInfo? name with
                  | some info => pure (← normalizeType info.function.returnType).toRValue
                  | none => codegenError pos s!"call to undefined function '{name}'"
    | .indirectCall callee _ _ pos =>
        match (← inferExprType callee).toRValue.functionPointerSignature? with
        | some (returnType, _) => pure (← normalizeType returnType).toRValue
        | none => codegenError pos "called expression is not a function pointer"
    | .assign target _ _ | .compoundAssign _ target _ _ |
        .postfix _ target _ | .prefix _ target _ =>
        pure (← inferLValueObjectType target).toRValue
    | .genericSelection control associations pos =>
        let controlType ← inferExprType control
        for association in associations do
          discard <| inferExprType association.2
        let selected ← selectGenericAssociation controlType associations pos
        inferExprType selected
    | .conditional condition thenValue elseValue pos =>
        let conditionType ← inferExprType condition
        unless conditionType.isInteger || conditionType.isPointer do
          codegenError condition.pos "conditional operator requires a scalar condition"
        let thenType ← inferExprType thenValue
        let elseType ← inferExprType elseValue
        if thenType.isInteger && elseType.isInteger then
          let thenArithmeticType ← promotedExprIntegerType thenValue thenType
          let elseArithmeticType ← promotedExprIntegerType elseValue elseType
          match CType.usualIntegerConversion thenArithmeticType elseArithmeticType with
          | some type => pure type
          | none => codegenError pos "internal error computing conditional integer type"
        else if thenType.isPointer && elseType.isPointer then
          if isNullPointerConstant elseValue then pure thenType
          else if isNullPointerConstant thenValue then pure elseType
          else match conditionalPointerType? thenType elseType with
            | some type => pure type
            | none => codegenError pos "conditional pointer operands have incompatible types"
        else if thenType.isPointer && elseType.isInteger &&
            isNullPointerConstant elseValue then
          pure thenType
        else if elseType.isPointer && thenType.isInteger &&
            isNullPointerConstant thenValue then
          pure elseType
        else if thenType.isVoid && elseType.isVoid then pure .void
        else if thenType.stripTopQualifiers == elseType.stripTopQualifiers &&
            thenType.isAggregate then
          pure thenType
        else
          codegenError pos "conditional operands have incompatible types"
    | .comma lhs rhs _ =>
        discard <| inferExprType lhs
        pure (← inferExprType rhs).toRValue
    | .cast type _ _ => pure (← normalizeType type).toRValue
    | .unary .addressOf value _ =>
        if (← bitFieldMember? value).isSome then
          codegenError value.pos "cannot take the address of a bit-field"
        match value with
        | .variable name pos =>
            match ← lookupStorage? name with
            | some (.local _ _ true) =>
                codegenError pos s!"cannot take the address of register object '{name}'"
            | some storage => pure (.pointer (← normalizeType storage.type))
            | none =>
                match ← functionInfo? name with
                | some info => pure (.pointer (← normalizeType (functionType info)))
                | none => codegenError pos s!"use of undeclared identifier '{name}'"
        | _ => pure (.pointer (← inferLValueObjectType value))
    | .unary .dereference value pos =>
        match (← inferExprType value).pointerPointee? with
        | some pointee => pure (← normalizeType pointee).toRValue
        | none => codegenError pos "dereference operand is not a pointer"
    | .unary op value pos =>
      let valueType ← inferExprType value
      if op == .logicalNot then
        if valueType.isInteger || valueType.isPointer then pure .int
        else codegenError pos "logical-not operator requires a scalar operand"
      else if valueType.isInteger then promotedExprIntegerType value valueType
      else codegenError pos "integer unary operator requires an integer operand"
    | .binary op lhs rhs pos =>
      let lhsType ← inferExprType lhs
      let rhsType ← inferExprType rhs
      if op == .logicalAnd || op == .logicalOr then
        if (lhsType.isInteger || lhsType.isPointer) &&
            (rhsType.isInteger || rhsType.isPointer) then pure .int
        else codegenError pos "logical operator requires scalar operands"
      else if lhsType.isInteger && rhsType.isInteger then
        let lhsArithmeticType ← promotedExprIntegerType lhs lhsType
        let rhsArithmeticType ← promotedExprIntegerType rhs rhsType
        if op == .lt || op == .le || op == .gt || op == .ge ||
            op == .eq || op == .ne || op == .logicalAnd || op == .logicalOr then
          pure .int
        else if op == .shl || op == .shr then
          pure lhsArithmeticType.integerPromotion
        else
          match CType.usualIntegerConversion lhsArithmeticType rhsArithmeticType with
          | some type => pure type
          | none => codegenError pos "internal error computing usual integer conversions"
      else match op, lhsType, rhsType with
        | .add, .pointer pointee, integerType | .add, integerType, .pointer pointee =>
            unless integerType.isInteger do
              codegenError pos "pointer arithmetic requires an integer displacement"
            if pointee.isObjectType then pure (.pointer pointee)
            else codegenError pos "pointer arithmetic requires a complete object type"
        | .sub, .pointer lhsPointee, .pointer rhsPointee =>
            if compatiblePointedTypes lhsPointee rhsPointee && lhsPointee.isObjectType then
              pure .int
            else codegenError pos "pointer subtraction requires compatible complete object types"
        | .sub, .pointer pointee, integerType =>
            unless integerType.isInteger do
              codegenError pos "pointer arithmetic requires an integer displacement"
            if pointee.isObjectType then pure (.pointer pointee)
            else codegenError pos "pointer arithmetic requires a complete object type"
        | .eq, .pointer lhsPointee, .pointer rhsPointee
        | .ne, .pointer lhsPointee, .pointer rhsPointee =>
            if pointerValueCompatible lhsPointee rhsPointee ||
                pointerValueCompatible rhsPointee lhsPointee ||
                isNullPointerConstant lhs || isNullPointerConstant rhs then pure .int
            else codegenError pos "pointer equality requires compatible pointer types"
        | .eq, .pointer _, integerType | .ne, .pointer _, integerType =>
            unless integerType.isInteger do
              codegenError pos "pointer comparison requires another pointer or an integer null constant"
            if isNullPointerConstant rhs then pure .int
            else codegenError pos "pointer comparison with integer requires a null pointer constant"
        | .eq, integerType, .pointer _ | .ne, integerType, .pointer _ =>
            unless integerType.isInteger do
              codegenError pos "pointer comparison requires another pointer or an integer null constant"
            if isNullPointerConstant lhs then pure .int
            else codegenError pos "pointer comparison with integer requires a null pointer constant"
        | .lt, .pointer lhsPointee, .pointer rhsPointee
        | .le, .pointer lhsPointee, .pointer rhsPointee
        | .gt, .pointer lhsPointee, .pointer rhsPointee
        | .ge, .pointer lhsPointee, .pointer rhsPointee =>
            if compatiblePointedTypes lhsPointee rhsPointee && lhsPointee.isObjectType then
              pure .int
            else codegenError pos "relational pointer comparison requires compatible object types"
        | _, _, _ => codegenError pos "invalid operand types for binary operator"
    | .subscript base index pos =>
        let (_, _, element) ← resolveSubscriptOperands base index pos
        pure element.toRValue
    | .member base name indirect pos =>
        pure (← memberObjectType base name indirect pos).toRValue

  partial def inferLValueObjectType (expression : Expr) : GenM CType := do
    match expression with
    | .variable name pos => normalizeType (← lookupStorage name pos).type
    | .compoundLiteral type _ _ _ => normalizeType type
    | .unary .dereference pointer pos =>
        match (← inferExprType pointer).pointerPointee? with
        | some pointee => normalizeType pointee
        | none => codegenError pos "dereference operand is not a pointer"
    | .subscript base index pos =>
        let (_, _, element) ← resolveSubscriptOperands base index pos
        pure element
    | .member base name indirect pos =>
        memberObjectType base name indirect pos true
    | .genericSelection control associations pos =>
        let controlType ← inferExprType control
        for association in associations do
          discard <| inferExprType association.2
        let selected ← selectGenericAssociation controlType associations pos
        inferLValueObjectType selected
    | _ => codegenError expression.pos "expression is not an lvalue"

  partial def memberObjectType (base : Expr) (name : String) (indirect : Bool)
      (pos : Pos) (requireLValueBase : Bool := false) : GenM CType := do
    let aggregateType ←
      if indirect then
        match (← inferExprType base).pointerPointee? with
        | some pointee => normalizeType pointee
        | none => codegenError pos "'->' requires a pointer to struct or union"
      else
        if requireLValueBase then normalizeType (← inferLValueObjectType base)
        else normalizeType (← inferExprType base)
    let member ← memberInfo aggregateType name pos
    let aggregateQualifiers := aggregateType.topQualifiers
    let propagated : TypeQualifiers := {
      isConst := aggregateQualifiers.isConst
      isVolatile := aggregateQualifiers.isVolatile }
    normalizeType (member.type.withQualifiers propagated)

  partial def bitFieldMember? (expression : Expr) : GenM (Option Member) := do
    match expression with
    | .member base name indirect pos =>
        let aggregateType ←
          if indirect then
            match (← inferExprType base).pointerPointee? with
            | some pointee => normalizeType pointee
            | none => codegenError pos "'->' requires a pointer to struct or union"
          else normalizeType (← inferExprType base)
        let member ← memberInfo aggregateType name pos
        pure (if member.bitWidth.isSome then some member else none)
    | .genericSelection control associations pos =>
        let selected ←
          selectGenericAssociation (← inferExprType control) associations pos
        bitFieldMember? selected
    | _ => pure none

  partial def promotedExprIntegerType (expression : Expr)
      (type : CType) : GenM CType := do
    match ← bitFieldMember? expression with
    | some member =>
        match member.bitWidth with
        | some width =>
            if type.isBool || width < 32 then pure .int
            else pure type.integerPromotion
        | none => pure type.integerPromotion
    | none => pure type.integerPromotion
end

def ensureModifiableLValue (target : Expr) (pos : Pos) : GenM CType := do
  let type ← inferLValueObjectType target
  if type.isArray then codegenError pos "array objects are not assignable"
  if type.isConstQualified then
    codegenError pos "assignment to a const-qualified object"
  if !type.isObjectType then codegenError pos "assignment target is not an object type"
  pure type

def requireValueCompatible (targetType : CType) (source : Expr) (pos : Pos)
    (context : String) : GenM Unit := do
  let sourceType ← inferExprType source
  unless valueCompatible targetType sourceType source do
    codegenError pos s!"incompatible types in {context}"

def isCharacterObjectType (type : CType) : Bool :=
  match type.stripTopQualifiers with
  | .plainChar | .integer .charRank _ => true
  | _ => false

def isCharacterArrayType (type : CType) : Bool :=
  match type.stripTopQualifiers with
  | .array element _ => isCharacterObjectType element
  | _ => false

def literalElementTypeCompatible (encoding : LiteralEncoding)
    (element : CType) : Bool :=
  if encoding == .ordinary || encoding == .utf8 then
    isCharacterObjectType element
  else
    element.stripTopQualifiers == encoding.elementType

structure InitializerSubobject where
  type : CType
  offset : Nat
  bitWidth : Option Nat := none
  bitOffset : Nat := 0
deriving Inhabited

def InitializerSubobject.selectionStart (target : InitializerSubobject) : Nat :=
  target.offset * 32 + target.bitOffset

def InitializerSubobject.selectionWidth (target : InitializerSubobject) : Nat :=
  target.bitWidth.getD (target.type.wordSize * 32)

def InitializerSubobject.selectionEnd (target : InitializerSubobject) : Nat :=
  target.selectionStart + target.selectionWidth

structure ResolvedInitializerAction (α : Type) where
  target : InitializerSubobject
  value : α
  pos : Pos
deriving Inhabited

structure InitializerResolution (α : Type) where
  zeroRegions : Array InitializerSubobject := #[]
  actions : Array (ResolvedInitializerAction α) := #[]
deriving Inhabited

def positionalInitializerSubobjects
    (target : InitializerSubobject) : GenM (Array InitializerSubobject) := do
  let type ← normalizeType target.type
  match type.stripTopQualifiers with
  | .array element length =>
      let element ← normalizeType element
      pure <| (Array.range length).map fun index =>
        { type := element, offset := target.offset + index * element.wordSize }
  | .structType name _ =>
      let aggregate ← match ← aggregateInfo? .structKind name with
        | some found => pure found
        | none => codegenError default s!"initializer requires complete struct '{name}'"
      let qualifiers := type.topQualifiers
      let propagated : TypeQualifiers := {
        isConst := qualifiers.isConst, isVolatile := qualifiers.isVolatile }
      let namedMembers := aggregate.members.filter fun member =>
        member.name != "" && member.bitWidth != some 0
      namedMembers.mapM fun member => do
        pure {
          type := ← normalizeType (member.type.withQualifiers propagated)
          offset := target.offset + member.offset
          bitWidth := member.bitWidth
          bitOffset := member.bitOffset }
  | .unionType name _ =>
      let aggregate ← match ← aggregateInfo? .unionKind name with
        | some found => pure found
        | none => codegenError default s!"initializer requires complete union '{name}'"
      match aggregate.members.find? fun member =>
          member.name != "" && member.bitWidth != some 0 with
      | some member =>
          let qualifiers := type.topQualifiers
          let propagated : TypeQualifiers := {
            isConst := qualifiers.isConst, isVolatile := qualifiers.isVolatile }
          pure #[{
            type := ← normalizeType (member.type.withQualifiers propagated)
            offset := target.offset + member.offset
            bitWidth := member.bitWidth
            bitOffset := member.bitOffset }]
      | none => pure #[]
  | _ => pure #[{ type := type, offset := target.offset }]

partial def initializerLeafSubobjects
    (target : InitializerSubobject) : GenM (Array InitializerSubobject) := do
  if target.bitWidth.isSome then
    pure (if target.bitWidth == some 0 then #[] else #[target])
  else
    match target.type.stripTopQualifiers with
    | .array .. | .structType .. | .unionType .. =>
        let direct ← positionalInitializerSubobjects target
        let mut leaves := #[]
        for subobject in direct do
          leaves := leaves ++ (← initializerLeafSubobjects subobject)
        pure leaves
    | _ => pure #[target]

def resolveInitializerDesignatorPath (root : InitializerSubobject)
    (designators : Array InitializerDesignator) :
    GenM (InitializerSubobject × Array InitializerSubobject) := do
  let mut current := root
  let mut regions := #[]
  for designator in designators do
    match designator with
    | .member name pos =>
        let member ← memberInfo current.type name pos
        current := {
          type := member.type
          offset := current.offset + member.offset
          bitWidth := member.bitWidth
          bitOffset := member.bitOffset }
        regions := regions.push current
    | .index value pos =>
        let (element, length) ← match current.type.arrayElement? with
          | some info => pure info
          | none => codegenError pos "array designator requires an array subobject"
        if value < 0 || value.toNat >= length then
          codegenError pos s!"array designator index {value} is outside bound {length}"
        let element ← normalizeType element
        current := {
          type := element
          offset := current.offset + value.toNat * element.wordSize }
        regions := regions.push current
  pure (current, regions)

def selectPositionalInitializerSubobject
    (sourceType? : α → GenM (Option CType)) (target : InitializerSubobject)
    (activeRegions : Array InitializerSubobject) (cursor : Nat)
    (initializer : Initializer α) : GenM InitializerSubobject := do
  if cursor >= target.selectionWidth then
    codegenError initializer.pos "too many initializers for object"
  if cursor == 0 && isCharacterArrayType target.type then
    match initializer with
    | .stringLiteral .. => return target
    | _ => pure ()
  let absoluteSelection := target.selectionStart + cursor
  let mut direct? := none
  let mut leaf? : Option InitializerSubobject := none
  for leaf in (← initializerLeafSubobjects target) do
    if leaf.selectionStart >= absoluteSelection &&
        leaf?.all (fun prior => leaf.selectionStart < prior.selectionStart) then
      leaf? := some leaf
  for region in activeRegions do
    if absoluteSelection >= region.selectionStart &&
        absoluteSelection < region.selectionEnd then
      let directObjects ← positionalInitializerSubobjects region
      for direct in directObjects do
        if direct.selectionStart >= absoluteSelection &&
            direct?.all (fun prior =>
              direct.selectionStart < prior.selectionStart) then
          direct? := some direct
      for leaf in (← initializerLeafSubobjects region) do
        if leaf.selectionStart >= absoluteSelection &&
            leaf?.all (fun prior => leaf.selectionStart < prior.selectionStart) then
          leaf? := some leaf
  if direct?.any (fun direct => direct.selectionStart > absoluteSelection) &&
      leaf?.isSome then
    direct? := none
  match initializer, direct? with
  | .list .., some direct | .stringLiteral .., some direct => pure direct
  | .value value _, some direct =>
      if direct.type.toRValue.isAggregate then
        match ← sourceType? value with
        | some sourceType =>
            if sourceType.stripTopQualifiers == direct.type.stripTopQualifiers then
              pure direct
            else
              match leaf? with
              | some leaf => pure leaf
              | none => codegenError initializer.pos "initializer does not select a scalar subobject"
        | none =>
            match leaf? with
            | some leaf => pure leaf
            | none => codegenError initializer.pos "initializer does not select a scalar subobject"
      else if direct.type.isArray then
        match leaf? with
        | some leaf => pure leaf
        | none => codegenError initializer.pos "initializer does not select a scalar subobject"
      else pure direct
  | _, none =>
      match leaf? with
      | some leaf => pure leaf
      | none => codegenError initializer.pos "too many initializers for aggregate or union"

partial def resolveInitializer [Inhabited α]
    (sourceType? : α → GenM (Option CType))
    (integerValue : Int → Pos → α) (stringValue : String → Pos → α)
    (target : InitializerSubobject) (initializer : Initializer α) :
    GenM (InitializerResolution α) := do
  let normalizedType ← normalizeType target.type
  let target := { target with type := normalizedType }
  match initializer with
  | .value value pos =>
      if target.type.isArray then
        codegenError pos "array object requires a brace or string initializer"
      if target.type.toRValue.isAggregate then
        match ← sourceType? value with
        | some sourceType =>
            unless sourceType.stripTopQualifiers == target.type.stripTopQualifiers do
              codegenError pos "aggregate initializer has an incompatible type"
        | none => codegenError pos "aggregate initializer requires a compatible expression"
      pure { actions := #[{ target := target, value := value, pos := pos }] }
  | .stringLiteral values encoding storageName pos =>
      match target.type.stripTopQualifiers with
      | .array element length =>
          let element ← normalizeType element
          unless literalElementTypeCompatible encoding element do
            codegenError pos s!"{encoding.prefix} string literal requires an array with compatible element type"
          if values.size > length then
            codegenError pos "string literal is too long for the initialized character array"
          let payload := if values.size < length then values.push 0 else values
          let mut actions := #[]
          for index in [0:payload.size] do
            actions := actions.push {
              target := { type := element, offset := target.offset + index }
              value := integerValue payload[index]! pos
              pos := pos }
          pure { zeroRegions := #[target], actions := actions }
      | _ =>
          pure { actions := #[{
            target := target, value := stringValue storageName pos, pos := pos }] }
  | .list elements _ =>
      let mut resolution : InitializerResolution α := { zeroRegions := #[target] }
      let mut cursor := 0
      for (designators, nested) in elements do
        let selected ←
          if designators.isEmpty then
            selectPositionalInitializerSubobject sourceType? target
              resolution.zeroRegions cursor nested
          else
            let designated ← resolveInitializerDesignatorPath target designators
            resolution := { resolution with
              zeroRegions := resolution.zeroRegions ++ designated.2 }
            pure designated.1
        let nestedResolution ← resolveInitializer sourceType? integerValue stringValue selected nested
        resolution := {
          zeroRegions := resolution.zeroRegions ++ nestedResolution.zeroRegions
          actions := resolution.actions ++ nestedResolution.actions }
        cursor := selected.selectionStart - target.selectionStart +
          selected.selectionWidth
      pure resolution

end JMachineC
