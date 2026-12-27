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
    "fn", "native", "import", "end", "bind", "say", "emit", "when", "elif",
    "else", "while", "repeat", "for", "in", "to", "by", "break", "continue",
    "swap", "exit", "assert", "return", "and", "or", "not", "true", "false",
}
TWO_CHAR = {"==", "!=", "<=", ">=", "+=", "-=", "*=", "/=", "%=", "++",
            "--"}
SINGLE = set("+-*/%<>=(),[]?:")
INT_MIN = -(1 << 62)
INT_MAX = (1 << 62) - 1

# Built-in runtime functions implemented by the Finter graphics/track runtime
# in libfinte.a (src/user/lib/finter_gfx.c).  They need no `native fn`
# declarations or per-program bridge objects.
BUILTIN_RAW = {
    "gfx_init": ("finter_gfx_init", 0),
    "gfx_end": ("finter_gfx_end", 0),
    "gfx_sleep": ("finter_gfx_sleep", 1),
    "gfx_input": ("finter_gfx_input", 0),
    "gfx_set_player": ("finter_gfx_set_player", 5),
    "gfx_set_ai": ("finter_gfx_set_ai", 3),
    "gfx_set_race": ("finter_gfx_set_race", 5),
    "gfx_set_flags": ("finter_gfx_set_flags", 2),
    "gfx_ai_x": ("finter_gfx_ai_x", 1),
    "gfx_ai_z": ("finter_gfx_ai_z", 1),
    "gfx_frame": ("finter_gfx_frame", 0),
    "track_count": ("finter_track_count", 0),
    "track_set": ("finter_track_set", 1),
    "track_start_prog": ("finter_track_start_prog", 0),
    "track_start_x": ("finter_track_start_x", 0),
    "track_start_z": ("finter_track_start_z", 0),
    "track_start_fx": ("finter_track_start_fx", 0),
    "track_start_fz": ("finter_track_start_fz", 0),
    "track_half_width": ("finter_track_half_width", 0),
    "track_base_speed": ("finter_track_base_speed", 0),
    "track_query": ("finter_track_query", 2),
    "track_lane": ("finter_track_lane", 1),
    "track_limit": ("finter_track_limit", 1),
    "track_x": ("finter_track_x", 2),
    "track_z": ("finter_track_z", 2),
}
BUILTIN_INLINE = {"len": 1, "array": 2, "abs": 1, "min": 2, "max": 2,
                  "clamp": 3}
ALL_BUILTINS = set(BUILTIN_RAW) | set(BUILTIN_INLINE)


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
class ArrayLit(Expr):
    elems: list[Expr] = field(default_factory=list)
    tmp_slot: int = -1


@dataclass
class IndexExpr(Expr):
    base: Expr = None  # type: ignore[assignment]
    index: Expr = None  # type: ignore[assignment]


@dataclass
class TernaryExpr(Expr):
    cond: Expr = None  # type: ignore[assignment]
    then_expr: Expr = None  # type: ignore[assignment]
    else_expr: Expr = None  # type: ignore[assignment]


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
class IndexAssignStmt(Stmt):
    name: str = ""
    index: Expr = None  # type: ignore[assignment]
    expr: Expr = None  # type: ignore[assignment]
    op: str = "="


@dataclass
class SwapStmt(Stmt):
    a: str = ""
    b: str = ""


@dataclass
class BreakStmt(Stmt):
    pass


@dataclass
class ContinueStmt(Stmt):
    pass


@dataclass
class ExitStmt(Stmt):
    expr: Expr = None  # type: ignore[assignment]


@dataclass
class AssertStmt(Stmt):
    cond: Expr = None  # type: ignore[assignment]


@dataclass
class ForStmt(Stmt):
    var: str = ""
    start: Expr = None  # type: ignore[assignment]
    end_expr: Expr = None  # type: ignore[assignment]
    step: Optional[Expr] = None
    body: list[Stmt] = field(default_factory=list)
    slot: int = -1
    end_slot: int = -1
    step_slot: int = -1


@dataclass
class ForInStmt(Stmt):
    var: str = ""
    iter_expr: Expr = None  # type: ignore[assignment]
    body: list[Stmt] = field(default_factory=list)
    slot: int = -1
    arr_slot: int = -1
    idx_slot: int = -1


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
    elifs: list[tuple[Expr, list[Stmt]]] = field(default_factory=list)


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
class NativeFunc:
    name: str
    params: list[str]
    line: int


@dataclass
class Program:
    funcs: list[Func]
    natives: list[NativeFunc] = field(default_factory=list)
    imports: list[tuple[str, int]] = field(default_factory=list)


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
        natives: list[NativeFunc] = []
        imports: list[tuple[str, int]] = []
        self.skip_nl()
        while self.cur().kind != "EOF":
            if self.is_kw("import"):
                imports.append(self.parse_import())
            elif self.is_kw("native"):
                natives.append(self.parse_native())
            elif self.is_kw("fn"):
                funcs.append(self.parse_func())
            else:
                self.fail("top-level statement must be import, fn or native fn")
            self.skip_nl()
        return Program(funcs, natives, imports)

    def parse_import(self) -> tuple[str, int]:
        start = self.advance()  # import
        tok = self.cur()
        if tok.kind != "STR":
            self.fail("import expects a quoted .finter path")
        self.advance()
        self.expect_nl()
        return str(tok.val), start.line

    def parse_native(self) -> NativeFunc:
        start = self.advance()  # native
        if not self.is_kw("fn"):
            self.fail("expected fn after native")
        self.advance()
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
        return NativeFunc(str(name_tok.val), params, start.line)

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
            if self.is_kw("end") or self.is_kw("else") or self.is_kw("elif"):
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
                    self.is_kw("else") or self.is_kw("elif"):
                expr = None
            else:
                expr = self.parse_expr()
            self.expect_nl()
            return ReturnStmt(t.line, expr)
        if self.is_kw("break"):
            self.advance()
            self.expect_nl()
            return BreakStmt(t.line)
        if self.is_kw("continue"):
            self.advance()
            self.expect_nl()
            return ContinueStmt(t.line)
        if self.is_kw("swap"):
            self.advance()
            a = self.expect_ident()
            self.expect_op(",")
            b = self.expect_ident()
            self.expect_nl()
            return SwapStmt(t.line, str(a.val), str(b.val))
        if self.is_kw("exit"):
            self.advance()
            if self.cur().kind in ("NL", "EOF") or self.is_kw("end") or \
                    self.is_kw("else") or self.is_kw("elif"):
                expr = IntLit(t.line, 0)
            else:
                expr = self.parse_expr()
            self.expect_nl()
            return ExitStmt(t.line, expr)
        if self.is_kw("assert"):
            self.advance()
            cond = self.parse_expr()
            self.expect_nl()
            return AssertStmt(t.line, cond)
        if self.is_kw("when"):
            self.advance()
            cond = self.parse_expr()
            self.expect_nl()
            then_body = self.parse_block()
            elifs: list[tuple[Expr, list[Stmt]]] = []
            while self.is_kw("elif"):
                self.advance()
                ec = self.parse_expr()
                self.expect_nl()
                eb = self.parse_block()
                elifs.append((ec, eb))
            else_body = None
            if self.is_kw("else"):
                self.advance()
                self.expect_nl()
                else_body = self.parse_block()
            if not self.is_kw("end"):
                self.fail("expected end to close when")
            self.advance()
            self.expect_nl()
            return WhenStmt(t.line, cond, then_body, else_body, elifs)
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
        if self.is_kw("for"):
            self.advance()
            var = self.expect_ident()
            if self.is_kw("in"):
                self.advance()
                it = self.parse_expr()
                self.expect_nl()
                body = self.parse_block()
                if not self.is_kw("end"):
                    self.fail("expected end to close for")
                self.advance()
                self.expect_nl()
                return ForInStmt(t.line, str(var.val), it, body)
            self.expect_op("=")
            start = self.parse_expr()
            if not self.is_kw("to"):
                self.fail("expected 'to' in numeric for loop")
            self.advance()
            end_expr = self.parse_expr()
            step = None
            if self.is_kw("by"):
                self.advance()
                step = self.parse_expr()
            self.expect_nl()
            body = self.parse_block()
            if not self.is_kw("end"):
                self.fail("expected end to close for")
            self.advance()
            self.expect_nl()
            return ForStmt(t.line, str(var.val), start, end_expr, step, body)
        assign_ops = {"=": "=", "+=": "+", "-=": "-", "*=": "*", "/=": "/",
                      "%=": "%"}
        if t.kind == "IDENT" and t.val not in KEYWORDS and \
                self.peek().kind == "OP" and self.peek().val in assign_ops:
            name = self.advance()
            op = str(self.advance().val)
            rhs = self.parse_expr()
            self.expect_nl()
            if op == "=":
                return AssignStmt(t.line, str(name.val), rhs)
            return AssignStmt(
                t.line, str(name.val),
                BinaryExpr(t.line, assign_ops[op], Var(t.line, str(name.val)),
                           rhs))
        if t.kind == "OP" and t.val in ("++", "--") and \
                self.peek().kind == "IDENT" and self.peek().val not in KEYWORDS:
            op = str(self.advance().val)
            name = self.advance()
            if self.is_op("["):
                self.advance()
                idx = self.parse_expr()
                self.expect_op("]")
                self.expect_nl()
                return IndexAssignStmt(t.line, str(name.val), idx,
                                       IntLit(t.line, 1), op[0])
            self.expect_nl()
            return AssignStmt(
                t.line, str(name.val),
                BinaryExpr(t.line, op[0], Var(t.line, str(name.val)),
                           IntLit(t.line, 1)))
        if t.kind == "IDENT" and t.val not in KEYWORDS and \
                self.peek().kind == "OP" and self.peek().val in ("++", "--") and \
                self.peek(2).kind in ("NL", "EOF"):
            name = self.advance()
            op = str(self.advance().val)
            self.expect_nl()
            return AssignStmt(
                t.line, str(name.val),
                BinaryExpr(t.line, op[0], Var(t.line, str(name.val)),
                           IntLit(t.line, 1)))
        if t.kind == "IDENT" and t.val not in KEYWORDS and \
                self.peek().kind == "OP" and self.peek().val == "[":
            idx_op = self._index_assign_ahead()
            if idx_op is not None:
                name = self.advance()
                self.expect_op("[")
                idx = self.parse_expr()
                self.expect_op("]")
                if idx_op in ("++", "--"):
                    self.advance()
                    self.expect_nl()
                    return IndexAssignStmt(
                        t.line, str(name.val), idx, IntLit(t.line, 1),
                        idx_op[0])
                self.advance()  # = or compound op
                rhs = self.parse_expr()
                self.expect_nl()
                op = "=" if idx_op == "=" else idx_op[0]
                return IndexAssignStmt(t.line, str(name.val), idx, rhs, op)
        expr = self.parse_expr()
        self.expect_nl()
        return ExprStmt(t.line, expr)

    def _index_assign_ahead(self) -> Optional[str]:
        depth = 0
        idx = self.pos + 1
        while idx < len(self.toks):
            t = self.toks[idx]
            if t.kind == "OP" and t.val == "[":
                depth += 1
            elif t.kind == "OP" and t.val == "]":
                depth -= 1
                if depth == 0:
                    nxt = self.toks[idx + 1] if idx + 1 < len(self.toks) \
                        else self.toks[-1]
                    if nxt.kind == "OP" and nxt.val in (
                            "=", "+=", "-=", "*=", "/=", "%=", "++", "--"):
                        return str(nxt.val)
                    return None
            elif t.kind in ("NL", "EOF"):
                return None
            idx += 1
        return None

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
        if min_prec == 0 and self.is_op("?"):
            q = self.advance()
            then_e = self.parse_expr(0)
            self.expect_op(":")
            else_e = self.parse_expr(0)
            return TernaryExpr(q.line, lhs, then_e, else_e)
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
            expr: Expr = IntLit(t.line, int(t.val))
        elif t.kind == "STR":
            self.advance()
            expr = StrLit(t.line, str(t.val))
        elif self.is_op("("):
            self.advance()
            expr = self.parse_expr()
            self.expect_op(")")
        elif self.is_op("["):
            self.advance()
            elems: list[Expr] = []
            if not self.is_op("]"):
                while True:
                    elems.append(self.parse_expr())
                    if self.is_op(","):
                        self.advance()
                        continue
                    break
            self.expect_op("]")
            expr = ArrayLit(t.line, elems)
        elif t.kind == "IDENT":
            if t.val in ("true", "false"):
                self.advance()
                expr = IntLit(t.line, 1 if t.val == "true" else 0)
            elif t.val in KEYWORDS:
                self.fail(f"unexpected keyword {t.val}")
            else:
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
                    expr = CallExpr(t.line, str(t.val), args)
                else:
                    expr = Var(t.line, str(t.val))
        else:
            self.fail("expected expression")
        while self.is_op("["):
            self.advance()
            idx = self.parse_expr()
            self.expect_op("]")
            expr = IndexExpr(t.line, expr, idx)
        return expr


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
        self.uses_array_runtime = False
        self.loop_stack: list[tuple[str, str]] = []
        self.funcs: dict[str, Func] = {}
        for fn in prog.funcs:
            if fn.name in ALL_BUILTINS:
                raise FinterError(
                    f"line {fn.line}: {fn.name} is a built-in runtime name")
            if fn.name in self.funcs:
                raise FinterError(f"line {fn.line}: duplicate function {fn.name}")
            self.funcs[fn.name] = fn
        self.natives: dict[str, NativeFunc] = {}
        for nf in prog.natives:
            if nf.name in ALL_BUILTINS:
                raise FinterError(
                    f"line {nf.line}: {nf.name} is a built-in runtime name")
            if nf.name in self.natives or nf.name in self.funcs:
                raise FinterError(
                    f"line {nf.line}: duplicate function {nf.name}")
            self.natives[nf.name] = nf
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
        if isinstance(e, ArrayLit):
            self.gen_array_lit(e, slots, fn_params)
            return
        if isinstance(e, IndexExpr):
            self.gen_index_read(e, slots, fn_params)
            return
        if isinstance(e, TernaryExpr):
            else_lbl = self.label("tern_else")
            end_lbl = self.label("tern_end")
            self.gen_expr(e.cond, slots, fn_params)
            self.emit_jump_if_false(else_lbl)
            self.gen_expr(e.then_expr, slots, fn_params)
            self.emit_jump(end_lbl)
            self.emit_label_line(else_lbl)
            self.gen_expr(e.else_expr, slots, fn_params)
            self.emit_label_line(end_lbl)
            return
        if isinstance(e, CallExpr):
            if e.name in ALL_BUILTINS:
                self.gen_builtin_call(e, slots, fn_params)
                return
            if e.name in self.natives:
                nf = self.natives[e.name]
                if len(e.args) != len(nf.params):
                    raise FinterError(
                        f"line {e.line}: {e.name} expects {len(nf.params)} "
                        f"arguments, got {len(e.args)}")
                self.gen_raw_call(e.name, e, e.args, slots, fn_params)
                return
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

    def gen_raw_call(self, symbol: str, e: Expr, args: list[Expr],
                     slots: dict[str, int], fn_params: list[str]) -> None:
        max_args = 6 if self.arch == "x86_64" else 8
        if len(args) > max_args:
            raise FinterError(
                f"line {e.line}: native call {e.name} has too many "
                f"arguments (max {max_args})")
        for arg in args:
            self.gen_expr(arg, slots, fn_params)
            self.emit_push("rax" if self.arch == "x86_64" else "x0")
        if self.arch == "x86_64":
            regs = ["rdi", "rsi", "rdx", "rcx", "r8", "r9"]
            for i in range(len(args) - 1, -1, -1):
                self.emit_pop(regs[i])
                self.emit(f"    sar {regs[i]}, 1")
            # Keep the System V 16-byte call alignment even when the
            # Finter function itself was entered through stack args.
            self.emit("    mov rbx, rsp")
            self.emit("    and rsp, -16")
            self.emit(f"    call {symbol}")
            self.emit("    mov rsp, rbx")
            self.emit_box()
        else:
            for i in range(len(args) - 1, -1, -1):
                self.emit_pop(f"x{i}")
                self.emit(f"    asr x{i}, x{i}, #1")
            self.emit(f"    bl {symbol}")
            self.emit_box()

    def gen_builtin_call(self, e: CallExpr, slots: dict[str, int],
                         fn_params: list[str]) -> None:
        args = e.args
        name = e.name
        if name in BUILTIN_INLINE:
            want = BUILTIN_INLINE[name]
            if len(args) != want:
                raise FinterError(
                    f"line {e.line}: {name} expects {want} arguments, "
                    f"got {len(args)}")
        if name == "len":
            self.gen_expr(args[0], slots, fn_params)
            self.uses_array_runtime = True
            self.emit("    call __finter_len" if self.arch == "x86_64"
                      else "    bl __finter_len")
            return
        if name == "array":
            self.gen_expr(args[0], slots, fn_params)
            if self.arch == "x86_64":
                self.emit("    sar rax, 1")
                self.emit_push("rax")
                self.gen_expr(args[1], slots, fn_params)
                self.emit("    mov rsi, rax")
                self.emit_pop("rdi")
                self.emit("    call __finter_array_new_raw")
            else:
                self.emit("    asr x0, x0, #1")
                self.emit_push("x0")
                self.gen_expr(args[1], slots, fn_params)
                self.emit("    mov x1, x0")
                self.emit_pop("x0")
                self.emit("    bl __finter_array_new_raw")
            self.uses_array_runtime = True
            return
        if name == "abs":
            self.gen_expr(args[0], slots, fn_params)
            if self.arch == "x86_64":
                self.emit("    sar rax, 1")
                self.emit("    mov rcx, rax")
                self.emit("    neg rcx")
                self.emit("    cmp rax, 0")
                self.emit("    cmovl rax, rcx")
                self.emit("    shl rax, 1")
                self.emit("    or rax, 1")
            else:
                self.emit("    asr x0, x0, #1")
                self.emit("    mov x1, x0")
                self.emit("    neg x1, x1")
                self.emit("    cmp x0, #0")
                self.emit("    csel x0, x1, x0, lt")
                self.emit("    lsl x0, x0, #1")
                self.emit("    orr x0, x0, #1")
            return
        if name in ("min", "max"):
            self.gen_expr(args[0], slots, fn_params)
            self.emit_push("rax" if self.arch == "x86_64" else "x0")
            self.gen_expr(args[1], slots, fn_params)
            if self.arch == "x86_64":
                self.emit_pop("rcx")
                self.emit("    cmp rcx, rax")
                self.emit("    cmovl rax, rcx" if name == "min"
                          else "    cmovg rax, rcx")
            else:
                self.emit_pop("x1")
                self.emit("    cmp x1, x0")
                self.emit("    csel x0, x1, x0, lt" if name == "min"
                          else "    csel x0, x1, x0, gt")
            return
        if name == "clamp":
            self.gen_expr(args[0], slots, fn_params)
            self.emit_push("rax" if self.arch == "x86_64" else "x0")
            self.gen_expr(args[1], slots, fn_params)
            self.emit_push("rax" if self.arch == "x86_64" else "x0")
            self.gen_expr(args[2], slots, fn_params)
            if self.arch == "x86_64":
                self.emit_pop("rcx")
                self.emit_pop("rdx")
                self.emit("    cmp rdx, rcx")
                self.emit("    cmovl rdx, rcx")
                self.emit("    cmp rdx, rax")
                self.emit("    cmovg rdx, rax")
                self.emit("    mov rax, rdx")
            else:
                self.emit_pop("x1")
                self.emit_pop("x2")
                self.emit("    cmp x2, x1")
                self.emit("    csel x2, x1, x2, lt")
                self.emit("    cmp x2, x0")
                self.emit("    csel x0, x0, x2, gt")
            return
        symbol, arity = BUILTIN_RAW[name]
        if len(args) != arity:
            raise FinterError(
                f"line {e.line}: {name} expects {arity} arguments, "
                f"got {len(args)}")
        self.gen_raw_call(symbol, e, args, slots, fn_params)

    def gen_array_lit(self, e: ArrayLit, slots: dict[str, int],
                      fn_params: list[str]) -> None:
        self.uses_array_runtime = True
        n = len(e.elems)
        if self.arch == "x86_64":
            self.emit(f"    mov rdi, {n}")
            self.emit("    mov esi, 1")
            self.emit("    call __finter_array_new_raw")
        else:
            if n > 65535:
                raise FinterError(f"line {e.line}: array literal too large")
            self.emit(f"    mov x0, #{n}")
            self.emit("    mov x1, #1")
            self.emit("    bl __finter_array_new_raw")
        self.emit_local_store(e.tmp_slot, "rax" if self.arch == "x86_64"
                              else "x0")
        for i, elem in enumerate(e.elems):
            self.gen_expr(elem, slots, fn_params)
            if self.arch == "x86_64":
                self.emit_local_load(e.tmp_slot, "rcx")
                self.emit("    and rcx, -4")
                self.emit(f"    mov [rcx + {8 + 8 * i}], rax")
            else:
                if 8 * i > 32760:
                    raise FinterError(
                        f"line {e.line}: array literal too large for arm64")
                self.emit_local_load(e.tmp_slot, "x1")
                self.emit("    bic x1, x1, #3")
                self.emit("    add x1, x1, #8")
                self.emit(f"    str x0, [x1, #{8 * i}]")
        self.emit_local_load(e.tmp_slot, "rax" if self.arch == "x86_64"
                             else "x0")

    def gen_index_read(self, e: IndexExpr, slots: dict[str, int],
                       fn_params: list[str]) -> None:
        self.uses_array_runtime = True
        self.gen_expr(e.base, slots, fn_params)
        self.emit_push("rax" if self.arch == "x86_64" else "x0")
        self.gen_expr(e.index, slots, fn_params)
        oob = self.label("idx_oob")
        done = self.label("idx_done")
        if self.arch == "x86_64":
            self.emit("    sar rax, 1")
            self.emit("    mov r8, rax")
            self.emit_pop("rcx")
            self.emit("    mov rdx, rcx")
            self.emit("    and edx, 3")
            self.emit("    cmp edx, 2")
            self.emit(f"    jne {oob}")
            self.emit("    and rcx, -4")
            self.emit("    cmp r8, [rcx]")
            self.emit(f"    jae {oob}")
            self.emit("    lea rdx, [rcx + 8]")
            self.emit("    mov rax, [rdx + r8*8]")
            self.emit(f"    jmp {done}")
            self.emit_label_line(oob)
            self.emit("    mov rax, 1")
            self.emit_label_line(done)
        else:
            self.emit("    asr x0, x0, #1")
            self.emit("    mov x2, x0")
            self.emit_pop("x1")
            self.emit("    mov x3, x1")
            self.emit("    and x3, x3, #3")
            self.emit("    cmp x3, #2")
            self.emit(f"    b.ne {oob}")
            self.emit("    bic x1, x1, #3")
            self.emit("    ldr x3, [x1]")
            self.emit("    cmp x2, x3")
            self.emit(f"    b.hs {oob}")
            self.emit("    add x1, x1, #8")
            self.emit("    ldr x0, [x1, x2, lsl #3]")
            self.emit(f"    b {done}")
            self.emit_label_line(oob)
            self.emit("    mov x0, #1")
            self.emit_label_line(done)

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
        try:
            self.emit_tagged_binop(e.op)
        except FinterError:
            raise FinterError(f"line {e.line}: unknown operator {e.op}")

    def emit_tagged_binop(self, op: str) -> None:
        """Combine tagged left (rcx/x1) and right (rax/x0), boxed result."""
        if self.arch == "x86_64":
            if op in ("==", "!="):
                self.emit("    xor edx, edx")
                self.emit("    cmp rcx, rax")
                self.emit("    sete dl" if op == "==" else "    setne dl")
                self.emit("    mov rax, rdx")
                self.emit_box()
                return
            self.emit("    sar rcx, 1")
            self.emit("    sar rax, 1")
            if op == "+":
                self.emit("    add rax, rcx")
            elif op == "-":
                self.emit("    sub rcx, rax")
                self.emit("    mov rax, rcx")
            elif op == "*":
                self.emit("    imul rax, rcx")
            elif op == "/":
                self.emit("    mov r8, rax")
                self.emit("    mov rax, rcx")
                self.emit("    cqo")
                self.emit("    idiv r8")
            elif op == "%":
                self.emit("    mov r8, rax")
                self.emit("    mov rax, rcx")
                self.emit("    cqo")
                self.emit("    idiv r8")
                self.emit("    mov rax, rdx")
            elif op in ("<", "<=", ">", ">="):
                cc = {"<": "setl", "<=": "setle", ">": "setg", ">=": "setge"}[op]
                self.emit("    xor edx, edx")
                self.emit("    cmp rcx, rax")
                self.emit(f"    {cc} dl")
                self.emit("    mov rax, rdx")
                self.emit_box()
                return
            else:
                raise FinterError(f"unknown operator {op}")
            self.emit_box()
            return
        if op in ("==", "!="):
            self.emit("    cmp x1, x0")
            self.emit("    cset x0, " + ("eq" if op == "==" else "ne"))
            self.emit_box()
            return
        self.emit("    asr x1, x1, #1")
        self.emit("    asr x0, x0, #1")
        if op == "+":
            self.emit("    add x0, x1, x0")
        elif op == "-":
            self.emit("    sub x0, x1, x0")
        elif op == "*":
            self.emit("    mul x0, x1, x0")
        elif op == "/":
            self.emit("    sdiv x0, x1, x0")
        elif op == "%":
            self.emit("    sdiv x2, x1, x0")
            self.emit("    msub x0, x2, x0, x1")
        elif op in ("<", "<=", ">", ">="):
            self.emit("    cmp x1, x0")
            cond = {"<": "lt", "<=": "le", ">": "gt", ">=": "ge"}[op]
            self.emit(f"    cset x0, {cond}")
            self.emit_box()
            return
        else:
            raise FinterError(f"unknown operator {op}")
        self.emit_box()

    # ---- statements -----------------------------------------------------
    def collect_slots(self, fn: Func) -> tuple[dict[str, int], list[RepeatStmt], int]:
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
                elif isinstance(s, IndexAssignStmt):
                    if s.name not in slots:
                        raise FinterError(
                            f"line {s.line}: assignment to unknown variable {s.name}")
                elif isinstance(s, SwapStmt):
                    for nm in (s.a, s.b):
                        if nm not in slots:
                            raise FinterError(
                                f"line {s.line}: unknown variable {nm}")
                elif isinstance(s, WhenStmt):
                    walk(s.then_body)
                    for _, eb in s.elifs:
                        walk(eb)
                    if s.else_body is not None:
                        walk(s.else_body)
                elif isinstance(s, WhileStmt):
                    walk(s.body)
                elif isinstance(s, RepeatStmt):
                    s.slot = len(slots)
                    repeats.append(s)
                    walk(s.body)
                elif isinstance(s, (ForStmt, ForInStmt)):
                    if s.var not in slots:
                        slots[s.var] = len(slots)
                    s.slot = slots[s.var]
                    walk(s.body)
        walk(fn.body)

        next_slot = len(slots)

        def walk_expr(e: Optional[Expr]) -> None:
            nonlocal next_slot
            if e is None:
                return
            if isinstance(e, ArrayLit):
                for elem in e.elems:
                    walk_expr(elem)
                e.tmp_slot = next_slot
                next_slot += 1
            elif isinstance(e, UnaryExpr):
                walk_expr(e.operand)
            elif isinstance(e, BinaryExpr):
                walk_expr(e.left)
                walk_expr(e.right)
            elif isinstance(e, CallExpr):
                for arg in e.args:
                    walk_expr(arg)
            elif isinstance(e, IndexExpr):
                walk_expr(e.base)
                walk_expr(e.index)
            elif isinstance(e, TernaryExpr):
                walk_expr(e.cond)
                walk_expr(e.then_expr)
                walk_expr(e.else_expr)

        def walk_expr_stmts(stmts: list[Stmt]) -> None:
            nonlocal next_slot
            for s in stmts:
                if isinstance(s, (BindStmt, AssignStmt, ExprStmt, SayStmt)):
                    walk_expr(s.expr)
                elif isinstance(s, IndexAssignStmt):
                    walk_expr(s.index)
                    walk_expr(s.expr)
                elif isinstance(s, ReturnStmt):
                    walk_expr(s.expr)
                elif isinstance(s, (ExitStmt, AssertStmt)):
                    walk_expr(s.expr if isinstance(s, ExitStmt) else s.cond)
                elif isinstance(s, WhenStmt):
                    walk_expr(s.cond)
                    walk_expr_stmts(s.then_body)
                    for ec, eb in s.elifs:
                        walk_expr(ec)
                        walk_expr_stmts(eb)
                    if s.else_body is not None:
                        walk_expr_stmts(s.else_body)
                elif isinstance(s, WhileStmt):
                    walk_expr(s.cond)
                    walk_expr_stmts(s.body)
                elif isinstance(s, RepeatStmt):
                    walk_expr(s.count)
                    walk_expr_stmts(s.body)
                elif isinstance(s, ForStmt):
                    walk_expr(s.start)
                    walk_expr(s.end_expr)
                    walk_expr(s.step)
                    s.end_slot = next_slot
                    next_slot += 1
                    s.step_slot = next_slot
                    next_slot += 1
                    walk_expr_stmts(s.body)
                elif isinstance(s, ForInStmt):
                    walk_expr(s.iter_expr)
                    s.arr_slot = next_slot
                    next_slot += 1
                    s.idx_slot = next_slot
                    next_slot += 1
                    walk_expr_stmts(s.body)
        walk_expr_stmts(fn.body)
        return slots, repeats, next_slot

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
        elif isinstance(s, IndexAssignStmt):
            if s.name not in slots:
                raise FinterError(f"line {s.line}: unknown variable {s.name}")
            self.uses_array_runtime = True
            done = self.label("idx_set_done")
            if s.op == "=":
                if self.arch == "x86_64":
                    self.emit_local_load(slots[s.name], "rax")
                    self.emit_push("rax")
                    self.gen_expr(s.index, slots, fn_params)
                    self.emit("    sar rax, 1")
                    self.emit_push("rax")
                    self.gen_expr(s.expr, slots, fn_params)
                    self.emit_pop("r8")
                    self.emit_pop("rcx")
                    self.emit("    mov rdx, rcx")
                    self.emit("    and edx, 3")
                    self.emit("    cmp edx, 2")
                    self.emit(f"    jne {done}")
                    self.emit("    and rcx, -4")
                    self.emit("    cmp r8, [rcx]")
                    self.emit(f"    jae {done}")
                    self.emit("    lea rdx, [rcx + 8]")
                    self.emit("    mov [rdx + r8*8], rax")
                    self.emit_label_line(done)
                else:
                    self.emit_local_load(slots[s.name], "x0")
                    self.emit_push("x0")
                    self.gen_expr(s.index, slots, fn_params)
                    self.emit("    asr x0, x0, #1")
                    self.emit_push("x0")
                    self.gen_expr(s.expr, slots, fn_params)
                    self.emit_pop("x2")
                    self.emit_pop("x1")
                    self.emit("    mov x3, x1")
                    self.emit("    and x3, x3, #3")
                    self.emit("    cmp x3, #2")
                    self.emit(f"    b.ne {done}")
                    self.emit("    bic x1, x1, #3")
                    self.emit("    ldr x4, [x1]")
                    self.emit("    cmp x2, x4")
                    self.emit(f"    b.hs {done}")
                    self.emit("    add x1, x1, #8")
                    self.emit("    str x0, [x1, x2, lsl #3]")
                    self.emit_label_line(done)
            elif self.arch == "x86_64":
                self.emit_local_load(slots[s.name], "rax")
                self.emit_push("rax")
                self.gen_expr(s.index, slots, fn_params)
                self.emit("    sar rax, 1")
                self.emit_push("rax")
                self.gen_expr(s.expr, slots, fn_params)
                self.emit_push("rax")
                self.emit_pop("r9")
                self.emit_pop("r8")
                self.emit_pop("rcx")
                self.emit("    mov rdx, rcx")
                self.emit("    and edx, 3")
                self.emit("    cmp edx, 2")
                self.emit(f"    jne {done}")
                self.emit("    and rcx, -4")
                self.emit("    cmp r8, [rcx]")
                self.emit(f"    jae {done}")
                self.emit("    lea r10, [rcx + 8]")
                self.emit("    mov rdx, [r10 + r8*8]")
                self.emit_push("rcx")
                self.emit_push("r8")
                self.emit("    mov rcx, rdx")
                self.emit("    mov rax, r9")
                self.emit_tagged_binop(s.op)
                self.emit_pop("r8")
                self.emit_pop("rcx")
                self.emit("    lea r10, [rcx + 8]")
                self.emit("    mov [r10 + r8*8], rax")
                self.emit_label_line(done)
            else:
                self.emit_local_load(slots[s.name], "x0")
                self.emit_push("x0")
                self.gen_expr(s.index, slots, fn_params)
                self.emit("    asr x0, x0, #1")
                self.emit_push("x0")
                self.gen_expr(s.expr, slots, fn_params)
                self.emit_push("x0")
                self.emit_pop("x9")
                self.emit_pop("x2")
                self.emit_pop("x1")
                self.emit("    mov x3, x1")
                self.emit("    and x3, x3, #3")
                self.emit("    cmp x3, #2")
                self.emit(f"    b.ne {done}")
                self.emit("    bic x1, x1, #3")
                self.emit("    ldr x3, [x1]")
                self.emit("    cmp x2, x3")
                self.emit(f"    b.hs {done}")
                self.emit("    add x4, x1, #8")
                self.emit("    ldr x0, [x4, x2, lsl #3]")
                self.emit_push("x1")
                self.emit_push("x2")
                self.emit("    mov x1, x0")
                self.emit("    mov x0, x9")
                self.emit_tagged_binop(s.op)
                self.emit_pop("x2")
                self.emit_pop("x1")
                self.emit("    add x1, x1, #8")
                self.emit("    str x0, [x1, x2, lsl #3]")
                self.emit_label_line(done)
        elif isinstance(s, SwapStmt):
            if s.a not in slots or s.b not in slots:
                raise FinterError(f"line {s.line}: unknown variable in swap")
            if self.arch == "x86_64":
                self.emit_local_load(slots[s.a], "rax")
                self.emit_local_load(slots[s.b], "rcx")
                self.emit_local_store(slots[s.a], "rcx")
                self.emit_local_store(slots[s.b], "rax")
            else:
                self.emit_local_load(slots[s.a], "x0")
                self.emit_local_load(slots[s.b], "x1")
                self.emit_local_store(slots[s.a], "x1")
                self.emit_local_store(slots[s.b], "x0")
        elif isinstance(s, BreakStmt):
            if not self.loop_stack:
                raise FinterError(f"line {s.line}: break outside loop")
            self.emit_jump(self.loop_stack[-1][0])
        elif isinstance(s, ContinueStmt):
            if not self.loop_stack:
                raise FinterError(f"line {s.line}: continue outside loop")
            self.emit_jump(self.loop_stack[-1][1])
        elif isinstance(s, ExitStmt):
            self.gen_expr(s.expr, slots, fn_params)
            halt = self.label("exit_halt")
            if self.arch == "x86_64":
                self.emit("    sar rax, 1")
                self.emit("    mov rdi, rax")
                self.emit("    mov eax, 60")
                self.emit("    int 0x80")
                self.emit_label_line(halt)
                self.emit(f"    jmp {halt}")
            else:
                self.emit("    asr x0, x0, #1")
                self.emit("    mov x8, #60")
                self.emit("    svc #0")
                self.emit_label_line(halt)
                self.emit(f"    b {halt}")
        elif isinstance(s, AssertStmt):
            fail = self.label("assert_fail")
            done = self.label("assert_done")
            self.gen_expr(s.cond, slots, fn_params)
            self.emit_jump_if_false(fail)
            self.emit_jump(done)
            self.emit_label_line(fail)
            halt = self.label("assert_halt")
            if self.arch == "x86_64":
                self.emit("    mov edi, 70")
                self.emit("    mov eax, 60")
                self.emit("    int 0x80")
                self.emit_label_line(halt)
                self.emit(f"    jmp {halt}")
            else:
                self.emit("    mov x0, #70")
                self.emit("    mov x8, #60")
                self.emit("    svc #0")
                self.emit_label_line(halt)
                self.emit(f"    b {halt}")
            self.emit_label_line(done)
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
            end_lbl = self.label("when_end")
            targets = [self.label("when_next") for _ in s.elifs]
            else_lbl = self.label("when_else") \
                if s.else_body is not None else None
            if else_lbl is not None:
                targets.append(else_lbl)
            if not targets:
                targets = [end_lbl]
            self.gen_cond(s.cond, slots, fn_params)
            self.emit_jump_if_false(targets[0])
            self.gen_block(s.then_body, slots, fn_params, ret_label)
            self.emit_jump(end_lbl)
            for i, (ec, eb) in enumerate(s.elifs):
                self.emit_label_line(targets[i])
                false_target = targets[i + 1] if i + 1 < len(targets) \
                    else end_lbl
                self.gen_cond(ec, slots, fn_params)
                self.emit_jump_if_false(false_target)
                self.gen_block(eb, slots, fn_params, ret_label)
                self.emit_jump(end_lbl)
            if else_lbl is not None:
                self.emit_label_line(else_lbl)
                self.gen_block(s.else_body, slots, fn_params, ret_label)
            self.emit_label_line(end_lbl)
        elif isinstance(s, WhileStmt):
            top_lbl = self.label("while_top")
            end_lbl = self.label("while_end")
            self.emit_label_line(top_lbl)
            self.gen_cond(s.cond, slots, fn_params)
            self.emit_jump_if_false(end_lbl)
            self.loop_stack.append((end_lbl, top_lbl))
            self.gen_block(s.body, slots, fn_params, ret_label)
            self.loop_stack.pop()
            self.emit_jump(top_lbl)
            self.emit_label_line(end_lbl)
        elif isinstance(s, RepeatStmt):
            top_lbl = self.label("repeat_top")
            cont_lbl = self.label("repeat_cont")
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
            self.loop_stack.append((end_lbl, cont_lbl))
            self.gen_block(s.body, slots, fn_params, ret_label)
            self.loop_stack.pop()
            self.emit_label_line(cont_lbl)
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
        elif isinstance(s, ForStmt):
            top_lbl = self.label("for_top")
            cont_lbl = self.label("for_cont")
            end_lbl = self.label("for_end")
            body_lbl = self.label("for_body")
            neg_lbl = self.label("for_neg")
            self.gen_expr(s.start, slots, fn_params)
            self.emit_local_store(s.slot, "rax" if self.arch == "x86_64"
                                  else "x0")
            self.gen_expr(s.end_expr, slots, fn_params)
            self.emit_local_store(s.end_slot, "rax" if self.arch == "x86_64"
                                  else "x0")
            if s.step is not None:
                self.gen_expr(s.step, slots, fn_params)
            else:
                self.emit_load_int(1)
            self.emit_local_store(s.step_slot, "rax" if self.arch == "x86_64"
                                  else "x0")
            if self.arch == "x86_64":
                self.emit_local_load(s.step_slot, "rax")
                self.emit("    cmp rax, 1")
                self.emit(f"    je {end_lbl}")
                self.emit_label_line(top_lbl)
                self.emit_local_load(s.slot, "rax")
                self.emit_local_load(s.end_slot, "rcx")
                self.emit_local_load(s.step_slot, "rdx")
                self.emit("    cmp rdx, 1")
                self.emit(f"    jl {neg_lbl}")
                self.emit("    cmp rax, rcx")
                self.emit(f"    jg {end_lbl}")
                self.emit(f"    jmp {body_lbl}")
                self.emit_label_line(neg_lbl)
                self.emit("    cmp rax, rcx")
                self.emit(f"    jl {end_lbl}")
                self.emit_label_line(body_lbl)
                self.loop_stack.append((end_lbl, cont_lbl))
                self.gen_block(s.body, slots, fn_params, ret_label)
                self.loop_stack.pop()
                self.emit_label_line(cont_lbl)
                self.emit_local_load(s.slot, "rcx")
                self.emit("    sar rcx, 1")
                self.emit_local_load(s.step_slot, "rax")
                self.emit("    sar rax, 1")
                self.emit("    add rcx, rax")
                self.emit("    mov rax, rcx")
                self.emit_box()
                self.emit_local_store(s.slot, "rax")
                self.emit_jump(top_lbl)
                self.emit_label_line(end_lbl)
            else:
                self.emit_local_load(s.step_slot, "x0")
                self.emit("    cmp x0, #1")
                self.emit(f"    b.eq {end_lbl}")
                self.emit_label_line(top_lbl)
                self.emit_local_load(s.slot, "x1")
                self.emit_local_load(s.end_slot, "x0")
                self.emit_local_load(s.step_slot, "x2")
                self.emit("    cmp x2, #1")
                self.emit(f"    b.lt {neg_lbl}")
                self.emit("    cmp x1, x0")
                self.emit(f"    b.gt {end_lbl}")
                self.emit(f"    b {body_lbl}")
                self.emit_label_line(neg_lbl)
                self.emit("    cmp x1, x0")
                self.emit(f"    b.lt {end_lbl}")
                self.emit_label_line(body_lbl)
                self.loop_stack.append((end_lbl, cont_lbl))
                self.gen_block(s.body, slots, fn_params, ret_label)
                self.loop_stack.pop()
                self.emit_label_line(cont_lbl)
                self.emit_local_load(s.slot, "x1")
                self.emit("    asr x1, x1, #1")
                self.emit_local_load(s.step_slot, "x2")
                self.emit("    asr x2, x2, #1")
                self.emit("    add x1, x1, x2")
                self.emit("    lsl x1, x1, #1")
                self.emit("    orr x1, x1, #1")
                self.emit_local_store(s.slot, "x1")
                self.emit_jump(top_lbl)
                self.emit_label_line(end_lbl)
        elif isinstance(s, ForInStmt):
            self.uses_array_runtime = True
            top_lbl = self.label("forin_top")
            cont_lbl = self.label("forin_cont")
            end_lbl = self.label("forin_end")
            self.gen_expr(s.iter_expr, slots, fn_params)
            self.emit_local_store(s.arr_slot, "rax" if self.arch == "x86_64"
                                  else "x0")
            if self.arch == "x86_64":
                self.emit("    xor eax, eax")
                self.emit_local_store(s.idx_slot, "rax")
                self.emit_label_line(top_lbl)
                self.emit_local_load(s.idx_slot, "r8")
                self.emit_local_load(s.arr_slot, "rcx")
                self.emit("    mov rdx, rcx")
                self.emit("    and edx, 3")
                self.emit("    cmp edx, 2")
                self.emit(f"    jne {end_lbl}")
                self.emit("    and rcx, -4")
                self.emit("    mov rdx, [rcx]")
                self.emit("    cmp r8, rdx")
                self.emit(f"    jae {end_lbl}")
                self.emit("    lea r10, [rcx + 8]")
                self.emit("    mov rax, [r10 + r8*8]")
                self.emit_local_store(s.slot, "rax")
                self.loop_stack.append((end_lbl, cont_lbl))
                self.gen_block(s.body, slots, fn_params, ret_label)
                self.loop_stack.pop()
                self.emit_label_line(cont_lbl)
                self.emit_local_load(s.idx_slot, "rax")
                self.emit("    inc rax")
                self.emit_local_store(s.idx_slot, "rax")
                self.emit_jump(top_lbl)
                self.emit_label_line(end_lbl)
            else:
                self.emit("    mov x0, #0")
                self.emit_local_store(s.idx_slot, "x0")
                self.emit_label_line(top_lbl)
                self.emit_local_load(s.idx_slot, "x2")
                self.emit_local_load(s.arr_slot, "x1")
                self.emit("    mov x3, x1")
                self.emit("    and x3, x3, #3")
                self.emit("    cmp x3, #2")
                self.emit(f"    b.ne {end_lbl}")
                self.emit("    bic x1, x1, #3")
                self.emit("    ldr x3, [x1]")
                self.emit("    cmp x2, x3")
                self.emit(f"    b.hs {end_lbl}")
                self.emit("    add x1, x1, #8")
                self.emit("    ldr x0, [x1, x2, lsl #3]")
                self.emit_local_store(s.slot, "x0")
                self.loop_stack.append((end_lbl, cont_lbl))
                self.gen_block(s.body, slots, fn_params, ret_label)
                self.loop_stack.pop()
                self.emit_label_line(cont_lbl)
                self.emit_local_load(s.idx_slot, "x0")
                self.emit("    add x0, x0, #1")
                self.emit_local_store(s.idx_slot, "x0")
                self.emit_jump(top_lbl)
                self.emit_label_line(end_lbl)
        else:
            raise FinterError(f"line {s.line}: unsupported statement")

    def gen_function(self, fn: Func) -> None:
        slots, _, frame_slots = self.collect_slots(fn)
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
        if self.uses_array_runtime:
            self.emit_array_runtime()

    def emit_array_runtime(self) -> None:
        if self.arch == "x86_64":
            self.emit(".bss")
            self.emit(".balign 16")
            self.emit("__finter_heap:")
            self.emit("    .zero 131072")
            self.emit("__finter_heap_used:")
            self.emit("    .zero 8")
            self.emit(".text")
            self.emit("__finter_array_new_raw:")
            self.emit("    test rdi, rdi")
            self.emit("    jns .Larr_count_ok")
            self.emit("    xor edi, edi")
            self.emit(".Larr_count_ok:")
            self.emit("    mov r8, rdi")
            self.emit("    shl r8, 3")
            self.emit("    add r8, 8")
            self.emit("    add r8, 15")
            self.emit("    and r8, -16")
            self.emit("    mov rdx, qword ptr [rip + __finter_heap_used]")
            self.emit("    mov rcx, rdx")
            self.emit("    add rcx, r8")
            self.emit("    cmp rcx, 131072")
            self.emit("    ja .Larr_oom")
            self.emit("    mov qword ptr [rip + __finter_heap_used], rcx")
            self.emit("    lea r9, [rip + __finter_heap]")
            self.emit("    add r9, rdx")
            self.emit("    mov [r9], rdi")
            self.emit("    xor rcx, rcx")
            self.emit("    test rdi, rdi")
            self.emit("    jz .Larr_done")
            self.emit("    lea r10, [r9 + 8]")
            self.emit(".Larr_fill:")
            self.emit("    mov [r10 + rcx*8], rsi")
            self.emit("    inc rcx")
            self.emit("    cmp rcx, rdi")
            self.emit("    jb .Larr_fill")
            self.emit(".Larr_done:")
            self.emit("    mov rax, r9")
            self.emit("    or rax, 2")
            self.emit("    ret")
            self.emit(".Larr_oom:")
            self.emit("    mov eax, 60")
            self.emit("    mov edi, 1")
            self.emit("    int 0x80")
            self.emit(".Larr_halt:")
            self.emit("    jmp .Larr_halt")
            self.emit("__finter_len:")
            self.emit("    test al, 1")
            self.emit("    jz .Llen_notint")
            self.emit("    mov rax, 1")
            self.emit("    ret")
            self.emit(".Llen_notint:")
            self.emit("    mov rcx, rax")
            self.emit("    and ecx, 3")
            self.emit("    cmp ecx, 2")
            self.emit("    jne .Llen_str")
            self.emit("    and rax, -4")
            self.emit("    mov rax, [rax]")
            self.emit("    shl rax, 1")
            self.emit("    or rax, 1")
            self.emit("    ret")
            self.emit(".Llen_str:")
            self.emit("    mov rcx, rax")
            self.emit("    xor edx, edx")
            self.emit(".Llen_loop:")
            self.emit("    cmp byte ptr [rcx], 0")
            self.emit("    je .Llen_done")
            self.emit("    inc rcx")
            self.emit("    inc rdx")
            self.emit("    jmp .Llen_loop")
            self.emit(".Llen_done:")
            self.emit("    mov rax, rdx")
            self.emit("    shl rax, 1")
            self.emit("    or rax, 1")
            self.emit("    ret")
        else:
            self.emit(".bss")
            self.emit(".balign 16")
            self.emit("__finter_heap:")
            self.emit("    .zero 131072")
            self.emit("__finter_heap_used:")
            self.emit("    .zero 8")
            self.emit(".text")
            self.emit("__finter_array_new_raw:")
            self.emit("    cmp x0, #0")
            self.emit("    b.ge .Larr_count_ok")
            self.emit("    mov x0, #0")
            self.emit(".Larr_count_ok:")
            self.emit("    lsl x2, x0, #3")
            self.emit("    add x2, x2, #8")
            self.emit("    add x2, x2, #15")
            self.emit("    and x2, x2, #0xfffffffffffffff0")
            self.emit("    adrp x3, __finter_heap_used")
            self.emit("    add x3, x3, :lo12:__finter_heap_used")
            self.emit("    ldr x4, [x3]")
            self.emit("    add x5, x4, x2")
            self.emit("    mov x6, #131072")
            self.emit("    cmp x5, x6")
            self.emit("    b.hi .Larr_oom")
            self.emit("    str x5, [x3]")
            self.emit("    adrp x6, __finter_heap")
            self.emit("    add x6, x6, :lo12:__finter_heap")
            self.emit("    add x6, x6, x4")
            self.emit("    str x0, [x6]")
            self.emit("    mov x7, #0")
            self.emit("    cmp x7, x0")
            self.emit("    b.hs .Larr_done")
            self.emit("    add x8, x6, #8")
            self.emit(".Larr_fill:")
            self.emit("    str x1, [x8, x7, lsl #3]")
            self.emit("    add x7, x7, #1")
            self.emit("    cmp x7, x0")
            self.emit("    b.lo .Larr_fill")
            self.emit(".Larr_done:")
            self.emit("    orr x0, x6, #2")
            self.emit("    ret")
            self.emit(".Larr_oom:")
            self.emit("    mov x0, #1")
            self.emit("    mov x8, #60")
            self.emit("    svc #0")
            self.emit(".Larr_halt:")
            self.emit("    b .Larr_halt")
            self.emit("__finter_len:")
            self.emit("    tst x0, #1")
            self.emit("    b.eq .Llen_notint")
            self.emit("    mov x0, #1")
            self.emit("    ret")
            self.emit(".Llen_notint:")
            self.emit("    and x1, x0, #3")
            self.emit("    cmp x1, #2")
            self.emit("    b.ne .Llen_str")
            self.emit("    bic x0, x0, #3")
            self.emit("    ldr x0, [x0]")
            self.emit("    lsl x0, x0, #1")
            self.emit("    orr x0, x0, #1")
            self.emit("    ret")
            self.emit(".Llen_str:")
            self.emit("    mov x1, x0")
            self.emit("    mov x2, #0")
            self.emit(".Llen_loop:")
            self.emit("    ldrb w3, [x1, x2]")
            self.emit("    cbz w3, .Llen_done")
            self.emit("    add x2, x2, #1")
            self.emit("    b .Llen_loop")
            self.emit(".Llen_done:")
            self.emit("    lsl x0, x2, #1")
            self.emit("    orr x0, x0, #1")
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


def load_program(path: Path) -> Program:
    """Parse a Finter source file and recursively splice `import` files."""
    funcs: list[Func] = []
    natives: list[NativeFunc] = []
    loaded: set[Path] = set()

    def load(p: Path, stack: list[Path]) -> None:
        ap = p.resolve()
        if ap in stack:
            raise FinterError(f"import cycle involving {p}")
        if ap in loaded:
            return
        loaded.add(ap)
        try:
            src = p.read_text(encoding="utf-8")
        except OSError as exc:
            raise FinterError(f"cannot read {p}: {exc}") from None
        prog = Parser(lex(src)).parse()
        for imp, line in prog.imports:
            target = p.parent / imp
            if not target.is_file():
                raise FinterError(f"{p}: line {line}: import not found: {imp}")
            load(target, stack + [ap])
        funcs.extend(prog.funcs)
        natives.extend(prog.natives)

    load(path, [])
    return Program(funcs, natives)


def compile_finter(arch: str, out_path: Path, src_path: Path,
                   emit_asm: Optional[Path] = None,
                   link_objs: Optional[list[Path]] = None,
                   link_libs: Optional[list[Path]] = None) -> None:
    try:
        prog = load_program(src_path)
        asm = Codegen(prog, arch).generate()
    except FinterError as exc:
        raise SystemExit(f"finterc: {src_path}: {exc}") from None
    out_path.parent.mkdir(parents=True, exist_ok=True)
    try:
        _compile_asm(arch, out_path, asm, emit_asm, link_objs or [],
                     link_libs or [])
    except FinterError as exc:
        raise SystemExit(f"finterc: {src_path}: {exc}") from None


def _compile_asm(arch: str, out_path: Path, asm: str,
                 emit_asm: Optional[Path],
                 link_objs: Optional[list[Path]] = None,
                 link_libs: Optional[list[Path]] = None) -> None:
    link_objs = link_objs or []
    link_libs = link_libs or []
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

        extra = [str(p) for p in link_objs] + [str(p) for p in link_libs]
        if arch == "x86_64":
            cc = os.environ.get("FINTER_CC") or os.environ.get("CC") or "cc"
            ld = os.environ.get("FINTER_LD") or os.environ.get("LD") or "ld"
            link = linker_for("user.ld")
            run_tool([cc, "-m64", "-c", str(asm_path), "-o", str(obj_path)])
            cmd = [ld, "-m", "elf_x86_64", "-s"]
            if extra:
                cmd += ["--gc-sections", "-z", "max-page-size=0x10"]
            cmd += ["-T", str(link), "-o", str(out_path), str(obj_path)]
            cmd += extra
            run_tool(cmd)
        else:
            cc = os.environ.get("FINTER_ARM64_CC") or "clang"
            ld = os.environ.get("FINTER_ARM64_LD") or "aarch64-linux-gnu-ld"
            link = linker_for("user_arm64.ld")
            run_tool([cc, "--target=aarch64-none-elf", "-c", str(asm_path),
                      "-o", str(obj_path)])
            cmd = [ld, "-s", "-T", str(link), "-o", str(out_path),
                   str(obj_path)]
            cmd += extra
            run_tool(cmd)


def main(argv: Optional[list[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Compile Finter source to Finte native ELF64")
    ap.add_argument("source", type=Path)
    ap.add_argument("-o", "--output", type=Path, required=True)
    ap.add_argument("--arch", choices=["x86_64", "arm64"], default="x86_64")
    ap.add_argument("--emit-asm", type=Path, default=None)
    ap.add_argument("--link-obj", action="append", type=Path, default=[],
                    help="extra object file to link (repeatable)")
    ap.add_argument("--link-lib", action="append", type=Path, default=[],
                    help="extra library/archive to link (repeatable)")
    args = ap.parse_args(argv)
    compile_finter(args.arch, args.output, args.source, args.emit_asm,
                   args.link_obj, args.link_lib)
    print(f"finterc: {args.source} -> {args.output} ({args.arch})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
