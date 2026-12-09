module

public import JMachineC.ABI

public section

namespace JMachineC

private def aggregateWordSize (aggregates : Array Aggregate) (type : CType) : Nat :=
  match type.stripTopQualifiers with
  | .structType name size =>
      if size != 0 then size
      else (aggregates.find? fun item => item.kind == .structKind && item.name == name).map
        (fun item => item.size) |>.getD 0
  | .unionType name size =>
      if size != 0 then size
      else (aggregates.find? fun item => item.kind == .unionKind && item.name == name).map
        (fun item => item.size) |>.getD 0
  | other => other.wordSize

mutual
partial def atomicAggregateWordsInType (aggregates : Array Aggregate) : CType → Nat
  | .qualified base qualifiers =>
      max (if qualifiers.isAtomic && base.isAggregate then aggregateWordSize aggregates base else 0)
        (atomicAggregateWordsInType aggregates base)
  | .pointer pointee | .array pointee _ => atomicAggregateWordsInType aggregates pointee
  | .function returnType parameters =>
      parameters.foldl (fun maximum parameter =>
        max maximum (atomicAggregateWordsInType aggregates parameter))
        (atomicAggregateWordsInType aggregates returnType)
  | _ => 0

partial def atomicAggregateWordsInExpr (aggregates : Array Aggregate) : Expr → Nat
  | .intLit _ type _ | .sizeofType type _ | .alignofType type _ =>
      atomicAggregateWordsInType aggregates type
  | .variable .. => 0
  | .call _ args destination _ =>
      args.foldl (fun maximum arg =>
        max maximum (atomicAggregateWordsInExpr aggregates arg))
        (destination.map (atomicAggregateWordsInExpr aggregates) |>.getD 0)
  | .indirectCall callee args destination _ =>
      args.foldl (fun maximum arg =>
        max maximum (atomicAggregateWordsInExpr aggregates arg)) <|
        max (atomicAggregateWordsInExpr aggregates callee)
          (destination.map (atomicAggregateWordsInExpr aggregates) |>.getD 0)
  | .assign target value _ | .compoundAssign _ target value _ |
      .comma target value _ | .binary _ target value _ | .subscript target value _ =>
      max (atomicAggregateWordsInExpr aggregates target)
        (atomicAggregateWordsInExpr aggregates value)
  | .conditional condition thenValue elseValue _ =>
      max (atomicAggregateWordsInExpr aggregates condition) <|
        max (atomicAggregateWordsInExpr aggregates thenValue)
          (atomicAggregateWordsInExpr aggregates elseValue)
  | .unary _ value _ | .member value _ _ _ | .postfix _ value _ |
      .prefix _ value _ | .sizeofExpr value _ => atomicAggregateWordsInExpr aggregates value
  | .cast type value _ =>
      max (atomicAggregateWordsInType aggregates type)
        (atomicAggregateWordsInExpr aggregates value)
  | .genericSelection _ associations _ =>
      associations.foldl (fun maximum association =>
        max maximum <| max
          (association.1.map (atomicAggregateWordsInType aggregates) |>.getD 0)
          (atomicAggregateWordsInExpr aggregates association.2)) 0
  | .compoundLiteral type initializer _ _ =>
      max (atomicAggregateWordsInType aggregates type)
        (atomicAggregateWordsInInitializer aggregates initializer)

partial def atomicAggregateWordsInInitializer (aggregates : Array Aggregate) :
    Initializer Expr → Nat
  | .value value _ => atomicAggregateWordsInExpr aggregates value
  | .stringLiteral .. => 0
  | .list elements _ => elements.foldl (fun maximum element =>
      max maximum (atomicAggregateWordsInInitializer aggregates element.2)) 0
end

partial def atomicAggregateWordsInStmt (aggregates : Array Aggregate) : Stmt → Nat
  | .block statements _ | .declarationGroup statements _ =>
      statements.foldl (fun maximum statement =>
        max maximum (atomicAggregateWordsInStmt aggregates statement)) 0
  | .declaration type _ initializer _ _ | .registerDeclaration type _ initializer _ =>
      max (atomicAggregateWordsInType aggregates type)
        (initializer.map (atomicAggregateWordsInInitializer aggregates) |>.getD 0)
  | .staticDeclaration type _ _ _ _ _ | .externDeclaration type _ _ _ |
      .functionDeclaration type _ _ => atomicAggregateWordsInType aggregates type
  | .expression value _ | .returnStmt value _ =>
      value.map (atomicAggregateWordsInExpr aggregates) |>.getD 0
  | .ite condition thenBranch elseBranch _ =>
      max (atomicAggregateWordsInExpr aggregates condition) <|
        max (atomicAggregateWordsInStmt aggregates thenBranch)
          (elseBranch.map (atomicAggregateWordsInStmt aggregates) |>.getD 0)
  | .whileLoop condition body _ =>
      max (atomicAggregateWordsInExpr aggregates condition)
        (atomicAggregateWordsInStmt aggregates body)
  | .doWhileLoop body condition _ =>
      max (atomicAggregateWordsInStmt aggregates body)
        (atomicAggregateWordsInExpr aggregates condition)
  | .forLoop init condition step body _ =>
      max (init.map (atomicAggregateWordsInStmt aggregates) |>.getD 0) <|
        max (condition.map (atomicAggregateWordsInExpr aggregates) |>.getD 0) <|
          max (step.map (atomicAggregateWordsInExpr aggregates) |>.getD 0)
            (atomicAggregateWordsInStmt aggregates body)
  | .switchStmt value body _ =>
      max (atomicAggregateWordsInExpr aggregates value)
        (atomicAggregateWordsInStmt aggregates body)
  | .caseLabel _ body _ | .defaultLabel body _ | .labeled _ body _ =>
      atomicAggregateWordsInStmt aggregates body
  | .breakStmt .. | .continueStmt .. | .gotoStmt .. => 0

def programAtomicAggregateWords (program : Program) : Nat :=
  let aggregates := program.aggregates
  let globals := program.globals.foldl (fun maximum global =>
    max maximum (atomicAggregateWordsInType aggregates global.type)) 0
  let declarations := program.declarations.foldl (fun maximum declaration =>
    let parameterMaximum := declaration.parameters.foldl (fun current parameter =>
      max current (atomicAggregateWordsInType aggregates parameter.type)) 0
    max maximum <| max (atomicAggregateWordsInType aggregates declaration.returnType)
      parameterMaximum) globals
  program.functions.foldl (fun maximum function =>
    let parameterMaximum := function.parameters.foldl (fun current parameter =>
      max current (atomicAggregateWordsInType aggregates parameter.type)) 0
    max maximum <| max (atomicAggregateWordsInType aggregates function.returnType) <|
      max parameterMaximum (atomicAggregateWordsInStmt aggregates function.body)) declarations

mutual
partial def exprLocalWords (aggregates : Array Aggregate) : Expr → Nat
  | .intLit .. | .variable .. | .sizeofExpr .. | .sizeofType .. | .alignofType .. => 0
  | .call _ args destination _ =>
      args.foldl (fun total arg => total + exprLocalWords aggregates arg)
        (destination.map (exprLocalWords aggregates) |>.getD 0)
  | .indirectCall callee args destination _ =>
      args.foldl (fun total arg => total + exprLocalWords aggregates arg)
        (exprLocalWords aggregates callee +
          (destination.map (exprLocalWords aggregates) |>.getD 0))
  | .assign target value _ | .compoundAssign _ target value _ |
      .comma target value _ | .binary _ target value _ | .subscript target value _ =>
      exprLocalWords aggregates target + exprLocalWords aggregates value
  | .conditional condition thenValue elseValue _ =>
      exprLocalWords aggregates condition + exprLocalWords aggregates thenValue +
        exprLocalWords aggregates elseValue
  | .unary _ value _ | .cast _ value _ | .member value _ _ _ |
      .postfix _ value _ | .prefix _ value _ => exprLocalWords aggregates value
  | .genericSelection _ associations _ =>
      associations.foldl (fun total association =>
        total + exprLocalWords aggregates association.2) 0
  | .compoundLiteral type initializer alignment _ =>
      let effectiveAlignment := max alignment (typeAlignmentFrom aggregates type)
      (effectiveAlignment - 1) + type.wordSize + initializerLocalWords aggregates initializer

partial def initializerLocalWords (aggregates : Array Aggregate) : Initializer Expr → Nat
  | .value value _ => exprLocalWords aggregates value
  | .stringLiteral .. => 0
  | .list elements _ => elements.foldl
      (fun total element => total + initializerLocalWords aggregates element.2) 0
end

partial def countLocals (aggregates : Array Aggregate) : Stmt → Nat
  | .block statements _ =>
      statements.foldl (fun total stmt => total + countLocals aggregates stmt) 0
  | .declarationGroup declarations _ =>
      declarations.foldl (fun total stmt => total + countLocals aggregates stmt) 0
  | .declaration type _ initializer alignment _ =>
      let effectiveAlignment := max alignment.value (typeAlignmentFrom aggregates type)
      (effectiveAlignment - 1) + type.wordSize +
        (initializer.map (initializerLocalWords aggregates) |>.getD 0)
  | .registerDeclaration type _ initializer _ =>
      let effectiveAlignment := typeAlignmentFrom aggregates type
      (effectiveAlignment - 1) + type.wordSize +
        (initializer.map (initializerLocalWords aggregates) |>.getD 0)
  | .staticDeclaration .. => 0
  | .externDeclaration .. | .functionDeclaration .. => 0
  | .expression value _ | .returnStmt value _ =>
      value.map (exprLocalWords aggregates) |>.getD 0
  | .ite condition thenBranch elseBranch _ =>
      exprLocalWords aggregates condition + countLocals aggregates thenBranch +
        (elseBranch.map (countLocals aggregates) |>.getD 0)
  | .whileLoop condition body _ =>
      exprLocalWords aggregates condition + countLocals aggregates body
  | .doWhileLoop body condition _ =>
      countLocals aggregates body + exprLocalWords aggregates condition
  | .forLoop init condition step body _ =>
      (init.map (countLocals aggregates) |>.getD 0) +
        (condition.map (exprLocalWords aggregates) |>.getD 0) +
        (step.map (exprLocalWords aggregates) |>.getD 0) + countLocals aggregates body
  | .switchStmt value body _ =>
      exprLocalWords aggregates value + countLocals aggregates body
  | .caseLabel _ body _ | .defaultLabel body _ => countLocals aggregates body
  | .labeled _ body _ => countLocals aggregates body
  | .breakStmt .. | .continueStmt .. | .gotoStmt .. => 0

mutual
partial def exprMaximumAlignment (aggregates : Array Aggregate) : Expr → Nat
  | .intLit .. | .variable .. | .sizeofExpr .. | .sizeofType .. | .alignofType .. => 1
  | .call _ args destination _ =>
      args.foldl (fun maximum arg => max maximum (exprMaximumAlignment aggregates arg))
        (destination.map (exprMaximumAlignment aggregates) |>.getD 1)
  | .indirectCall callee args destination _ =>
      args.foldl (fun maximum arg => max maximum (exprMaximumAlignment aggregates arg)) <|
        max (exprMaximumAlignment aggregates callee)
          (destination.map (exprMaximumAlignment aggregates) |>.getD 1)
  | .assign target value _ | .compoundAssign _ target value _ |
      .comma target value _ | .binary _ target value _ | .subscript target value _ =>
      max (exprMaximumAlignment aggregates target) (exprMaximumAlignment aggregates value)
  | .conditional condition thenValue elseValue _ =>
      max (exprMaximumAlignment aggregates condition) <|
        max (exprMaximumAlignment aggregates thenValue)
          (exprMaximumAlignment aggregates elseValue)
  | .unary _ value _ | .cast _ value _ | .member value _ _ _ |
      .postfix _ value _ | .prefix _ value _ => exprMaximumAlignment aggregates value
  | .genericSelection _ associations _ =>
      associations.foldl (fun maximum association =>
        max maximum (exprMaximumAlignment aggregates association.2)) 1
  | .compoundLiteral type initializer alignment _ =>
      max (max alignment (typeAlignmentFrom aggregates type))
        (initializerMaximumAlignment aggregates initializer)

partial def initializerMaximumAlignment (aggregates : Array Aggregate) : Initializer Expr → Nat
  | .value value _ => exprMaximumAlignment aggregates value
  | .stringLiteral .. => 1
  | .list elements _ => elements.foldl
      (fun maximum element => max maximum (initializerMaximumAlignment aggregates element.2)) 1
end

partial def statementMaximumAlignment (aggregates : Array Aggregate) : Stmt → Nat
  | .block statements _ | .declarationGroup statements _ =>
      statements.foldl (fun maximum stmt =>
        max maximum (statementMaximumAlignment aggregates stmt)) 1
  | .declaration type _ initializer alignment _ =>
      max (max alignment.value (typeAlignmentFrom aggregates type))
        (initializer.map (initializerMaximumAlignment aggregates) |>.getD 1)
  | .registerDeclaration type _ initializer _ =>
      max (typeAlignmentFrom aggregates type)
        (initializer.map (initializerMaximumAlignment aggregates) |>.getD 1)
  | .staticDeclaration type _ _ _ alignment _ | .externDeclaration type _ alignment _ =>
      max alignment.value (typeAlignmentFrom aggregates type)
  | .expression value _ | .returnStmt value _ =>
      value.map (exprMaximumAlignment aggregates) |>.getD 1
  | .ite condition thenBranch elseBranch _ =>
      max (exprMaximumAlignment aggregates condition) <|
        max (statementMaximumAlignment aggregates thenBranch)
          (elseBranch.map (statementMaximumAlignment aggregates) |>.getD 1)
  | .whileLoop condition body _ =>
      max (exprMaximumAlignment aggregates condition) (statementMaximumAlignment aggregates body)
  | .doWhileLoop body condition _ =>
      max (statementMaximumAlignment aggregates body) (exprMaximumAlignment aggregates condition)
  | .switchStmt value body _ =>
      max (exprMaximumAlignment aggregates value) (statementMaximumAlignment aggregates body)
  | .caseLabel _ body _ | .defaultLabel body _ | .labeled _ body _ =>
      statementMaximumAlignment aggregates body
  | .forLoop init condition step body _ =>
      max (init.map (statementMaximumAlignment aggregates) |>.getD 1) <|
        max (condition.map (exprMaximumAlignment aggregates) |>.getD 1) <|
          max (step.map (exprMaximumAlignment aggregates) |>.getD 1)
            (statementMaximumAlignment aggregates body)
  | _ => 1

partial def collectSourceLabels : Stmt → Array (String × Pos)
  | .block statements _ | .declarationGroup statements _ =>
      statements.foldl (fun labels stmt => labels ++ collectSourceLabels stmt) #[]
  | .ite _ thenBranch elseBranch _ =>
      collectSourceLabels thenBranch ++
        (elseBranch.map collectSourceLabels |>.getD #[])
  | .whileLoop _ body _ | .doWhileLoop body _ _ => collectSourceLabels body
  | .forLoop init _ _ body _ =>
      (init.map collectSourceLabels |>.getD #[]) ++ collectSourceLabels body
  | .switchStmt _ body _ | .caseLabel _ body _ | .defaultLabel body _ =>
      collectSourceLabels body
  | .labeled name body pos => #[(name, pos)] ++ collectSourceLabels body
  | _ => #[]

partial def collectSourceGotos : Stmt → Array (String × Pos)
  | .block statements _ | .declarationGroup statements _ =>
      statements.foldl (fun gotos stmt => gotos ++ collectSourceGotos stmt) #[]
  | .ite _ thenBranch elseBranch _ =>
      collectSourceGotos thenBranch ++
        (elseBranch.map collectSourceGotos |>.getD #[])
  | .whileLoop _ body _ | .doWhileLoop body _ _ => collectSourceGotos body
  | .forLoop init _ _ body _ =>
      (init.map collectSourceGotos |>.getD #[]) ++ collectSourceGotos body
  | .switchStmt _ body _ | .caseLabel _ body _ | .defaultLabel body _ =>
      collectSourceGotos body
  | .labeled _ body _ => collectSourceGotos body
  | .gotoStmt name pos => #[(name, pos)]
  | _ => #[]

partial def collectSwitchLabels : Stmt → Array (Option Int × Pos)
  | .block statements _ | .declarationGroup statements _ =>
      statements.foldl (fun labels stmt => labels ++ collectSwitchLabels stmt) #[]
  | .ite _ thenBranch elseBranch _ =>
      collectSwitchLabels thenBranch ++
        (elseBranch.map collectSwitchLabels |>.getD #[])
  | .whileLoop _ body _ | .doWhileLoop body _ _ => collectSwitchLabels body
  | .forLoop init _ _ body _ =>
      (init.map collectSwitchLabels |>.getD #[]) ++ collectSwitchLabels body
  | .switchStmt .. => #[]
  | .caseLabel value body pos =>
      #[(some value, pos)] ++ collectSwitchLabels body
  | .defaultLabel body pos => #[(none, pos)] ++ collectSwitchLabels body
  | .labeled _ body _ => collectSwitchLabels body
  | _ => #[]

partial def containsReturn : Stmt → Bool
  | .block statements _ | .declarationGroup statements _ =>
      statements.any containsReturn
  | .ite _ thenBranch elseBranch _ =>
      containsReturn thenBranch || (elseBranch.map containsReturn |>.getD false)
  | .whileLoop _ body _ | .doWhileLoop body _ _ => containsReturn body
  | .forLoop init _ _ body _ =>
      (init.map containsReturn |>.getD false) || containsReturn body
  | .switchStmt _ body _ | .caseLabel _ body _ | .defaultLabel body _ |
      .labeled _ body _ => containsReturn body
  | .returnStmt .. => true
  | _ => false

private partial def collectLocalDeclaredNames : Stmt → List String
  | .block statements _ | .declarationGroup statements _ =>
      statements.foldl (fun acc stmt => collectLocalDeclaredNames stmt ++ acc) []
  | .declaration _ name _ _ _ | .registerDeclaration _ name _ _
  | .staticDeclaration _ name _ _ _ _ | .externDeclaration _ name _ _ => [name]
  | .ite _ thenBranch elseBranch _ =>
      collectLocalDeclaredNames thenBranch ++
        (elseBranch.map collectLocalDeclaredNames |>.getD [])
  | .whileLoop _ body _ | .doWhileLoop body _ _ | .switchStmt _ body _
  | .caseLabel _ body _ | .defaultLabel body _ | .labeled _ body _ =>
      collectLocalDeclaredNames body
  | .forLoop init _ _ body _ =>
      (init.map collectLocalDeclaredNames |>.getD []) ++ collectLocalDeclaredNames body
  | _ => []

private def shadowingObjectNames (program : Program) (function : Function) : List String :=
  let paramNames := function.parameters.toList.map fun p => p.name
  let localNames := collectLocalDeclaredNames function.body
  let globalNames := program.globals.toList.filterMap fun g =>
    if g.linkage == .external || g.translationUnit == function.translationUnit then some g.name
    else none
  paramNames ++ localNames ++ globalNames

mutual
partial def exprSpills (directCallWords : String → Nat)
    (indirectCallWords maxAtomicWords : Nat) : Expr → Nat
  | .intLit .. => 0
  | .variable .. => if maxAtomicWords > 0 then maxAtomicWords + 1 else 0
  | .call name args destination _ =>
      let nested := args.foldl
        (fun maximum arg =>
          max maximum (exprSpills directCallWords indirectCallWords maxAtomicWords arg))
        (destination.map (exprSpills directCallWords indirectCallWords maxAtomicWords) |>.getD 0)
      if (atomicBuiltin? name).isSome && destination.isNone then
        max 64 (17 + 2 * maxAtomicWords) + nested
      else if name == "computer" && destination.isNone then 3 + nested
      else if destination.isSome then directCallWords name + 17 + nested
      else directCallWords name + nested
  | .indirectCall callee args destination _ =>
      let nested := args.foldl
        (fun maximum arg =>
          max maximum (exprSpills directCallWords indirectCallWords maxAtomicWords arg))
        (max (exprSpills directCallWords indirectCallWords maxAtomicWords callee)
          (destination.map (exprSpills directCallWords indirectCallWords maxAtomicWords) |>.getD 0))
      (if destination.isSome then indirectCallWords + 17 else indirectCallWords + 1) + nested
  | .assign target value _ =>
      let assignOverhead := if maxAtomicWords > 0 then 5 + maxAtomicWords else 5
      assignOverhead + max (exprSpills directCallWords indirectCallWords maxAtomicWords value)
        (exprSpills directCallWords indirectCallWords maxAtomicWords target)
  | .compoundAssign _ target value _ =>
      20 + max (exprSpills directCallWords indirectCallWords maxAtomicWords value)
        (exprSpills directCallWords indirectCallWords maxAtomicWords target)
  | .conditional condition thenValue elseValue _ =>
      max (exprSpills directCallWords indirectCallWords maxAtomicWords condition) <|
        max (exprSpills directCallWords indirectCallWords maxAtomicWords thenValue)
          (exprSpills directCallWords indirectCallWords maxAtomicWords elseValue)
  | .comma lhs rhs _ =>
      max (exprSpills directCallWords indirectCallWords maxAtomicWords lhs)
        (exprSpills directCallWords indirectCallWords maxAtomicWords rhs)
  | .unary op value _ =>
      let inner := exprSpills directCallWords indirectCallWords maxAtomicWords value
      match op with
      | .neg => max 2 inner
      | .addressOf => 4 + inner
      | .dereference => max (if maxAtomicWords > 0 then maxAtomicWords + 1 else 0) inner
      | _ => inner
  | .cast _ value _ => exprSpills directCallWords indirectCallWords maxAtomicWords value
  | .genericSelection _ associations _ =>
      associations.foldl (fun maximum association =>
        max maximum (exprSpills directCallWords indirectCallWords maxAtomicWords association.2)) 0
  | .subscript base index _ =>
      let inner := 6 + max (exprSpills directCallWords indirectCallWords maxAtomicWords base)
        (exprSpills directCallWords indirectCallWords maxAtomicWords index)
      max (if maxAtomicWords > 0 then maxAtomicWords + 1 else 0) inner
  | .member base _ _ _ =>
      let inner := 4 + exprSpills directCallWords indirectCallWords maxAtomicWords base
      max (if maxAtomicWords > 0 then maxAtomicWords + 1 else 0) inner
  | .compoundLiteral _ initializer _ _ =>
      let inner := initializerSpills directCallWords indirectCallWords maxAtomicWords initializer
      max (if maxAtomicWords > 0 then maxAtomicWords + 1 else 0) inner
  | .sizeofExpr .. | .sizeofType .. | .alignofType .. => 0
  | .postfix _ target _ | .prefix _ target _ =>
      12 + exprSpills directCallWords indirectCallWords maxAtomicWords target
  | .binary op lhs rhs _ =>
      if op == .logicalAnd || op == .logicalOr then
        max (exprSpills directCallWords indirectCallWords maxAtomicWords lhs)
          (exprSpills directCallWords indirectCallWords maxAtomicWords rhs)
      else
        -- Integer unsigned arithmetic temporarily changes the architectural U
        -- flag and therefore preserves both operands and the result.  Reserve
        -- the same eight-word window for every non-short-circuit binary form
        -- so nested expressions cannot alias that state.
        max (exprSpills directCallWords indirectCallWords maxAtomicWords lhs)
          (8 + exprSpills directCallWords indirectCallWords maxAtomicWords rhs)

partial def initializerSpills (directCallWords : String → Nat)
    (indirectCallWords maxAtomicWords : Nat) : Initializer Expr → Nat
  | .value value _ => 5 + exprSpills directCallWords indirectCallWords maxAtomicWords value
  | .stringLiteral .. => 0
  | .list elements _ => elements.foldl (fun maximum element =>
      max maximum (initializerSpills directCallWords indirectCallWords maxAtomicWords element.2)) 0
end

partial def stmtSpills (directCallWords : String → Nat)
    (indirectCallWords maxAtomicWords : Nat) : Stmt → Nat
  | .block statements _ => statements.foldl
      (fun maximum stmt =>
        max maximum (stmtSpills directCallWords indirectCallWords maxAtomicWords stmt)) 0
  | .declarationGroup declarations _ => declarations.foldl
      (fun maximum stmt =>
        max maximum (stmtSpills directCallWords indirectCallWords maxAtomicWords stmt)) 0
  | .declaration _ _ initializer _ _ | .registerDeclaration _ _ initializer _ =>
      initializer.map (initializerSpills directCallWords indirectCallWords maxAtomicWords) |>.getD 0
  | .staticDeclaration .. => 0
  | .externDeclaration .. | .functionDeclaration .. => 0
  | .expression value _ =>
      value.map (exprSpills directCallWords indirectCallWords maxAtomicWords) |>.getD 0
  | .returnStmt value _ =>
      4 + (value.map (exprSpills directCallWords indirectCallWords maxAtomicWords) |>.getD 0)
  | .ite condition thenBranch elseBranch _ =>
      max (exprSpills directCallWords indirectCallWords maxAtomicWords condition) <|
        max (stmtSpills directCallWords indirectCallWords maxAtomicWords thenBranch)
          (elseBranch.map (stmtSpills directCallWords indirectCallWords maxAtomicWords) |>.getD 0)
  | .whileLoop condition body _ =>
      max (exprSpills directCallWords indirectCallWords maxAtomicWords condition)
        (stmtSpills directCallWords indirectCallWords maxAtomicWords body)
  | .doWhileLoop body condition _ =>
      max (stmtSpills directCallWords indirectCallWords maxAtomicWords body)
        (exprSpills directCallWords indirectCallWords maxAtomicWords condition)
  | .forLoop init condition step body _ =>
      let expressionMaximum := [condition, step].foldl
        (fun maximum value => max maximum
          (value.map (exprSpills directCallWords indirectCallWords maxAtomicWords) |>.getD 0)) 0
      max (init.map (stmtSpills directCallWords indirectCallWords maxAtomicWords) |>.getD 0) <|
        max expressionMaximum
          (stmtSpills directCallWords indirectCallWords maxAtomicWords body)
  | .switchStmt value body _ =>
      max (1 + exprSpills directCallWords indirectCallWords maxAtomicWords value)
        (stmtSpills directCallWords indirectCallWords maxAtomicWords body)
  | .caseLabel _ body _ | .defaultLabel body _ =>
      stmtSpills directCallWords indirectCallWords maxAtomicWords body
  | .labeled _ body _ => stmtSpills directCallWords indirectCallWords maxAtomicWords body
  | .breakStmt .. | .continueStmt .. | .gotoStmt .. => 0

def isInlineDefinition (program : Program) (function : Function) : Bool :=
  if function.linkage != .external || !function.specifiers.isInline ||
      function.explicitExtern then false
  else
    (program.declarations.filter fun declaration =>
      declaration.fileScope && declaration.name == function.name &&
        declaration.translationUnit == function.translationUnit).all fun declaration =>
      declaration.specifiers.isInline && !declaration.explicitExtern

def effectiveNoreturn (program : Program) (function : Function) : Bool :=
  function.specifiers.isNoreturn || program.declarations.any fun declaration =>
    declarationFunctionIdentity declaration function && declaration.specifiers.isNoreturn

def linkedFunctionName (function : Function) (inlineDefinition : Bool) : String :=
  if function.linkage == .internal then
    s!"__jmc.tu{function.translationUnit}.{function.name}"
  else if inlineDefinition then
    s!"__jmc.inline.tu{function.translationUnit}.{function.name}"
  else function.name

structure RemoteInvocationInfo where
  hasRemoteCalls : Bool := false
  hasRemoteIndirectCalls : Bool := false
  directRemoteCalls : List (Nat × String) := []
  addressTakenFunctions : List (Nat × String) := []
deriving Repr, Inhabited

private def RemoteInvocationInfo.merge (a b : RemoteInvocationInfo) : RemoteInvocationInfo := {
  hasRemoteCalls := a.hasRemoteCalls || b.hasRemoteCalls
  hasRemoteIndirectCalls := a.hasRemoteIndirectCalls || b.hasRemoteIndirectCalls
  directRemoteCalls := a.directRemoteCalls ++ b.directRemoteCalls
  addressTakenFunctions := a.addressTakenFunctions ++ b.addressTakenFunctions
}

private partial def collectRemoteConstInit (tu : Nat) :
    Initializer ConstantInitializer → RemoteInvocationInfo
  | .value (.functionDesignator name _) _ => { addressTakenFunctions := [(tu, name)] }
  | .value _ _ | .stringLiteral .. => {}
  | .list elements _ =>
      elements.foldl (fun acc el => acc.merge (collectRemoteConstInit tu el.2)) {}

mutual
private partial def collectRemoteExpr (tu : Nat) (shadowed : List String) :
    Expr → RemoteInvocationInfo
  | .intLit .. | .sizeofExpr .. | .sizeofType .. | .alignofType .. => {}
  | .variable name _ => { addressTakenFunctions := [(tu, name)] }
  | .call name args destination _ =>
      let base : RemoteInvocationInfo :=
        match destination with
        | some dest =>
            let isIndirect := shadowed.contains name
            ({ hasRemoteCalls := true
               hasRemoteIndirectCalls := isIndirect
               directRemoteCalls := if isIndirect then [] else [(tu, name)]
               addressTakenFunctions := [] } : RemoteInvocationInfo).merge
              (collectRemoteExpr tu shadowed dest)
        | none => {}
      args.foldl (fun acc arg => acc.merge (collectRemoteExpr tu shadowed arg)) base
  | .indirectCall callee args destination _ =>
      let base : RemoteInvocationInfo :=
        match destination with
        | some dest =>
            ({ hasRemoteCalls := true, hasRemoteIndirectCalls := true } : RemoteInvocationInfo).merge
              (collectRemoteExpr tu shadowed dest)
        | none => {}
      let withCallee := base.merge (collectRemoteExpr tu shadowed callee)
      args.foldl (fun acc arg => acc.merge (collectRemoteExpr tu shadowed arg)) withCallee
  | .assign target value _ | .compoundAssign _ target value _ |
      .comma target value _ | .binary _ target value _ | .subscript target value _ =>
      (collectRemoteExpr tu shadowed target).merge (collectRemoteExpr tu shadowed value)
  | .conditional cond t e _ =>
      ((collectRemoteExpr tu shadowed cond).merge (collectRemoteExpr tu shadowed t)).merge
        (collectRemoteExpr tu shadowed e)
  | .unary _ value _ | .cast _ value _ | .member value _ _ _ |
      .postfix _ value _ | .prefix _ value _ =>
      collectRemoteExpr tu shadowed value
  | .genericSelection control associations _ =>
      associations.foldl (fun acc assoc => acc.merge (collectRemoteExpr tu shadowed assoc.2))
        (collectRemoteExpr tu shadowed control)
  | .compoundLiteral _ initializer _ _ => collectRemoteInit tu shadowed initializer

private partial def collectRemoteInit (tu : Nat) (shadowed : List String) :
    Initializer Expr → RemoteInvocationInfo
  | .value value _ => collectRemoteExpr tu shadowed value
  | .stringLiteral .. => {}
  | .list elements _ =>
      elements.foldl (fun acc el => acc.merge (collectRemoteInit tu shadowed el.2)) {}
end

private partial def collectRemoteStmt (tu : Nat) (shadowed : List String) :
    Stmt → RemoteInvocationInfo
  | .block stmts _ | .declarationGroup stmts _ =>
      stmts.foldl (fun acc s => acc.merge (collectRemoteStmt tu shadowed s)) {}
  | .declaration _ _ init _ _ | .registerDeclaration _ _ init _ =>
      init.map (collectRemoteInit tu shadowed) |>.getD {}
  | .staticDeclaration _ _ _ init _ _ =>
      init.map (collectRemoteConstInit tu) |>.getD {}
  | .externDeclaration .. | .functionDeclaration .. | .breakStmt .. |
      .continueStmt .. | .gotoStmt .. => {}
  | .expression value _ | .returnStmt value _ =>
      value.map (collectRemoteExpr tu shadowed) |>.getD {}
  | .ite cond t e _ =>
      ((collectRemoteExpr tu shadowed cond).merge (collectRemoteStmt tu shadowed t)).merge
        (e.map (collectRemoteStmt tu shadowed) |>.getD {})
  | .whileLoop cond body _ | .doWhileLoop body cond _ =>
      (collectRemoteExpr tu shadowed cond).merge (collectRemoteStmt tu shadowed body)
  | .forLoop init cond step body _ =>
      let a := init.map (collectRemoteStmt tu shadowed) |>.getD {}
      let b := cond.map (collectRemoteExpr tu shadowed) |>.getD {}
      let c := step.map (collectRemoteExpr tu shadowed) |>.getD {}
      ((a.merge b).merge c).merge (collectRemoteStmt tu shadowed body)
  | .switchStmt value body _ =>
      (collectRemoteExpr tu shadowed value).merge (collectRemoteStmt tu shadowed body)
  | .caseLabel _ body _ | .defaultLabel body _ | .labeled _ body _ =>
      collectRemoteStmt tu shadowed body

def collectRemoteInvocationInfo (program : Program) : RemoteInvocationInfo :=
  let fromGlobals := program.globals.foldl (fun acc global =>
    match global.initializer with
    | some init => acc.merge (collectRemoteConstInit global.translationUnit init)
    | none => acc) {}
  program.functions.foldl (fun acc fn =>
    let shadowed := shadowingObjectNames program fn
    acc.merge (collectRemoteStmt fn.translationUnit shadowed fn.body)) fromGlobals

private def referenceResolvesToFunction (functions : Array FunctionInfo)
    (tu : Nat) (name : String) (target : FunctionInfo) : Bool :=
  match functions.toList.find? fun info =>
      info.function.name == name && info.function.linkage == .internal &&
        info.function.translationUnit == tu with
  | some internal => internal.id == target.id
  | none =>
      match functions.toList.find? fun info =>
          info.function.name == name && info.function.linkage == .external &&
            !info.inlineDefinition with
      | some ext => ext.id == target.id
      | none => false

def validateProgram (program : Program) (file : String) :
    Except CompileError (Array FunctionInfo × Array GlobalInfo × FunctionInfo × Bool) := do
  let err (pos : Pos) (message : String) : CompileError :=
    { file := effectiveErrorFile file pos, pos := pos, message := message }
  let sameParameters (lhs rhs : Array Parameter) : Bool :=
    lhs.size == rhs.size && (List.zip lhs.toList rhs.toList).all fun pair =>
      pair.1.type.toRValue == pair.2.type.toRValue
  let mut priorDeclarations : Array FunctionDeclaration := #[]
  for declaration in program.declarations do
    if declaration.name == "main" && declaration.specifiers != {} then
      throw (err declaration.pos "function specifiers are not permitted on main")
    if declaration.specifiers.isInline && declaration.linkage == .external &&
        !(program.functions.any fun function =>
          function.name == declaration.name &&
            function.translationUnit == declaration.translationUnit &&
            function.linkage == .external) then
      throw (err declaration.pos
        s!"external inline function '{declaration.name}' must be defined in the same translation unit")
    if (priorDeclarations.toList.find? fun prior =>
        prior.name == declaration.name &&
          prior.translationUnit == declaration.translationUnit &&
          prior.linkage != declaration.linkage).isSome then
      throw (err declaration.pos s!"conflicting linkage for function '{declaration.name}'")
    match priorDeclarations.toList.find? fun prior =>
        functionDeclarationIdentity prior declaration with
    | some prior =>
        if prior.returnType.toRValue != declaration.returnType.toRValue ||
            !sameParameters prior.parameters declaration.parameters then
          throw (err declaration.pos s!"conflicting declarations for function '{declaration.name}'")
    | none => priorDeclarations := priorDeclarations.push declaration
    if (program.functions.toList.find? fun function =>
        function.name == declaration.name &&
          function.translationUnit == declaration.translationUnit &&
          function.linkage != declaration.linkage).isSome then
      throw (err declaration.pos s!"conflicting linkage for function '{declaration.name}'")
    match program.functions.toList.find? fun function =>
        declarationFunctionIdentity declaration function with
    | some function =>
        if function.returnType.toRValue != declaration.returnType.toRValue ||
            !sameParameters function.parameters declaration.parameters then
          throw (err declaration.pos
            s!"declaration of '{declaration.name}' does not match its definition")
    | none => pure ()
  let mut functions := #[]
  let callWordsForFunction (function : Function) : Nat :=
    localCallTemporaryWords function.returnType
      (function.parameters.map fun parameter => parameter.type)
  let callWordsForDeclaration (declaration : FunctionDeclaration) : Nat :=
    localCallTemporaryWords declaration.returnType
      (declaration.parameters.map fun parameter => parameter.type)
  let indirectCallWords :=
    max (program.functions.foldl (fun maximum function =>
          max maximum (callWordsForFunction function)) 0)
      (program.declarations.foldl (fun maximum declaration =>
          max maximum (callWordsForDeclaration declaration)) 0)
  let aggregateAlignment := program.aggregates.foldl
    (fun maximum aggregate => max maximum aggregate.alignment) 1
  let globalAlignment := program.globals.foldl
    (fun maximum global => max maximum global.alignment.value) 1
  let functionAlignment := program.functions.foldl
    (fun maximum function =>
      max maximum (statementMaximumAlignment program.aggregates function.body)) 1
  let programAlignment := max aggregateAlignment (max globalAlignment functionAlignment)
  let maxAtomicWords := programAtomicAggregateWords program
  let atomicAggregateSpillWords :=
    match maxAtomicWords with
    | 0 => 0
    | words => 3 * words + 3
  for function in program.functions do
    let inlineDefinition := isInlineDefinition program function
    let noreturn := effectiveNoreturn program function
    if function.name == "main" && function.specifiers != {} then
      throw (err function.pos "function specifiers are not permitted on main")
    if (functions.toList.find? fun info =>
        info.function.name == function.name &&
          info.function.translationUnit == function.translationUnit &&
          info.function.linkage != function.linkage).isSome then
      throw (err function.pos s!"conflicting linkage for function '{function.name}'")
    if (functions.toList.find? fun info =>
        info.function.name == function.name &&
          info.function.linkage == function.linkage &&
          info.function.translationUnit == function.translationUnit).isSome then
      throw (err function.pos s!"duplicate function definition '{function.name}'")
    if function.linkage == .external then
      match functions.toList.find? fun info =>
          info.function.name == function.name && info.function.linkage == .external with
      | some prior =>
          if prior.function.returnType.toRValue != function.returnType.toRValue ||
              !sameParameters prior.function.parameters function.parameters then
            throw (err function.pos s!"conflicting definitions for function '{function.name}'")
          if !prior.inlineDefinition && !inlineDefinition then
            throw (err function.pos
              s!"duplicate external definition of function '{function.name}'")
      | none => pure ()
    if noreturn && containsReturn function.body then
      throw (err function.pos
        s!"_Noreturn function '{function.name}' contains a return statement")
    if function.parameters.size > 31 then
      throw (err function.pos "at most 31 parameters are supported")
    match function.returnType.toRValue with
    | .array .. =>
        throw (err function.pos "functions cannot return arrays")
    | aggregate@(.structType ..) | aggregate@(.unionType ..) =>
        let returnWords := aggregateWordSize program.aggregates aggregate
        if returnWords == 0 then
          throw (err function.pos "function return type is an incomplete aggregate")
        if returnWords > 1023 then
          throw (err function.pos "function return type exceeds the MDP ADDR length field")
    | _ => pure ()
    let mut parameterNames : List String := []
    for parameter in function.parameters do
      if parameter.type.wordSize > 1023 then
        throw (err parameter.pos "parameter exceeds the MDP ADDR length field")
      if parameterNames.contains parameter.name then
        throw (err parameter.pos s!"duplicate parameter name '{parameter.name}'")
      parameterNames := parameter.name :: parameterNames
    let sourceLabels := collectSourceLabels function.body
    let mut seenSourceLabels : List String := []
    for (name, pos) in sourceLabels do
      if seenSourceLabels.contains name then
        throw (err pos s!"duplicate label '{name}' in function '{function.name}'")
      seenSourceLabels := name :: seenSourceLabels
    for (name, pos) in collectSourceGotos function.body do
      unless seenSourceLabels.contains name do
        throw (err pos s!"goto to undefined label '{name}' in function '{function.name}'")
    let locals := countLocals program.aggregates function.body
    let shadowed := shadowingObjectNames program function
    let directCallWords (name : String) : Nat :=
      if name == "computer" || name == "computers" then 0
      else
        let internal := program.functions.toList.find? fun candidate =>
          candidate.name == name && candidate.linkage == .internal &&
            candidate.translationUnit == function.translationUnit
        let external := program.functions.toList.find? fun candidate =>
          candidate.name == name && candidate.linkage == .external &&
            !isInlineDefinition program candidate
        match internal.orElse (fun _ => external) with
        | some target =>
            if shadowed.contains name then
              max (callWordsForFunction target) indirectCallWords
            else
              callWordsForFunction target
        | none => indirectCallWords
    let spills := stmtSpills directCallWords indirectCallWords maxAtomicWords function.body +
      atomicAggregateSpillWords
    let hiddenResultWords := if function.returnType.toRValue.isAggregate then 1 else 0
    let layout := parameterLayout program.aggregates function.returnType
      (function.parameters.map fun parameter => parameter.type)
    let rawFrameSize := 1 + hiddenResultWords + layout.words + locals + spills
    let frameSize := alignUp rawFrameSize programAlignment
    functions := functions.push {
      function := function
      linkName := linkedFunctionName function inlineDefinition
      inlineDefinition := inlineDefinition
      effectiveNoreturn := noreturn
      id := functions.size
      parameterSlots := layout.slots
      parameterStorageWords := layout.words
      localCount := locals
      spillCount := spills
      frameSize := frameSize }
  let remoteInfo := collectRemoteInvocationInfo program
  functions := functions.map fun info =>
    let directlyCalled := remoteInfo.directRemoteCalls.any fun (tu, name) =>
      referenceResolvesToFunction functions tu name info
    let indirectlyCallable := remoteInfo.hasRemoteIndirectCalls &&
      remoteInfo.addressTakenFunctions.any fun (tu, name) =>
        referenceResolvesToFunction functions tu name info
    { info with remotelyCallable := directlyCalled || indirectlyCallable }
  if functions.size > 64 then
    throw { file := file, pos := default, message := "MDP CALL vector supports at most 64 functions" }
  match functions.toList.find? fun info =>
      info.function.name == "main" && info.function.linkage == .internal with
  | some info =>
      throw (err info.function.pos "main must have external linkage")
  | none => pure ()
  let main ← match functions.toList.find? fun info =>
      info.function.name == "main" && info.function.linkage == .external &&
        !info.inlineDefinition with
    | some info => pure info
    | none => throw { file := file, pos := default, message := "program has no main function" }
  if !main.function.parameters.isEmpty then
    throw (err main.function.pos "main must not take parameters")
  if main.function.returnType.stripTopQualifiers != .int then
    throw (err main.function.pos "main must return int")
  let mut globals := #[]
  let mut nextGlobalSlot := 0
  for global in program.globals do
    if (program.globals.toList.find? fun prior =>
        prior.name == global.name &&
          prior.translationUnit == global.translationUnit &&
          prior.linkage != global.linkage).isSome then
      throw (err global.pos s!"conflicting linkage for global '{global.name}'")
  for declaration in program.globals do
    for prior in program.globals do
      if globalIdentity prior declaration &&
          prior.isThreadLocal != declaration.isThreadLocal then
        throw (err declaration.pos
          s!"declarations of global '{declaration.name}' disagree on '_Thread_local'")
      if globalIdentity prior declaration && prior.alignment.specified &&
          declaration.alignment.specified &&
          prior.alignment.value != declaration.alignment.value then
        throw (err declaration.pos
          s!"declaration of global '{declaration.name}' has a conflicting alignment")
    if declaration.declarationOnly then
      match program.globals.toList.find? fun definition =>
          !definition.declarationOnly && globalIdentity declaration definition with
      | some definition =>
          if definition.type != declaration.type then
            throw (err declaration.pos
              s!"extern declaration of '{declaration.name}' has a conflicting type")
      | none =>
          for prior in program.globals do
            if prior.declarationOnly && globalIdentity prior declaration &&
                prior.type != declaration.type then
              throw (err declaration.pos
                s!"extern declaration of '{declaration.name}' has a conflicting type")
  let mut processedGlobals : Array Global := #[]
  for global in program.globals do
    if global.declarationOnly then continue
    if !global.type.isObjectType then
      throw (err global.pos "global has an incomplete object type")
    if global.type.wordSize > 1023 then
      throw (err global.pos "global object exceeds the MDP ADDR length field")
    if processedGlobals.any fun prior => globalIdentity prior global then continue
    let group := program.globals.filter fun candidate =>
      !candidate.declarationOnly && globalIdentity candidate global
    for candidate in group do
      if candidate.type != global.type then
        throw (err candidate.pos s!"conflicting declarations for global '{global.name}'")
    if global.linkage == .external &&
        group.any fun candidate => candidate.translationUnit != global.translationUnit then
      throw (err global.pos s!"duplicate external global definition '{global.name}'")
    let initialized := group.filter fun candidate => candidate.hasInitializer
    if initialized.size > 1 then
      throw (err initialized[1]!.pos
        s!"duplicate initialized global definition '{global.name}'")
    let allDeclarations := program.globals.filter fun candidate =>
      globalIdentity candidate global
    let explicitAlignments := allDeclarations.filter fun candidate =>
      candidate.alignment.specified
    let definitionAlignment :=
      match initialized[0]? with
      | some definition => definition.alignment
      | none =>
          (group.find? fun candidate => candidate.alignment.specified).map
            (fun candidate => candidate.alignment) |>.getD {}
    if !definitionAlignment.specified && !explicitAlignments.isEmpty then
      throw (err explicitAlignments[0]!.pos
        s!"definition of global '{global.name}' has no alignment specifier")
    for declaration in explicitAlignments do
      if declaration.alignment.value != definitionAlignment.value then
        throw (err declaration.pos
          s!"declaration of global '{global.name}' has a conflicting alignment")
    let representativeBase := initialized[0]?.getD global
    let representative := { representativeBase with alignment := definitionAlignment }
    processedGlobals := processedGlobals.push representative
    if (functions.toList.find? fun info =>
        info.function.name == representative.name &&
          ((info.function.linkage == .external && representative.linkage == .external) ||
           info.function.translationUnit == representative.translationUnit)).isSome then
      throw (err representative.pos s!"global '{representative.name}' conflicts with a function")
    nextGlobalSlot := alignUp nextGlobalSlot representative.alignment.value
    if nextGlobalSlot + representative.type.wordSize > codeBase - globalBase then
      throw (err representative.pos "global data would overlap the protected code image")
    globals := globals.push { global := representative, slot := nextGlobalSlot }
    nextGlobalSlot := nextGlobalSlot + representative.type.wordSize
  pure (functions, globals, main, remoteInfo.hasRemoteCalls)

end JMachineC
