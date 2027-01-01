#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Revengesuzuki
# Stands in for cl.exe on Linux: GCC, with the output that cl.exe has. #line without
# flags, no #define of the compiler itself, and /PD for those.
import re, subprocess, sys
pd = '-PD' in sys.argv
out = ['gcc']
for a in sys.argv[1:]:
    if a in ('-nologo', '-d1PP', '-PD', '-Zc:preprocessor', '-wd4068') or a.startswith('-Fo'): continue
    if a == '-E': out += ['-E', '-dM'] if pd else ['-E', '-dD']
    elif a == '-Zs': out.append('-fsyntax-only')
    elif a.startswith('-Tc'): out += ['-x', 'c', a[3:]]
    elif a.startswith('-Tp'): out += ['-x', 'c++', a[3:]]
    else: out.append(a)
if any(re.search(r'\.(cc|cpp|cxx|C)$', a) for a in out) and '-x' not in out: out[0] = 'g++'
p = subprocess.run(out, stdout=subprocess.PIPE)
if '-E' not in out or pd:
    sys.stdout.buffer.write(p.stdout); sys.exit(p.returncode)
show = True
res = []
for l in p.stdout.split(b'\n'):
    m = re.match(rb'\s*# (\d+) "((?:[^"\\]|\\.)*)"', l)
    if m:
        show = not m.group(2).startswith(b'<')
        if show: res.append(b'#line ' + m.group(1) + b' "' + m.group(2) + b'"')
    elif show: res.append(l)
sys.stdout.buffer.write(b'\n'.join(res)); sys.exit(p.returncode)
