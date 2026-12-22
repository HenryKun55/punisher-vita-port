"""Stack slots kept in C locals (PUN_RECOMP_LOCALS).

The recompiled code keeps a function's locals in guest memory, where every access
is a load or a store the C compiler cannot remove: any guest pointer may alias
them. A slot of the function's own frame whose address never leaves the function
can live in a C local instead (a register, or the host stack), which the compiler
then optimises like any variable.

Analysis (per function):

  1. The offset of esp from its value at entry is followed through the function
     ("base 0"); `and esp, -16` (the aligned frames) starts "base 1". push/pop,
     add/sub esp, imm, calls (the callee's `ret N`; for indirect calls and imports
     the bytes pushed since the last call, or 0 when an `add esp` of that size
     follows) are static. A guessed call gets a run-time check of esp.
  2. The frame is the area the prologue's `sub esp, N` reserves: positions
     [L, L + N) in the base's coordinates, slot F = position - L.
  3. Slots stay in memory when their address is taken (`lea r, [esp + k]`: from F
     up to the end of the frame, or the range LOCALS_MEM gives), when an indexed
     access reaches them (the whole frame, or LOCALS_MEM), when a call may read
     them as arguments (F_call .. F_call + 0x40), or when two accesses overlap with
     different offsets or sizes.
  4. The function is left alone when esp is read in any other way (mov r, esp
     except the prologue's mov ebp, esp; ebp below 0 after an and esp), when an
     esp access happens where the offset is unknown, or when it has try blocks,
     setjmp, a native hook or a jump out of the function.

The rewriting is textual on the emitted C: PRDn/PWRn(gm + esp + k) of a local slot
become reads and assignments of the C local; if any reference to a local slot is
left in another form, the function is left alone.

Selection: PUN_RECOMP_LOCALS=all, or a list of function addresses (hex). In a
PUN_DIFFTEST build the locals version runs as the native version of the function
(runtime/src/difftest.c), so every sampled call is compared with the recompiled
one."""

import os
import re

from capstone import x86 as X

# Frame ranges [lo, hi) (slot offsets from the frame bottom) of objects whose
# address is taken or that are indexed, per function: the default for those is the
# rest of the frame (lea) or the whole frame (indexed access).
# When a function is listed, its indexed frame accesses are known to stay inside the
# listed ranges (checked by reading the code; difftest checks the result).
LOCALS_MEM = {
    # The three Havok MOPP-style tree walkers of the collision queries: the box
    # copied for the recursive call (lea, indexed by the opcode), the node bounds
    # (lea'd, indexed by opcodes 0x60-0x6B, which also reach 12 bytes past it), the
    # arguments of a virtual call at a leaf and the buffer a leaf's virtual call
    # (vtable +0x34) fills, taken as 0x40 bytes.
    0x0055A470: [(0x2C, 0x64)],                                                # esp+0x38..0x6F
    0x0057ECA0: [(0x24, 0x50), (0x74, 0x84), (0x84, 0xA4), (0xC4, 0x104)],     # +0x30, +0x80, +0x90, +0xD0
    0x00589CD0: [(0x34, 0x74), (0x94, 0xA4), (0xA4, 0xC4), (0xE4, 0x124)],     # +0x40, +0xA0, +0xB0, +0xF0
}

ARG_AREA = 0x40   # bytes above esp a callee may read as its arguments, when unknown


def selected(entry):
    v = os.environ.get('PUN_RECOMP_LOCALS', '').strip()
    if not v:
        return False
    if v == 'all':
        return True
    return entry in {int(x, 16) for x in v.replace(',', ' ').split()}


class Disq(Exception):
    pass


class Plan:
    def __init__(self, fg):
        self.fg = fg
        self.fn = fg.fn
        self.g = fg.g
        self.state = {}       # insn addr -> (base, off) at its start, or None
        self.after = {}       # insn addr -> (base, off) after it (for calls)
        self.checks = {}      # call addr -> expected esp - lfb after it
        self.frame_ins = None
        self.L = None
        self.N = None
        self.base = None
        self.slots = {}       # F -> size
        self.mem = set()      # F slots (any byte) kept in memory
        self.types = {}
        self.call_pops = {}
        self.seh = []
        self.extent_only = False

    # ---------------------------------------------------------------- helpers
    def rname(self, r):
        return self.fg.rname(r)

    def esp_mem(self, ins):
        return [o for o in ins.ops if o.type == X.X86_OP_MEM and o.mem.base and self.rname(o.mem.base) == 'esp']

    def pushed_before(self, ins, idx):
        """Bytes pushed since the previous call in the same block (the arguments)."""
        pushed = 0
        order = self.fg.order
        j = idx - 1
        cur = ins
        while j >= 0:
            p = self.fn.insns[order[j]]
            if p.addr + p.size != cur.addr or cur.addr in self.fn.block_starts:
                break
            m = p.mnem.split()[-1]
            if m == 'call':
                break
            if m == 'push':
                if not self.is_save(p):
                    pushed += 4
            elif m == 'pop':
                pushed -= 4
            cur = p
            j -= 1
        return pushed

    def is_save(self, p):
        """A push of a callee-saved register that no earlier instruction of the
        function writes (in address order): the caller's value being saved (MSVC
        also saves after an early test, outside the entry block), not an argument."""
        o = p.ops[0] if p.ops else None
        if o is None or o.type != X.X86_OP_REG or self.rname(o.reg) not in ('ebx', 'esi', 'edi', 'ebp'):
            return False
        r = self.rname(o.reg)
        for a in self.fg.order:
            if a >= p.addr:
                break
            i = self.fn.insns[a]
            try:
                _, wr = i.raw.regs_access()
            except Exception:           # noqa: BLE001
                return False
            if r in [self.rname(w) for w in wr]:
                return False
        return True

    def callee_pops(self, ins, st_off, idx):
        """Bytes the callee pops, and whether that is a guess."""
        t = self.fg.an.direct_target(ins)
        if t is not None and t in self.g.funcs:
            f = self.g.funcs[t]
            pops = set()
            for i in f.insns.values():
                if i.mnem.split()[-1] == 'ret':
                    pops.add(i.ops[0].imm if i.ops else 0)
            if len(pops) == 1:
                return pops.pop(), False
        # Guess: the arguments pushed for it, or 0 when an add esp of that size follows.
        pushed = self.pushed_before(ins, idx)
        order = self.fg.order
        # cdecl: the caller's `add esp, pushed` later in the block, before esp is
        # used in any other way.
        cur, j = ins, idx + 1
        while pushed > 0 and j < len(order):
            n = self.fn.insns[order[j]]
            if n.addr != cur.addr + cur.size or n.addr in self.fn.block_starts:
                break
            m = n.mnem.split()[-1]
            if m == 'add' and n.ops[0].type == X.X86_OP_REG and self.rname(n.ops[0].reg) == 'esp' \
                    and n.ops[1].type == X.X86_OP_IMM and n.ops[1].imm == pushed:
                return 0, True
            if m in ('push', 'pop', 'call', 'ret', 'leave') or self.esp_mem(n) or \
                    any(o.type == X.X86_OP_REG and self.rname(o.reg) == 'esp' for o in n.ops):
                break
            cur, j = n, j + 1
        return max(pushed, 0), True

    # --------------------------------------------------------------- analysis
    def run(self):
        fn, g = self.fn, self.g
        if fn.entry in g.an.eh_try_funcs or fn.entry in g.hle or fn.entry in g.probes \
                or set(fn.insns) & set(g.block_hooks):
            raise Disq('excluded (try blocks, native or probe)')
        order = self.fg.order
        index = {a: i for i, a in enumerate(order)}
        for a in order:
            for kind, _ in self.fg.exit_targets(a):
                if kind != 'ret':
                    raise Disq('leaves the function at %08X' % a)
        self.flow()
        if self.L is None:
            raise Disq('no frame')
        self.collect()

    def flow(self):
        fn = self.fn
        index = {a: i for i, a in enumerate(self.fg.order)}
        self.state = {fn.entry: (0, 0)}
        work = [fn.entry]
        while work:
            a = work.pop()
            st = self.state[a]
            out = self.transfer(fn.insns[a], st, index[a])
            for s in self.fg.succ.get(a, ()):
                old = self.state.get(s, 'unset')
                if old == 'unset':
                    self.state[s] = out
                    work.append(s)
                elif old != out:
                    if old is None:
                        continue
                    self.state[s] = None
                    work.append(s)

    def transfer(self, ins, st, idx):
        m = ins.mnem.split()[-1]
        ops = ins.ops
        # esp read as a value (beyond memory bases and the stack instructions)
        for o in ops:
            if o.type == X.X86_OP_MEM:
                if o.mem.index and self.rname(o.mem.index) == 'esp':
                    raise Disq('esp index at %08X' % ins.addr)
                if o.mem.base and self.rname(o.mem.base) == 'ebp' and o.mem.disp < 0 and st is not None \
                        and st[0] == 1:
                    raise Disq('ebp below the aligned frame at %08X' % ins.addr)
        if self.esp_mem(ins) and st is None:
            raise Disq('esp access at an unknown offset at %08X' % ins.addr)
        regs = [o for o in ops if o.type == X.X86_OP_REG and self.rname(o.reg) == 'esp']
        if st is None:
            if regs and ops[0].type == X.X86_OP_REG and self.rname(ops[0].reg) == 'esp' and len(regs) == 1:
                return None             # esp = something: still unknown
            if regs:
                raise Disq('esp read at %08X' % ins.addr)
            return None
        base, off = st
        if m == 'lea' and self.rname(ops[0].reg) == 'esp':
            mm = ops[1].mem
            if mm.base and self.rname(mm.base) == 'esp' and not mm.index:
                return (base, off + mm.disp)
            return None
        if regs:
            d = ops[0]
            if d.type == X.X86_OP_REG and self.rname(d.reg) == 'esp':
                if m == 'sub' and ops[1].type == X.X86_OP_IMM:
                    if self.L is None and self.frame_ins is None and ins.addr in self.entry_block():
                        self.frame_ins = ins.addr
                        self.L = off - ops[1].imm
                        self.N = ops[1].imm
                        self.base = base
                    return (base, off - ops[1].imm)
                if m == 'add' and ops[1].type == X.X86_OP_IMM:
                    return (base, off + ops[1].imm)
                if m == 'and' and ops[1].type == X.X86_OP_IMM and base == 0 and self.L is None:
                    self.base = 1
                    return (1, 0)
                if m == 'mov' and len(regs) == 1:
                    return None             # mov esp, ebp
                raise Disq('esp written by %s at %08X' % (ins.text, ins.addr))
            if m == 'mov' and d.type == X.X86_OP_MEM and d.mem.segment and self.rname(d.mem.segment) == 'fs' \
                    and not d.mem.base and not d.mem.index and d.mem.disp == 0:
                # The SEH registration record pushed by the prologue (next, handler,
                # state): the system's unwinder reads it, so it stays in memory.
                self.seh.append((base, off))
                return st
            if m == 'mov' and d.type == X.X86_OP_REG and self.rname(d.reg) == 'ebp' and base == 0 \
                    and self.L is None:
                return st                   # the prologue's mov ebp, esp
            raise Disq('esp read by %s at %08X' % (ins.text, ins.addr))
        if m == 'push':
            if ops and ops[0].size != 4:
                raise Disq('push size at %08X' % ins.addr)
            return (base, off - 4)
        if m == 'pop':
            if self.esp_mem(ins):
                raise Disq('pop to esp memory at %08X' % ins.addr)
            return (base, off + 4)
        if m in ('pushfd', 'pushal', 'pushad'):
            return (base, off - (4 if m == 'pushfd' else 32))
        if m in ('popfd', 'popal', 'popad'):
            return (base, off + (4 if m == 'popfd' else 32))
        if m in ('leave', 'enter'):
            if m == 'enter':
                raise Disq('enter')
            return None
        if m == 'call':
            if self.fg.g.import_thunk(self.fg.an.direct_target(ins) or 0) == '_ftol' or \
                    (self.fg.an.import_of(ins) or (None, None))[1] == '_ftol':
                return st
            self.calls_at = getattr(self, 'calls_at', {})
            self.calls_at[ins.addr] = off
            pops, guess = self.callee_pops(ins, off, idx)
            t = self.fg.an.direct_target(ins)
            if t is not None and t in self.g.funcs:
                # What the callee reads above the return address.
                # (unknown, e.g. varargs or a tail jump: its arguments, as pushed)
                n = arg_extent(self.g, t, type(self.fg))
                self.call_pops[ins.addr] = max(pops, self.pushed_before(ins, idx)) if n is None else n - 4
            else:
                self.call_pops[ins.addr] = max(pops, self.pushed_before(ins, idx))
            out = (base, off + pops)
            if guess:
                self.checks[ins.addr] = out
            return out
        return st

    def entry_block(self):
        if not hasattr(self, '_eb'):
            eb = set()
            a = self.fn.entry
            while a in self.fn.insns:
                eb.add(a)
                ins = self.fn.insns[a]
                nxt = a + ins.size
                m = ins.mnem.split()[-1]
                if m in ('jmp', 'ret', 'call') or m.startswith('j') or nxt in self.fn.block_starts:
                    break
                a = nxt
            self._eb = eb
        return self._eb

    def pin(self, lo, hi, why=''):
        if os.environ.get('PUN_RECOMP_LOCALS_VERBOSE') == '1' and lo < self.N and hi > 0:
            print('  %08X pin %X-%X %s' % (self.fn.entry, max(lo, 0), min(hi, self.N), why))
        for f in range(max(lo, 0), min(hi, self.N)):
            self.mem.add(f)

    def mem_range(self, f, default_hi):
        for lo, hi in LOCALS_MEM.get(self.fn.entry, ()):
            if lo <= f < hi:
                return lo, hi
        return f, default_hi

    def collect(self):
        acc = {}
        known = LOCALS_MEM.get(self.fn.entry)
        for lo, hi in known or ():
            self.pin(lo, hi, 'LOCALS_MEM')
        for base, off in self.seh:
            if base == self.base:
                self.pin(off - self.L, off - self.L + 16, 'SEH record')
        for a in self.fg.order:
            st = self.state.get(a)
            ins = self.fn.insns[a]
            if st is None or st == 'unset' or st[0] != self.base:
                continue
            off = st[1]
            m = ins.mnem.split()[-1]
            if m == 'call' and a in getattr(self, 'calls_at', {}):
                fc = off - self.L
                # The callee reads its arguments: what was pushed for it (or what
                # its ret pops).
                self.pin(fc, fc + self.call_pops.get(a, ARG_AREA), 'args of call %08X' % a)
            for o in self.esp_mem(ins):
                f = off + o.mem.disp - self.L
                if m == 'lea':
                    self.pin(*self.mem_range(f, self.N), why='lea %08X' % a)
                elif o.mem.index:
                    if known is None:
                        self.pin(0, self.N, 'indexed %08X' % a)
                elif 0 <= f < self.N:
                    acc.setdefault(f, set()).add(o.size)
                    if os.environ.get('PUN_RECOMP_LOCALS_TRACE') == '%X' % self.fn.entry:
                        print('  trace %08X F=%03X size %d  %s' % (a, f, o.size, ins.text))
                    if m in ('push', 'pop') or ins.mnem.startswith('rep'):
                        self.pin(f, f + o.size)
        # Overlaps between different (offset, size).
        cover = {}
        for f, sizes in acc.items():
            for s in sizes:
                for b in range(f, f + s):
                    cover.setdefault(b, set()).add((f, s))
        for b, owners in cover.items():
            if len(owners) > 1:
                for f, s in owners:
                    self.pin(f, f + s)
        for f, sizes in acc.items():
            if len(sizes) != 1:
                continue
            s = next(iter(sizes))
            if s not in (1, 2, 4, 8):
                continue
            if any(b in self.mem for b in range(f, f + s)):
                continue
            self.slots[f] = s
        self.pin_uninitialised()
        only = os.environ.get('PUN_RECOMP_LOCALS_ONLY')     # debugging: these slots only
        if only:
            keep = {int(x, 16) for x in only.replace(',', ' ').split()}
            self.slots = {f: s for f, s in self.slots.items() if f in keep}

    WRITE_ONLY = ('mov', 'fstp', 'fst', 'fistp', 'fist', 'fisttp', 'fnstcw', 'fnstsw', 'movss', 'movsd',
                  'movq', 'movd', 'movaps', 'movups', 'movlps', 'movhps')

    def pin_uninitialised(self):
        """Slots read where some path from the entry has not written them stay in
        memory: the game reads what an earlier call left on the stack there, which a
        C local (zero) would not reproduce."""
        if not self.slots:
            return
        bit = {f: 1 << i for i, f in enumerate(sorted(self.slots))}
        full = (1 << len(bit)) - 1
        reads, writes = {}, {}
        for a in self.fg.order:
            st = self.state.get(a)
            if st is None or st == 'unset' or st[0] != self.base:
                continue
            ins = self.fn.insns[a]
            m = ins.mnem.split()[-1]
            r = w = 0
            for k, o in enumerate(ins.ops):
                if o.type != X.X86_OP_MEM or not o.mem.base or self.rname(o.mem.base) != 'esp' or o.mem.index:
                    continue
                f = st[1] + o.mem.disp - self.L
                if f not in bit:
                    continue
                if k == 0 and m in self.WRITE_ONLY or (k == 0 and m.startswith('set')):
                    w |= bit[f]
                else:
                    r |= bit[f]
            reads[a], writes[a] = r, w
        preds = {}
        for a in self.fg.order:
            for t in self.fg.succ.get(a, ()):
                preds.setdefault(t, []).append(a)
        out = {a: full for a in self.fg.order}
        changed = True
        while changed:
            changed = False
            for a in self.fg.order:
                ps = preds.get(a, [])
                inn = 0 if a == self.fn.entry or not ps else full
                for p in ps:
                    inn &= out[p]
                if a == self.fn.entry:
                    inn = 0
                o = inn | writes.get(a, 0)
                if o != out[a]:
                    out[a] = o
                    changed = True
                self._in = getattr(self, '_in', {})
                self._in[a] = inn
        bad = 0
        for a in self.fg.order:
            bad |= reads.get(a, 0) & ~self._in.get(a, 0)
        # Written on every path to every ret (the others are loaded at the entry, so
        # that the frame left behind is the recompiled code's, see rewrite()).
        must = full
        for a in self.fg.order:
            if self.fn.insns[a].mnem.split()[-1] == 'ret':
                must &= self._in.get(a, 0) | writes.get(a, 0)
        self.ret_must = {f for f, b in bit.items() if must & b}
        for f, b in bit.items():
            if bad & b:
                self.pin(f, f + self.slots[f], 'read before written')
                del self.slots[f]

    # -------------------------------------------------------------- rewriting
    PTR = r'gm \+ esp(?: ([+-]) (\d+))?'

    def slot_of(self, a, sign, num):
        st = self.state.get(a)
        if st is None or st == 'unset' or st[0] != self.base:
            return None
        k = int(num) if num else 0
        if sign == '-':
            k = -k
        f = st[1] + k - self.L
        return f if f in self.slots else None

    @staticmethod
    def split_args(s, start):
        """Arguments of the call whose '(' is at s[start - 1]: (args, index after ')')."""
        depth, args, cur = 1, [], start
        i = start
        while i < len(s):
            ch = s[i]
            if ch == '(':
                depth += 1
            elif ch == ')':
                depth -= 1
                if depth == 0:
                    args.append(s[cur:i])
                    return args, i + 1
            elif ch == ',' and depth == 1:
                args.append(s[cur:i])
                cur = i + 1
            i += 1
        raise Disq('unbalanced')

    MACRO = re.compile(r'\b(PRD8|PRD16|PRD32|PRD64|PRDF32|PRDF64|PWR8|PWR16|PWR32|PWR64|PWRF32|PWRF64)\(')

    def scan(self, a, line, uses):
        """Record the macro used on each local slot in the line."""
        for mt in self.MACRO.finditer(line):
            args, _ = self.split_args(line, mt.end())
            p = re.fullmatch(r'\s*' + self.PTR + r'\s*', args[0])
            if p:
                f = self.slot_of(a, p.group(1), p.group(2))
                if f is not None:
                    uses.setdefault(f, set()).add(mt.group(1))

    def decide_types(self, uses):
        for f, s in self.slots.items():
            u = uses.get(f, set())
            kinds = {x.replace('PRD', '').replace('PWR', '') for x in u}
            if s == 4 and kinds <= {'F32'} and kinds:
                self.types[f] = 'float'
            elif s == 8 and kinds <= {'F64'} and kinds:
                self.types[f] = 'double'
            else:
                self.types[f] = {1: 'uint8_t', 2: 'uint16_t', 4: 'uint32_t', 8: 'uint64_t'}[s]

    def name(self, f):
        return 'lv_%03X' % f

    def read_expr(self, f, macro):
        t, n = self.types[f], self.name(f)
        k = macro[3:]
        if k == 'F32':
            return '((double)%s)' % (n if t == 'float' else 'rt_u2f(%s)' % n)
        if k == 'F64':
            return '(%s)' % (n if t == 'double' else 'rt_u2d(%s)' % n)
        if k == '32' and t == 'float':
            return 'rt_f2u(%s)' % n
        if k == '64':
            return '(%s)' % (n if t == 'uint64_t' else 'rt_d2u(%s)' % n)
        return '((uint32_t)%s)' % n

    def write_stmt(self, f, macro, v):
        t, n = self.types[f], self.name(f)
        k = macro[3:]
        if k == 'F32':
            return '(%s = %s)' % (n, '(float)(%s)' % v if t == 'float' else 'rt_f2u((float)(%s))' % v)
        if k == 'F64':
            return '(%s = %s)' % (n, '(double)(%s)' % v if t == 'double' else 'rt_d2u((double)(%s))' % v)
        if k == '32' and t == 'float':
            return '(%s = rt_u2f((uint32_t)(%s)))' % (n, v)
        if k == '64' and t == 'double':
            return '(%s = rt_u2d((uint64_t)(%s)))' % (n, v)
        return '(%s = (%s)(%s))' % (n, t, v)

    def rewrite_line(self, a, line):
        # Host pointer variables (`uint8_t *ep = gm + esp + k;`) of a local slot.
        alias = {}

        def drop_alias(mt):
            f = self.slot_of(a, mt.group(2), mt.group(3))
            if f is None:
                return mt.group(0)
            alias[mt.group(1)] = f
            return ''
        line = re.sub(r'uint8_t \*(\w+) = ' + self.PTR + r';', drop_alias, line)
        out, i = [], 0
        while True:
            mt = self.MACRO.search(line, i)
            if not mt:
                out.append(line[i:])
                break
            args, end = self.split_args(line, mt.end())
            p = re.fullmatch(r'\s*' + self.PTR + r'\s*', args[0])
            f = None
            if p:
                f = self.slot_of(a, p.group(1), p.group(2))
            elif args[0].strip() in alias:
                f = alias[args[0].strip()]
            if f is None:
                out.append(line[i:mt.end()])
                i = mt.end()
                continue
            macro = mt.group(1)
            out.append(line[i:mt.start()])
            if macro.startswith('PRD'):
                out.append(self.read_expr(f, macro))
            else:
                v = self.rewrite_line(a, ','.join(args[1:]))
                out.append(self.write_stmt(f, macro, v))
            i = end
        res = ''.join(out)
        # Any other reference to a local slot: give up on the function.
        for p in re.finditer(self.PTR, res):
            if self.slot_of(a, p.group(1), p.group(2)) is not None:
                raise Disq('slot reference left at %08X: %s' % (a, res.strip()[:80]))
        for v in alias:
            if re.search(r'\b%s\b' % v, res):
                raise Disq('pointer to a slot left at %08X' % a)
        return res

    def rewrite(self, items):
        uses = {}
        for a, text, code, falls, nxt in items:
            for line in code:
                if 'setjmp(' in line or 'rt_unimplemented' in line:
                    raise Disq('setjmp or unimplemented code')
                self.scan(a, line, uses)
        # Slots never touched by a recognised macro stay as they are.
        self.slots = {f: s for f, s in self.slots.items() if f in uses}
        self.decide_types(uses)
        # The frame left behind is the recompiled code's: later code (another
        # function's uninitialised local) may read it. The slots are stored back at
        # every ret, those not written on every path loaded at the frame's creation.
        rd = {'uint8_t': 'PRD8', 'uint16_t': 'PRD16', 'uint32_t': 'PRD32', 'uint64_t': 'PRD64',
              'float': 'PRD32', 'double': 'PRD64'}
        wr = {'uint8_t': 'PWR8', 'uint16_t': 'PWR16', 'uint32_t': 'PWR32', 'uint64_t': 'PWR64',
              'float': 'PWR32', 'double': 'PWR64'}
        loads, stores = [], []
        for f in sorted(self.slots):
            t, n = self.types[f], self.name(f)
            ptr = 'gm + (uint32_t)(lfb + %du)' % f
            v = '%s(%s)' % (rd[t], ptr)
            if t == 'float':
                v = 'rt_u2f(%s)' % v
            elif t == 'double':
                v = 'rt_u2d(%s)' % v
            if f not in getattr(self, 'ret_must', set()):
                loads.append('%s = (%s)%s;' % (n, t, v))
            sv = {'float': 'rt_f2u(%s)', 'double': 'rt_d2u(%s)'}.get(t, '%s') % n
            stores.append('%s(%s, %s);' % (wr[t], ptr, sv))
        out = []
        for a, text, code, falls, nxt in items:
            code = [self.rewrite_line(a, line) for line in code]
            if a == self.frame_ins:
                code = code + ['lfb = esp;'] + ([' '.join(loads)] if loads else [])
            if self.fn.insns[a].mnem.split()[-1] == 'ret' and stores:
                code = [' '.join(stores)] + code
            if a in self.checks and self.checks[a][0] == self.base:
                code = code + ['if (esp != lfb + %du) { rt_locals_bad(c, 0x%08Xu); }'
                               % ((self.checks[a][1] - self.L) & 0xFFFFFFFF, a)]
            out.append((a, text, code, falls, nxt))
        return out

    def decls(self):
        out = ['    uint32_t lfb = 0; (void)lfb;']
        by = {}
        for f in sorted(self.slots):
            by.setdefault(self.types[f], []).append('%s = 0' % self.name(f))
        for t, names in sorted(by.items()):
            out.append('    %s %s;' % (t, ', '.join(names)))
        return out


_extent = {}


def _ret_bytes(g, t):
    pops = {i.ops[0].imm if i.ops else 0 for i in g.funcs[t].insns.values() if i.mnem.split()[-1] == 'ret'}
    return max(pops) if pops else 0


def arg_extent(g, t, cls, depth=0):
    """Bytes above its entry esp (return address included) that function `t` (and
    what it calls with its own stack) may read: its arguments, or more for the C
    runtime's helpers that read their caller's frame. None when unknown (varargs,
    tail jumps, esp copies): the caller then counts what it pushed."""
    if t in _extent:
        return _extent[t]
    if depth > 6 or t not in g.funcs:
        return None
    # Recursion: start from the bytes its ret pops and iterate.
    guess = 4 + _ret_bytes(g, t)
    for _ in range(3):
        _extent[t] = guess
        res = _arg_extent_once(g, t, cls, depth)
        if res is None or res <= guess:
            break
        guess = res
    _extent[t] = None if res is None else max(res, guess)
    return _extent[t]


def _arg_extent_once(g, t, cls, depth):
    fg = cls(g, g.funcs[t])
    fg.compute_succ()
    p = Plan(fg)
    p.extent_only = True
    res = 4
    try:
        for a in fg.order:
            if any(k != 'ret' for k, _ in fg.exit_targets(a)):
                raise Disq('leaves')
        p.flow()
        for a in fg.order:
            st = p.state.get(a)
            ins = fg.fn.insns[a]
            if st is None or st == 'unset':
                if p.esp_mem(ins):
                    raise Disq('unknown')
                continue
            if st[0] != 0:
                continue                    # an aligned frame: its own area
            m = ins.mnem.split()[-1]
            for o in p.esp_mem(ins):
                pos = st[1] + o.mem.disp
                if o.mem.index or m == 'lea':
                    if pos + 4 > 4 or o.mem.index:
                        raise Disq('address of the arguments')
                    continue
                res = max(res, pos + o.size)
            if m == 'call':
                ct = fg.an.direct_target(ins)
                n = arg_extent(g, ct, cls, depth + 1) if ct is not None and ct in g.funcs else None
                if n is None:
                    n = 4 + p.pushed_before(ins, fg.order.index(a))
                res = max(res, st[1] + n - 4)
    except Disq:
        return None
    return max(res, 4)


def plan_for(fg, items):
    """The locals rewrite of a function's emitted items, or None (with the reason
    printed when PUN_RECOMP_LOCALS_VERBOSE=1)."""
    p = Plan(fg)
    try:
        p.run()
        if not p.slots:
            raise Disq('no local slot')
        items = p.rewrite(items)
        if not p.slots:
            raise Disq('no local slot used')
    except Disq as e:
        if os.environ.get('PUN_RECOMP_LOCALS_VERBOSE') == '1':
            print('locals %08X: %s' % (fg.fn.entry, e))
        return None, None
    if os.environ.get('PUN_RECOMP_LOCALS_VERBOSE') == '1':
        print('locals %08X: %d slots in C (frame 0x%X, %d bytes in memory, %d checked calls)' % (
            fg.fn.entry, len(p.slots), p.N, len(p.mem), len(p.checks)))
    return p, items
