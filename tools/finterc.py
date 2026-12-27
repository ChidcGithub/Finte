#!/usr/bin/env python3
"""Finter ahead-of-time compiler.

Finter is a small, deliberately simple compiled language with a unique
semicolon-free/block-ended syntax.  This compiler parses a .finter source file
and emits native ELF64 executables for Finte on x86_64 or AArch64.  Generated
programs use only Finte's native syscall ABI (WRITE_FD=14, EXIT=60); there is
no bytecode interpreter or runtime VM.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional

ROOT = Path(__file__).resolve().parent.parent
KEYWORDS = {
    "fn", "end", "bind", "say", "emit", "when", "else", "while", "repeat",
    "return", "and", "or", "not", "true", "false",
}
TWO_CHAR = {"==", "!=", "<=", ">="}
SINGLE = set("+-*/%<>=(),")
INT_MIN = -(1 << 62)
INT_MAX = (1 << 62) - 1


class FinterError(Exception):
    pass


@dataclass
class Tok:
    kind: str
    val: object
    line: int
    col: int


def lex(src: str) -> list[Tok]:
    toks: list[Tok] = []
    i = 0
    line = 1
    col = 1
    n = len(src)

    def advance(ch: str) -> None:
        nonlocal i, line, col
        i += 1
        if ch == "\n":
            line += 1
            col = 1
        else:
            col += 1

    while i < n:
        ch = src[i]
        if ch in " \t\r":
            advance(ch)
            continue
        if ch == "\n":
            toks.append(Tok("NL", "\n", line, col))
            advance(ch)
            continue
        if ch == "#":
            while i < n and src[i] != "\n":
                advance(src[i])
            continue
        if ch == '"':
            start_line, start_col = line, col
            advance(ch)
            chars: list[str] = []
            while i < n and src[i] != '"':
                c = src[i]
                if c == "\n":
                    raise FinterError(
                        f"line {start_line}:{start_col}: unterminated string")
                if c == "\\":
                    advance(c)
                    if i >= n:
                        raise FinterError(
                            f"line {start_line}:{start_col}: unterminated escape")
                    esc = src[i]
                    mapping = {"n": "\n", "t": "\t", "r": "\r",
                               "\\": "\\", '"': '"', "0": "\0"}
                    if esc not in mapping:
                        raise FinterError(
                            f"line {line}:{col}: unsupported escape \\{esc}")
                    chars.append(mapping[esc])
                    advance(esc)
                else:
                    chars.append(c)
                    advance(c)
            if i >= n:
                raise FinterError(
                    f"line {start_line}:{start_col}: unterminated string")
            advance('"')
            toks.append(Tok("STR", "".join(chars), start_line, start_col))
            continue
        if ch.isdigit():
            start_line, start_col = line, col
            start = i
            while i < n and src[i].isdigit():
                advance(src[i])
            toks.append(Tok("INT", int(src[start:i]), start_line, start_col))
            continue
        if ch.isalpha() or ch == "_":
            start_line, start_col = line, col
            start = i
            while i < n and (src[i].isalnum() or src[i] == "_"):
                advance(src[i])
            toks.append(Tok("IDENT", src[start:i], start_line, start_col))
            continue
        two = src[i:i + 2]
        if two in TWO_CHAR:
            toks.append(Tok("OP", two, line, col))
            advance(src[i])
            advance(src[i])
            continue
        if ch in SINGLE:
            toks.append(Tok("OP", ch, line, col))
            advance(ch)
            continue
        raise FinterError(f"line {line}:{col}: unexpected character {ch!r}")
    toks.append(Tok("EOF", None, line, col))
    return toks


@dataclass
class Expr:
    line: int = 0


@dataclass
class IntLit(Expr):
    value: int = 0


@dataclass
class StrLit(Expr):
    value: str = ""


@dataclass
class Var(Expr):
    name: str = ""


@dataclass
class CallExpr(Expr):
    name: str = ""
    args: list[Expr] = field(default_factory=list)


@dataclass
class UnaryExpr(Expr):
    op: str = ""
    operand: Expr = None  # type: ignore[assignment]


@dataclass
class BinaryExpr(Expr):
    op: str = ""
    left: Expr = None  # type: ignore[assignment]
    right: Expr = None  # type: ignore[assignment]


@dataclass
class Stmt:
    line: int = 0


@dataclass
class BindStmt(Stmt):
    name: str = ""
    expr: Expr = None  # type: ignore[assignment]


@dataclass
class AssignStmt(Stmt):
    name: str = ""
    expr: Expr = None  # type: ignore[assignment]


@dataclass
class ExprStmt(Stmt):
    expr: Expr = None  # type: ignore[assignment]


@dataclass
class SayStmt(Stmt):
    expr: Expr = None  # type: ignore[assignment]
    newline: bool = True


@dataclass
class ReturnStmt(Stmt):
    expr: Optional[Expr] = None


@dataclass
class WhenStmt(Stmt):
    cond: Expr = None  # type: ignore[assignment]
    then_body: list[Stmt] = field(default_factory=list)
    else_body: Optional[list[Stmt]] = None


@dataclass
class WhileStmt(Stmt):
    cond: Expr = None  # type: ignore[assignment]
    body: list[Stmt] = field(default_factory=list)


@dataclass
class RepeatStmt(Stmt):
    count: Expr = None  # type: ignore[assignment]
    body: list[Stmt] = field(default_factory=list)
    slot: int = -1


@dataclass
class Func:
    name: str
    params: list[str]
    body: list[Stmt]
    line: int


@dataclass
class Program:
    funcs: list[Func]


class Parser:
    def __init__(self, toks: list[Tok]):
        self.toks = toks
        self.pos = 0

    def cur(self) -> Tok:
        return self.toks[self.pos]

    def peek(self, off: int = 1) -> Tok:
        idx = self.pos + off
        return self.toks[idx] if idx < len(self.toks) else self.toks[-1]

    def advance(self) -> Tok:
        t = self.cur()
        self.pos += 1
        return t

    def fail(self, msg: str, tok: Optional[Tok] = None) -> None:
        t = tok or self.cur()
        raise FinterError(f"line {t.line}:{t.col}: {msg}")

    def is_kw(self, kw: str, tok: Optional[Tok] = None) -> bool:
        t = tok or self.cur()
        return t.kind == "IDENT" and t.val == kw

    def is_op(self, op: str, tok: Optional[Tok] = None) -> bool:
        t = tok or self.cur()
        return t.kind == "OP" and t.val == op

    def expect_op(self, op: str) -> Tok:
        if not self.is_op(op):
            self.fail(f"expected {op!r}")
        return self.advance()

    def expect_ident(self) -> Tok:
        t = self.cur()
        if t.kind != "IDENT" or t.val in KEYWORDS:
            self.fail("expected identifier")
        return self.advance()

    def expect_nl(self) -> None:
        if self.cur().kind == "NL":
            self.advance()
            return
        if self.cur().kind == "EOF":
            return
        self.fail("expected end of line")

    def skip_nl(self) -> None:
        while self.cur().kind == "NL":
            self.advance()

    def parse(self) -> Program:
        funcs: list[Func] = []
        self.skip_nl()
        while self.cur().kind != "EOF":
            if not self.is_kw("fn"):
                self.fail("top-level statement must be a fn declaration")
            funcs.append(self.parse_func())
            self.skip_nl()
        return Program(funcs)

    def parse_func(self) -> Func:
        start = self.advance()  # fn
        name_tok = self.expect_ident()
        self.expect_op("(")
        params: list[str] = []
        if not self.is_op(")"):
            while True:
                p = self.expect_ident()
                if p.val in params:
                    self.fail(f"duplicate parameter {p.val}", p)
                params.append(str(p.val))
                if self.is_op(","):
                    self.advance()
                    continue
                break
        self.expect_op(")")
        self.expect_nl()
        body = self.parse_block()
        if not self.is_kw("end"):
            self.fail("expected end to close fn")
        self.advance()
        self.expect_nl()
        return Func(str(name_tok.val), params, body, start.line)

    def parse_block(self) -> list[Stmt]:
        body: list[Stmt] = []
        while True:
            self.skip_nl()
            if self.cur().kind == "EOF":
                self.fail("unterminated block")
            if self.is_kw("end") or self.is_kw("else"):
                return body
            body.append(self.parse_stmt())

    def parse_stmt(self) -> Stmt:
        t = self.cur()
        if self.is_kw("bind"):
            self.advance()
            name = self.expect_ident()
            self.expect_op("=")
            expr = self.parse_expr()
            self.expect_nl()
            return BindStmt(t.line, str(name.val), expr)
        if self.is_kw("say") or self.is_kw("emit"):
            word = str(t.val)
            self.advance()
            expr = self.parse_expr()
            self.expect_nl()
            return SayStmt(t.line, expr, word == "say")
        if self.is_kw("return"):
            self.advance()
            if self.cur().kind in ("NL", "EOF") or self.is_kw("end") or \
                    self.is_kw("else"):
                expr = None
            else:
                expr = self.parse_expr()
            self.expect_nl()
            return ReturnStmt(t.line, expr)
        if self.is_kw("when"):
            self.advance()
            cond = self.parse_expr()
            self.expect_nl()
            then_body = self.parse_block()
            else_body = None
            if self.is_kw("else"):
                self.advance()
                self.expect_nl()
                else_body = self.parse_block()
            if not self.is_kw("end"):
                self.fail("expected end to close when")
            self.advance()
            self.expect_nl()
            return WhenStmt(t.line, cond, then_body, else_body)
        if self.is_kw("while"):
            self.advance()
            cond = self.parse_expr()
            self.expect_nl()
            body = self.parse_block()
            if not self.is_kw("end"):
                self.fail("expected end to close while")
            self.advance()
            self.expect_nl()
            return WhileStmt(t.line, cond, body)
        if self.is_kw("repeat"):
            self.advance()
            count = self.parse_expr()
            self.expect_nl()
            body = self.parse_block()
            if not self.is_kw("end"):
                self.fail("expected end to close repeat")
            self.advance()
            self.expect_nl()
            return RepeatStmt(t.line, count, body)
        # Assignment if IDENT '=' ... (not '==').
        if t.kind == "IDENT" and t.val not in KEYWORDS and \
                self.peek().kind == "OP" and self.peek().val == "=":
            name = self.advance()
            self.advance()  # =
            expr = self.parse_expr()
            self.expect_nl()
            return AssignStmt(t.line, str(name.val), expr)
        expr = self.parse_expr()
        self.expect_nl()
        return ExprStmt(t.line, expr)

    def parse_expr(self, min_prec: int = 0) -> Expr:
        lhs = self.parse_unary()
        # INFIX_PREC maps logical keywords and operators.
        while True:
            t = self.cur()
            if t.kind == "IDENT" and t.val in ("and", "or"):
                op = str(t.val)
            elif t.kind == "OP" and t.val in (
                    "==", "!=", "<=", ">=", "<", ">", "+", "-", "*", "/", "%"):
                op = str(t.val)
            else:
                break
            prec = {
                "or": 1, "and": 2,
                "==": 3, "!=": 3,
                "<": 4, "<=": 4, ">": 4, ">=": 4,
                "+": 5, "-": 5,
                "*": 6, "/": 6, "%": 6,
            }[op]
            if prec < min_prec:
                break
            self.advance()
            rhs = self.parse_expr(prec + 1)
            lhs = BinaryExpr(t.line, op, lhs, rhs)
        return lhs

    def parse_unary(self) -> Expr:
        t = self.cur()
        if self.is_op("-") or self.is_kw("not"):
            self.advance()
            op = "-" if t.val == "-" else "not"
            operand = self.parse_unary()
            return UnaryExpr(t.line, op, operand)
        return self.parse_primary()

    def parse_primary(self) -> Expr:
        t = self.cur()
        if t.kind == "INT":
            self.advance()
            return IntLit(t.line, int(t.val))
        if t.kind == "STR":
            self.advance()
            return StrLit(t.line, str(t.val))
        if self.is_op("("):
            self.advance()
            expr = self.parse_expr()
            self.expect_op(")")
            return expr
        if t.kind == "IDENT":
            if t.val in ("true", "false"):
                self.advance()
                return IntLit(t.line, 1 if t.val == "true" else 0)
            if t.val in KEYWORDS:
                self.fail(f"unexpected keyword {t.val}")
            self.advance()
            if self.is_op("("):
                self.advance()
                args: list[Expr] = []
                if not self.is_op(")"):
                    while True:
                        args.append(self.parse_expr())
                        if self.is_op(","):
                            self.advance()
                            continue
                        break
                self.expect_op(")")
                return CallExpr(t.line, str(t.val), args)
            return Var(t.line, str(t.val))
        self.fail("expected expression")


class Codegen:
    def __init__(self, prog: Program, arch: str):
        if arch not in ("x86_64", "arm64"):
            raise FinterError("unsupported architecture: " + arch)
        self.prog = prog
        self.arch = arch
        self.lines: list[str] = []
        self.rodata: list[str] = []
        self.label_seq = 0
        self.str_seq = 0
        self.strings: list[tuple[str, bytes]] = []
        self.funcs: dict[str, Func] = {}
        for fn in prog.funcs:
            if fn.name in self.funcs:
                raise FinterError(f"line {fn.line}: duplicate function {fn.name}")
            self.funcs[fn.name] = fn
        if "main" not in self.funcs:
            raise FinterError("program must define fn main()")
        if self.funcs["main"].params:
            raise FinterError("main must not take parameters")

    def label(self, prefix: str = "L") -> str:
        self.label_seq += 1
        return f".{prefix}{self.label_seq}"

    def emit(self, line: str) -> None:
        self.lines.append(line)

    def string_label(self, text: str) -> str:
        raw = text.encode("utf-8") + b"\0"
        for label, existing in self.strings:
            if existing == raw:
                return label
        label = f".Lstr{self.str_seq}"
        self.str_seq += 1
        self.strings.append((label, raw))
        return label

    # ---- architecture primitives ---------------------------------------
    def emit_load_int(self, value: int) -> None:
        if value < INT_MIN or value > INT_MAX:
            raise FinterError(f"integer literal out of 62-bit range: {value}")
        raw = ((value << 1) | 1) & 0xFFFFFFFFFFFFFFFF
        if self.arch == "x86_64":
            self.emit(f"    movabs rax, 0x{raw:016x}")
        else:
            self.emit_arm64_imm("x0", raw)

    def emit_arm64_imm(self, reg: str, value: int) -> None:
        value &= 0xFFFFFFFFFFFFFFFF
        chunks = [(value >> (16 * i)) & 0xFFFF for i in range(4)]
        first = True
        for i, chunk in enumerate(chunks):
            if chunk != 0 or (first and i == 3):
                if first:
                    if i == 0:
                        self.emit(f"    movz {reg}, #{chunk}")
                    else:
                        self.emit(f"    movz {reg}, #{chunk}, lsl #{16 * i}")
                    first = False
                else:
                    self.emit(f"    movk {reg}, #{chunk}, lsl #{16 * i}")
        if first:
            self.emit(f"    movz {reg}, #0")

    def emit_load_str(self, text: str) -> None:
        label = self.string_label(text)
        if self.arch == "x86_64":
            self.emit(f"    lea rax, [rip + {label}]")
        else:
            self.emit(f"    adrp x0, {label}")
            self.emit(f"    add x0, x0, :lo12:{label}")

    def emit_push(self, reg: str) -> None:
        if self.arch == "x86_64":
            self.emit(f"    push {reg}")
        else:
            self.emit(f"    str {reg}, [sp, #-16]!")

    def emit_pop(self, reg: str) -> None:
        if self.arch == "x86_64":
            self.emit(f"    pop {reg}")
        else:
            self.emit(f"    ldr {reg}, [sp], #16")

    def emit_local_load(self, slot: int, reg: str) -> None:
        if self.arch == "x86_64":
            self.emit(f"    mov {reg}, [rbp - {8 * (slot + 1)}]")
        else:
            off = 16 * (slot + 1)
            if off <= 255:
                self.emit(f"    ldur {reg}, [x29, #-{off}]")
            else:
                self.emit(f"    sub x9, x29, #{off}")
                self.emit(f"    ldr {reg}, [x9]")

    def emit_local_store(self, slot: int, reg: str) -> None:
        if self.arch == "x86_64":
            self.emit(f"    mov [rbp - {8 * (slot + 1)}], {reg}")
        else:
            off = 16 * (slot + 1)
            if off <= 255:
                self.emit(f"    stur {reg}, [x29, #-{off}]")
            else:
                self.emit(f"    sub x9, x29, #{off}")
                self.emit(f"    str {reg}, [x9]")

    def emit_param_load(self, index: int, total: int, reg: str) -> None:
        if self.arch == "x86_64":
            off = 16 + 8 * (total - 1 - index)
            self.emit(f"    mov {reg}, [rbp + {off}]")
        else:
            off = 16 + 16 * (total - 1 - index)
            if off <= 255:
                self.emit(f"    ldur {reg}, [x29, #{off}]")
            else:
                self.emit(f"    add x9, x29, #{off}")
                self.emit(f"    ldr {reg}, [x9]")

    def emit_box(self) -> None:
        if self.arch == "x86_64":
            self.emit("    shl rax, 1")
            self.emit("    or rax, 1")
        else:
            self.emit("    lsl x0, x0, #1")
            self.emit("    orr x0, x0, #1")

    def emit_decode(self, reg: str) -> None:
        if self.arch == "x86_64":
            self.emit(f"    sar {reg}, 1")
        else:
            self.emit(f"    asr {reg}, {reg}, #1")

    def emit_truthy_bool(self) -> None:
        """Convert current raw tagged value to boxed boolean (true iff != 0)."""
        if self.arch == "x86_64":
            self.emit("    xor edx, edx")
            self.emit("    cmp rax, 1")
            self.emit("    setne dl")
            self.emit("    mov rax, rdx")
        else:
            self.emit("    cmp x0, #1")
            self.emit("    cset x1, ne")
            self.emit("    mov x0, x1")
        self.emit_box()

    def emit_jump_if_false(self, label: str) -> None:
        if self.arch == "x86_64":
            self.emit("    cmp rax, 1")
            self.emit(f"    je {label}")
        else:
            self.emit("    cmp x0, #1")
            self.emit(f"    b.eq {label}")

    def emit_jump(self, label: str) -> None:
        if self.arch == "x86_64":
            self.emit(f"    jmp {label}")
        else:
            self.emit(f"    b {label}")

    def emit_label_line(self, label: str) -> None:
        self.lines.append(label + ":")

    # ---- expressions ----------------------------------------------------
    def gen_expr(self, e: Expr, slots: dict[str, int],
                 fn_params: list[str]) -> None:
        if isinstance(e, IntLit):
            self.emit_load_int(e.value)
            return
        if isinstance(e, StrLit):
            self.emit_load_str(e.value)
            return
        if isinstance(e, Var):
            if e.name not in slots:
                raise FinterError(f"line {e.line}: unknown variable {e.name}")
            self.emit_local_load(slots[e.name], "rax" if self.arch == "x86_64"
                                 else "x0")
            return
        if isinstance(e, UnaryExpr):
            self.gen_expr(e.operand, slots, fn_params)
            if e.op == "-":
                if self.arch == "x86_64":
                    self.emit("    sar rax, 1")
                    self.emit("    neg rax")
                else:
                    self.emit("    asr x0, x0, #1")
                    self.emit("    neg x0, x0")
                self.emit_box()
            elif e.op == "not":
                if self.arch == "x86_64":
                    self.emit("    xor edx, edx")
                    self.emit("    cmp rax, 1")
                    self.emit("    sete dl")
                    self.emit("    mov rax, rdx")
                else:
                    self.emit("    cmp x0, #1")
                    self.emit("    cset x1, eq")
                    self.emit("    mov x0, x1")
                self.emit_box()
            else:
                raise FinterError(f"line {e.line}: unknown unary operator {e.op}")
            return
        if isinstance(e, BinaryExpr):
            self.gen_binary(e, slots, fn_params)
            return
        if isinstance(e, CallExpr):
            if e.name not in self.funcs:
                raise FinterError(f"line {e.line}: unknown function {e.name}")
            fn = self.funcs[e.name]
            if len(e.args) != len(fn.params):
                raise FinterError(
                    f"line {e.line}: {e.name} expects {len(fn.params)} "
                    f"arguments, got {len(e.args)}")
            for arg in e.args:
                self.gen_expr(arg, slots, fn_params)
                self.emit_push("rax" if self.arch == "x86_64" else "x0")
            if self.arch == "x86_64":
                self.emit(f"    call finter_fn_{e.name}")
                if e.args:
                    self.emit(f"    add rsp, {8 * len(e.args)}")
            else:
                self.emit(f"    bl finter_fn_{e.name}")
                if e.args:
                    self.emit(f"    add sp, sp, #{16 * len(e.args)}")
            return
        raise FinterError(f"line {e.line}: unsupported expression")

    def gen_binary(self, e: BinaryExpr, slots: dict[str, int],
                   fn_params: list[str]) -> None:
        if e.op == "and":
            false_lbl = self.label("and_false")
            end_lbl = self.label("and_end")
            self.gen_expr(e.left, slots, fn_params)
            self.emit_jump_if_false(false_lbl)
            self.gen_expr(e.right, slots, fn_params)
            self.emit_truthy_bool()
            self.emit_jump(end_lbl)
            self.emit_label_line(false_lbl)
            if self.arch == "x86_64":
                self.emit("    mov rax, 1")
            else:
                self.emit("    mov x0, #1")
            self.emit_label_line(end_lbl)
            return
        if e.op == "or":
            right_lbl = self.label("or_right")
            end_lbl = self.label("or_end")
            self.gen_expr(e.left, slots, fn_params)
            self.emit_jump_if_false(right_lbl)
            if self.arch == "x86_64":
                self.emit("    movabs rax, 0x0000000000000003")
            else:
                self.emit("    mov x0, #3")
            self.emit_jump(end_lbl)
            self.emit_label_line(right_lbl)
            self.gen_expr(e.right, slots, fn_params)
            self.emit_truthy_bool()
            self.emit_label_line(end_lbl)
            return
        self.gen_expr(e.left, slots, fn_params)
        self.emit_push("rax" if self.arch == "x86_64" else "x0")
        self.gen_expr(e.right, slots, fn_params)
        self.emit_pop("rcx" if self.arch == "x86_64" else "x1")
        if self.arch == "x86_64":
            if e.op in ("==", "!="):
                self.emit("    xor edx, edx")
                self.emit("    cmp rcx, rax")
                self.emit("    sete dl" if e.op == "==" else "    setne dl")
                self.emit("    mov rax, rdx")
                self.emit_box()
                return
            self.emit("    sar rcx, 1")
            self.emit("    sar rax, 1")
            if e.op == "+":
                self.emit("    add rax, rcx")
            elif e.op == "-":
                self.emit("    sub rcx, rax")
                self.emit("    mov rax, rcx")
            elif e.op == "*":
                self.emit("    imul rax, rcx")
            elif e.op == "/":
                self.emit("    mov r8, rax")
                self.emit("    mov rax, rcx")
                self.emit("    cqo")
                self.emit("    idiv r8")
            elif e.op == "%":
                self.emit("    mov r8, rax")
                self.emit("    mov rax, rcx")
                self.emit("    cqo")
                self.emit("    idiv r8")
                self.emit("    mov rax, rdx")
            elif e.op in ("<", "<=", ">", ">="):
                cc = {"<": "setl", "<=": "setle", ">": "setg", ">=": "setge"}[e.op]
                self.emit("    xor edx, edx")
                self.emit("    cmp rcx, rax")
                self.emit(f"    {cc} dl")
                self.emit("    mov rax, rdx")
                self.emit_box()
                return
            else:
                raise FinterError(f"line {e.line}: unknown operator {e.op}")
            self.emit_box()
            return
        # arm64
        if e.op in ("==", "!="):
            self.emit("    cmp x1, x0")
            self.emit("    cset x0, " + ("eq" if e.op == "==" else "ne"))
            self.emit_box()
            return
        self.emit("    asr x1, x1, #1")
        self.emit("    asr x0, x0, #1")
        if e.op == "+":
            self.emit("    add x0, x1, x0")
        elif e.op == "-":
            self.emit("    sub x0, x1, x0")
        elif e.op == "*":
            self.emit("    mul x0, x1, x0")
        elif e.op == "/":
            self.emit("    sdiv x0, x1, x0")
        elif e.op == "%":
            self.emit("    sdiv x2, x1, x0")
            self.emit("    msub x0, x2, x0, x1")
        elif e.op in ("<", "<=", ">", ">="):
            self.emit("    cmp x1, x0")
            cond = {"<": "lt", "<=": "le", ">": "gt", ">=": "ge"}[e.op]
            self.emit(f"    cset x0, {cond}")
            self.emit_box()
            return
        else:
            raise FinterError(f"line {e.line}: unknown operator {e.op}")
        self.emit_box()

    # ---- statements -----------------------------------------------------
    def collect_slots(self, fn: Func) -> tuple[dict[str, int], list[RepeatStmt]]:
        slots: dict[str, int] = {}
        repeats: list[RepeatStmt] = []
        for p in fn.params:
            if p in slots:
                raise FinterError(f"line {fn.line}: duplicate parameter {p}")
            slots[p] = len(slots)

        def walk(stmts: list[Stmt]) -> None:
            for s in stmts:
                if isinstance(s, BindStmt):
                    if s.name in slots:
                        raise FinterError(
                            f"line {s.line}: duplicate binding {s.name}")
                    slots[s.name] = len(slots)
                elif isinstance(s, AssignStmt):
                    if s.name not in slots:
                        raise FinterError(
                            f"line {s.line}: assignment to unknown variable {s.name}")
                elif isinstance(s, WhenStmt):
                    walk(s.then_body)
                    if s.else_body is not None:
                        walk(s.else_body)
                elif isinstance(s, WhileStmt):
                    walk(s.body)
                elif isinstance(s, RepeatStmt):
                    s.slot = len(slots)
                    repeats.append(s)
                    walk(s.body)
        walk(fn.body)
        return slots, repeats

    def gen_cond(self, e: Expr, slots: dict[str, int], fn_params: list[str]) -> None:
        self.gen_expr(e, slots, fn_params)

    def gen_block(self, body: list[Stmt], slots: dict[str, int],
                  fn_params: list[str], ret_label: str) -> None:
        for s in body:
            self.gen_stmt(s, slots, fn_params, ret_label)

    def gen_stmt(self, s: Stmt, slots: dict[str, int], fn_params: list[str],
                 ret_label: str) -> None:
        if isinstance(s, BindStmt):
            self.gen_expr(s.expr, slots, fn_params)
            self.emit_local_store(slots[s.name],
                                  "rax" if self.arch == "x86_64" else "x0")
        elif isinstance(s, AssignStmt):
            if s.name not in slots:
                raise FinterError(f"line {s.line}: unknown variable {s.name}")
            self.gen_expr(s.expr, slots, fn_params)
            self.emit_local_store(slots[s.name],
                                  "rax" if self.arch == "x86_64" else "x0")
        elif isinstance(s, ExprStmt):
            self.gen_expr(s.expr, slots, fn_params)
        elif isinstance(s, SayStmt):
            self.gen_expr(s.expr, slots, fn_params)
            if self.arch == "x86_64":
                self.emit("    call __finter_say" if s.newline
                          else "    call __finter_emit")
            else:
                self.emit("    bl __finter_say" if s.newline
                          else "    bl __finter_emit")
        elif isinstance(s, ReturnStmt):
            if s.expr is None:
                self.emit_load_int(0)
            else:
                self.gen_expr(s.expr, slots, fn_params)
            self.emit_jump(ret_label)
        elif isinstance(s, WhenStmt):
            else_lbl = self.label("when_else")
            end_lbl = self.label("when_end")
            self.gen_cond(s.cond, slots, fn_params)
            self.emit_jump_if_false(else_lbl if s.else_body is not None
                                    else end_lbl)
            self.gen_block(s.then_body, slots, fn_params, ret_label)
            if s.else_body is not None:
                self.emit_jump(end_lbl)
                self.emit_label_line(else_lbl)
                self.gen_block(s.else_body, slots, fn_params, ret_label)
            self.emit_label_line(end_lbl)
        elif isinstance(s, WhileStmt):
            top_lbl = self.label("while_top")
            end_lbl = self.label("while_end")
            self.emit_label_line(top_lbl)
            self.gen_cond(s.cond, slots, fn_params)
            self.emit_jump_if_false(end_lbl)
            self.gen_block(s.body, slots, fn_params, ret_label)
            self.emit_jump(top_lbl)
            self.emit_label_line(end_lbl)
        elif isinstance(s, RepeatStmt):
            top_lbl = self.label("repeat_top")
            end_lbl = self.label("repeat_end")
            self.gen_expr(s.count, slots, fn_params)
            if self.arch == "x86_64":
                self.emit("    sar rax, 1")
                self.emit_local_store(s.slot, "rax")
            else:
                self.emit("    asr x0, x0, #1")
                self.emit_local_store(s.slot, "x0")
            self.emit_label_line(top_lbl)
            if self.arch == "x86_64":
                self.emit_local_load(s.slot, "rax")
                self.emit("    cmp rax, 0")
                self.emit(f"    jle {end_lbl}")
            else:
                self.emit_local_load(s.slot, "x0")
                self.emit("    cmp x0, #0")
                self.emit(f"    b.le {end_lbl}")
            self.gen_block(s.body, slots, fn_params, ret_label)
            if self.arch == "x86_64":
                self.emit_local_load(s.slot, "rax")
                self.emit("    sub rax, 1")
                self.emit_local_store(s.slot, "rax")
            else:
                self.emit_local_load(s.slot, "x0")
                self.emit("    sub x0, x0, #1")
                self.emit_local_store(s.slot, "x0")
            self.emit_jump(top_lbl)
            self.emit_label_line(end_lbl)
        else:
            raise FinterError(f"line {s.line}: unsupported statement")

    def gen_function(self, fn: Func) -> None:
        slots, _ = self.collect_slots(fn)
        frame_slots = len(slots)
        if self.arch == "x86_64":
            frame = ((frame_slots * 8 + 15) // 16) * 16
            self.emit(f"finter_fn_{fn.name}:")
            self.emit("    push rbp")
            self.emit("    mov rbp, rsp")
            if frame:
                self.emit(f"    sub rsp, {frame}")
            for i, p in enumerate(fn.params):
                self.emit_param_load(i, len(fn.params), "rax")
                self.emit_local_store(slots[p], "rax")
            ret_lbl = f".Lret_{fn.name}"
            self.gen_block(fn.body, slots, fn.params, ret_lbl)
            self.emit_load_int(0)
            self.emit_label_line(ret_lbl)
            self.emit("    leave")
            self.emit("    ret")
        else:
            frame = ((frame_slots * 16 + 15) // 16) * 16
            self.emit(f"finter_fn_{fn.name}:")
            self.emit("    stp x29, x30, [sp, #-16]!")
            self.emit("    mov x29, sp")
            if frame:
                self.emit(f"    sub sp, sp, #{frame}")
            for i, p in enumerate(fn.params):
                self.emit_param_load(i, len(fn.params), "x0")
                self.emit_local_store(slots[p], "x0")
            ret_lbl = f".Lret_{fn.name}"
            self.gen_block(fn.body, slots, fn.params, ret_lbl)
            self.emit_load_int(0)
            self.emit_label_line(ret_lbl)
            self.emit("    mov sp, x29")
            self.emit("    ldp x29, x30, [sp], #16")
            self.emit("    ret")

    def emit_runtime(self) -> None:
        if self.arch == "x86_64":
            self.emit(".section .rodata")
            self.emit(".balign 8")
            self.emit("__finter_nl:")
            self.emit("    .byte 10")
            for label, raw in self.strings:
                self.emit(".balign 8")
                self.emit(label + ":")
                self.emit("    .byte " + ", ".join(str(b) for b in raw))
            self.emit(".text")
            self.emit("__finter_emit:")
            self.emit("    push rbp")
            self.emit("    mov rbp, rsp")
            self.emit("    sub rsp, 64")
            self.emit("    test al, 1")
            self.emit("    jz .Lemit_str")
            self.emit("    sar rax, 1")
            self.emit("    lea rdi, [rbp - 8]")
            self.emit("    mov r9b, 0")
            self.emit("    test rax, rax")
            self.emit("    jns .Lemit_pos")
            self.emit("    mov r9b, 1")
            self.emit("    neg rax")
            self.emit(".Lemit_pos:")
            self.emit("    mov r8, 10")
            self.emit(".Lemit_loop:")
            self.emit("    xor rdx, rdx")
            self.emit("    div r8")
            self.emit("    add dl, 48")
            self.emit("    dec rdi")
            self.emit("    mov [rdi], dl")
            self.emit("    test rax, rax")
            self.emit("    jnz .Lemit_loop")
            self.emit("    test r9b, r9b")
            self.emit("    jz .Lemit_nosign")
            self.emit("    dec rdi")
            self.emit("    mov byte ptr [rdi], 45")
            self.emit(".Lemit_nosign:")
            self.emit("    lea rdx, [rbp - 8]")
            self.emit("    sub rdx, rdi")
            self.emit("    mov rsi, rdi")
            self.emit("    mov rdi, 1")
            self.emit("    mov rax, 14")
            self.emit("    int 0x80")
            self.emit("    leave")
            self.emit("    ret")
            self.emit(".Lemit_str:")
            self.emit("    mov rsi, rax")
            self.emit("    mov rdi, rsi")
            self.emit("    xor rdx, rdx")
            self.emit(".Lemit_slen:")
            self.emit("    cmp byte ptr [rdi], 0")
            self.emit("    je .Lemit_sdone")
            self.emit("    inc rdi")
            self.emit("    inc rdx")
            self.emit("    jmp .Lemit_slen")
            self.emit(".Lemit_sdone:")
            self.emit("    mov rdi, 1")
            self.emit("    mov rax, 14")
            self.emit("    int 0x80")
            self.emit("    leave")
            self.emit("    ret")
            self.emit("__finter_say:")
            self.emit("    call __finter_emit")
            self.emit("    lea rsi, [rip + __finter_nl]")
            self.emit("    mov rdi, 1")
            self.emit("    mov rdx, 1")
            self.emit("    mov rax, 14")
            self.emit("    int 0x80")
            self.emit("    ret")
        else:
            self.emit(".section .rodata")
            self.emit(".balign 8")
            self.emit("__finter_nl:")
            self.emit("    .byte 10")
            for label, raw in self.strings:
                self.emit(".balign 8")
                self.emit(label + ":")
                self.emit("    .byte " + ", ".join(str(b) for b in raw))
            self.emit(".text")
            self.emit("__finter_emit:")
            self.emit("    stp x29, x30, [sp, #-16]!")
            self.emit("    mov x29, sp")
            self.emit("    sub sp, sp, #64")
            self.emit("    tst x0, #1")
            self.emit("    b.eq .Lemit_str")
            self.emit("    asr x0, x0, #1")
            self.emit("    add x1, sp, #64")
            self.emit("    mov x2, x1")
            self.emit("    mov x3, #0")
            self.emit("    cmp x0, #0")
            self.emit("    b.ge .Lemit_pos")
            self.emit("    mov x3, #1")
            self.emit("    neg x0, x0")
            self.emit(".Lemit_pos:")
            self.emit("    mov x4, #10")
            self.emit(".Lemit_loop:")
            self.emit("    udiv x5, x0, x4")
            self.emit("    msub x6, x5, x4, x0")
            self.emit("    add x6, x6, #48")
            self.emit("    sub x1, x1, #1")
            self.emit("    strb w6, [x1]")
            self.emit("    mov x0, x5")
            self.emit("    cbnz x0, .Lemit_loop")
            self.emit("    cbz x3, .Lemit_nosign")
            self.emit("    sub x1, x1, #1")
            self.emit("    mov w6, #45")
            self.emit("    strb w6, [x1]")
            self.emit(".Lemit_nosign:")
            self.emit("    sub x2, x2, x1")
            self.emit("    mov x0, #1")
            self.emit("    mov x8, #14")
            self.emit("    svc #0")
            self.emit("    b .Lemit_done")
            self.emit(".Lemit_str:")
            self.emit("    mov x1, x0")
            self.emit("    mov x2, #0")
            self.emit(".Lemit_slen:")
            self.emit("    ldrb w3, [x1, x2]")
            self.emit("    cbz w3, .Lemit_sdone")
            self.emit("    add x2, x2, #1")
            self.emit("    b .Lemit_slen")
            self.emit(".Lemit_sdone:")
            self.emit("    mov x0, #1")
            self.emit("    mov x8, #14")
            self.emit("    svc #0")
            self.emit(".Lemit_done:")
            self.emit("    mov sp, x29")
            self.emit("    ldp x29, x30, [sp], #16")
            self.emit("    ret")
            self.emit("__finter_say:")
            self.emit("    stp x29, x30, [sp, #-16]!")
            self.emit("    bl __finter_emit")
            self.emit("    adrp x1, __finter_nl")
            self.emit("    add x1, x1, :lo12:__finter_nl")
            self.emit("    mov x0, #1")
            self.emit("    mov x2, #1")
            self.emit("    mov x8, #14")
            self.emit("    svc #0")
            self.emit("    ldp x29, x30, [sp], #16")
            self.emit("    ret")

    def generate(self) -> str:
        if self.arch == "x86_64":
            self.emit(".intel_syntax noprefix")
        self.emit(".text")
        self.emit(".globl _start")
        self.emit("_start:")
        if self.arch == "x86_64":
            self.emit("    call finter_fn_main")
            self.emit("    sar rax, 1")
            self.emit("    mov rdi, rax")
            self.emit("    mov rax, 60")
            self.emit("    int 0x80")
            self.emit("_start_halt:")
            self.emit("    jmp _start_halt")
        else:
            self.emit("    bl finter_fn_main")
            self.emit("    asr x0, x0, #1")
            self.emit("    mov x8, #60")
            self.emit("    svc #0")
            self.emit(".Lstart_halt:")
            self.emit("    b .Lstart_halt")
        for fn in self.prog.funcs:
            self.gen_function(fn)
        self.emit_runtime()
        self.emit("")
        return "\n".join(self.lines)


def compile_finter(arch: str, out_path: Path, src_path: Path,
                   emit_asm: Optional[Path] = None) -> None:
    src = src_path.read_text(encoding="utf-8")
    try:
        prog = Parser(lex(src)).parse()
        asm = Codegen(prog, arch).generate()
    except FinterError as exc:
        raise SystemExit(f"finterc: {src_path}: {exc}") from None
    out_path.parent.mkdir(parents=True, exist_ok=True)
    try:
        _compile_asm(arch, out_path, asm, emit_asm)
    except FinterError as exc:
        raise SystemExit(f"finterc: {src_path}: {exc}") from None


def _compile_asm(arch: str, out_path: Path, asm: str,
                 emit_asm: Optional[Path]) -> None:
    with tempfile.TemporaryDirectory(prefix="finterc-") as td:
        tdir = Path(td)
        asm_path = tdir / "program.s"
        obj_path = tdir / "program.o"
        asm_path.write_text(asm, encoding="utf-8")
        if emit_asm:
            emit_asm.parent.mkdir(parents=True, exist_ok=True)
            emit_asm.write_text(asm, encoding="utf-8")
        def linker_for(name: str) -> Path:
            for candidate in (ROOT / "src/user" / name,
                              ROOT / "linker" / name):
                if candidate.is_file():
                    return candidate
            raise FinterError(f"Finter linker script not found: {name}")

        def run_tool(cmd: list[str]) -> None:
            try:
                subprocess.run(cmd, check=True)
            except FileNotFoundError as exc:
                raise FinterError(f"tool not found: {cmd[0]}") from exc
            except subprocess.CalledProcessError as exc:
                raise FinterError(
                    f"tool failed ({exc.returncode}): {' '.join(cmd)}") from exc

        if arch == "x86_64":
            cc = os.environ.get("FINTER_CC") or os.environ.get("CC") or "cc"
            ld = os.environ.get("FINTER_LD") or os.environ.get("LD") or "ld"
            link = linker_for("user.ld")
            run_tool([cc, "-m64", "-c", str(asm_path), "-o", str(obj_path)])
            run_tool([ld, "-m", "elf_x86_64", "-s", "-T", str(link),
                      "-o", str(out_path), str(obj_path)])
        else:
            cc = os.environ.get("FINTER_ARM64_CC") or "clang"
            ld = os.environ.get("FINTER_ARM64_LD") or "aarch64-linux-gnu-ld"
            link = linker_for("user_arm64.ld")
            run_tool([cc, "--target=aarch64-none-elf", "-c", str(asm_path),
                      "-o", str(obj_path)])
            run_tool([ld, "-s", "-T", str(link), "-o", str(out_path),
                      str(obj_path)])


def main(argv: Optional[list[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Compile Finter source to Finte native ELF64")
    ap.add_argument("source", type=Path)
    ap.add_argument("-o", "--output", type=Path, required=True)
    ap.add_argument("--arch", choices=["x86_64", "arm64"], default="x86_64")
    ap.add_argument("--emit-asm", type=Path, default=None)
    args = ap.parse_args(argv)
    compile_finter(args.arch, args.output, args.source, args.emit_asm)
    print(f"finterc: {args.source} -> {args.output} ({args.arch})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
