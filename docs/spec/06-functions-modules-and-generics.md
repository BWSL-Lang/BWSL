# Functions, Modules, and Generics

Status: `stable` for the current constraint-based model

Primary implementation sources:

- `phases/parser/bwsl_parser_soa.cpp`
- `core/bwsl_types.h`

## Function Declaration Form

Functions use the `name :: (params) -> return_type` form:

```bwsl
square :: (float x) -> float {
    return x * x;
}
```

## Parameter Syntax

The parser currently accepts more than one parameter spelling, including:

- C-style: `Type name`
- colon form: `name: Type`
- module-qualified types: `Module::Type name`
- anonymous parameters in some contexts

The spec should treat `Type name` as canonical for now, while recording the
other accepted spellings as implementation-defined compatibility syntax.

Ordinary parameters are passed by value. A call gives each parameter its own
mutable local copy; assigning to that parameter does not change the caller's
argument. Struct copies include nested fields and fixed arrays. Fixed-array
parameters receive independent array storage, including when the same array
is passed to two parameters or a function is called repeatedly.

Parameters shadow outer constants inside the function or method body. A
pattern binding shadows a same-named parameter or constant only in its own
arm. Inside a module, local names take precedence over unqualified module
members.

Local pointers retain their reference behavior: writing through an alias
changes its pointee. Passing an ordinary value that also has a local pointer
alias still gives the callee an independent value copy.

A struct method selects its receiver before evaluating the arguments. For a
local variable, dereferenced struct pointer, nested field or array element,
`self` refers to that storage.
For example, `rows[i++].item.add(delta)` increments `i` once and updates the
selected item. The other ordinary parameters follow the value-copy rule.
The same rule applies to writable storage buffer elements. For example,
`resources.rows[i].item.add(delta)` updates the selected item in the
buffer. Writes to its fields preserve neighboring fields. Local pointer
parameters cannot take the address of storage buffer data, including
`self` and its fields in such a call.

A `const` receiver or a read-only resource allows only `const` methods on
itself and its fields. A `const` pointer can still call a mutating method
on its mutable pointee.

## Pointer Parameters

A parameter declared `Type^ name` (or `name: Type^`) is a pointer parameter.
Functions, pass functions, module functions, struct methods and constrained
generic functions may declare them:

```bwsl
swap :: (int^ a, int^ b) -> void {
    int t = a^;
    a^ = b^;
    b^ = t;
}
```

The parameter is a local pointer initialized from the argument. Reads use
`p^`, writes use `p^ = value`, and struct pointees use `p^.field`, exactly as
for a local `Type^`. A write through the parameter changes the pointee
immediately, so the caller observes it after the call and parameters given
the same address alias: `swap(^x, ^x)` leaves `x` unchanged. Assigning the
parameter itself (`p = ^local`) rebinds only the callee's pointer.

The argument must be a pointer to memory local to the calling invocation:

- `^v`, where `v` is a local variable or a parameter of the calling function
- `^v.field`, including nested fields and `self` fields in a method
- `^a[i]`, an element of a local array or of a local struct's array field,
  with a constant or dynamic index
- a pointer local or pointer parameter holding such an address
- a field or array element reached through such a pointer, as in `^p^.field`

An argument that points to a resource, a stage input or output, shared
memory or a pipeline-scope value is an error, as is one that points to a
temporary, such as a vector component (`^v.x`) or a matrix column (`^m[1]`).
A pointer to a whole array is an error.

`Type^` and `Type` are distinct parameter types for overloading. A pointer
argument matches only a pointer parameter with the same pointee type; no
conversion applies through a pointer. Passing a value to a pointer parameter,
a pointer to a value parameter, an intrinsic or a constructor, or a pointer to
a different pointee type is an error. A constrained parameter such as
`Number^ v` is specialized by the pointee type of its argument.

Pointer parameters are not supported in compile-time (`eval`) functions or
enum methods. Pointer-to-pointer parameters (`Type^^`), arrays of pointers
(`Type^[N]`), pointers to whole arrays (`Type[N]^`) and pointers to textures
or samplers are rejected. Function return types cannot be pointers.

Implementation note: every call to a user function is inlined during IR
lowering, so a pointer parameter becomes a local pointer to the caller's
variable and no backend emits a pointer-typed function signature.

## Return Types

Function return types currently include the following; pointer types are not
return types:

- built-in source types
- custom and module-qualified types
- `vertex_function`
- `fragment_function`
- `compute_function`
- `pass_block`

An ordinary non-void function must return a value on every reachable path.
A conditional return without another return for the remaining paths is
rejected. Paths that cannot complete, such as an unconditional infinite loop,
do not require a following return.

In a runtime function or method, each returned value converts to the
declared return type under the same rules as assignment. For example,
a function returning `float` can return an `int` expression. This applies
to early returns and pattern arms as well. A function declared `eval`
requires a compatible compile-time value. Use an explicit cast for
conversions such as `float` to `int` in an `eval` function.

## Function Scope

Functions can currently appear in:

- pipeline scope
- pass scope
- module scope
- enum bodies as methods

Overloads are selected by argument count and parameter types. When a function
shares a name with a built-in value constructor, a matching function takes
precedence. Otherwise the ordinary constructor rules apply. For example,
`double :: (int x) -> int` can be called as `double(3)`. The expression `double(3.0)`
uses the built-in scalar constructor. Neither accepts `double(3, 4)`.

The same precedence applies to calls inside constant expressions and
subscripts. For example, given `int :: (uint x) -> int { return 1; }`,
`values[int(3u)]` selects element 1. A module can expose a type-named
function through a qualified call such as `Casts::int(3u)`.

## Stage-Returning Functions

The language currently allows helpers that return stage blocks:

```bwsl
makeVertex :: () -> vertex_function {
    vertex {
        output.position = float4(0.0, 0.0, 0.0, 1.0);
    }
}
```

These helpers can be assigned into pass stages. Stage and `pass_block`
arguments must resolve to compile-time values. Overloads match the number
and types of the arguments. An exact match takes precedence over one that
requires numeric conversion. A tie between equally good matches is an error.
Conversions take effect before the body is evaluated, so a `float` parameter
with argument `3` yields `1.5` when divided by `2`.

Each stage call has its own parameter bindings. Nested declarations and
loop iterators can shadow a parameter. An `eval` expression in the stage
uses the input value supplied to that call. Runtime statements can modify
the local copy, including through a pointer. These runtime writes have no
effect on compile-time evaluation.

## Pass-Block-Returning Functions

Functions returning `pass_block` return a complete reusable pass body. Their
function body must contain a `pass { ... }` wrapper:

```bwsl
makeSpritePass :: () -> pass_block {
    pass {
        use attributes { position, uv }

        vertex {
            output.position = float4(attributes.position, 1.0);
            output.uv = attributes.uv;
        }

        fragment {
            output.color = float4(input.uv, 0.0, 1.0);
        }
    }
}
```

The `pass` wrapper is part of the syntax. A bare body beginning with `use`,
`vertex`, `fragment`, or `compute` is rejected.

Pass-block helpers may take parameters, but instantiation arguments must be
compile-time constants. During instantiation, argument values are substituted
into the cloned pass body before normal lowering:

```bwsl
makeDepthPass :: (float bias) -> pass_block {
    pass {
        vertex {
            output.position = float4(0.0, 0.0, bias, 1.0);
        }
        fragment = null
    }
}

pass "Depth" = makeDepthPass(0.001);
```

## Modules

Modules are declared with `module Name { ... }` and imported with `import Name`.
Imports may use an alias:

```bwsl
import Math as M
```

Module-qualified access uses `::`:

```bwsl
Math::square(2.0)
Math::PI
M::square(2.0)
```

`using M` makes an already-imported module available for unqualified lookup in
the current pipeline or module scope.

Module bodies currently accept imports, `using`, functions, structs, enums, and
consts.

## Constraint-Based Generics

BWSL's supported generic system is constraint-based.

Example:

```bwsl
constraint FloatVectors = float2 | float3 | float4;

scale :: (FloatVectors v, float s) -> FloatVectors {
    return v * s;
}
```

Constraints currently support unions of built-in types and previously defined
constraints.

Each named constraint binds one concrete type per call. Repeated occurrences
must agree, including the pointee of a pointer parameter. Different constraint
names can bind independently even when their allowed types coincide. A
constrained return type must also appear on a parameter. Inside the body,
the binding applies to local types, array elements, and constructors.

Generic overloads must match the argument count, pointer qualifiers, and
concrete parameters as well as the constraints. Each overload and each
instantiated pass body has independent specializations.

## Type Pattern Dispatch

Generic function bodies may use type-arm dispatch:

```bwsl
componentSum :: (FloatVectors v) -> float {
    float2: v.x + v.y
    float3: v.x + v.y + v.z
    default: 0.0
}
```

The first explicit type arm matching any bound constraint wins, in source
order. A single optional `default` handles all other bindings regardless of
its position. Each explicit type must belong to a parameter constraint and
may appear only once. A function may cover just part of its constraints.
Calling it with an uncovered combination is an error at the call site.

An expression arm supplies the result directly. A block follows the same
return rules as an ordinary function body, including for arms that are never
selected. A void function may use a void call as an expression arm.

## Unsupported Generic Syntax

The token set includes some future-facing pieces such as `where`, but the
current supported surface does not include:

- angle-bracket generic parameters like `foo<T>`
- `where` clauses

A void function may use a bare `return`, but cannot return a value. Non-void
functions must return a value on every reachable path that finishes. A fragment
discard terminates the invocation and does not require a return value.
