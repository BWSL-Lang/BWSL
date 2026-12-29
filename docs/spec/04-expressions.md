# Expressions

Status: `stable`

Primary implementation source:

- `phases/parser/bwsl_parser_soa.cpp`

## Primary Expressions

The current expression grammar includes:

- literals
- identifiers
- parenthesized expressions
- constructor calls such as `float3(...)`
- namespace roots such as `resources`, `attributes`, `variants`, `self`

## Postfix Forms

The parser currently supports these postfix operations, from tightest-binding
upward:

- function call: `f(...)`
- member access: `value.member`
- array access: `value[index]`
- module-qualified access: `Module::member`, `Module::Enum::Variant`
- postfix increment and decrement: `x++`, `x--`
- postfix dereference: `ptr^`

## Prefix Unary Forms

The parser currently supports:

- logical not: `!x`
- unary plus: `+x`
- numeric negation: `-x`
- prefix increment and decrement: `++x`, `--x`
- bitwise not: `~x`
- address-of: `^x`

The same `^` token is therefore used in three positions:

- prefix address-of
- postfix dereference
- infix bitwise XOR

## Binary Operators

The parser's current precedence order, from tighter to looser, is:

1. postfix operations
2. unary operations
3. `*`, `/`, `%`
4. `+`, `-`
5. `<<`, `>>`
6. `<`, `<=`, `>`, `>=`
7. `==`, `!=`
8. `&`
9. `^`
10. `|`
11. `&&`
12. `||`
13. ternary `?:`
14. assignment and compound assignment

Assignment is right-associative. Ternary is also parsed right-associatively.
Assignments, increments, decrements and address-taking require a writable
variable, member, indexed element or dereference. Temporary expression and
function-call results are not assignment targets.

Bitwise and shift operators require signed or unsigned integer operands. Use
an explicit integer conversion or bitcast when starting with a floating value.
Scalar float-to-int/uint assignment performs the same truncating conversion
as the corresponding explicit cast. Converting a 64-bit value to a 32-bit
type requires an explicit constructor. See [64-bit arithmetic and
portability](03-types-and-declarations.md#64-bit-arithmetic-and-portability).

Implicit conversion on assignment, initialization and `return` is scalar to
scalar only. A vector value must already have the target's width and
component type, a scalar does not splat into a vector, and a vector does not
collapse to a scalar. Spell the conversion out: a swizzle narrows
(`size3.xy`), a constructor widens (`int3(size2, 1)`), converts component
types (`float3(cells)`) or splats (`float2(0.5)`). The same applies to struct
fields, array elements and swizzle stores, whose value must match the
swizzle's width. Component-wise binary operators reject two vector operands
of different widths. A scalar operand applies to every component. In
expressions combining an integer scalar with a numeric vector, the scalar
first converts to the vector's component type, on either side of the
operator. For example, `uint2(9u, 12u) / 2` uses unsigned division and
`int2(-8, 8) >> 2u` uses signed right shift. An integer vector and a float
scalar require an explicit conversion.

Matrix operands must have the same dimensions and component precision. For a pair of matrices,
`*` is matrix multiplication and `+`, `-`, and `/` operate element-wise.
With a numeric scalar, all four operations apply to each element in
operand order. Multiplication by a vector of matching floating-point precision uses the
matrix's upper-left square of the vector's width. For example, `mat4 * float3`
transforms a direction without translation and yields a `float3`.
A vector wider than the matrix is an error.

Floating-point `!=` is true if either input is NaN. The other comparisons
(`==`, `<`, `<=`, `>`, `>=`) are false in that case. These rules apply to
each vector component independently. Positive and negative zero compare
equal. To classify a value explicitly, use `isnan(x)`.

For integer operands with the same component width, the left operand
determines signedness and the right operand keeps its bit pattern. When
two integer scalars have different widths, the smaller one converts to the
wider one's type first. This also applies to comparisons and compile-time
arithmetic.
For example, `1 < 0xffffffffu` compares signed values 1 and -1, while
`0xffffffffu > 1` compares unsigned values 4294967295 and 1. Use explicit
constructors when you need the other signedness.

Signed integer `/` truncates toward zero, and `%` returns the corresponding
remainder: `a - b * (a / b)`. A nonzero remainder has the sign of the dividend,
so `-4 % 3` is `-1` and `4 % -3` is `1`. This also applies component-wise to
integer vectors and during compile-time evaluation. Floating-point `%` is
floor-based like `mod()`: `a - b * floor(a / b)`, so a nonzero result has the
sign of the divisor and `-7.5 % 2.0` is `0.5`, in runtime code and during
compile-time evaluation. `fmod()` truncates instead and has the sign of the
dividend.

Scalar `&&` and `||` evaluate the left operand first and short-circuit:
`&&` evaluates its right operand only when the left is true, and `||` only
when the left is false. A scalar `condition ? a : b` evaluates its condition
once and then evaluates only the selected arm. Numeric scalar conditions use
zero as false and nonzero as true. Side effects in an unselected operand or
arm do not occur. Both signs of floating-point zero count as false.

Boolean scalars and vectors support equality and logical operations.
Use an explicit conversion for arithmetic. Vector `!`, `&&`, and `||`
operate component-wise on boolean vectors of matching width and evaluate
all operands. A boolean vector mask in `mask ? a : b` evaluates both
arms. They must have the same type. Each lane comes from the matching
lane of `a` or `b`. This applies to vectors, each column of a matrix,
or each vector field of a struct. Each selected vector must have the
same width as the mask. Statements such as `if` require a scalar condition.

## Operand Evaluation

Binary operands, arguments to a function or constructor, and elements of
a brace initializer are evaluated from left to right. Each value is taken
when the expression is evaluated. For example, with `int i = 3`,
`int2(i, i++)` produces `int2(3, 3)` and leaves `i` equal to 4. A pointer
argument continues to refer to its target. The scalar short-circuit and
conditional rules above determine which operands are evaluated.

## Compound Assignment

The parser accepts:

- `=`
- `+=`, `-=`, `*=`, `/=`, `%=`
- `&=`, `|=`, `^=`
- `<<=`, `>>=`

Compound assignments apply the corresponding binary operation and store its
result. The target, including any index expression, is evaluated once.
The load and store use the same indices even if a later subscript or the
right operand changes an index variable. For example, `values[i] += i++`
adds the original value of `i` to the element at that original index.
Prefix and postfix updates also evaluate their target once. Increment and
decrement apply to numeric scalars and vectors. A vector update adds or
subtracts one in each component, retaining the component type and width.
Prefix forms return the updated value and postfix forms return the previous
value. Use `(p^)++` to update a numeric value through a pointer.

## Special Namespaces

Several names receive special treatment in expression parsing and lowering:

- `attributes.*`
- `input.*`
- `output.*`
- `resources.*`
- `variants.*`
- `self`

These are part of the language, not user-defined module names.

## Module and Enum Qualification

The parser currently resolves:

- module member access such as `Math::square`
- module constants such as `Math::PI`
- enum member access such as `Channels::Red`
- module-qualified enum member access such as `Module::Channels::Red`

For plain enums, member access currently resolves to the corresponding numeric
literal during front-end processing.

## Swizzles

Vectors support one to four components from either `xyzw` or `rgba`.
All components must exist in the source vector. A swizzle may repeat a
component when reading, such as `uv.xx`, but each destination component
must be distinct when writing. Mixing naming sets, as in `uv.xg`, is invalid.

A numeric or boolean scalar has a single component, spelled `.x` or `.r`.
Both refer to the scalar itself. For example, `values[i].x += 2` updates
the same scalar element as `values[i] += 2`. This also applies during
compile-time evaluation. Dereference a pointer before accessing a
component, as in `p^.x`.

## Current Known Restriction

The error suite currently treats ternary expressions with pointer operands as
unsupported.
