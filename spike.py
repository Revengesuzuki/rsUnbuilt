# A trial on real projects, not a part of the program. Leaves the branch before it is merged.
# The projects are not ours, so the log has numbers in the place of names, and what was found
# is encrypted for the one who asked.
import base64, hashlib, json, os, re, shutil, subprocess, sys, time
PORTS = ['0ea55c28f801', 'd846fc5d0425', '3ba51a8839fd', '9a30f6212b16', '95f2e560bdf4', 'c63e082dd70f', '866ae556fee6', 'a48a707eb53f', '8ad3f20d0fbe', '965bf9b55ad0', 'a422afc28aaa', '7d75315954fd', 'af59e3c593ac', 'ff2a9a407f63', '242daddb4ed7', 'ad55a1e09123', '706b47ce7302', '61f2e49ece58', '71277441e2cf', '35b7192134ea', '3d6456d27c73', '88e7cb8164be']
CERT = """-----BEGIN CERTIFICATE-----
MIIEATCCAmmgAwIBAgIUdEzCSAIERm9YFrXawDBJOmgOqncwDQYJKoZIhvcNAQEL
BQAwEDEOMAwGA1UEAwwFdHJpYWwwHhcNMjYxMjMxMTUxMzI2WhcNMjcwMTMwMTUx
MzI2WjAQMQ4wDAYDVQQDDAV0cmlhbDCCAaIwDQYJKoZIhvcNAQEBBQADggGPADCC
AYoCggGBAMLhCMEocedrSbeb1RDuo/D4Og4ytseP6u6MNsTNwe8j4J+am/jNQ2SD
XZu6ZTneDNTdhAc5+0pV2nr3Qcx4dAnT1z1Q6jQE3bRSjuFgHuo6asUctCFi1PrJ
x8OffT9v9QQEWN/YenUGkB8UsD3tGjTyf70hhKtY5An7KqpGyt4P5adkAi0+c1cF
7NuAUhJO+UDvzcb/RXlaxSNDl9ynKZTgWCr1kCu2m1IjW8GX3SHVkFx8GIdgZwcb
mD5+YOnpkxkgzVf3iAgIaAgLSLX2SZc+MJB6/hn0568FPJUDJGEn6VyFdApsMdMN
bYlX595526I0rRS9tMhdH6X8O+AawuJTSbdmCvd6HjQ62TStLP/07Whiaoi6F+tu
5tLYeKA0mYMllBTvaeqQA0+j+LOPObBtfy0VO4p3vGtbmPkbo5Xw6Ynv+VgssS7h
fXI741c6pfDHg76AdWrA/FWJ4Pjay6JHZBRO5wL3tmkts/NDAj1xyD3Izw2IJOV+
gTbDzJZR+QIDAQABo1MwUTAdBgNVHQ4EFgQUiEP7VBKAankjNMGrgXn9Fy6VC4Qw
HwYDVR0jBBgwFoAUiEP7VBKAankjNMGrgXn9Fy6VC4QwDwYDVR0TAQH/BAUwAwEB
/zANBgkqhkiG9w0BAQsFAAOCAYEAljTz4KjsDB//8kx8ECejf7Naf5P/7DX4UNCH
WY1eizWYaN5kVZrFg2afsgZQ8KntloDP3uHLj3mNzVl8uKQf/0h1FJNZrcYXrTwv
2cqxrQRyEIQU0Lb6wkk0utg+l90kRAF8H5IjcKPBrs0PF5ZF7bhkF1Dlvq67ERAn
b8UV8xY5/bQdDgR/UANaAZc8nZohFVJqiXYNP5InoE2PrzZFKROJ2A17kOanzg1u
mODXzcSoeeGkdQeDmyjaySjcEihlICZ8sozR8YNkKCketLgg77iq1Dj0H3KgPBi1
WkT1BDf8eWcDchB7KAg+DpJP8+4jrg5WsGjIAIMsP49495Apa/XWhR4E7thV/fz1
O3cJbjwZHCnHCwbmAAAJdA6jtSKlTAH0mFQtVd1mTXOQuD2FB+AKQE+p6LKmYGMF
EFVD1p5o6YOO9KLkbYwHUhNv/2rKBuPglGuR4bTjQ2d1SZR+3MrqpNSBgQFm9IsU
5MtD0p2E8/oelOd6XMcXRzFLt2Wg
-----END CERTIFICATE-----
"""
tool = os.path.abspath(sys.argv[1]); part, parts = int(sys.argv[2]), int(sys.argv[3])
top = os.path.abspath('trial'); os.makedirs(top + '/triplets'); vcpkg = os.environ['VCPKG_INSTALLATION_ROOT']
open(top + '/triplets/x64-rsu.cmake', 'w').write("""set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_CMAKE_CONFIGURE_OPTIONS -DCMAKE_EXPORT_COMPILE_COMMANDS=ON)
""")
secret = []
def run(a, cwd=None, limit=1500):
    t = time.time()
    try:
        p = subprocess.run(a, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=limit)
        return p.returncode, p.stdout.decode('utf-8', 'replace').replace('\r', ''), time.time() - t
    except subprocess.TimeoutExpired as e:
        return 999, (e.stdout or b'').decode('utf-8', 'replace'), limit
def files(d):
    out = {}
    for r, ds, fs in os.walk(d):
        for f in fs + ds:
            p = os.path.join(r, f)
            out[p] = os.path.getmtime(p), hashlib.sha256(open(p, 'rb').read()).hexdigest() if os.path.isfile(p) else 'dir'
    return out
def entered(f):
    return {(n, l) for n, v in json.load(open(f, encoding='utf-8'))['files'].items() for l in v['entered']}
known = {hashlib.sha256(p.encode()).hexdigest()[:12]: p for p in os.listdir(vcpkg + '/ports')}
for i, h in enumerate(PORTS):
    if i % parts != part:
        continue
    port = known.get(h)
    if not port:
        print(i, 'not there'); continue
    c, o, t = run([vcpkg + '/vcpkg.exe', 'install', port + ':x64-rsu', '--overlay-triplets=' + top + '/triplets', '--x-buildtrees-root=' + top + '/bt'])
    bt = f'{top}/bt/{port}'
    dbs = [r + '/compile_commands.json' for r, d, f in os.walk(bt) if 'compile_commands.json' in f]
    if c or not dbs:
        print(i, 'not built' if c else 'no database'); secret.append(f'## {i} {o[-1500:]}'); continue
    db = dbs[0]; build = os.path.dirname(db); src = [bt + '/src/' + d for d in os.listdir(bt + '/src') if d.endswith('.clean')][0]
    w = f'{top}/w{i}'; os.makedirs(w); before = files(src), files(build)
    base = ['--root', src]
    c, o, t = run([tool, 'record', '--job', 'cl', '-p', build, '-o', w + '/cl.rsu.json'] + base)
    line = f'{i} record {c} {t:.0f}s'; secret.append(f'## {i} record {c}\n{o[-3000:]}')
    d = json.load(open(db, encoding='utf-8')); os.makedirs(w + '/cc')
    for e in d:
        e['command'] = re.sub(r'^("[^"]*"|\S+)', lambda m: 'clang-cl', e['command'], count=1)
    json.dump(d, open(w + '/cc/compile_commands.json', 'w'))
    c, o, t = run([tool, 'record', '--job', 'clang', '-p', w + '/cc', '-o', w + '/clang.rsu.json'] + base)
    line += f' clang-cl {c}'; secret.append(f'## {i} clang-cl {c}\n{o[-3000:]}')
    if os.path.exists(w + '/clang.rsu.json') and os.path.exists(w + '/cl.rsu.json'):
        a, b = entered(w + '/cl.rsu.json'), entered(w + '/clang.rsu.json')
        line += f' entered {len(a & b)} both {len(a - b)} cl only {len(b - a)} clang-cl only'
        show = []
        for who, x in ('cl', a - b), ('clang-cl', b - a):
            for f, l in sorted(x):
                try: text = open(src + '/' + f, encoding='latin1').read().split('\n')[l - 1]
                except OSError: text = '?'
                show.append(f'{who} {f}:{l} {text.strip()}')
        secret.append(f'## {i} different\n' + '\n'.join(show[:150]))
    c, o, t = run([tool, 'report', w + '/cl.rsu.json', '--root', src])
    secret.append(f'## {i} report {c}\n{o[-6000:]}')
    c, o, t = run([tool, 'try', w + '/cl.rsu.json', '-p', build] + base)
    line += f'\n{i} try {c} {t:.0f}s ' + '; '.join(re.findall(r'^\S.*: \d+$', o, re.M)); secret.append(f'## {i} try {c}\n{o[-40000:]}')
    c, o, t = run([tool, 'plan', w + '/cl.rsu.json', '-p', build, '--json', w + '/plan.json'] + base)
    line += f'\n{i} plan {c} {t:.0f}s'; secret.append(f'## {i} plan {c}\n{o[-6000:]}')
    after = files(src), files(build)
    line += ' nothing changed' if after == before else ' FILES CHANGED'
    if after != before:
        secret.append(f'## {i} changed ' + str([k for x, y in zip(before, after) for k in set(x) | set(y) if x.get(k) != y.get(k)][:20]))
    left = [x for x in os.listdir(os.environ['TEMP']) if x.startswith('rsunbuilt-')]
    line += f' {len(left)} left in TEMP'
    # every command of the build with the flags of each job, and what the plan promised
    if os.path.exists(w + '/plan.json'):
        plan = json.load(open(w + '/plan.json', encoding='utf-8'))
        jobs = [j for j in plan['jobs'] if not j['changes']]
        for j in jobs:
            jd = f"{w}/{j['name']}"; os.makedirs(jd + '/obj'); bad = 0; d = json.load(open(db, encoding='utf-8')); flags = j['flags'] if isinstance(j['flags'], str) else ' '.join(j['flags'])
            for n, e in enumerate(d):
                e['command'] += ' ' + flags
                cmd = re.sub(r'\s[/-]F[od]\S+', '', e['command']) + f' /Fo"{jd}/obj/{n}.obj" /Fd"{jd}/obj/{n}.pdb"'
                p = subprocess.run(cmd, cwd=e['directory'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                if p.returncode:
                    bad += 1; secret.append(f"## {i} {j['name']} fails: " + p.stdout.decode('latin1')[-600:])
            json.dump(d, open(jd + '/compile_commands.json', 'w'))
            c, o, t = run([tool, 'record', '--job', j['name'], '-p', jd, '-o', jd + '.rsu.json'] + base)
            new = entered(jd + '.rsu.json') - entered(w + '/cl.rsu.json') if os.path.exists(jd + '.rsu.json') else set()
            line += f"\n{i} job {len(d)} commands {bad} fail, record {c}, {len(new)} new branches"
        secret.append(f'## {i} plan.json ' + json.dumps(plan)[:8000])
    print(line, flush=True)
text = '\n'.join(secret).encode()
print(len(text), 'bytes for the one who asked')
open('c.pem', 'w').write(CERT); open('t.gz', 'wb').write(__import__('gzip').compress(text))
ssl = r'C:\Program Files\Git\usr\bin\openssl.exe'
b = subprocess.run([ssl, 'smime', '-encrypt', '-binary', '-aes256', '-outform', 'DER', '-in', 't.gz', 'c.pem'], stdout=subprocess.PIPE, check=True).stdout
b = base64.b64encode(b).decode()
print('<<<'); [print(b[k:k + 4000]) for k in range(0, len(b), 4000)]; print('>>>')
