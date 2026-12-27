# Finter — a small compiled language for Finte

Finter is Finte's native programming language. It is a deliberately compact
**ahead-of-time compiled language**: `tools/finterc.py` parses `.finter`
source and emits native ELF64 machine-code executables for Finte on both
x86_64 and AArch64. Generated programs use Finte's native syscall ABI directly
(`WRITE_FD` 14 and `EXIT` 60); there is no bytecode interpreter, VM or
JavaScript-style runtime.

The syntax is line-oriented and block-ended (`end` instead of braces or
indentation), with a few distinctive keywords:

- `fn` declares a function; `main()` is the entry point.
- `import "file.finter"` recursively includes another Finter source file at
  compile time (paths are relative to the importing file).
- `bind` introduces a function-local variable; `name = value` updates it.
- `when ... elif ... else ... end` is the conditional (arbitrary `elif`
  chains).
- `while ... end`, `repeat count ... end`, `for i = a to b [by step] ... end`
  and `for v in array ... end` are the loops; `break` and `continue` control
  them.
- Shorthand assignments: `+=`, `-=`, `*=`, `/=`, `%=`, `x++`/`x--`/`++x`/`--x`
  (also `a[i] += v` and `a[i]++`), `swap a, b`; ternary expression
  `cond ? a : b`; `assert cond` (exits status 70 on failure) and `exit [code]`.
- `say expr` prints a value followed by a newline; `emit expr` prints without a
  newline.
- `return expr` returns from a function; falling off a function returns `0`.
- Arrays use `[a, b, c]` literals, `array(count, fill)` allocation, `a[i]`
  indexing (read/write) and `len(a)`; built-ins `abs`, `min`, `max` and
  `clamp` cover common integer math.
- Built-in runtime functions (`gfx_*` and `track_*`) provide the Fresco
  graphics/input/track runtime in `libfinte.a` without per-program bridge files
  or `native fn` declarations.

## Example

```finter
# examples/finter/demo.finter
fn fib(n)
    when n < 2
        return n
    end
    return fib(n - 1) + fib(n - 2)
end

fn sum_to(n)
    bind total = 0
    bind i = 1
    while i <= n
        total = total + i
        i = i + 1
    end
    return total
end

fn main()
    say "Hello from Finter"
    say fib(10)      # 55
    say sum_to(100)  # 5050
    repeat 3
        emit "."
    end
    say ""
    return 0
end
```

## Language reference

### Source layout

- One statement per line; blank lines are allowed; `#` starts a comment
  outside strings.
- Identifiers are `[A-Za-z_][A-Za-z0-9_]*`.
- Strings use double quotes and support `\n`, `\t`, `\r`, `\\`, `\"` and
  `\0` escapes. Strings are UTF-8 byte sequences and are printed by `say` and
  `emit`.
- Integer literals are decimal signed integers in the 62-bit range
  `[-2^62, 2^62 - 1]`. `true` and `false` are aliases for `1` and `0`.

### Statements

| Form | Meaning |
| --- | --- |
| `import "path.finter"` | Top-level compile-time import; paths are relative to the importing file; cycles and duplicate files are rejected/deduplicated. |
| `fn name(a, b)` … `end` | Function declaration (top level only). Parameters are positional. |
| `bind x = expr` | Declare a function-local variable (flat function scope; no duplicate names). |
| `x = expr` | Assign an existing variable or parameter. |
| `x[i] = expr` | Assign an array element (array variable, integer index). Out-of-range indices and non-array targets are ignored. |
| `when cond` … `elif cond` … `else` … `end` | Conditional chain; every branch may contain any statements. |
| `while cond` … `end` | Loop while `cond` is truthy. |
| `repeat expr` … `end` | Evaluate integer `expr` once and run the body that many times (zero/negative runs zero times). |
| `for i = start to end [by step]` … `end` | Inclusive numeric range loop (`i` is declared if new or reuses an existing variable; default step 1; step 0 skips). |
| `for v in array_expr` … `end` | Iterate over array elements in order. |
| `break` / `continue` | Leave the innermost loop / skip to its next iteration (valid in `while`, `repeat`, numeric `for`, `for..in`). |
| `x += expr` etc.; `x++`/`++x` | Compound assignment and increment/decrement shorthand for variables and array elements (`a[i] += expr`, `a[i]++`, `++a[i]`). |
| `swap a, b` | Exchange two existing variables (or array/string values). |
| `assert cond` | Exit with status 70 immediately if `cond` is false. |
| `exit [expr]` | Terminate the process with decoded integer status (default 0). |
| `say expr` | Print value with trailing newline. |
| `emit expr` | Print value without trailing newline. |
| `return [expr]` | Return value (or `0` if omitted). `return` exits loops/conditionals in the function. |
| `callee(args)` | Expression statement; returned value is discarded. |

### Expressions

- Primary: integer, string, boolean, variable, function call, array literal
  `[e1, e2, ...]`, indexing `expr[index]`, parenthesized expression; ternary
  shorthand `cond ? then_expr : else_expr` (right-associative, returns the
  selected value without converting it to boolean).
- Built-in functions: `len(x)` (array or string length), `array(n, fill)`
  (allocate length `n` filled with `fill`), `abs(x)`, `min(a, b)`,
  `max(a, b)`, `clamp(x, lo, hi)`.
- Arithmetic (integers only): `+`, `-`, `*`, `/`, `%`, unary `-`.
  Division/modulo are signed; division by zero traps.
- Comparison: `==`, `!=`, `<`, `<=`, `>`, `>=`. Ordered comparisons decode
  signed integers. `==`/`!=` compare tagged values directly (integers/booleans
  by value; strings by identity).
- Logic: `and`, `or` (short-circuit) and unary `not`, yielding boolean values
  `1`/`0`. Truthiness is false for integer `0` and true for nonzero integers
  and string values.
- Precedence (low to high): `or`, `and`, equality, ordered comparison,
  `+ -`, `* / %`, unary `-`/`not`, primary.
- No implicit type conversions: arithmetic and ordered comparison are for
  integers; strings are immutable values that can be stored, passed, returned
  and printed.

### Runtime values and ABI

Values are 64-bit tagged words: integers use `(value << 1) | 1`, strings are
aligned pointers to NUL-terminated bytes in `.rodata`, and arrays are aligned
pointers tagged with `| 2` to a tiny header (`uint64_t length` followed by
tagged elements). Arrays use a 128 KiB bump heap in `.bss` emitted only for
programs that use array features; there is no garbage collector or free.
Functions pass arguments on the stack using a simple generated-code
convention and return a tagged value in the accumulator register. Generated
programs are freestanding ELF64 `ET_EXEC` binaries with `_start` calling
`main`, then issuing Finte `EXIT` (60) with the decoded integer return value.
`say`/`emit` format integers in decimal and write byte strings using Finte
`WRITE_FD` (14) on descriptor 1. The ELF is stripped and statically linked
with no libc or dynamic loader for programs that do not use built-in runtime
functions.

## Arrays and built-in math

```finter
bind a = [3, 5, 7]
a[1] = 11
say len(a)          # 3
bind b = array(4, 9)
b[3] = 2
say b[3]            # 2
say len("finter")   # 6
say clamp(20, 0, 10) # 10
```

Array reads out of range (or non-array / non-integer indexing) return `0`;
out-of-range writes are ignored. Arrays are reference values and compare by
identity with `==`; they can be passed to and returned from functions.
`array(n, fill)` with `n <= 0` creates an empty array. Exhausting the 128 KiB
bump heap exits the process with status 1.

## Built-in runtime and native functions

Finter includes a built-in runtime module implemented in
`src/user/lib/finter_gfx.c` and shipped in `libfinte.a`. Programs call these
functions directly, with no `native fn` declarations, bridge source files or
`--link-obj` flags; link `--link-lib build/libfinte.a` (as the racing game
Makefile rule does):

| Names | Purpose |
| --- | --- |
| `gfx_init`, `gfx_end`, `gfx_frame`, `gfx_sleep(ms)`, `gfx_input()` | Console/UEFI GOP graphics session, frame present, pacing sleep and packed key input. |
| `gfx_set_player(px,pz,fx,fz,speed)`, `gfx_set_ai(idx,prog,lane)`, `gfx_set_race(lap,pos,race_ms,lap_ms,best_ms)`, `gfx_set_flags(mode,flags)`, `gfx_ai_x(idx)`, `gfx_ai_z(idx)` | Feed game state into the Fresco scene/HUD/minimap renderer. |
| `track_count()`, `track_set(idx)`, `track_start_prog()`, `track_start_x/z/fx/fz()`, `track_half_width()`, `track_base_speed()`, `track_query(px,pz)`, `track_lane(prog)`, `track_limit(prog)`, `track_x/z(prog,lane_cm)` | Select and query circuit geometry, progress/lateral offset, racing-line lane and braking-limited corner speed tables. |

Built-in names are reserved and cannot be declared as Finter functions or
native functions. Arguments/returns follow the native C ABI conversion
(integer arguments/returns), max 6 args x86_64 / 8 arm64.

User-defined integer-only native C functions remain available with
`native fn`:

```finter
native fn my_helper(x)

fn main()
    return my_helper(41)
end
```

- Arguments are evaluated left-to-right, converted from Finter tagged
  integers to raw C integers, passed in the platform C ABI registers
  (x86_64 System V up to 6 args, AArch64 up to 8 args), and the raw C integer
  return value is boxed back into a Finter integer. Strings/pointers are not
  converted by native calls.
- `native fn` declarations are top-level line-oriented statements (no `end`);
  native names cannot collide with Finter functions or built-ins.
- `finterc.py --link-obj path.o --link-lib libfinte.a` (both repeatable) links
  extra objects/libraries after the generated program object. The racing game
  no longer needs a per-game bridge object: `examples/racing/race.finter` is
  pure Finter and calls the built-in `gfx_*`/`track_*` runtime directly; see
  [examples/racing/README.md](../examples/racing/README.md).
- The generated `_start` still owns process entry and exit; do not link a
  second libc `crt0.o` that defines `_start` (the archive member is only pulled
  when needed).

## Compiler

```sh
python3 tools/finterc.py --arch x86_64 -o build/finter.elf examples/finter/demo.finter
python3 tools/finterc.py --arch arm64  -o build/arm64/finter.elf examples/finter/demo.finter
python3 tools/finterc.py --arch x86_64 --emit-asm path/to/out.s -o out.elf source.finter
```

- The compiler is pure Python 3 plus the normal Finte assembler/linker
  toolchain (`cc`/`ld` for x86_64, `clang`/`aarch64-linux-gnu-ld` for arm64;
  override with `FINTER_CC`, `FINTER_LD`, `FINTER_ARM64_CC`,
  `FINTER_ARM64_LD`).
- It supports `--arch x86_64` and `--arch arm64`; `--emit-asm` preserves the
  generated assembly for inspection.
- Syntax and semantic errors report source line/column and exit non-zero.
- The compiler is packaged inside the SDK under `finter/finterc.py` alongside
  `finter/finter.md` and example `.finter` programs.

## Finte integration and tests

- `make finter` builds `build/finter.elf` and `build/arm64/finter.elf` from
  `examples/finter/demo.finter`.
- Standard native initrds include `finter.elf`; `finte_proc_abi_test()` runs it
  on both architectures as a stage (ABI summary includes `finter=OK`) and the
  demo prints `[finter] compiled and running` and `[finter] OK`, exiting 0.
- The x86_64 shell exposes the command `finter` to run the compiled demo.
- `make finter-test` builds Finter and depends on the x86 ABI, arm64, and x86
  CLI QEMU tests that execute it.
- Example sources live in `examples/finter/` (`hello.finter`,
  `fizzbuzz.finter`, `demo.finter`, imported helper `demo_lib.finter`); the
  demo checks imports, arrays, indexing, built-in math, compound assignments,
  ternary, `elif`, numeric `for`, `for..in`, `break`/`continue`, `swap` and
  `assert` on both architectures.
- The complete racing game `examples/racing/race.finter` is pure Finter using
  the built-in `gfx_*`/`track_*` runtime from `libfinte.a`; there is no
  per-game C bridge file. `make race-image` builds it into a dedicated hybrid
  UEFI bootable full-colour GOP game image.

## Current limits

- No maps/structs/classes/closures or floating point; arrays are 1-D,
  fixed-length and bump-allocated from a 128 KiB heap with no freeing.
- Built-in runtime functions are integer-argument/return only and limited to
  6 args on x86_64 / 8 on arm64; user native FFI is likewise integer-only (no
  string/pointer marshalling, structs/floats or callbacks from C into Finter).
- No string concatenation or slicing; strings are immutable pointers.
  `say`/`emit` print integers and strings (not arrays).
- Function variables have flat function scope; no block-local shadowing.
- Arithmetic is 62-bit signed integer; division by zero traps. Array
  out-of-range reads return `0` and out-of-range writes are ignored.
- The compiler is host-side (Python); Finter source is not compiled inside the
  ring-3 shell.
