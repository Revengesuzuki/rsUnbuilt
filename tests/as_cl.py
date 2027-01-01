# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Revengesuzuki
# as_cl.py IN OUT PROGRAM: a compile_commands.json for GCC becomes one for PROGRAM, which
# has to be a link with the name cl to fake_cl.py. Then record both and compare the entered
# branches. That is how the marks are checked with real projects on Linux.
import json, shlex, sys, os
d = json.load(open(sys.argv[1])); out = []
drop1 = {'-MF', '-MT', '-MQ', '-o'}
for e in d:
    a = e.get('arguments') or shlex.split(e['command']); r = [sys.argv[3]]; i = 1
    while i < len(a):
        x = a[i]
        if x in drop1: i += 1
        elif x in ('-MD', '-MMD', '-MP', '-c', '-pipe') or x.startswith('-fdiag'): pass
        elif x in ('-I', '-D', '-U'): r.append(x + a[i + 1]); i += 1
        else: r.append(x)
        i += 1
    out.append({'directory': e['directory'], 'file': e['file'], 'arguments': r})
os.makedirs(os.path.dirname(sys.argv[2]), exist_ok=True); json.dump(out, open(sys.argv[2], 'w'))
