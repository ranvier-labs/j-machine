module

public import JMachineC.Emitter
public import JMachineC.Layout

public section

namespace JMachineC
open MDP

mutual
 partial def emitExpr (expression : Expr) (depth : Nat := 0) : GenM Unit := do
  match expression with
  | .intLit value _ _ => emitInteger value
  | .variable name pos =>
      match ← lookupStorage? name with
      | some storage@(.function ..) => emitAddressOfStorage storage
      | some storage =>
          if storage.type.toRValue.isAggregate then
            if storage.type.isAtomicQualified then
              emitAddressOfStorage storage
              emitInstruction .writeR 0 0 (registerOperand false false 0x06)
                "atomic aggregate lvalue base := A2"
              emitInteger 0 "atomic aggregate lvalue offset"
              emitMove 2 0
              emitAtomicAggregateLoad storage.type depth
            else emitAddressOfStorage storage
          else emitLoadVariable name pos
      | none =>
          match ← functionInfo? name with
          | some info => emitFunctionDesignator info
          | none => codegenError pos s!"use of undeclared identifier '{name}'"
  | .compoundLiteral sourceType initializers _alignment pos =>
      let type ← normalizeType sourceType
      let slot ← allocateAnonymousLocal type
      emitInitializeLocalObject type "compound literal" initializers pos slot none depth
      if type.toRValue.isAggregate && type.isAtomicQualified then
        emitAddressOfStorage (.local slot type false)
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "atomic aggregate compound-literal base := A2"
        emitInteger 0 "atomic aggregate compound-literal offset"
        emitMove 2 0
        emitAtomicAggregateLoad type depth
      else if type.isArray || type.toRValue.isAggregate then
        emitAddressOfStorage (.local slot type false)
      else if type.toRValue.isInteger then
        emitForceLocal slot 0
      else
        emitLoadLocal slot 0
  | .genericSelection control associations pos =>
      discard <| inferExprType expression
      let beforeControl ← get
      emitExpr control depth
      set beforeControl
      for association in associations do
        let beforeAssociation ← get
        emitExpr association.2 depth
        set beforeAssociation
      let selected ← selectGenericAssociation (← inferExprType control) associations pos
      emitExpr selected depth
  | .assign target value pos =>
      let targetObjectType ← ensureModifiableLValue target pos
      let bitField? ← bitFieldMember? target
      requireValueCompatible targetObjectType value pos "assignment"
      let targetType := targetObjectType.toRValue
      match targetType with
      | .structType .. | .unionType .. =>
          let sourceType ← inferExprType value
          if sourceType != targetType then
            codegenError pos "aggregate assignment requires identical struct or union types"
          let info ← currentFunction
          let scratch := info.scratchBase + depth
          let nestedDepth :=
            if targetObjectType.isAtomicQualified then depth + 4 + targetType.wordSize
            else depth + 4
          emitLValueLocation target nestedDepth
          emitLValueRegistersAsAddress targetType
          emitStoreLocal scratch 0
          emitExpr value nestedDepth
          if targetObjectType.isAtomicQualified then
            -- Materialize the converted right operand before entering the
            -- target's critical section. Besides making the complete store
            -- indivisible, this stable snapshot is the value of the
            -- assignment expression after dispatch is restored.
            emitCopyAggregateAddressToLocal targetType (scratch + 4)
            emitEnterAtomic (scratch + 2)
            emitLoadLocal scratch 0
            emitInstruction .writeR 0 0 (registerOperand false false 0x06)
              "atomic aggregate target := A2"
            for offset in [0:targetType.wordSize] do
              emitLoadLocal (scratch + 4 + offset) 1
              emitInteger (Int.ofNat offset) "atomic aggregate target word offset"
              emitInstruction .write 0 1 (operandMemoryRegister 0 2)
                "store atomic aggregate word"
            emitLeaveAtomic (scratch + 2)
            emitAddressOfStorage (.local (scratch + 4) targetType false)
          else
            emitStoreLocal (scratch + 1) 0
            for offset in [0:targetType.wordSize] do
              emitLoadLocal (scratch + 1) 0
              emitInstruction .writeR 0 0 (registerOperand false false 0x06)
                "aggregate source := A2"
              emitInteger (Int.ofNat offset) "aggregate source word offset"
              emitInstruction .read 1 0 (operandMemoryRegister 0 2)
                "copy aggregate source word"
              emitLoadLocal scratch 0
              emitInstruction .writeR 0 0 (registerOperand false false 0x06)
                "aggregate target := A2"
              emitInteger (Int.ofNat offset) "aggregate target word offset"
              emitInstruction .write 0 1 (operandMemoryRegister 0 2)
                "copy aggregate target word"
            emitLoadLocal scratch 0
      | _ =>
          match target with
          | .variable name _ =>
              emitExpr value depth
              emitTargetConversion targetObjectType (← inferExprType value)
              emitStoreVariable name pos
          | _ =>
              let info ← currentFunction
              let scratch := info.scratchBase + depth
              emitExpr value depth
              emitTargetConversion targetObjectType (← inferExprType value)
              emitStoreLocal scratch 0
              emitLValueLocation target (depth + 5)
              emitLoadLocal scratch 1
              match bitField? with
              | some member =>
                  emitStoreBitField member scratch "store through C bit-field lvalue"
              | none =>
                  emitInstruction .write 0 1 (operandMemoryRegister 2 2)
                    "store through C lvalue"
                  emitMove 0 1
  | .compoundAssign op target value pos =>
      emitCompoundAssignment op target value pos depth
  | .conditional condition thenValue elseValue _ =>
      let resultType ← inferExprType expression
      let conditionType ← inferExprType condition
      let elseLabel ← freshLabel "conditional.else"
      let endLabel ← freshLabel "conditional.end"
      emitExpr condition depth
      if conditionType.isPointer then emitNormalizeBoolValue conditionType
      emitConditionalBranch .branchZero elseLabel
      emitExpr thenValue depth
      let thenType ← inferExprType thenValue
      if resultType.isPointer && thenType.isInteger then
        unless resultType.isFunctionPointer do emitIntegerToPointer
      else
        emitTargetConversion resultType thenType
      emitMove 1 0
      emitBranch .branch 0 endLabel
      defineLabel elseLabel
      emitExpr elseValue depth
      let elseType ← inferExprType elseValue
      if resultType.isPointer && elseType.isInteger then
        unless resultType.isFunctionPointer do emitIntegerToPointer
      else
        emitTargetConversion resultType elseType
      emitMove 1 0
      defineLabel endLabel
      emitMove 0 1
  | .comma lhs rhs _ =>
      emitExpr lhs depth
      emitExpr rhs depth
  | .unary op value pos =>
      match op with
      | .addressOf =>
          if (← bitFieldMember? value).isSome then
            codegenError value.pos "cannot take the address of a bit-field"
          match value with
          | .variable name variablePos =>
              match ← lookupStorage? name with
              | some (.local _ _ true) =>
                  codegenError variablePos s!"cannot take the address of register object '{name}'"
              | some storage => emitAddressOfStorage storage
              | none =>
                  match ← functionInfo? name with
                  | some info => emitFunctionDesignator info
                  | none => codegenError variablePos s!"use of undeclared identifier '{name}'"
          | .unary .dereference pointer _ => emitExpr pointer depth
          | _ =>
              let info ← currentFunction
              let scratch := info.scratchBase + depth
              emitLValueLocation value (depth + 4)
              emitInstruction .readR 0 0 (registerOperand false false 0x06)
                "address-of lvalue base"
              emitMove 1 2
              emitPointerOffset 1 false scratch
      | .dereference =>
          match (← inferExprType value).pointerPointee? with
          | some pointee =>
              if pointee.isFunction || pointee.isArray then
                emitExpr value depth
              else
                emitLValueLocation (.unary .dereference value pos) depth
                let resultType ← inferExprType (.unary .dereference value pos)
                if resultType.isAggregate then
                  let objectType ← inferLValueObjectType (.unary .dereference value pos)
                  if objectType.isAtomicQualified then
                    emitAtomicAggregateLoad objectType depth
                  else emitLValueRegistersAsAddress resultType
                else if resultType.isInteger then
                  emitForceMemoryRegister 2 2 0 "dereferenced object"
                else
                  emitInstruction .read 0 0 (operandMemoryRegister 2 2) "dereference pointer"
          | none => codegenError pos "dereference operand is not a pointer"
      | .plus =>
          discard <| inferExprType (.unary .plus value pos)
          emitExpr value depth
      | .neg =>
          emitExpr value depth
          let valueType := (← inferExprType value).integerPromotion
          if valueType.isSignedInteger then
            emitInstruction .negate 0 0 (operandR 0) "signed negate"
          else
            let info ← currentFunction
            let scratch := info.scratchBase + depth
            emitUncheckedIntegerUnary .negate scratch "unsigned negate modulo 2^32"
      | .bitNot =>
          emitExpr value depth
          emitInstruction .not 0 0 (operandR 0) "bitwise not"
      | .logicalNot =>
          emitExpr value depth
          let valueType ← inferExprType value
          if valueType.isPointer then emitNormalizeBoolValue valueType
          emitMove 1 0
          emitInteger 0
          emitInstruction .equalData 0 1 (operandR 0) "logical not"
          emitRetagInt
  | .cast targetType value pos =>
      let targetType ← normalizeType targetType
      let sourceType := (← inferExprType value).toRValue
      match targetType.toRValue, sourceType with
      | .void, _ =>
          emitExpr value depth
          emitInteger 0 "discarded void cast value"
      | target, source =>
          if target.isBool && (source.isInteger || source.isPointer) then
            emitExpr value depth
            emitNormalizeBoolValue source
          else if target.isInteger && source.isInteger then
            -- All integer scalar representations are one 32-bit MDP word;
            -- rank and signedness affect operations, not the stored bits.
            emitExpr value depth
          else if target.isInteger && source.isPointer then
            emitExpr value depth
            unless source.isFunctionPointer do emitPointerBaseAsInteger
          else if target.isPointer && source.isInteger then
            emitExpr value depth
            unless target.isFunctionPointer do emitIntegerToPointer
          else match target, source with
          | target@(.pointer _), source@(.pointer _) =>
              if target.isFunctionPointer == source.isFunctionPointer then emitExpr value depth
              else if target.isFunctionPointer && isNullPointerConstant value then
                emitExpr value depth
                emitPointerBaseAsInteger
              else codegenError pos "conversion between function and object pointers is not supported"
          | .array .., _ => codegenError pos "cast target cannot be an array type"
          | _, _ => codegenError pos "invalid C cast"
  | .subscript base index pos =>
      emitLValueLocation (.subscript base index pos) depth
      let resultType ← inferExprType (.subscript base index pos)
      if resultType.isAggregate then
        let objectType ← inferLValueObjectType (.subscript base index pos)
        if objectType.isAtomicQualified then
          emitAtomicAggregateLoad objectType depth
        else emitLValueRegistersAsAddress resultType
      else if resultType.isInteger then
        emitForceMemoryRegister 2 2 0 "array element"
      else
        emitInstruction .read 0 0 (operandMemoryRegister 2 2) "load array element"
  | .member base name indirect pos =>
      let type ← memberObjectType base name indirect pos
      let bitField? ← bitFieldMember? (.member base name indirect pos)
      if type.isArray then
        let info ← currentFunction
        let scratch := info.scratchBase + depth
        emitLValueLocation (.member base name indirect pos) (depth + 4)
        emitInstruction .readR 0 0 (registerOperand false false 0x06)
          "array member base"
        emitMove 1 2
        emitPointerOffset 1 false scratch
      else
        emitLValueLocation (.member base name indirect pos) depth
        match type.toRValue with
        | .int | .boolType | .plainChar | .integer .. =>
            emitForceMemoryRegister 2 2 0 s!"member {name}"
            match bitField? with
            | some member => emitExtractBitField member
            | none => pure ()
        | .pointer _ =>
            emitInstruction .read 0 0 (operandMemoryRegister 2 2) s!"load member {name}"
        | .structType .. | .unionType .. =>
            if type.isAtomicQualified then emitAtomicAggregateLoad type depth
            else emitLValueRegistersAsAddress type
        | .void => codegenError pos "member has void type"
        | .function .. => codegenError pos "member has function type"
        | .array .. | .enumType .. | .qualified .. =>
            codegenError pos "internal error: non-canonical qualified member type"
  | .sizeofType sourceType pos =>
      let type ← normalizeType sourceType
      if type.isVoid || type.isFunction || type.wordSize == 0 then
        codegenError pos "sizeof requires a complete object type"
      emitInteger (Int.ofNat type.wordSize) "sizeof(type)"
  | .sizeofExpr value pos =>
      if (← bitFieldMember? value).isSome then
        codegenError pos "sizeof may not be applied to a bit-field"
      let beforeOperand ← get
      emitExpr value depth
      set beforeOperand
      let type ← match value with
        | .variable name variablePos => pure (← lookupStorage name variablePos).type
        | .compoundLiteral sourceType _ _ _ => normalizeType sourceType
        | .unary .dereference _ _ | .subscript .. | .member .. =>
            inferLValueObjectType value
        | _ => inferExprType value
      if type.isVoid || type.isFunction || type.wordSize == 0 then
        codegenError pos "sizeof requires a complete object type"
      emitInteger (Int.ofNat type.wordSize) "sizeof(expression)"
  | .alignofType sourceType pos =>
      let type ← normalizeType sourceType
      unless type.isObjectType do
        codegenError pos "_Alignof requires a complete object type"
      emitInteger (Int.ofNat (← typeAlignment type)) "_Alignof(type)"
  | .binary .logicalAnd lhs rhs _ =>
      let falseLabel ← freshLabel "land.false"
      let endLabel ← freshLabel "land.end"
      emitExpr lhs depth
      let lhsType ← inferExprType lhs
      if lhsType.isPointer then emitNormalizeBoolValue lhsType
      emitConditionalBranch .branchZero falseLabel
      emitExpr rhs depth
      let rhsType ← inferExprType rhs
      if rhsType.isPointer then emitNormalizeBoolValue rhsType
      emitConditionalBranch .branchZero falseLabel
      emitInteger 1 "logical true"
      emitMove 1 0
      emitBranch .branch 0 endLabel
      defineLabel falseLabel
      emitInteger 0 "logical false"
      emitMove 1 0
      defineLabel endLabel
      emitMove 0 1
  | .binary .logicalOr lhs rhs _ =>
      -- Comparison operands are BOOL-tagged words. BNZ on a BOOL takes the
      -- branch for false as well as true on the RTL, so `||` is built from
      -- BZ alone, the way `&&` is: fall into the true value when an operand
      -- is nonzero, and branch past it when it is zero. Preserve the result
      -- in R1 across unconditional branches because long branches clobber R0.
      let tryRhsLabel ← freshLabel "lor.rhs"
      let trueLabel ← freshLabel "lor.true"
      let falseLabel ← freshLabel "lor.false"
      let endLabel ← freshLabel "lor.end"
      emitExpr lhs depth
      let lhsType ← inferExprType lhs
      if lhsType.isPointer then emitNormalizeBoolValue lhsType
      emitConditionalBranch .branchZero tryRhsLabel
      emitBranch .branch 0 trueLabel
      defineLabel tryRhsLabel
      emitExpr rhs depth
      let rhsType ← inferExprType rhs
      if rhsType.isPointer then emitNormalizeBoolValue rhsType
      emitConditionalBranch .branchZero falseLabel
      defineLabel trueLabel
      emitInteger 1 "logical true"
      emitMove 1 0
      emitBranch .branch 0 endLabel
      defineLabel falseLabel
      emitInteger 0 "logical false"
      emitMove 1 0
      defineLabel endLabel
      emitMove 0 1
  | .binary op lhs rhs pos =>
      let lhsType ← inferExprType lhs
      let rhsType ← inferExprType rhs
      discard <| inferExprType (.binary op lhs rhs pos)
      let info ← currentFunction
      let scratch := info.scratchBase + depth
      if lhsType.isInteger && rhsType.isInteger then
        let lhsArithmeticType ← promotedExprIntegerType lhs lhsType
        let rhsArithmeticType ← promotedExprIntegerType rhs rhsType
        let operationType ←
          if op == .shl || op == .shr then pure lhsArithmeticType.integerPromotion
          else match CType.usualIntegerConversion lhsArithmeticType rhsArithmeticType with
            | some type => pure type
            | none => codegenError pos "internal error computing usual integer conversions"
        let signedOperation := operationType.isSignedInteger
        let powerOfTwoDivisor ←
          if op == .mod then positivePowerOfTwoConstant? rhs else pure none
        match op, powerOfTwoDivisor with
        | .mod, some divisor =>
            emitExpr lhs depth
            if signedOperation then
              emitSignedPowerOfTwoRemainder divisor scratch
            else
              emitAluImmediate .and 0 0 (Int.ofNat (divisor - 1))
                "unsigned power-of-two remainder"
        | _, _ =>
            emitExpr lhs depth
            emitStoreLocal scratch 0
            emitExpr rhs (depth + 8)
            emitMove 1 0
            emitLoadLocal scratch 0
            if op == .div || op == .mod then
              if signedOperation then emitSignedDivision op scratch
              else emitUnsignedDivision op scratch
            else match op with
            | .add =>
                if signedOperation then emitInstruction .add 0 0 (operandR 1) "signed add"
                else emitUncheckedIntegerBinary .add scratch "unsigned add modulo 2^32"
            | .sub =>
                if signedOperation then emitInstruction .sub 0 0 (operandR 1) "signed subtract"
                else emitUncheckedIntegerBinary .sub scratch "unsigned subtract modulo 2^32"
            | .mul =>
                if signedOperation then emitInstruction .mul 0 0 (operandR 1) "signed multiply"
                else emitUncheckedIntegerBinary .mul scratch "unsigned multiply modulo 2^32"
            | .shl =>
                if signedOperation then
                  emitInstruction .logicalShift 0 0 (operandR 1) "signed shift left"
                else
                  emitUncheckedIntegerBinary .logicalShift scratch
                    "unsigned shift left modulo 2^32"
            | .shr =>
                emitInstruction .negate 1 0 (operandR 1) "negate shift count"
                emitInstruction (if signedOperation then .arithmeticShift else .logicalShift)
                  0 0 (operandR 1)
                  (if signedOperation then "signed shift right" else "unsigned shift right")
            | .bitAnd => emitInstruction .and 0 0 (operandR 1) "bitwise and"
            | .bitXor => emitInstruction .xor 0 0 (operandR 1) "bitwise xor"
            | .bitOr => emitInstruction .or 0 0 (operandR 1) "bitwise or"
            | compare@(.lt) | compare@(.le) | compare@(.gt) | compare@(.ge) =>
                let opcode := match compare with
                  | .lt => Opcode.less
                  | .le => Opcode.lessEqual
                  | .gt => Opcode.greater
                  | _ => Opcode.greaterEqual
                if signedOperation then
                  emitInstruction opcode 0 0 (operandR 1) "signed integer comparison"
                  emitRetagInt
                else
                  emitUnsignedComparison opcode scratch "unsigned integer comparison"
            | .eq => emitInstruction .equalData 0 0 (operandR 1) "integer equal"; emitRetagInt
            | .ne => emitInstruction .notEqualData 0 0 (operandR 1) "integer not equal"; emitRetagInt
            | .div | .mod | .logicalAnd | .logicalOr => pure ()
      else match op, lhsType, rhsType with
      | .sub, .pointer pointee, .pointer _ =>
          emitExpr lhs depth
          emitStoreLocal scratch 0
          emitExpr rhs (depth + 8)
          emitPointerBaseAsInteger
          emitMove 2 0
          emitLoadLocal scratch 0
          emitPointerBaseAsInteger
          emitInstruction .sub 0 0 (operandR 2) "pointer base difference"
          if pointee.wordSize != 1 then
            emitStoreLocal scratch 0
            emitInteger (Int.ofNat pointee.wordSize) "pointer difference element width"
            emitMove 1 0
            emitSignedDivision .div scratch
      | _, lhsPointer@(.pointer _), rhsPointer@(.pointer _) =>
          emitExpr lhs depth
          emitStoreLocal scratch 0
          emitExpr rhs (depth + 8)
          unless rhsPointer.isFunctionPointer do emitPointerBaseAsInteger
          emitMove 2 0
          emitLoadLocal scratch 0
          unless lhsPointer.isFunctionPointer do emitPointerBaseAsInteger
          match op with
          | .lt => emitInstruction .less 0 0 (operandR 2) "pointer less than"
          | .le => emitInstruction .lessEqual 0 0 (operandR 2) "pointer less or equal"
          | .gt => emitInstruction .greater 0 0 (operandR 2) "pointer greater than"
          | .ge => emitInstruction .greaterEqual 0 0 (operandR 2) "pointer greater or equal"
          | .eq => emitInstruction .equalData 0 0 (operandR 2) "pointer equal"
          | .ne => emitInstruction .notEqualData 0 0 (operandR 2) "pointer not equal"
          | _ => pure ()
          emitRetagInt
      | .add, .pointer pointee, integerType | .sub, .pointer pointee, integerType =>
          unless integerType.isInteger do codegenError pos "pointer displacement is not an integer"
          emitExpr lhs depth
          emitStoreLocal scratch 0
          emitExpr rhs (depth + 8)
          emitMove 1 0
          emitLoadLocal scratch 0
          emitPointerOffset pointee.wordSize (op == .sub) (scratch + 2)
      | .add, integerType, .pointer pointee =>
          unless integerType.isInteger do codegenError pos "pointer displacement is not an integer"
          emitExpr lhs depth
          emitStoreLocal scratch 0
          emitExpr rhs (depth + 8)
          emitMove 2 0
          emitLoadLocal scratch 1
          emitMove 0 2
          emitPointerOffset pointee.wordSize false (scratch + 2)
      | compare, lhsPointer@(.pointer _), integerType =>
          unless integerType.isInteger do codegenError pos "pointer null operand is not an integer"
          emitExpr lhs depth
          unless lhsPointer.isFunctionPointer do emitPointerBaseAsInteger
          emitStoreLocal scratch 0
          emitExpr rhs (depth + 8)
          emitMove 2 0
          emitLoadLocal scratch 0
          emitInstruction (if compare == .eq then .equalData else .notEqualData)
            0 0 (operandR 2) "pointer/null comparison"
          emitRetagInt
      | compare, integerType, rhsPointer@(.pointer _) =>
          unless integerType.isInteger do codegenError pos "pointer null operand is not an integer"
          emitExpr lhs depth
          emitStoreLocal scratch 0
          emitExpr rhs (depth + 8)
          unless rhsPointer.isFunctionPointer do emitPointerBaseAsInteger
          emitMove 2 0
          emitLoadLocal scratch 0
          emitInstruction (if compare == .eq then .equalData else .notEqualData)
            0 0 (operandR 2) "null/pointer comparison"
          emitRetagInt
      | _, _, _ => codegenError pos "invalid operand types for binary operator"
  | .postfix op target pos => emitUpdate op target pos depth true
  | .prefix op target pos => emitUpdate op target pos depth false
  | .indirectCall callee args destination pos =>
      match (← inferExprType callee).toRValue.functionPointerSignature? with
      | some (returnType, parameters) =>
          emitIndirectCall callee args destination returnType parameters pos depth
      | none => codegenError pos "called expression is not a function pointer"
  | .call name args destination pos =>
      match atomicBuiltin? name with
      | some builtin =>
          emitAtomicBuiltin name builtin args destination pos depth
          return
      | none => pure ()
      match ← lookupStorage? name with
      | some (.function ..) => pure ()
      | some storage =>
          match (← normalizeType storage.type).toRValue.functionPointerSignature? with
          | some (returnType, parameters) =>
              emitIndirectCall (.variable name pos) args destination returnType parameters pos depth
              return
          | none => codegenError pos s!"called object '{name}' is not a function pointer"
      | none => pure ()
      match destination with
      | none =>
          if name == "computer" then
            if !args.isEmpty then codegenError pos "computer() takes no arguments"
            let info ← currentFunction
            let scratch := info.scratchBase + depth
            emitInstruction .readR 0 0 (registerOperand false false 0x14)
              "read packed current-computer NNR"
            emitNnrToLogicalRank scratch
          else if name == "computers" then
            if !args.isEmpty then codegenError pos "computers() takes no arguments"
            emitInteger (Int.ofNat (← get).options.nodeCount) "number of computers"
          else
            let info ← match ← functionInfo? name with
              | some found => pure found
              | none => codegenError pos s!"call to undefined function '{name}'"
            if args.size != info.function.parameters.size then
              codegenError pos s!"function '{name}' expects {info.function.parameters.size} arguments, got {args.size}"
            let caller ← currentFunction
            let scratchBase := caller.scratchBase
            let parameterTypes := info.function.parameters.map fun parameter => parameter.type
            let parameterWords := parameterTypeStorageWords parameterTypes
            let returnWords := aggregateResultWords info.function.returnType
            let temporaryWords := parameterWords + returnWords
            let argumentBase := scratchBase + depth
            let returnBufferSlot := argumentBase + parameterWords
            for index in [0:args.size] do
              let parameterType ← normalizeType info.function.parameters[index]!.type
              requireValueCompatible parameterType args[index]!
                args[index]!.pos s!"argument {index + 1} of '{name}'"
              let argumentSlot := argumentBase +
                (parameterTypes.toList.take index |>.foldl
                  (fun total type => total + type.wordSize) 0)
              emitExpr args[index]! (depth + temporaryWords)
              if parameterType.toRValue.isAggregate then
                emitCopyAggregateAddressToLocal parameterType argumentSlot
              else
                emitTargetConversion parameterType (← inferExprType args[index]!)
                emitStoreLocal argumentSlot 0
            if info.hasAggregateResult then
              emitAddressOfStorage (.local returnBufferSlot
                (.array .int info.function.returnType.wordSize) false)
              emitStoreLocal (caller.frameSize + 1) 0
            for index in [0:args.size] do
              let parameterType := info.function.parameters[index]!.type
              let sourceSlot := argumentBase +
                (parameterTypes.toList.take index |>.foldl
                  (fun total type => total + type.wordSize) 0)
              let targetSlot := caller.frameSize + info.parameterSlot index
              for offset in [0:parameterType.wordSize] do
                emitLoadLocal (sourceSlot + offset) 0
                emitStoreLocal (targetSlot + offset) 0
            emitInteger (Int.ofNat caller.frameSize) "advance stack frame"
            emitInstruction .add 3 3 (operandR 0) "sp += frame size"
            emitDirectCall info.id s!"call {name}"
            emitInteger (-Int.ofNat caller.frameSize) "restore stack frame"
            emitInstruction .add 3 3 (operandR 0) "sp -= frame size"
            if info.hasAggregateResult then
              emitAddressOfStorage (.local returnBufferSlot
                (.array .int info.function.returnType.wordSize) false)
            else
              emitMove 0 1
      | some destinationExpr =>
          if name == "computer" || name == "computers" then
            codegenError pos s!"builtin '{name}' cannot be remotely invoked"
          let info ← match ← functionInfo? name with
            | some found => pure found
            | none => codegenError pos s!"remote call to undefined function '{name}'"
          emitRemoteCall none info.id name args destinationExpr
            info.function.returnType info.function.parameters pos depth

 partial def emitAtomicBuiltin (name : String) (builtin : AtomicBuiltin)
    (args : Array Expr) (destination : Option Expr) (pos : Pos) (depth : Nat) : GenM Unit := do
  discard <| inferExprType (.call name args destination pos)
  let info ← currentFunction
  let scratch := info.scratchBase + depth
  let objectType : GenM CType := do
    let pointerType ← inferExprType args[0]!
    match pointerType.pointerPointee? with
    | some pointee => normalizeType pointee
    | none => codegenError pos s!"'{name}' requires a pointer to an atomic object"
  let atomicWordSize ← match builtin with
    | .killDependency | .threadFence | .signalFence => pure 0
    | _ => pure (← objectType).wordSize
  let nestedDepth := depth + max 64 (17 + 2 * atomicWordSize)
  let emitObjectPointer : GenM CType := do
    let type ← objectType
    emitExpr args[0]! nestedDepth
    emitStoreLocal scratch 0
    pure type
  let restoreObjectAddress : GenM Unit := do
    emitLoadLocal scratch 0
    emitInstruction .writeR 0 0 (registerOperand false false 0x06)
      s!"{name} object := A2"
    emitInteger 0 s!"{name} object offset"
    emitMove 2 0
  let emitOrder (index : Nat) : GenM Unit := do
    emitExpr args[index]! nestedDepth
    emitStoreLocal (scratch + 8 + index) 0
  let constantOrder? (index : Nat) : Option Int :=
    match args[index]? with
    | some (.intLit value _ _) => some value
    | _ => none
  let validateOrder (index : Nat) (allowed : List Int) : GenM Unit := do
    match constantOrder? index with
    | some value => unless allowed.contains value do
        codegenError args[index]!.pos s!"invalid memory_order value for '{name}'"
    | none => pure ()
  let evaluateDesired (objectType : CType) (index : Nat) (slot : Nat) : GenM Unit := do
    emitExpr args[index]! nestedDepth
    if objectType.toRValue.isAggregate then
      emitCopyAggregateAddressToLocal objectType.toRValue slot
    else
      emitTargetConversion objectType (← inferExprType args[index]!)
      emitStoreLocal slot 0
  let emitScalarStore (slot : Nat) (annotation : String) : GenM Unit := do
    restoreObjectAddress
    emitLoadLocal slot 1
    emitInstruction .write 0 1 (operandMemoryRegister 2 2) annotation
  let emitAggregateStore (type : CType) (sourceSlot : Nat)
      (masked : Bool) (annotation : String) : GenM Unit := do
    if masked then emitEnterAtomic (scratch + 12)
    restoreObjectAddress
    for offset in [0:type.wordSize] do
      emitLoadLocal (sourceSlot + offset) 1
      emitInteger (Int.ofNat offset) s!"{annotation} offset"
      emitInstruction .write 0 1 (operandMemoryRegister 0 2) annotation
    if masked then emitLeaveAtomic (scratch + 12)
  let emitBool (value : Bool) (annotation : String) : GenM Unit := do
    emitInteger (if value then 1 else 0) annotation
    emitNormalizeBoolValue .int
  match builtin with
  | .killDependency =>
      emitExpr args[0]! nestedDepth
  | .threadFence | .signalFence =>
      validateOrder 0 [0, 1, 2, 3, 4, 5]
      emitOrder 0
      emitInstruction .nop 0 0 (operandR 0)
        (if builtin == .threadFence then "atomic thread fence" else "atomic signal fence")
      emitInteger 0 "void atomic fence result"
  | .isLockFree =>
      let type ← emitObjectPointer
      emitBool (type.wordSize == 1) "atomic lock-free query"
  | .init =>
      let type ← emitObjectPointer
      evaluateDesired type 1 (scratch + 16)
      if type.toRValue.isAggregate then
        emitAggregateStore type.toRValue (scratch + 16) false "initialize atomic aggregate word"
      else emitScalarStore (scratch + 16) "initialize atomic scalar"
      emitInteger 0 "void atomic_init result"
  | .store explicit =>
      let type ← emitObjectPointer
      evaluateDesired type 1 (scratch + 16)
      if explicit then
        validateOrder 2 [0, 3, 5]
        emitOrder 2
      if type.toRValue.isAggregate then
        emitAggregateStore type.toRValue (scratch + 16) true "atomic_store aggregate word"
      else emitScalarStore (scratch + 16) "atomic_store scalar"
      emitInteger 0 "void atomic_store result"
  | .load explicit =>
      let type ← emitObjectPointer
      if explicit then
        validateOrder 1 [0, 1, 2, 5]
        emitOrder 1
      restoreObjectAddress
      if type.toRValue.isAggregate then
        emitAtomicAggregateLoad type (depth + 16)
      else
        emitInstruction .read 0 0 (operandMemoryRegister 2 2) "atomic_load scalar"
  | .exchange explicit =>
      let type ← emitObjectPointer
      let valueType := type.toRValue
      evaluateDesired type 1 (scratch + 16)
      if explicit then
        validateOrder 2 [0, 1, 2, 3, 4, 5]
        emitOrder 2
      if valueType.isAggregate then
        let oldSlot := scratch + 16 + valueType.wordSize
        emitEnterAtomic (scratch + 16 + 2 * valueType.wordSize)
        restoreObjectAddress
        for offset in [0:valueType.wordSize] do
          emitInteger (Int.ofNat offset) "atomic_exchange source word offset"
          emitInstruction .read 1 0 (operandMemoryRegister 0 2)
            "atomic_exchange load prior aggregate word"
          emitStoreLocal (oldSlot + offset) 1
          emitLoadLocal (scratch + 16 + offset) 1
          emitInteger (Int.ofNat offset) "atomic_exchange target word offset"
          emitInstruction .write 0 1 (operandMemoryRegister 0 2)
            "atomic_exchange store aggregate word"
        emitLeaveAtomic (scratch + 16 + 2 * valueType.wordSize)
        emitAddressOfStorage (.local oldSlot valueType false)
      else
        emitEnterAtomic (scratch + 4)
        restoreObjectAddress
        emitInstruction .read 0 0 (operandMemoryRegister 2 2)
          "atomic_exchange load prior scalar"
        emitStoreLocal (scratch + 2) 0
        emitLoadLocal (scratch + 16) 1
        emitInstruction .write 0 1 (operandMemoryRegister 2 2)
          "atomic_exchange store scalar"
        emitLeaveAtomic (scratch + 4)
        emitLoadLocal (scratch + 2) 0
  | .compareExchange _weak explicit =>
      let type ← emitObjectPointer
      let valueType := type.toRValue
      emitExpr args[1]! nestedDepth
      emitStoreLocal (scratch + 1) 0
      evaluateDesired type 2 (scratch + 16)
      if explicit then
        validateOrder 3 [0, 1, 2, 3, 4, 5]
        validateOrder 4 [0, 1, 2, 5]
        match constantOrder? 3, constantOrder? 4 with
        | some success, some failure =>
            let allowedFailure : List Int := match success with
              | 0 => [0]
              | 1 => [0, 1]
              | 2 => [0, 1, 2]
              | 3 => [0]
              | 4 => [0, 1, 2]
              | _ => [0, 1, 2, 5]
            unless allowedFailure.contains failure do
              codegenError args[4]!.pos
                "compare-exchange failure memory order is stronger than success order"
        | _, _ => pure ()
        emitOrder 3
        emitOrder 4
      let failureLabel ← freshLabel "atomic.compare.failure"
      let finishLabel ← freshLabel "atomic.compare.finish"
      if valueType.isAggregate then
        let oldSlot := scratch + 16 + valueType.wordSize
        let savedInterruptSlot := scratch + 16 + 2 * valueType.wordSize
        emitEnterAtomic savedInterruptSlot
        restoreObjectAddress
        for offset in [0:valueType.wordSize] do
          emitInteger (Int.ofNat offset) "compare-exchange object word offset"
          emitInstruction .read 1 0 (operandMemoryRegister 0 2)
            "compare-exchange load object word"
          emitStoreLocal (oldSlot + offset) 1
        emitLoadLocal (scratch + 1) 0
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "compare-exchange expected := A2"
        for offset in [0:valueType.wordSize] do
          emitInteger (Int.ofNat offset) "compare-exchange expected word offset"
          emitInstruction .read 1 0 (operandMemoryRegister 0 2)
            "compare-exchange load expected word"
          emitLoadLocal (oldSlot + offset) 0
          emitInstruction .notEqual 0 0 (operandR 1)
            "compare-exchange aggregate word mismatch"
          emitRetagInt
          emitConditionalBranch .branchNotZero failureLabel
        restoreObjectAddress
        for offset in [0:valueType.wordSize] do
          emitLoadLocal (scratch + 16 + offset) 1
          emitInteger (Int.ofNat offset) "compare-exchange desired word offset"
          emitInstruction .write 0 1 (operandMemoryRegister 0 2)
            "compare-exchange store desired aggregate word"
        emitBool true "compare-exchange success"
        emitStoreLocal (scratch + 3) 0
        emitBranch .branch 0 finishLabel
        defineLabel failureLabel
        emitLoadLocal (scratch + 1) 0
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "compare-exchange failure expected := A2"
        for offset in [0:valueType.wordSize] do
          emitLoadLocal (oldSlot + offset) 1
          emitInteger (Int.ofNat offset) "compare-exchange expected update offset"
          emitInstruction .write 0 1 (operandMemoryRegister 0 2)
            "compare-exchange update expected aggregate word"
        emitBool false "compare-exchange failure"
        emitStoreLocal (scratch + 3) 0
        defineLabel finishLabel
        emitLeaveAtomic savedInterruptSlot
        emitLoadLocal (scratch + 3) 0
      else
        emitEnterAtomic (scratch + 12)
        restoreObjectAddress
        emitInstruction .read 0 0 (operandMemoryRegister 2 2)
          "compare-exchange load object scalar"
        emitStoreLocal (scratch + 4) 0
        emitLoadLocal (scratch + 1) 0
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "compare-exchange expected := A2"
        emitInstruction .read 1 0 (operandMemoryImmediate 0 2)
          "compare-exchange load expected scalar"
        emitLoadLocal (scratch + 4) 0
        emitInstruction .notEqual 0 0 (operandR 1) "compare-exchange scalar mismatch"
        emitRetagInt
        emitConditionalBranch .branchNotZero failureLabel
        restoreObjectAddress
        emitLoadLocal (scratch + 16) 1
        emitInstruction .write 0 1 (operandMemoryRegister 2 2)
          "compare-exchange store desired scalar"
        emitBool true "compare-exchange success"
        emitStoreLocal (scratch + 3) 0
        emitBranch .branch 0 finishLabel
        defineLabel failureLabel
        emitLoadLocal (scratch + 1) 0
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "compare-exchange failure expected := A2"
        emitLoadLocal (scratch + 4) 1
        emitInstruction .write 0 1 (operandMemoryImmediate 0 2)
          "compare-exchange update expected scalar"
        emitBool false "compare-exchange failure"
        emitStoreLocal (scratch + 3) 0
        defineLabel finishLabel
        emitLeaveAtomic (scratch + 12)
        emitLoadLocal (scratch + 3) 0
  | .fetch op explicit =>
      let type ← emitObjectPointer
      let valueType := type.toRValue
      emitExpr args[1]! nestedDepth
      emitStoreLocal (scratch + 1) 0
      if explicit then
        validateOrder 2 [0, 1, 2, 3, 4, 5]
        emitOrder 2
      emitEnterAtomic (scratch + 12)
      restoreObjectAddress
      emitInstruction .read 0 0 (operandMemoryRegister 2 2)
        "atomic_fetch load prior value"
      emitStoreLocal (scratch + 2) 0
      emitLoadLocal (scratch + 1) 1
      emitLoadLocal (scratch + 2) 0
      if valueType.isPointer then
        emitPointerOffset valueType.pointerPointee?.get!.wordSize (op == .sub) (scratch + 4)
      else
        match op with
        | .add | .sub =>
            emitUncheckedIntegerBinary (if op == .add then .add else .sub)
              (scratch + 4) "atomic_fetch arithmetic modulo 2^32"
        | .bitOr => emitInstruction .or 0 0 (operandR 1) "atomic_fetch_or"
        | .bitXor => emitInstruction .xor 0 0 (operandR 1) "atomic_fetch_xor"
        | .bitAnd => emitInstruction .and 0 0 (operandR 1) "atomic_fetch_and"
        | _ => codegenError pos "internal error: invalid atomic fetch operation"
      emitStoreLocal (scratch + 3) 0
      restoreObjectAddress
      emitLoadLocal (scratch + 3) 1
      emitInstruction .write 0 1 (operandMemoryRegister 2 2)
        "atomic_fetch store updated value"
      emitLeaveAtomic (scratch + 12)
      emitLoadLocal (scratch + 2) 0
  | .flagTestAndSet explicit =>
      discard <| emitObjectPointer
      if explicit then
        validateOrder 1 [0, 1, 2, 3, 4, 5]
        emitOrder 1
      emitEnterAtomic (scratch + 12)
      restoreObjectAddress
      emitInstruction .read 0 0 (operandMemoryRegister 2 2)
        "atomic_flag_test_and_set prior value"
      emitNormalizeBoolValue .boolType
      emitStoreLocal (scratch + 2) 0
      emitBool true "atomic flag set value"
      emitMove 1 0
      emitInstruction .write 0 1 (operandMemoryRegister 2 2) "set atomic_flag"
      emitLeaveAtomic (scratch + 12)
      emitLoadLocal (scratch + 2) 0
  | .flagClear explicit =>
      discard <| emitObjectPointer
      if explicit then
        validateOrder 1 [0, 3, 5]
        emitOrder 1
      restoreObjectAddress
      emitBool false "atomic flag clear value"
      emitMove 1 0
      emitInstruction .write 0 1 (operandMemoryRegister 2 2) "clear atomic_flag"
      emitInteger 0 "void atomic_flag_clear result"

 partial def emitUpdate (op : PostfixOp) (target : Expr) (pos : Pos)
    (depth : Nat) (returnPrior : Bool) : GenM Unit := do
  let objectType ← ensureModifiableLValue target pos
  let bitField? ← bitFieldMember? target
  let valueType := objectType.toRValue
  unless valueType.isInteger || valueType.isPointer do
    codegenError pos "increment/decrement requires an integer or pointer lvalue"
  match valueType.pointerPointee? with
  | some pointee => unless pointee.isObjectType do
      codegenError pos "increment/decrement requires a pointer to an object type"
  | none => pure ()
  let info ← currentFunction
  let scratch := info.scratchBase + depth

  -- Preserve the exact lvalue capability and offset before reading it. This
  -- is required for targets such as a[index++] whose address expression may
  -- have side effects and must be evaluated exactly once.
  emitLValueLocation target (depth + 12)
  emitInstruction .readR 0 0 (registerOperand false false 0x06)
    "save update lvalue capability"
  emitStoreLocal scratch 0
  emitStoreLocal (scratch + 1) 2
  if objectType.isAtomicQualified then emitEnterAtomic (scratch + 11)
  if valueType.isInteger then
    emitForceMemoryRegister 2 2 0 "increment/decrement operand"
    match bitField? with
    | some member => emitExtractBitField member
    | none => pure ()
  else
    emitInstruction .read 0 0 (operandMemoryRegister 2 2)
      "load pointer increment/decrement operand"
  emitStoreLocal (scratch + 2) 0

  if valueType.isInteger then
    let arithmeticType ← promotedExprIntegerType target valueType
    if arithmeticType.isSignedInteger then
      emitInstruction (if op == .inc then .add else .sub) 0 0 (operandImmediate 1)
        (if op == .inc then "signed increment" else "signed decrement")
    else
      emitInteger 1 "unsigned update unit"
      emitMove 1 0
      emitLoadLocal (scratch + 2) 0
      emitUncheckedIntegerBinary (if op == .inc then .add else .sub) (scratch + 4)
        (if op == .inc then "unsigned increment" else "unsigned decrement")
  else
    let pointee := valueType.pointerPointee?.get!
    emitInteger 1 "pointer update displacement"
    emitMove 1 0
    emitLoadLocal (scratch + 2) 0
    emitPointerOffset pointee.wordSize (op == .dec) (scratch + 4)
  if valueType.isBool then emitNormalizeBoolValue valueType
  emitStoreLocal (scratch + 3) 0

  emitLoadLocal scratch 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "restore update lvalue capability"
  emitLoadLocal (scratch + 1) 2
  emitLoadLocal (scratch + 3) 1
  match bitField? with
  | some member =>
      emitStoreBitField member (scratch + 6) "store bit-field increment/decrement result"
      emitStoreLocal (scratch + 3) 0
  | none =>
      emitInstruction .write 0 1 (operandMemoryRegister 2 2)
        "store increment/decrement result"
  if objectType.isAtomicQualified then emitLeaveAtomic (scratch + 11)
  emitLoadLocal (scratch + if returnPrior then 2 else 3) 0

 partial def emitCompoundAssignment (op : BinaryOp) (target value : Expr)
    (pos : Pos) (depth : Nat) : GenM Unit := do
  let objectType ← ensureModifiableLValue target pos
  let bitField? ← bitFieldMember? target
  let targetType := objectType.toRValue
  let sourceType ← inferExprType value
  let pointerUpdate := targetType.isPointer && (op == .add || op == .sub)
  if pointerUpdate then
    unless sourceType.isInteger do
      codegenError pos "pointer compound assignment requires an integer displacement"
    let pointee := targetType.pointerPointee?.get!
    unless pointee.isObjectType do
      codegenError pos "pointer compound assignment requires a complete object type"
  else
    unless targetType.isInteger && sourceType.isInteger do
      codegenError pos "compound assignment requires integer operands"
    if op == .logicalAnd || op == .logicalOr || op == .eq || op == .ne ||
        op == .lt || op == .le || op == .gt || op == .ge then
      codegenError pos "invalid compound-assignment operator"

  let info ← currentFunction
  let scratch := info.scratchBase + depth
  emitLValueLocation target (depth + 20)
  emitInstruction .readR 0 0 (registerOperand false false 0x06)
    "save compound-assignment lvalue capability"
  emitStoreLocal scratch 0
  emitStoreLocal (scratch + 1) 2
  unless objectType.isAtomicQualified do
    if targetType.isInteger then
      emitForceMemoryRegister 2 2 0 "compound-assignment left operand"
      match bitField? with
      | some member => emitExtractBitField member
      | none => pure ()
    else
      emitInstruction .read 0 0 (operandMemoryRegister 2 2)
        "load pointer compound-assignment left operand"
    emitStoreLocal (scratch + 2) 0
    emitStoreLocal (scratch + 4) 0
  emitExpr value (depth + 20)
  emitMove 1 0
  if objectType.isAtomicQualified then
    emitStoreLocal (scratch + 18) 1
    emitEnterAtomic (scratch + 19)
    emitLoadLocal scratch 0
    emitInstruction .writeR 0 0 (registerOperand false false 0x06)
      "restore atomic compound-assignment lvalue capability"
    emitLoadLocal (scratch + 1) 2
    if targetType.isInteger then
      emitForceMemoryRegister 2 2 0 "atomic compound-assignment left operand"
    else
      emitInstruction .read 0 0 (operandMemoryRegister 2 2)
        "load atomic pointer compound-assignment left operand"
    emitStoreLocal (scratch + 2) 0
    emitStoreLocal (scratch + 4) 0
    emitLoadLocal (scratch + 18) 1

  if pointerUpdate then
    emitLoadLocal (scratch + 2) 0
    let pointee := targetType.pointerPointee?.get!
    emitPointerOffset pointee.wordSize (op == .sub) (scratch + 4)
  else
    let operationType ←
      if op == .shl || op == .shr then
        promotedExprIntegerType target targetType
      else
        let targetArithmeticType ← promotedExprIntegerType target targetType
        match CType.usualIntegerConversion targetArithmeticType sourceType with
        | some type => pure type
        | none => codegenError pos "internal error computing compound-assignment type"
    let signedOperation := operationType.isSignedInteger
    emitLoadLocal (scratch + 4) 0
    match op with
    | .div | .mod =>
        if signedOperation then emitSignedDivision op (scratch + 4)
        else emitUnsignedDivision op (scratch + 4)
    | .add | .sub | .mul =>
        let opcode := match op with
          | .add => Opcode.add
          | .sub => Opcode.sub
          | _ => Opcode.mul
        if signedOperation then
          emitInstruction opcode 0 0 (operandR 1) "signed compound assignment"
        else
          emitUncheckedIntegerBinary opcode (scratch + 4)
            "unsigned compound assignment modulo 2^32"
    | .shl =>
        if signedOperation then
          emitInstruction .logicalShift 0 0 (operandR 1) "signed compound left shift"
        else
          emitUncheckedIntegerBinary .logicalShift (scratch + 4)
            "unsigned compound left shift modulo 2^32"
    | .shr =>
        emitInstruction .negate 1 0 (operandR 1) "negate compound shift count"
        emitInstruction (if signedOperation then .arithmeticShift else .logicalShift)
          0 0 (operandR 1) "compound right shift"
    | .bitAnd => emitInstruction .and 0 0 (operandR 1) "compound bitwise and"
    | .bitXor => emitInstruction .xor 0 0 (operandR 1) "compound bitwise xor"
    | .bitOr => emitInstruction .or 0 0 (operandR 1) "compound bitwise or"
    | .lt | .le | .gt | .ge | .eq | .ne | .logicalAnd | .logicalOr =>
        codegenError pos "invalid compound-assignment operator"

  emitTargetConversion objectType targetType
  emitStoreLocal (scratch + 3) 0
  emitLoadLocal scratch 0
  emitInstruction .writeR 0 0 (registerOperand false false 0x06)
    "restore compound-assignment lvalue capability"
  emitLoadLocal (scratch + 1) 2
  emitLoadLocal (scratch + 3) 1
  match bitField? with
  | some member =>
      emitStoreBitField member (scratch + 12) "store bit-field compound-assignment result"
      emitStoreLocal (scratch + 3) 0
  | none =>
      emitInstruction .write 0 1 (operandMemoryRegister 2 2)
        "store compound-assignment result"
  if objectType.isAtomicQualified then emitLeaveAtomic (scratch + 19)
  emitLoadLocal (scratch + 3) 0

 partial def emitLValueLocation (target : Expr) (depth : Nat := 0) : GenM Unit := do
  match target with
  | .variable name pos =>
      emitAddressOfStorage (← lookupStorage name pos)
      emitInstruction .writeR 0 0 (registerOperand false false 0x06) "lvalue base := A2"
      emitInteger 0 "lvalue offset"
      emitMove 2 0
  | .compoundLiteral sourceType initializers _alignment pos =>
      let type ← normalizeType sourceType
      let slot ← allocateAnonymousLocal type
      emitInitializeLocalObject type "compound literal" initializers pos slot none depth
      emitAddressOfStorage (.local slot type false)
      emitInstruction .writeR 0 0 (registerOperand false false 0x06)
        "compound-literal lvalue base := A2"
      emitInteger 0 "compound-literal lvalue offset"
      emitMove 2 0
  | .unary .dereference pointer _ =>
      match ← inferExprType pointer with
      | .pointer _ => pure ()
      | _ => codegenError pointer.pos "dereference operand is not a pointer"
      emitExpr pointer depth
      emitInstruction .writeR 0 0 (registerOperand false false 0x06) "pointer base := A2"
      emitInteger 0 "pointer offset"
      emitMove 2 0
  | .subscript base index pos =>
      let (pointerExpr, indexExpr, elementType) ← resolveSubscriptOperands base index pos
      let info ← currentFunction
      let scratch := info.scratchBase + depth
      emitExpr pointerExpr depth
      emitStoreLocal scratch 0
      emitExpr indexExpr (depth + 6)
      emitMove 1 0
      emitLoadLocal scratch 0
      emitPointerOffset elementType.wordSize false (scratch + 2)
      emitInstruction .writeR 0 0 (registerOperand false false 0x06) "subscript address := A2"
      emitInteger 0 "subscript offset"
      emitMove 2 0
  | .member base name indirect pos =>
      let baseType ← inferExprType base
      let aggregateType ←
        if indirect then
          match baseType with
          | .pointer pointee => pure pointee
          | _ => codegenError pos "'->' requires a pointer to struct or union"
        else pure baseType
      let member ← memberInfo aggregateType name pos
      if indirect then
        emitExpr base depth
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "indirect aggregate base := A2"
        emitInteger (Int.ofNat member.offset) s!"member {name} offset"
        emitMove 2 0
      else
        -- Aggregate rvalues (notably function results and assignment
        -- expressions) are represented internally by an exact ADDR
        -- capability. Lvalue aggregates use the same representation.
        emitExpr base depth
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "aggregate value base := A2"
        emitInteger 0 "aggregate value base offset"
        emitMove 2 0
        if member.offset != 0 then
          emitAluImmediate .add 2 2 (Int.ofNat member.offset) s!"member {name} offset"
  | .genericSelection control associations pos =>
      discard <| inferExprType target
      let selected ← selectGenericAssociation (← inferExprType control) associations pos
      emitLValueLocation selected depth
  | _ => codegenError target.pos "expression is not an assignable lvalue"

 partial def emitStoreInitializerScalar (target : InitializerSubobject)
    (displayName : String) (slot depth : Nat) (pos : Pos) : GenM Unit := do
  match target.bitWidth with
  | none => emitStoreLocal (slot + target.offset) 0
  | some width =>
      let info ← currentFunction
      let scratch := info.scratchBase + depth
      emitStoreLocal scratch 0
      emitAddressOfStorage (.local (slot + target.offset) .int false)
      emitInstruction .writeR 0 0 (registerOperand false false 0x06)
        s!"{displayName} bit-field base := A2"
      emitInteger 0 s!"{displayName} bit-field word offset"
      emitMove 2 0
      emitLoadLocal scratch 1
      let member : Member := {
        type := target.type, name := displayName, offset := target.offset,
        bitWidth := some width, bitOffset := target.bitOffset, pos := pos }
      emitStoreBitField member scratch s!"initialize {displayName} bit-field"

 partial def emitInitializeLocalObject (type : CType) (displayName : String)
    (initializer : Initializer Expr) (pos : Pos) (slot : Nat)
    (futureDestination : Option Expr) (depth : Nat := 0) : GenM Unit := do
  if !type.isObjectType then codegenError pos s!"{displayName} has an incomplete object type"
  if type.wordSize > 1023 then
    codegenError pos s!"{displayName} exceeds the MDP ADDR length field"
  let resolution ← resolveInitializer
    (fun value => do pure (some (← inferExprType value)))
    (fun value valuePos => .intLit value .int valuePos)
    (fun name valuePos => .variable name valuePos)
    { type := type, offset := 0 } initializer
  unless resolution.zeroRegions.isEmpty do
    for offset in [0:type.wordSize] do
      let explicitlyInitialized := resolution.actions.any fun action =>
        action.target.bitWidth.isNone && offset >= action.target.offset &&
          offset < action.target.offset + action.target.type.wordSize
      unless explicitlyInitialized do
        let mut zeroType? : Option CType := none
        for region in resolution.zeroRegions do
          if offset >= region.offset && offset < region.offset + region.type.wordSize then
            match ← initializerObjectTypeAt? region.type (offset - region.offset) with
            | some regionType => zeroType? := some regionType
            | none => pure ()
        emitInteger 0 s!"zero-initialize {displayName}"
        match zeroType? with
        | some zeroType => emitTargetConversion zeroType .int
        | none => pure ()
        emitStoreLocal (slot + offset) 0
  for action in resolution.actions do
    let targetType := action.target.type
    let value := action.value
    let rootFutureTarget := action.target.offset == 0 &&
      action.target.type.stripTopQualifiers == type.stripTopQualifiers &&
      resolution.actions.size == 1 && futureDestination.isSome
    if targetType.toRValue.isAggregate then
      match value with
      | .call _ _ (some _) _ | .indirectCall _ _ (some _) _ =>
          if rootFutureTarget then
            modify fun state => { state with futureTarget := futureDestination }
            emitExpr value depth
          else
            emitExpr value depth
            emitCopyAggregateAddressToLocal targetType (slot + action.target.offset)
      | _ =>
          emitExpr value depth
          emitCopyAggregateAddressToLocal targetType (slot + action.target.offset)
    else
      requireValueCompatible targetType value action.pos s!"initializer for {displayName}"
      match value with
      | .call _ _ (some _) _ | .indirectCall _ _ (some _) _ =>
          if rootFutureTarget && targetType.toRValue.isInteger then
            modify fun state => { state with futureTarget := futureDestination }
            emitExpr value depth
          else
            emitExpr value depth
            emitTargetConversion targetType (← inferExprType value)
            emitStoreInitializerScalar action.target displayName slot depth action.pos
      | _ =>
          emitExpr value depth
          emitTargetConversion targetType (← inferExprType value)
          emitStoreInitializerScalar action.target displayName slot depth action.pos

 partial def emitIndirectCall (callee : Expr) (args : Array Expr)
    (destination : Option Expr) (returnType : CType) (parameters : Array CType)
    (pos : Pos) (depth : Nat) : GenM Unit := do
  match destination with
  | some destinationExpr =>
      let parameterInfos := parameters.map fun type =>
        { type := type, name := "", pos := pos : Parameter }
      emitRemoteCall (some callee) 0 "indirect call" args destinationExpr
        returnType parameterInfos pos depth
      return
  | none => pure ()
  if args.size != parameters.size then
    codegenError pos s!"function pointer expects {parameters.size} arguments, got {args.size}"
  let caller ← currentFunction
  let scratchBase := caller.scratchBase
  let calleeSlot := scratchBase + depth
  let parameterWords := parameterTypeStorageWords parameters
  let returnWords := aggregateResultWords returnType
  let temporaryWords := 1 + parameterWords + returnWords
  let argumentBase := calleeSlot + 1
  let returnBufferSlot := argumentBase + parameterWords
  emitExpr callee (depth + temporaryWords)
  emitStoreLocal calleeSlot 0
  for index in [0:args.size] do
    let parameterType ← normalizeType parameters[index]!
    requireValueCompatible parameterType args[index]!
      args[index]!.pos s!"argument {index + 1} of indirect call"
    let argumentSlot := argumentBase +
      (parameters.toList.take index |>.foldl (fun total type => total + type.wordSize) 0)
    emitExpr args[index]! (depth + temporaryWords)
    if parameterType.toRValue.isAggregate then
      emitCopyAggregateAddressToLocal parameterType argumentSlot
    else
      emitTargetConversion parameterType (← inferExprType args[index]!)
      emitStoreLocal argumentSlot 0
  if returnType.toRValue.isAggregate then
    emitAddressOfStorage (.local returnBufferSlot (.array .int returnType.wordSize) false)
    emitStoreLocal (caller.frameSize + 1) 0
  for index in [0:args.size] do
    let parameterType := parameters[index]!
    let sourceSlot := argumentBase +
      (parameters.toList.take index |>.foldl (fun total type => total + type.wordSize) 0)
    let targetSlot := caller.frameSize + parameterSlotFromTypes
      (← get).aggregates returnType parameters index
    for offset in [0:parameterType.wordSize] do
      emitLoadLocal (sourceSlot + offset) 0
      emitStoreLocal (targetSlot + offset) 0
  emitLoadLocal calleeSlot 2
  emitInstruction .sub 2 2 (operandImmediate 1)
    "decode non-null function pointer CALL-vector index"
  emitInteger (Int.ofNat caller.frameSize) "advance stack frame"
  emitInstruction .add 3 3 (operandR 0) "sp += frame size"
  emitInstruction .call 0 0 (operandR 2) "indirect call through CALL vector index"
  emitInteger (-Int.ofNat caller.frameSize) "restore stack frame"
  emitInstruction .add 3 3 (operandR 0) "sp -= frame size"
  if returnType.toRValue.isAggregate then
    emitAddressOfStorage (.local returnBufferSlot (.array .int returnType.wordSize) false)
  else
    emitMove 0 1
    if returnType.toRValue.isVoid then emitInteger 0 "void indirect-call value"

 partial def emitRemoteCall (callee : Option Expr) (directId : Nat)
    (displayName : String) (args : Array Expr) (destinationExpr : Expr)
    (returnType : CType) (parameters : Array Parameter) (pos : Pos)
    (depth : Nat) : GenM Unit := do
  let futureTarget := (← get).futureTarget
  modify fun state => { state with futureTarget := none }
  if args.size != parameters.size then
    codegenError pos s!"function '{displayName}' expects {parameters.size} arguments, got {args.size}"
  for index in [0:args.size] do
    requireValueCompatible parameters[index]!.type args[index]!
      args[index]!.pos s!"argument {index + 1} of remote call '{displayName}'"
  if !returnType.toRValue.isInteger && !returnType.toRValue.isVoid &&
      !returnType.toRValue.isAggregate then
    codegenError pos "remote pointer returns require MDC bulk-data marshalling"
  if returnType.toRValue.isAggregate && returnType.wordSize + 3 > 1020 then
    codegenError pos "remote aggregate result exceeds the MDP queue message limit"
  if returnType.toRValue.isAggregate then
    requireRemoteAggregateWords returnType pos
  if futureTarget.isSome && returnType.toRValue.isVoid then
    codegenError pos "void remote call cannot initialize a future destination"
  let mut parameterIndex := 0
  let mut minimumMessageWords := 7
  while parameterIndex < parameters.size do
    if isBulkPairAt parameters parameterIndex then
      minimumMessageWords := minimumMessageWords + 1
      parameterIndex := parameterIndex + 2
    else
      let parameter := parameters[parameterIndex]!
      if !parameter.type.toRValue.isInteger && !parameter.type.toRValue.isAggregate then
        codegenError parameter.pos
          "remote pointers must be int length, int *data parameter pairs"
      if parameter.type.toRValue.isAggregate then
        requireRemoteAggregateWords parameter.type parameter.pos
      minimumMessageWords := minimumMessageWords + parameter.type.wordSize + 1
      parameterIndex := parameterIndex + 1
  if minimumMessageWords > 1020 then
    codegenError pos "remote argument envelopes exceed the MDP queue message limit"
  let caller ← currentFunction
  let scratchBase := caller.scratchBase
  let destinationSlot := scratchBase + depth
  let argumentBase := destinationSlot + 1
  let argumentWords := parameterStorageWords parameters
  let mailboxSlot := argumentBase + argumentWords
  let messageLengthSlot := mailboxSlot + 1
  let loopSlot := mailboxSlot + 2
  -- Place calleeSlot strictly before the 11-word scratch window used by
  -- emitLogicalRankToNnr (nnrScratch .. nnrScratch + 10) so non-power-of-two
  -- mesh divisions never overwrite the remote function pointer.
  let calleeSlot := loopSlot + 1
  let nnrScratch := calleeSlot + 1
  let returnBufferWords := if returnType.toRValue.isVoid then 0 else returnType.wordSize
  let resultBufferSlot := destinationSlot + argumentWords + 16
  let reserved := argumentWords + returnBufferWords + 16
  match callee with
  | some expression =>
      emitExpr expression (depth + reserved)
      emitStoreLocal calleeSlot 0
  | none => pure ()
  emitExpr destinationExpr (depth + reserved)
  emitLogicalRankToNnr nnrScratch
  emitStoreLocal destinationSlot 0
  for index in [0:args.size] do
    let parameterType := parameters[index]!.type
    let argumentSlot := argumentBase +
      (parameters.toList.take index |>.foldl
        (fun total parameter => total + parameter.type.wordSize) 0)
    emitExpr args[index]! (depth + reserved)
    if parameterType.toRValue.isAggregate then
      emitCopyAggregateAddressToLocal parameterType argumentSlot
    else
      emitTargetConversion parameterType (← inferExprType args[index]!)
      emitStoreLocal argumentSlot 0

  -- Seven fixed words precede the historical logical-argument
  -- envelopes. An (int length, int *data) source pair becomes one
  -- logical argument [length, data...], exactly as in MDC.
  emitInteger 7 "initial MDC message length"
  emitStoreLocal messageLengthSlot 0
  parameterIndex := 0
  while parameterIndex < parameters.size do
    if isBulkPairAt parameters parameterIndex then
      let lengthSlot := argumentBase +
        (parameters.toList.take parameterIndex |>.foldl
          (fun total parameter => total + parameter.type.wordSize) 0)
      emitLoadLocal lengthSlot 0
      emitInstruction .less 0 0 (operandImmediate 0)
        "MDC bulk data length is negative"
      emitRetagInt
      emitConditionalBranch .branchNotZero mdcArgumentErrorHandlerLabel
      emitLoadLocal lengthSlot 1
      emitLoadLocal messageLengthSlot 0
      emitInstruction .add 0 0 (operandR 1) "add MDC bulk data length"
      emitInstruction .add 0 0 (operandImmediate 1) "add MDC bulk length word"
      emitStoreLocal messageLengthSlot 0
      parameterIndex := parameterIndex + 2
    else
      let envelopeWords := parameters[parameterIndex]!.type.wordSize + 1
      emitLoadLocal messageLengthSlot 0
      emitAluImmediate .add 0 0 (Int.ofNat envelopeWords)
        (if parameters[parameterIndex]!.type.toRValue.isAggregate then
          "add aggregate MDC envelope" else "add scalar MDC envelope")
      emitStoreLocal messageLengthSlot 0
      parameterIndex := parameterIndex + 1

  emitLoadLocal messageLengthSlot 1
  emitInteger 1020 "maximum committed MDC queue message length"
  emitInstruction .greater 0 1 (operandR 0)
    "MDC argument envelope exceeds queue limit"
  emitRetagInt
  emitConditionalBranch .branchNotZero mdcArgumentErrorHandlerLabel

  if !returnType.toRValue.isVoid then
    match futureTarget with
    | some target =>
        let targetType ← ensureModifiableLValue target target.pos
        if returnType.toRValue.isAggregate then
          unless targetType.stripTopQualifiers == returnType.stripTopQualifiers do
            codegenError target.pos
              "remote aggregate future destination must have the exact result type"
        else if !targetType.toRValue.isInteger then
          codegenError target.pos "only integer lvalues can hold scalar MDC futures"
        emitLValueLocation target (depth + reserved)
        emitPhysicalAddressFromA2R2
        emitStoreLocal mailboxSlot 0
        emitLoadLocal mailboxSlot 0
        emitSetAddressRegisterFromInteger 2 returnType.wordSize
        for offset in [0:returnType.wordSize] do
          emitConstantWord (tagged .future 0) "unresolved lvalue future"
          if offset < 64 then
            emitInstruction .write (offset / 16) 0 (operandMemoryImmediate offset 2)
              s!"initialize future destination word {offset}"
          else
            emitMove 1 0
            emitInteger (Int.ofNat offset) "future destination offset"
            emitInstruction .write 0 1 (operandMemoryRegister 0 2)
              s!"initialize future destination word {offset}"
    | none =>
        -- Allocate non-deferred remote-call mailboxes (both scalar and
        -- aggregate) inside the caller's stack frame. This eliminates both
        -- heap leaks and unmasked bump-pointer races with __mdc_spawn on 0x700.
        emitAddressOfStorage (.local resultBufferSlot
          (.array .int returnType.wordSize) false)
        emitPointerBaseAsInteger
        emitStoreLocal mailboxSlot 0
        emitLoadLocal mailboxSlot 0
        emitSetAddressRegisterFromInteger 2 returnType.wordSize
        for offset in [0:returnType.wordSize] do
          emitConstantWord (tagged .future 0) "unresolved remote result"
          if offset < 64 then
            emitInstruction .write (offset / 16) 0 (operandMemoryImmediate offset 2)
              s!"initialize remote-result future word {offset}"
          else
            emitMove 1 0
            emitInteger (Int.ofNat offset) "remote-result future offset"
            emitInstruction .write 0 1 (operandMemoryRegister 0 2)
              s!"initialize remote-result future word {offset}"
  else
    emitInteger 0 "no return mailbox"
    emitStoreLocal mailboxSlot 0

  emitLoadLocal destinationSlot 0
  emitInstruction .send 0 0 (operandR 0) "MDC routing word"
  emitDynamicMessageHeader spawnHandlerLabel messageLengthSlot
  emitInstruction .send 0 0 (operandR 0) "MDC spawn header"
  match callee with
  | some _ =>
      emitLoadLocal calleeSlot 0
      emitInstruction .sub 0 0 (operandImmediate 1)
        "decode remote function pointer CALL-vector index"
  | none => emitInteger (Int.ofNat directId) s!"function id for {displayName}"
  emitInstruction .send 0 0 (operandR 0) "MDC function id"
  emitConstantWord (tagged .sym 0) "receiver temporary storage"
  emitInstruction .send 0 0 (operandR 0) "MDC receiver temporary"
  emitInteger (if !returnType.toRValue.isVoid then Int.ofNat returnType.wordSize else -1)
    "MDC return length"
  emitInstruction .send 0 0 (operandR 0) "MDC return length"
  emitInstruction .readR 0 0 (registerOperand false false 0x14)
    "return computer"
  emitInstruction .send 0 0 (operandR 0) "MDC return computer"
  emitLoadLocal mailboxSlot 0
  emitInstruction .send 0 0 (operandR 0) "MDC return address"
  let logicalArgumentCount := remoteLogicalArgumentCount parameters
  emitInteger (Int.ofNat logicalArgumentCount) "MDC logical argument count"
  emitInstruction (if logicalArgumentCount == 0 then .sendEnd else .send) 0 0 (operandR 0)
    "MDC argument count"
  parameterIndex := 0
  let mut logicalIndex := 0
  while parameterIndex < parameters.size do
    let lastLogical := logicalIndex + 1 == logicalArgumentCount
    if isBulkPairAt parameters parameterIndex then
      let lengthSlot := argumentBase +
        (parameters.toList.take parameterIndex |>.foldl
          (fun total parameter => total + parameter.type.wordSize) 0)
      let pointerSlot := lengthSlot + 1
      if lastLogical then
        let nonemptyLabel ← freshLabel "mdc.bulk.nonempty"
        let bulkDoneLabel ← freshLabel "mdc.bulk.done"
        emitLoadLocal lengthSlot 0
        emitConditionalBranch .branchNotZero nonemptyLabel
        emitLoadLocal lengthSlot 0
        emitInstruction .sendEnd 0 0 (operandR 0)
          s!"MDC bulk argument {logicalIndex} empty length"
        emitBranch .branch 0 bulkDoneLabel
        defineLabel nonemptyLabel
        emitLoadLocal lengthSlot 0
        emitInstruction .send 0 0 (operandR 0)
          s!"MDC bulk argument {logicalIndex} length"
        emitLoadLocal pointerSlot 0
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "MDC bulk source := A2"
        emitInteger 0 "MDC bulk index"
        emitStoreLocal loopSlot 0
        let bulkLoopLabel ← freshLabel "mdc.bulk.loop"
        let lastDataLabel ← freshLabel "mdc.bulk.last"
        defineLabel bulkLoopLabel
        emitLoadLocal lengthSlot 1
        emitLoadLocal loopSlot 0
        emitInstruction .add 0 0 (operandImmediate 1) "next MDC bulk index"
        emitInstruction .equalData 0 0 (operandR 1) "last MDC bulk word"
        emitRetagInt
        emitConditionalBranch .branchNotZero lastDataLabel
        emitLoadLocal loopSlot 0
        emitInstruction .read 1 0 (operandMemoryRegister 0 2)
          "load MDC bulk data"
        emitInstruction .send 0 0 (operandR 1) "send MDC bulk data"
        emitLoadLocal loopSlot 0
        emitInstruction .add 0 0 (operandImmediate 1) "advance MDC bulk index"
        emitStoreLocal loopSlot 0
        emitBranch .branch 0 bulkLoopLabel
        defineLabel lastDataLabel
        emitLoadLocal loopSlot 0
        emitInstruction .read 1 0 (operandMemoryRegister 0 2)
          "load last MDC bulk data"
        emitInstruction .sendEnd 0 0 (operandR 1) "send last MDC bulk data"
        defineLabel bulkDoneLabel
      else
        emitLoadLocal lengthSlot 0
        emitInstruction .send 0 0 (operandR 0)
          s!"MDC bulk argument {logicalIndex} length"
        emitLoadLocal pointerSlot 0
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "MDC bulk source := A2"
        emitInteger 0 "MDC bulk index"
        emitStoreLocal loopSlot 0
        let bulkLoopLabel ← freshLabel "mdc.bulk.loop"
        let bulkDoneLabel ← freshLabel "mdc.bulk.done"
        defineLabel bulkLoopLabel
        emitLoadLocal lengthSlot 1
        emitLoadLocal loopSlot 0
        emitInstruction .less 0 0 (operandR 1) "MDC bulk index < length"
        emitRetagInt
        emitConditionalBranch .branchZero bulkDoneLabel
        emitLoadLocal loopSlot 0
        emitInstruction .read 1 0 (operandMemoryRegister 0 2)
          "load MDC bulk data"
        emitInstruction .send 0 0 (operandR 1) "send MDC bulk data"
        emitLoadLocal loopSlot 0
        emitInstruction .add 0 0 (operandImmediate 1) "advance MDC bulk index"
        emitStoreLocal loopSlot 0
        emitBranch .branch 0 bulkLoopLabel
        defineLabel bulkDoneLabel
      parameterIndex := parameterIndex + 2
    else
      let parameterType := parameters[parameterIndex]!.type
      let argumentSlot := argumentBase +
        (parameters.toList.take parameterIndex |>.foldl
          (fun total parameter => total + parameter.type.wordSize) 0)
      emitInteger (Int.ofNat parameterType.wordSize)
        s!"MDC argument {logicalIndex} length"
      emitInstruction .send 0 0 (operandR 0)
        s!"MDC argument {logicalIndex} length"
      if parameterType.toRValue.isAggregate then
        for offset in [0:parameterType.wordSize] do
          emitLoadLocal (argumentSlot + offset) 0
          let isLastWord := offset + 1 == parameterType.wordSize
          emitInstruction (if lastLogical && isLastWord then .sendEnd else .send)
            0 0 (operandR 0) s!"MDC aggregate argument {logicalIndex} word {offset}"
      else
        emitLoadLocal argumentSlot 0
        emitInstruction (if lastLogical then .sendEnd else .send)
          0 0 (operandR 0) s!"MDC scalar argument {logicalIndex} data"
      parameterIndex := parameterIndex + 1
    logicalIndex := logicalIndex + 1

  if !returnType.toRValue.isVoid then
    match futureTarget with
    | some _ =>
        if returnType.toRValue.isAggregate then
          emitLoadLocal mailboxSlot 0
          emitAddressWordFromInteger returnType.wordSize
        else
          emitConstantWord (tagged .future 0) "deferred MDC expression result"
    | none =>
        -- Force the frame-resident mailbox via emitForceMemoryRegister so
        -- priority-0 callers suspend cleanly (preventing self/cyclic deadlock)
        -- while the background main context polls safely.
        emitLoadLocal mailboxSlot 0
        emitSetAddressRegisterFromInteger 2 returnType.wordSize
        emitInteger 0 "remote-result future offset"
        emitMove 2 0
        emitForceMemoryRegister 2 2 0 "remote result"
        if returnType.toRValue.isAggregate then
          emitLoadLocal mailboxSlot 0
          emitAddressWordFromInteger returnType.wordSize
  else
    emitInteger 0 "void remote call"
  emitMove 1 0
  emitSetAddressRegisterConstant 2 resultBase 1
  emitMove 0 1

end

def emitReturn (value : Option Expr) (pos : Pos) : GenM Unit := do
  let info ← currentFunction
  match info.function.returnType.toRValue, value with
  | .void, some _ => codegenError pos "void function cannot return a value"
  | .int, none | .boolType, none | .plainChar, none | .integer .., none =>
      codegenError pos "integer-returning function must return a value"
  | .pointer _, none => codegenError pos "pointer-returning function must return a value"
  | .function .., _ => codegenError pos "functions cannot return a function"
  | .array .., _ => codegenError pos "functions cannot return an array"
  | .structType .., none | .unionType .., none =>
      codegenError pos "aggregate-returning function must return a value"
  | .void, none => emitInteger 0 "void return value"
  | .int, some expression | .boolType, some expression |
      .plainChar, some expression | .integer .., some expression =>
      requireValueCompatible info.function.returnType expression pos "return"
      emitExpr expression
      emitTargetConversion info.function.returnType (← inferExprType expression)
  | .pointer _, some expression =>
      requireValueCompatible info.function.returnType expression pos "return"
      emitExpr expression
      emitTargetConversion info.function.returnType (← inferExprType expression)
  | aggregate@(.structType ..), some expression |
      aggregate@(.unionType ..), some expression =>
      requireValueCompatible info.function.returnType expression pos "return"
      let scratch := info.scratchBase
      emitExpr expression 4
      emitStoreLocal scratch 0
      emitLoadLocal 1 0
      emitStoreLocal (scratch + 1) 0
      for offset in [0:aggregate.wordSize] do
        emitLoadLocal scratch 0
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "aggregate return source := A2"
        emitInteger (Int.ofNat offset) "aggregate return source offset"
        emitInstruction .read 1 0 (operandMemoryRegister 0 2)
          "load aggregate return word"
        emitLoadLocal (scratch + 1) 0
        emitInstruction .writeR 0 0 (registerOperand false false 0x06)
          "aggregate return destination := A2"
        emitInteger (Int.ofNat offset) "aggregate return destination offset"
        emitInstruction .write 0 1 (operandMemoryRegister 0 2)
          "store aggregate return word"
      emitLoadLocal (scratch + 1) 0
  | .enumType .., _ | .qualified .., _ =>
      codegenError pos "internal error: non-canonical function return type"
  emitMove 1 0
  emitSetAddressRegisterConstant 2 resultBase 1
  emitLoadLocal 0 2
  emitMove 0 1
  emitInstruction .loadIp 0 0 (operandR 2) "return"

partial def staticObjectIsModifiable : CType → Bool
  | .qualified _ qualifiers => !qualifiers.isConst
  | .array element _ => staticObjectIsModifiable element
  | _ => true

partial def constantInitializerReferences :
    Initializer ConstantInitializer → Array (String × Bool × Pos)
  | .value (.functionDesignator name pos) _ => #[(name, true, pos)]
  | .value (.objectDesignator name _ pos) _ => #[(name, false, pos)]
  | .value (.integer _) _ | .stringLiteral .. => #[]
  | .list elements _ => elements.foldl (fun references element =>
      references ++ constantInitializerReferences element.2) #[]

def emitAutomaticDeclaration (type : CType) (name : String)
    (initializer : Option (Initializer Expr)) (alignment : AlignmentSpec) (pos : Pos)
    (isRegister : Bool) : GenM Unit := do
  let slot ← declareLocal type name pos isRegister alignment.value
  match initializer with
  | some value =>
      emitInitializeLocalObject type s!"local '{name}'" value pos slot
        (some (.variable name pos))
  | none =>
      if !type.isObjectType then codegenError pos s!"local '{name}' has an incomplete object type"
      if type.wordSize > 1023 then
        codegenError pos s!"local '{name}' exceeds the MDP ADDR length field"

partial def emitStmt (statement : Stmt) : GenM Unit := do
  let previousSource := (← get).sourcePos
  modify fun state => { state with sourcePos := some statement.pos }
  match statement with
  | .block statements _ =>
      pushScope
      for stmt in statements do emitStmt stmt
      popScope
  | .declarationGroup declarations _ =>
      for declaration in declarations do emitStmt declaration
  | .declaration type name initializers alignment pos =>
      emitAutomaticDeclaration type name initializers alignment pos false
  | .registerDeclaration type name initializers pos =>
      emitAutomaticDeclaration type name initializers {} pos true
  | .staticDeclaration type name backingName initializer _alignment pos =>
      if (← get).currentFunction.any FunctionInfo.inlineDefinition then
        if staticObjectIsModifiable type then
          codegenError pos
            s!"external inline definition may not define modifiable static object '{name}'"
        match initializer with
        | some value =>
            for (reference, isFunction, referencePos) in
                constantInitializerReferences value do
              if isFunction then
                match ← functionInfo? reference with
                | some _ => pure ()
                | none => codegenError referencePos s!"use of undefined function '{reference}'"
              else if reference != name then
                match ← lookupStorage? reference with
                | some _ => pure ()
                | none => codegenError referencePos s!"use of undeclared identifier '{reference}'"
        | none => pure ()
      if !type.isObjectType then codegenError pos s!"'{name}' has an incomplete object type"
      if type.wordSize > 1023 then
        codegenError pos s!"object '{name}' exceeds the MDP ADDR length field"
      declareStaticLocal type name backingName pos
  | .externDeclaration type name _alignment pos =>
      declareExternObject type name pos
  | .functionDeclaration type name pos =>
      declareBlockFunction type name pos
  | .expression value _ =>
      match value with
      | some (.assign target call@(.call _ _ (some _) _) _)
      | some (.assign target call@(.indirectCall _ _ (some _) _) _) =>
          modify fun state => { state with futureTarget := some target }
          emitExpr call
      | some expression => emitExpr expression
      | none => pure ()
  | .ite condition thenBranch elseBranch _ =>
      let elseLabel ← freshLabel "if.else"
      let endLabel ← freshLabel "if.end"
      let conditionType ← inferExprType condition
      unless conditionType.isInteger || conditionType.isPointer do
        codegenError condition.pos "if condition must have scalar type"
      emitExpr condition
      if conditionType.isPointer then emitNormalizeBoolValue conditionType
      emitConditionalBranch .branchZero elseLabel
      emitStmt thenBranch
      emitBranch .branch 0 endLabel
      defineLabel elseLabel
      match elseBranch with | some branch => emitStmt branch | none => pure ()
      defineLabel endLabel
  | .whileLoop condition body _ =>
      let conditionLabel ← freshLabel "while.condition"
      let endLabel ← freshLabel "while.end"
      let state ← get
      defineLabel conditionLabel
      let conditionType ← inferExprType condition
      unless conditionType.isInteger || conditionType.isPointer do
        codegenError condition.pos "while condition must have scalar type"
      emitExpr condition
      if conditionType.isPointer then emitNormalizeBoolValue conditionType
      emitConditionalBranch .branchZero endLabel
      modify fun current => { current with
        breakTarget := some endLabel
        continueTarget := some conditionLabel }
      emitStmt body
      modify fun current => { current with
        breakTarget := state.breakTarget
        continueTarget := state.continueTarget }
      emitBranch .branch 0 conditionLabel
      defineLabel endLabel
  | .doWhileLoop body condition _ =>
      let bodyLabel ← freshLabel "do.body"
      let conditionLabel ← freshLabel "do.condition"
      let endLabel ← freshLabel "do.end"
      let state ← get
      defineLabel bodyLabel
      modify fun current => { current with
        breakTarget := some endLabel
        continueTarget := some conditionLabel }
      emitStmt body
      modify fun current => { current with
        breakTarget := state.breakTarget
        continueTarget := state.continueTarget }
      defineLabel conditionLabel
      let conditionType ← inferExprType condition
      unless conditionType.isInteger || conditionType.isPointer do
        codegenError condition.pos "do-while condition must have scalar type"
      emitExpr condition
      if conditionType.isPointer then emitNormalizeBoolValue conditionType
      emitConditionalBranch .branchNotZero bodyLabel
      defineLabel endLabel
  | .forLoop init condition step body _ =>
      let conditionLabel ← freshLabel "for.condition"
      let stepLabel ← freshLabel "for.step"
      let endLabel ← freshLabel "for.end"
      pushScope
      match init with | some statement => emitStmt statement | none => pure ()
      defineLabel conditionLabel
      match condition with
      | some expression =>
          let conditionType ← inferExprType expression
          unless conditionType.isInteger || conditionType.isPointer do
            codegenError expression.pos "for condition must have scalar type"
          emitExpr expression
          if conditionType.isPointer then emitNormalizeBoolValue conditionType
          emitConditionalBranch .branchZero endLabel
      | none => pure ()
      let state ← get
      modify fun current => { current with
        breakTarget := some endLabel
        continueTarget := some stepLabel }
      emitStmt body
      modify fun current => { current with
        breakTarget := state.breakTarget
        continueTarget := state.continueTarget }
      defineLabel stepLabel
      match step with | some expression => emitExpr expression | none => pure ()
      emitBranch .branch 0 conditionLabel
      defineLabel endLabel
      popScope
  | .switchStmt value body _ =>
      let info ← currentFunction
      let scratch := info.scratchBase
      let valueType ← inferExprType value
      unless valueType.isInteger do
        codegenError value.pos "switch expression must have integer type"
      emitExpr value 1
      emitStoreLocal scratch 0
      let endLabel ← freshLabel "switch.end"
      let switchLabels := collectSwitchLabels body
      let mut codeLabels : List (Pos × String) := []
      let mut defaultLabel : Option String := none
      let mut seenValues : List Int := []
      for item in switchLabels do
        let label ← freshLabel (if item.1.isSome then "switch.case" else "switch.default")
        match item.1 with
        | some caseValue =>
            if seenValues.contains caseValue then
              codegenError item.2 s!"duplicate switch case value {caseValue}"
            seenValues := caseValue :: seenValues
            emitLoadLocal scratch 1
            emitInteger caseValue "switch case value"
            emitInstruction .equalData 0 1 (operandR 0) "switch case comparison"
            emitRetagInt
            emitConditionalBranch .branchNotZero label
        | none =>
            if defaultLabel.isSome then
              codegenError item.2 "multiple default labels in switch"
            defaultLabel := some label
        codeLabels := (item.2, label) :: codeLabels
      emitBranch .branch 0 (defaultLabel.getD endLabel)
      let state ← get
      modify fun current => { current with
        breakTarget := some endLabel
        switchCaseLabels := codeLabels }
      emitStmt body
      modify fun current => { current with
        breakTarget := state.breakTarget
        switchCaseLabels := state.switchCaseLabels }
      defineLabel endLabel
  | .caseLabel _ body pos =>
      match ← switchCaseCodeLabel? pos with
      | some label =>
          defineLabel label pos
          emitStmt body
      | none => codegenError pos "case label is not within a switch statement"
  | .defaultLabel body pos =>
      match ← switchCaseCodeLabel? pos with
      | some label =>
          defineLabel label pos
          emitStmt body
      | none => codegenError pos "default label is not within a switch statement"
  | .returnStmt value pos => emitReturn value pos
  | .breakStmt pos =>
      match (← get).breakTarget with
      | some target => emitBranch .branch 0 target
      | none => codegenError pos "break statement is not inside a loop"
  | .continueStmt pos =>
      match (← get).continueTarget with
      | some target => emitBranch .branch 0 target
      | none => codegenError pos "continue statement is not inside a loop"
  | .labeled name body pos =>
      defineLabel (← sourceCodeLabel name) pos
      emitStmt body
  | .gotoStmt name _ =>
      emitBranch .branch 0 (← sourceCodeLabel name)
  modify fun state => { state with sourcePos := previousSource }

def emitFunction (info : FunctionInfo) : GenM Unit := do
  defineLabel info.linkName info.function.pos
  let parameterScope := Id.run do
    let mut scope := []
    for index in [0:info.function.parameters.size] do
      let parameter := info.function.parameters[index]!
      scope := (parameter.name, Storage.local (info.parameterSlot index)
        parameter.type parameter.isRegister) :: scope
    return scope
  modify fun state => { state with
    currentFunction := some info
    sourcePos := some info.function.pos
    scopes := [parameterScope]
    nextLocal := info.localBase
    breakTarget := none
    continueTarget := none
    switchCaseLabels := [] }
  emitInstruction .readR 0 0 (registerOperand false false 0x0c) "read return IP"
  emitStoreLocal 0 0
  -- A function's parameters and its outermost compound statement share a C
  -- scope. Nested compound statements still pass through `emitStmt` and push
  -- their own scopes.
  match info.function.body with
  | .block statements _ => for statement in statements do emitStmt statement
  | statement => emitStmt statement
  if info.effectiveNoreturn then
    let trap := s!"{info.linkName}.noreturn.fallthrough"
    defineLabel trap
    emitBranch .branch 0 trap
  else if info.hasAggregateResult then
    -- Reaching the closing brace of a non-main value-returning function is
    -- undefined C behavior. Emit a deterministic zero aggregate only for the
    -- unreachable fallthrough epilogue, just as scalar functions use zero.
    emitLoadLocal 1 0
    emitInstruction .writeR 0 0 (registerOperand false false 0x06)
      "implicit aggregate return destination := A2"
    for offset in [0:info.function.returnType.wordSize] do
      emitInteger 0 "implicit aggregate return zero"
      emitMove 1 0
      emitInteger (Int.ofNat offset) "implicit aggregate return offset"
      emitInstruction .write 0 1 (operandMemoryRegister 0 2)
        "store implicit aggregate return word"
    emitLoadLocal 1 0
    emitMove 1 0
    emitSetAddressRegisterConstant 2 resultBase 1
    emitLoadLocal 0 2
    emitMove 0 1
    emitInstruction .loadIp 0 0 (operandR 2) "implicit aggregate return"
  else
    emitReturn (if !info.function.returnType.toRValue.isVoid then
        some (.intLit 0 .int info.function.pos) else none) info.function.pos
  modify fun state => { state with sourcePos := none }

end JMachineC
