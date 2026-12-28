# Statements and Control Flow

Status: `stable`, with `eval` details still partly `provisional`

Primary implementation source:

- `phases/parser/bwsl_parser_soa.cpp`

## Blocks

Blocks are delimited by braces and contain zero or more statements:

```bwsl
{
    statement;
    other_statement;
}
```

## Core Statements

The current parser accepts:

- variable declarations
- `const` declarations
- expression statements
- `if` / `else`
- `for`
- `foreach`
- `loop`
- `switch`
- `return`
- `break`
- `skip`
- `discard`
- `eval` forms

`skip` is the language's continue-like control-flow statement.

## If Statements

The parser supports:

- block bodies
- single-statement bodies without braces
- chained `else if`

`@branch` or `@flatten` before `if` says how the branch should be compiled:

```bwsl
@branch if (h > 0.0) {
    float t = -b - sqrt(h);
    if (t > 0.001 && t < best) { best = t; }
}
```

- `@branch` keeps a real branch, so a wave whose lanes all skip the body
  skips its work. The selection is marked `DontFlatten` (`[branch]` in HLSL,
  `[[dont_flatten]]` in GLSL where `GL_EXT_control_flow_attributes` exists).
  Because some drivers ignore that, AMD's among them, the
  `enforce-branch-hints` optimization (on by default; see `--optimizations`)
  also makes `&&` and `||` in the condition and body branch on every
  operand, and keeps values assigned in the body and read after it in
  one-element local arrays, stored only where they change: a compiler can't
  evaluate those unconditionally.
- `@flatten` marks the selection `Flatten` (`[flatten]` in HLSL).

Both are hints and never change results. GLSL ES, Metal and WGSL output has no
equivalent; there `@branch` keeps only the code shape. Whether `@branch` helps
depends on the GPU and the data: a ray tracer's sphere tests ran 20% faster
with it on an AMD iGPU, and within 2% either way on an NVIDIA RTX 4060 Ti.

## Return Variants

The current syntax surface includes:

- `return;`
- `return expr;`
- `return if (cond);`
- `return expr if (cond);`

These conditional return forms are real parser syntax and should be treated as
part of the current language.

## Break and Skip Variants

The parser supports:

- `break;`
- `break if (cond);`
- `skip;`
- `skip if (cond);`

Inside a loop, `break` exits the innermost loop and `skip` transfers to its
continuation, including when written in a switch arm. Outside a loop,
`break` can end the current switch arm early. These statements can only
target constructs in the same function or method.

## For and Foreach

The current parser accepts several loop families:

- C-style loops
  ```bwsl
  for (int i = 0; i < n; i++) { ... }
  ```
- while loops
  ```bwsl
  while (cond) { ... }
  ```
- range loops
  ```bwsl
  for (i in 0..n) { ... }
  for (i in 0..=n) { ... }
  for (i in 0..n by 4) { ... }
  ```
- collection loops
  ```bwsl
  for (item in values) { ... }
  for (values) { ... } // implicit `it`
  ```
- multi-range `foreach`
  ```bwsl
  foreach (x in 0..w, y in 0..h) { ... }
  ```

A runtime collection loop visits the elements of a fixed-size array in
row-major order. It evaluates the collection expression once. Each iteration
binds a copy of the current element to the iterator name or to `it` when
the name is omitted. Assigning to the iterator leaves the original element
unchanged. The iterator is in scope only inside the body, even if its name
is also the name of the array.

Range bounds and steps must be scalar `int` or `uint` values. A declared
iterator, as in `for (uint i in 0..4)`, has the written type. Otherwise the
iterator takes the type of the end expression. Both bounds are converted
to the iterator type. The step keeps its own sign so that a negative step
can count down over unsigned values.

A range evaluates and captures its start, end and step once on entry, in that
order. The default step is one. Positive steps visit increasing values and
negative signed steps visit decreasing values; a runtime-computed step follows
the same rule as a literal. `..` excludes the endpoint and `..=` includes it
when reached. A zero step performs no iterations. A step whose direction does
not approach the endpoint likewise performs no iterations. Changing the
original bound or step variables in the body does not change the captured
range. Iteration stops if its next addition would wrap the iterator's integer
type, including at an inclusive type-limit endpoint.

## Loop

The current parser accepts:

- counted loop: `loop (count) { ... }`
- indefinite loop: `loop { ... }`
- post-condition form: `loop { ... } until (cond)`

A runtime counted loop evaluates its `int` or `uint` count once on entry.
A zero or negative count runs no iterations. A counted loop may also have
an `until` condition, which can stop it early. The scalar condition is
checked after each iteration, including one ended by `skip`. A `break`
or `return` exits without evaluating that condition.

## Switch

The current parser accepts:

- `switch (expr) { ... }`
- `case` labels with one or more comma-separated values
- `default`

Each arm ends at the next label or the closing brace. There is no implicit
fallthrough. Use `case 1, 2:` to share a body between two values. An empty
arm is valid and runs no statements.

The selector must be an `int`, `uint` or enum value, and case labels must be
integer, enum or bool constants. Constant expressions such as `case 1u + 2u:`
are allowed. Labels must be distinct after evaluation, including across
signed, unsigned and bool spellings of the same value. For example, `true`
and `1u` are duplicate labels.

A selector that is a compile-time constant,
such as a `bool` variant, keeps only the matching arm and may be a `bool`.
A runtime `bool` or `float` selector, or a `float` case label, is a source
error.

An eval function can switch on a compile-time integer, bool or enum value.
All labels must be valid and distinct, even in arms that will not execute.
Inside an eval expansion, a known selector executes only the selected arm.
A runtime selector emits a runtime switch. It cannot choose an update to an
enclosing eval variable or a `break` or `skip` targeting a compile-time loop.
An ordinary switch with a known selector applies only the selected arm's
updates to enclosing eval variables.

## Discard

`discard;` terminates the current fragment invocation. A vertex or compute
shader cannot discard, including through a call to a helper function.

## Eval Forms

The current implementation supports:

- `eval { ... }`
- `eval` variable declarations
- `eval if (...)`
- `eval for (...)`
- `eval loop (...)`
- `eval while (...)`
- `eval` function declarations

Eval syntax is parsed into AST markers and evaluated by a dedicated
post-parse comptime pass before IR lowering. The parser is responsible for
syntax and AST construction only; it does not execute eval blocks, unroll eval
loops, substitute eval locals, or emit expanded runtime statements.

The comptime pass owns:

- eval scopes and compile-time bindings
- execution of eval statements and control flow
- emitted runtime statement lists
- diagnostics for invalid compile-time execution
- expansion and clone budgets

IR lowering must not receive `eval` blocks or eval-marked control-flow nodes.
Leaving one behind is a compiler error.

### Eval Blocks

`eval { ... }` executes at compile time. Statements that are purely compile-time
state, such as eval declarations and assignments to eval bindings, affect only
the comptime environment. Runtime statements emitted from the block are cloned
into the surrounding runtime block after any visible comptime bindings have
been substituted.

Both compile-time and emitted runtime declarations keep their lexical scope.
Each expanded loop iteration has its own locals. An inner declaration can
shadow a runtime or compile-time name. The outer name is visible again after
the block.

```bwsl
int x = 10;
int sum = 0;
eval for (i in 0..3) {
    int x = x + i;
    sum += x;
}
// sum is 33 and x is still 10.
```

### Eval Declarations and Assignments

`eval` variable declarations require an initializer:

```bwsl
eval int taps = 4;
```

The initializer must evaluate to a compile-time value and must be compatible
with the declared type. Assignments retain that declared type and use the same
compatibility rules: integers can promote to float, nonnegative signed integers
can convert to uint, and uint values within the signed range can convert to int.
Other scalar kinds and vector component types or widths must match; use an
explicit constructor for a conversion. Assignments to visible eval bindings are
executed by the comptime pass:

```bwsl
eval int sum = 0;
sum = sum + 1;
```

The current comptime value domain is limited to scalar and numeric vector literals
(`float2/3/4`, `int2/3/4`, and `uint2/3/4`) plus
existing enum, module, and variant constants. Richer comptime data is planned
but not currently part of the language.

Vector arithmetic is component-wise. The operators `+`, `-`, `*`, `/` and `%`
take two float vectors or two integer vectors of equal width, or a vector
and a scalar in either order. The scalar applies to every component. An
integer scalar converts to match a numeric vector. When two integer vectors
have the same width, the right vector takes the left one's signedness as
in [Expressions](04-expressions.md). These operation rules leave the range
checks on assignment unchanged. The bit operators apply to `int` and `uint`
vectors.

Integer division truncates toward zero. Integer division by zero is
rejected. Float `%` uses floor division as described in Expressions.
Unary `-` negates each component. Swizzle reads (`tint.y`, `tint.zyx`)
produce a scalar or vector. Swizzle stores to an eval binding
(`tint.xy = float2(1.0, 0.5);`) take a scalar for one component or a
matching vector for several, with distinct components.

A vector subscript
(`tint[i]`) uses an in-range compile-time `int` or `uint` index. It can be
assigned or updated just like a single-component swizzle. A compound
assignment evaluates the index once and reads the old component before
evaluating the right operand. Prefix and postfix updates yield the new and
old scalar or vector value, respectively. If a conditional expression or
short-circuit operator controls an update to an eval variable, its condition
must be known at compile time. Only the selected operand executes.

An ordinary `if` may update an enclosing eval variable when its condition is
known at compile time. The compiler checks both branches, but only the selected
branch changes the enclosing value. Use `eval if` to omit the other branch
entirely. A runtime condition cannot choose an update to an enclosing eval
variable. Likewise, a runtime loop cannot update an enclosing eval variable
in its repeated condition, body or increment. Use an eval loop for a
compile-time accumulation. A runtime branch or loop may declare and update
its own eval locals during expansion.

Vector comparisons are not evaluated at compile time.

```bwsl
eval float3 tint = float3(0.2, 0.4, 0.6);
tint = tint * 2.0;
eval float g = tint.y;
tint = float3(tint.x, 1.0, tint.z);
```

### Compile-time Array and Vector Reads

Compile-time expressions can read elements of a named `const` array with
compile-time elements. They can also index numeric vectors. Each index must
be an `int` or `uint` scalar within the corresponding dimension. The indices
are evaluated from left to right. A read of a multidimensional array needs
one index per dimension.

The `.length` property gives the size of the next dimension, including on
fixed-size runtime arrays and array parameters. A `const` array declared inside
an `eval` block only exists during expansion. Use a compile-time index when
reading it in an emitted statement.

```bwsl
const int[2][3] grid = {3, 4, 5, 6, 7, 8};
eval int columns = grid[0].length; // 3
eval int last = grid[1][columns - 1]; // 8
```

### Eval Functions

Pipeline-scope eval functions can be called with compile-time arguments from eval
initializers, pipeline-, pass- and local-scope `const` initializers, or runtime
expressions. Their result is substituted into emitted code. A pipeline constant
whose eval call has runtime arguments is rejected at its declaration.

```bwsl
eval taps :: (int quality) -> int {
    return quality * 2 + 1;
}

const int TAPS = taps(2);
```

Function execution supports typed local declarations, assignments, scalar
increments/decrements, if statements, switches, range loops, collection loops,
counted loops, and while loops.
Returns stop execution immediately, including within loops. Arguments and return
values must match their declared types using the eval assignment rules above.
Nested calls and recursion share the execution budgets and have a maximum call
depth of 128. An executed path without a return value is an error. Statements
that require runtime execution are rejected inside an evaluated function.

### Eval If

`eval if (condition)` requires `condition` to be a compile-time value. The
selected branch is executed or emitted by the comptime pass. A condition that
depends on runtime shader data is rejected.

Example:

```bwsl
eval if (taps > 2) {
    sum += 1.0;
}
```

Invalid example:

```bwsl
bool runtime_cond = attributes.position.x > 0.0;
eval if (runtime_cond) {
    sum += 1.0;
}
```

### Eval For

`eval for` range bounds and step values must be compile-time integers. The loop
is unrolled by executing the body once per compile-time iteration, with the
iterator bound as a compile-time integer in a loop-local scope. Its type
follows the same rules as a runtime range, including the full unsigned
32-bit range. A zero step in `eval for` is a compile-time error.

```bwsl
eval for (i in 0..4) {
    sum += float(i);
}
```

An `eval for` collection loop expands once per element of a named fixed-size
array in row-major order. As with a runtime collection loop, a typed iterator
must match the element type. A `const` array with compile-time elements
provides a compile-time copy of each element, including in an eval function.
For a runtime array or array parameter, each expanded iteration starts with
a local copy of that element read at runtime. Mutations to later elements
are therefore visible to later iterations. A runtime element cannot be used
to update an eval binding or decide an eval condition.

```bwsl
const int[3] taps = {3, 5, 8};
eval int sum = 0;
eval for (value in taps) { sum += value; } // 16
```

C-style `for` loops are not supported inside eval contexts.

### Eval Loop

`eval loop (count)` requires a compile-time integer count. `eval loop { ... }
until (condition)` requires `condition` to be a compile-time value on each
iteration. An uncounted eval loop must have an `until` condition.

Range, collection, counted and while loops executed at compile time support
`break`, `skip`, and their conditional forms. They target the innermost loop
in the current function. A `skip` still checks the `until` condition. A
`break` or an eval function return bypasses it. Runtime statements emitted
before the exit remain in the expanded code. Counts may use the full `uint`
range, subject to the same execution budgets.

The pass enforces expansion budgets for executed statements, emitted
statements, loop iterations, cloned nodes, and clone depth.
