"""Port 1550 (tools/codegen_batch9.py): i5600, the last rule."""
import glob, os, re
HAND = 'app/src/cpu/hot/hand.txt'
NATIVES = 'app/src/cpu/hot/banjo_hand_natives.h'
KEYS = 'app/src/cpu/banjo_hot_guest.cpp'
def rd(p): return open(p, encoding='utf-8', newline='').read()
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
def hand_text(text):
    """hand.txt's text: {the namespace's suffix: (the function's address, its options)}; a function with a name of its own is left out"""
    out = {}
    for l in text.splitlines():
        w = l.split('#')[0].split()
        if w and re.fullmatch(r'[0-9A-Fa-f]{8}', w[0]):
            a = w[0].upper(); out[next((x[3:] for x in w[1:] if x.startswith('id=')), a)] = (a, set(w[1:]))
    return out
def hand_list(root): return hand_text(rd(root + '/' + HAND)) if os.path.isfile(root + '/' + HAND) else {}
def switched_off(root):
    """The natives (their namespaces' suffixes) that the game's settings file keeps off: what app/CMakeLists.txt's RENUT_NATIVES_FIXED makes a constant
    of the build. A key the file does not name has its definition's default. Nothing where the sources do not have this form. Port 2079: a game's own natives
    (cpu/hot/own_natives.h) by the addresses in its <game>_hand_off."""
    T = glob.glob(root + '/app/*_switch_defaults.toml')
    if len(T) != 1 or not all(os.path.isfile(root + '/' + p) for p in (NATIVES, KEYS)): return set()
    toml = re.split(r'(?m)^[ \t]*\[', rd(T[0]))[0]; c = rd(root + '/' + KEYS); h = re.sub(r'//[^\n]*', '', rd(root + '/' + NATIVES).replace('\r', ''))
    if re.search(r'(?m)^[ \t]*banjo_cpu_enhancements[ \t]*=[ \t]*false', toml): return set()  # (then the keys are asked at run time)
    keys = re.search(r'kKeys\[\w+\] = \{([^}]*)\}', c)
    if not keys: return set()
    no = set()
    for i, k in enumerate(re.findall(r'"([a-z0-9_]+)"', keys[1])):
        m = re.search(r'(?m)^[ \t]*%s[ \t]*=[ \t]*(true|false)' % k, toml) or re.search(r'REXCVAR_DEFINE_BOOL\(%s,\s*(true|false)' % k, c)
        if m and m[1] == 'false': no.add(i)
    number = {m[1]: int(m[2]) for m in re.finditer(r'\b(k[A-Z]\w*) = (\d+)\b', h)}; out = set()
    for part in re.split(r'\nnamespace n_', h)[1:]:
        at = re.search(r'\bbool Native\(', part); test = at and re.search(r'\bif\s*\(((?:[^;{}])*?)\)\s*(?:\[\[unlikely\]\]\s*)?return false;', part[at.start():at.start() + 600])
        if test and '||' + ''.join(test[1].split()) == ''.join('||' + x for x in re.findall(r'!(?:\w+::)*K?On\(k\w+\)', test[1])) and \
           any(number.get(k) in no for k in re.findall(r'On\((k\w+)\)', test[1])): out.add(re.match(r'\w+', part)[0])
    own = re.search(r'REXCVAR_DEFINE_STRING\((\w+_hand_off),\s*"([^"]*)"', c)
    listed = own and (re.search(r'(?m)^[ \t]*%s[ \t]*=[ \t]*"([^"]*)"' % own[1], toml) or [0, own[2]])[1].upper()
    return out | {i for i, (a, _) in hand_list(root).items() if listed and a in listed}
def i5600_declined_body_that_runs(root):
    """The generated body behind a hand native is `noinline, cold` and called through i3505's stub: right where the native answers the calls. GCC takes a
    block that surely leads to a cold call for cold, too: where the native is off in the game's settings file, or declines a good part of its calls
    (hand.txt: `runs`, port 1567), the whole loop round the call was compiled for size. An off native's body is `static` like any member, a `runs` one's stays
    out of line and is not cold; both, and the bodies behind hand.txt's `prefetch` natives (they always decline), are called as any function, not through
    the stub. Runs last: the other rules see the text they were judged on. Exact: the same calls with the same arguments, no other statement changes."""
    H = hand_list(root); no = {H[i][0] for i in switched_off(root) if i in H}; often = {a for a, o in H.values() if 'runs' in o} - no; n = 0; calls = 0
    head = re.compile(r'(?m)^\[\[gnu::noinline(, gnu::cold)?\]\] (static void f_sub_([0-9A-F]{8})\()'); call = re.compile(r'\bREX_DECLINED\(f_sub_([0-9A-F]{8}), base, s\);')
    for p in HOT(root):
        s = rd(p); k = 0
        if 'REX_DECLINED(' not in s and not head.search(s): continue
        def warm(m):
            nonlocal k
            if m[3] not in no and (m[3] not in often or not m[1]): return m[0]
            k += 1; return m[2] if m[3] in no else '[[gnu::noinline]] ' + m[2]
        t = head.sub(warm, s); cold = {m[3] for m in head.finditer(t) if m[1]}
        def plain(m):
            nonlocal k, calls
            if m[1] in cold: return m[0]
            k += 1; calls += 1; return 'f_sub_%s(ctx, base, s);' % m[1]
        t = call.sub(plain, t)
        if k: wr(p, t); n += k
    print('i5600_declined_body_that_runs: %d places (%d calls; off: %s; runs: %s)' % (n, calls, ' '.join(sorted(no)) or '-', ' '.join(sorted(often)) or '-'))
