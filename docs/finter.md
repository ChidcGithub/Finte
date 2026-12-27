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
- `bind` introduces a function-local variable; `name = value` updates it.
- `when ... else ... end` is the conditional.
- `while ... end` and `repeat count ... end` are the loops.
- `say expr` prints a value followed by a newline; `emit expr` prints without a
  newline.
- `return expr` returns from a function; falling off a function returns `0`.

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
| `fn name(a, b)` … `end` | Function declaration (top level only). Parameters are positional. |
| `bind x = expr` | Declare a function-local variable (flat function scope; no duplicate names). |
| `x = expr` | Assign an existing variable or parameter. |
| `when cond` … `else` … `end` | Conditional; both branches may contain any statements. |
| `while cond` … `end` | Loop while `cond` is truthy. |
| `repeat expr` … `end` | Evaluate integer `expr` once and run the body that many times (zero/negative runs zero times). |
| `say expr` | Print value with trailing newline. |
| `emit expr` | Print value without trailing newline. |
| `return [expr]` | Return value (or `0` if omitted). `return` exits loops/conditionals in the function. |
| `callee(args)` | Expression statement; returned value is discarded. |

### Expressions

- Primary: integer, string, boolean, variable, function call, parenthesized
  expression.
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

Values are 64-bit tagged words: integers use `(value << 1) | 1` and string
values are aligned pointers to NUL-terminated bytes in `.rodata`. Functions
pass arguments on the stack using a simple generated-code convention and
return a tagged value in the accumulator register. Generated programs are
freestanding ELF64 `ET_EXEC` binaries with `_start` calling `main`, then
issuing Finte `EXIT` (60) with the decoded integer return value. `say`/`emit`
format integers in decimal and write byte strings using Finte `WRITE_FD` (14)
on descriptor 1. The ELF is stripped and statically linked with no libc or
dynamic loader.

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
  `fizzbuzz.finter`, `demo.finter`).

## Current limits

- No arrays/maps, structs, classes, closures, modules or floating point.
- No string concatenation, slicing or built-in library functions beyond
  `say`/`emit`; strings are immutable pointers.
- Function variables have flat function scope; no block-local shadowing.
- No runtime bounds/type checks beyond arithmetic instructions; division by
  zero traps. Integer arithmetic is 62-bit signed.
- The compiler is host-side (Python); Finter source is not compiled inside the
  ring-3 shell.
