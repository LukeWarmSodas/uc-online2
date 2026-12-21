"""Build a catalog of every Steam interface version: its methods in vtable order,
checked against the adapters in the installed steamclient.

    python -I tools/steam_catalog/build_catalog.py [--gbe <gbe_fork>/sdk/steam]
        [--steamclient <path>]...   (defaults: the Steam install's x64 and x86 clients)

Writes tools/steam_catalog/catalog.json and catalog.md. Method order comes from the
SDK headers (ours in include/sdk for the newest versions, gbe_fork's for older ones);
the steamclient pass checks the slot counts and flags slots whose code body is shared
with ANOTHER interface (an inline hook there would also catch that interface -- see
UcoIsForwardingThunk in dllmain.cpp).
"""
import argparse
import json
import os
import re
import sys
from collections import defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import steamclient_vtables  # noqa: E402

# Symbols defined when Valve builds the Windows client; anything else is undefined.
DEFINED = {'_WIN32', 'STEAM_WIN32', 'WIN32'}


def strip_comments(s):
    s = re.sub(r'/\*.*?\*/', ' ', s, flags=re.S)
    return re.sub(r'//[^\n]*', '', s)


def preprocess(text):
    """Keep only lines active on Windows. Understands #if/#ifdef/#ifndef/#else/#elif/#endif
    with defined(X), !, || and && -- enough for the Steamworks headers."""
    def evaluate(expr):
        expr = expr.strip()
        expr = re.sub(r'defined\s*\(\s*(\w+)\s*\)', lambda m: ' 1 ' if m.group(1) in DEFINED else ' 0 ', expr)
        expr = re.sub(r'defined\s+(\w+)', lambda m: ' 1 ' if m.group(1) in DEFINED else ' 0 ', expr)
        expr = re.sub(r'\b[A-Za-z_]\w*\b', ' 0 ', expr)
        expr = expr.replace('||', ' or ').replace('&&', ' and ').replace('!', ' not ')
        try:
            return bool(eval(expr, {'__builtins__': {}}))
        except Exception:
            return False

    out, stack = [], []  # stack of (active, taken, parent_active)
    active = True
    for line in text.splitlines():
        t = line.strip()
        m = re.match(r'#\s*(ifdef|ifndef|if|elif|else|endif)\b(.*)', t)
        if not m:
            if active:
                out.append(line)
            continue
        kind, rest = m.group(1), m.group(2)
        if kind in ('ifdef', 'ifndef', 'if'):
            if kind == 'ifdef':
                cond = rest.strip() in DEFINED
            elif kind == 'ifndef':
                sym = rest.strip()
                cond = sym not in DEFINED  # include guards land here: fine
            else:
                cond = evaluate(rest)
            stack.append((active, cond))
            active = active and cond
        elif kind == 'elif':
            parent, taken = stack[-1]
            cond = not taken and evaluate(rest)
            stack[-1] = (parent, taken or cond)
            active = parent and cond
        elif kind == 'else':
            parent, taken = stack[-1]
            active = parent and not taken
            stack[-1] = (parent, True)
        elif kind == 'endif':
            if stack:
                active, _ = stack.pop()
    return '\n'.join(out)


def msvc_order(methods):
    """MSVC lays out overloaded virtuals together at the first one's position, in REVERSE
    declaration order (e.g. ISteamUserStats GetStat(int32*) / GetStat(float*)). Steam is
    built with MSVC, so slot numbers must follow that rule, not plain declaration order."""
    out, seen = [], set()
    for m in methods:
        if m in seen:
            continue
        seen.add(m)
        n = methods.count(m)
        out.extend([m] * n)  # names are equal; order only matters for the 'overload' tag
    return out


def overload_rank(methods):
    """For each slot: None, or (k, n) meaning the k-th of n overloads in DECLARATION order
    (slot order is reversed, so the last-declared overload comes first)."""
    ranks, pos = [], {}
    for m in methods:
        n = methods.count(m)
        if n == 1:
            ranks.append(None)
            continue
        i = pos.get(m, 0)
        pos[m] = i + 1
        ranks.append((n - i, n))
    return ranks


def parse_classes(path):
    """{class_name: [method names in vtable order]} for every `class ISteam...` body."""
    text = preprocess(strip_comments(open(path, encoding='utf-8', errors='replace').read()))
    classes = {}
    for m in re.finditer(r'\bclass\s+(ISteam\w+)\s*(?::[^{;]*)?\{', text):
        name, i, depth = m.group(1), m.end(), 1
        while depth and i < len(text):
            depth += {'{': 1, '}': -1}.get(text[i], 0)
            i += 1
        body = text[m.end():i - 1]
        methods = []
        # gbe_fork writes struct-returning methods as STEAMWORKS_STRUCT_RETURN_N(type, Name, ...);
        # they are vtable entries like any other virtual.
        for v in re.finditer(r'\bvirtual\b([^;]*?)\(|\bSTEAMWORKS_STRUCT_RETURN_\d+\(\s*[^,]+,\s*(\w+)', body):
            if v.group(2):
                methods.append(v.group(2))
                continue
            ids = re.findall(r'[A-Za-z_]\w*', v.group(1))
            if ids:
                methods.append(ids[-1])
        if methods:
            classes[name] = msvc_order(methods)
    return classes


def version_templates(sdk_dir):
    """family prefix ('isteamfriends') -> (latest version string, its number, digits)."""
    tmpl = {}
    for f in os.listdir(sdk_dir):
        if not re.fullmatch(r'isteam[a-z]+\.h', f):
            continue
        for m in re.finditer(r'#define\s+STEAM\w*_INTERFACE_VERSION\s+"([^"]+)"',
                             open(os.path.join(sdk_dir, f), encoding='utf-8', errors='replace').read()):
            s = m.group(1)
            n = re.search(r'(\d+)$', s)
            if n:
                tmpl.setdefault(f[:-2], []).append((s, n.group(1)))
    return tmpl


# Methods UCO2 hooks, by the version it hooks them on (dllmain.cpp). The catalog
# reports whether each one's code is shared with a DIFFERENT interface: if so an
# inline (MinHook) hook there also fires for that interface, and it must be a vtable
# patch instead (UcoIsForwardingThunk/UcoPatchVtableSlot). Keep in step with dllmain.cpp.
UCO2_HOOKS = {
    'SteamUtils010': ['GetAppID'],
    'STEAMAPPS_INTERFACE_VERSION008': ['BIsSubscribedApp', 'BIsDlcInstalled', 'GetEarliestPurchaseUnixTime',
                                       'GetDLCCount', 'BGetDLCDataByIndex'],
    'SteamUser023': ['InitiateGameConnection', 'TerminateGameConnection', 'GetAuthSessionTicket',
                     'GetAuthTicketForWebApi', 'BeginAuthSession', 'EndAuthSession', 'CancelAuthTicket'],
    'STEAMREMOTESTORAGE_INTERFACE_VERSION016': [
        'FileWrite', 'FileRead', 'FileWriteAsync', 'FileReadAsync', 'FileReadAsyncComplete', 'FileForget',
        'FileDelete', 'SetSyncPlatforms', 'FileWriteStreamOpen', 'FileWriteStreamWriteChunk',
        'FileWriteStreamClose', 'FileWriteStreamCancel', 'FileExists', 'FilePersisted', 'GetFileSize',
        'GetFileTimestamp', 'GetSyncPlatforms', 'GetFileCount', 'GetFileNameAndSize', 'GetQuota',
        'IsCloudEnabledForAccount', 'IsCloudEnabledForApp', 'SetCloudEnabledForApp'],
    'SteamFriends017': ['GetFriendGamePlayed'],
    'SteamFriends018': ['GetFriendGamePlayed'],
}


def source_rank(source):
    """Which header wins for the same version: newer SDK (3) > include/sdk (2) > gbe_fork (1)."""
    if source.startswith('sdk:'):
        return 3
    if source.startswith('include/sdk'):
        return 2
    return 1


def find_method(methods, name):
    """Exact name, else the SDK's renamed form (InitiateGameConnection_DEPRECATED)."""
    if name in methods:
        return name
    for m in methods:
        if re.sub(r'_(DEPRECATED|OLD|old)$', '', m) == name:
            return m
    return name


def adapter_name(cls, number):
    fam = cls[len('ISteam'):]
    if fam == 'User':
        return 'CSteamUserV%03d' % number
    return 'CAdapterSteam%s%03d' % (fam, number)


def is_forwarder(b, x64):
    if not b:
        return False
    if x64:
        return b[:4] == bytes.fromhex('488b4908')
    if b[:3] == bytes.fromhex('558bec'):
        b = b[3:]
    return b[:3] == bytes.fromhex('8b4904')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gbe', default=os.path.join(os.path.dirname(REPO), 'gbe_fork', 'sdk', 'steam'))
    ap.add_argument('--sdk', default=os.path.join(REPO, 'include', 'sdk'))
    ap.add_argument('--newsdk', action='append',
                    help='a newer Steamworks SDK public/steam folder: adds versions UCO2\'s headers lack '
                         '(default: ~/Downloads/sdk/public/steam if present)')
    ap.add_argument('--steamclient', action='append')
    ap.add_argument('--check', action='store_true',
                    help='exit 1 if a UCO2-hooked method is missing or shares non-forwarder code with another interface')
    a = ap.parse_args()
    clients = a.steamclient or [p for p in (
        r'C:/Program Files (x86)/Steam/steamclient64.dll',
        r'C:/Program Files (x86)/Steam/steamclient.dll') if os.path.exists(p)]

    templates = version_templates(a.sdk)
    newsdks = a.newsdk or [p for p in (os.path.join(os.path.expanduser('~'), 'Downloads', 'sdk', 'public', 'steam'),)
                           if os.path.isdir(p)]
    for d in newsdks:
        for fam, opts in version_templates(d).items():
            templates.setdefault(fam, [])
            templates[fam] += [o for o in opts if o not in templates[fam]]
    catalog = {}  # version string -> entry

    def norm(version_string):
        """'STEAMREMOTESTORAGE_INTERFACE_VERSION016' -> 'remotestorage', 'SteamFriends018' -> 'friends'."""
        t = re.sub(r'\d+$', '', version_string).lower()
        t = re.sub(r'_?interface_?(version|v)_?$', '', t).replace('_', '')
        return t[len('steam'):] if t.startswith('steam') else t

    def add(cls, methods, number_str, source):
        key = cls[len('ISteam'):].rstrip('0123456789').lower()
        match = [(s, d) for opts in templates.values() for s, d in opts if norm(s) == key]
        if not match:  # e.g. ISteamGameSearch -> "SteamMatchGameSearch001"
            match = [(s, d) for opts in templates.values() for s, d in opts if norm(s).endswith(key)]
        if not match:
            return
        s, digits = match[0]
        ver = s[:-len(digits)] + number_str.zfill(len(digits))
        if ver in catalog and source_rank(catalog[ver]['source']) >= source_rank(source):
            return  # a newer SDK's header for that exact version wins, then ours, then gbe_fork's
        catalog[ver] = {'class': re.sub(r'\d+$', '', cls), 'number': int(number_str),
                        'source': source, 'methods': methods}
        ranks = overload_rank(methods)
        if any(ranks):
            catalog[ver]['overloads'] = {str(i): 'declared %d of %d' % r for i, r in enumerate(ranks) if r}

    # Newer Steamworks SDKs: unnumbered classes, number from that SDK's own #define
    for d in newsdks:
        nt = version_templates(d)
        for f in sorted(os.listdir(d)):
            if not re.fullmatch(r'isteam[a-z]+\.h', f):
                continue
            for cls, methods in parse_classes(os.path.join(d, f)).items():
                key = cls[len('ISteam'):].lower()
                for s, digits in nt.get(f[:-2], []):
                    if norm(s) == key or norm(s).endswith(key):
                        ver = s
                        if True:  # runs first, so nothing to override yet
                            catalog[ver] = {'class': cls, 'number': int(digits), 'source': 'sdk:' + f,
                                            'methods': methods}
                            ranks = overload_rank(methods)
                            if any(ranks):
                                catalog[ver]['overloads'] = {str(i): 'declared %d of %d' % r
                                                             for i, r in enumerate(ranks) if r}

    # Older versions from gbe_fork (classes named ISteamFriends017 etc.)
    if os.path.isdir(a.gbe):
        for f in sorted(os.listdir(a.gbe)):
            if not f.startswith('isteam') or not f.endswith('.h'):
                continue
            for cls, methods in parse_classes(os.path.join(a.gbe, f)).items():
                m = re.fullmatch(r'(ISteam[A-Za-z]+?)(\d{3})', cls)
                if m:
                    add(m.group(1), methods, m.group(2), 'gbe_fork:' + f)
    # Current versions from our SDK (unnumbered classes; number from the #define)
    own = version_templates(a.sdk)
    for f in sorted(os.listdir(a.sdk)):
        if not re.fullmatch(r'isteam[a-z]+\.h', f):
            continue
        for cls, methods in parse_classes(os.path.join(a.sdk, f)).items():
            key = cls[len('ISteam'):].lower()
            for s, digits in own.get(f[:-2], []):
                if norm(s) == key or norm(s).endswith(key):
                    add(cls, methods, digits, 'include/sdk/' + f)

    # steamclient cross-check
    for path in clients:
        tag = os.path.basename(path).replace('.dll', '')
        tables = steamclient_vtables.dump(path, r'^(CAdapterSteam|CSteamUserV)')
        x64 = tag.endswith('64')
        where = defaultdict(set)
        for name, rvas in tables.items():
            fam = re.sub(r'\d+$', '', name)
            for r in rvas:
                where[r].add(fam)
        all_rvas = {r for v in tables.values() for r in v}
        heads = steamclient_vtables.code_bytes(path, all_rvas)
        for ver, e in catalog.items():
            adapter = adapter_name(e['class'], e['number'])
            rvas = tables.get(adapter)
            info = {'adapter': adapter}
            if rvas is None:
                info['found'] = False
            else:
                fam = re.sub(r'\d+$', '', adapter)
                info.update(found=True, slots=len(rvas), count_matches=len(rvas) == len(e['methods']))
                shared = []
                for i, r in enumerate(rvas):
                    others = sorted(where[r] - {fam})
                    if others:
                        shared.append({'slot': i, 'method': e['methods'][i] if i < len(e['methods']) else None,
                                       'forwarder': is_forwarder(heads.get(r), x64),
                                       'also': [o.replace('CAdapterSteam', '').replace('CSteamUserV', 'User') for o in others]})
                info['shared'] = shared
                hooks = []
                for meth in UCO2_HOOKS.get(ver, []):
                    meth = find_method(e['methods'], meth)
                    if meth not in e['methods']:
                        hooks.append({'method': meth, 'problem': 'not in this version'})
                        continue
                    i = e['methods'].index(meth)
                    r = rvas[i] if i < len(rvas) else None
                    others = sorted(where[r] - {fam}) if r is not None else []
                    hooks.append({'method': meth, 'slot': i, 'forwarder': is_forwarder(heads.get(r), x64),
                                  'shared_with': [o.replace('CAdapterSteam', '').replace('CSteamUserV', 'User')
                                                  for o in others]})
                if hooks:
                    info['uco2_hooks'] = hooks
            e[tag] = info

    out = {'note': 'Generated by tools/steam_catalog/build_catalog.py -- do not edit by hand.',
           'clients': [os.path.basename(p) for p in clients],
           'interfaces': dict(sorted(catalog.items(), key=lambda kv: (kv[1]['class'], kv[1]['number'])))}
    with open(os.path.join(HERE, 'catalog.json'), 'w', encoding='utf-8', newline='\n') as fh:
        json.dump(out, fh, indent=1)

    lines = ['# Steam interface catalog', '',
             'Generated by `tools/steam_catalog/build_catalog.py`. One row per interface version: '
             'method count from the headers, slot count in each steamclient, and how many slots share '
             'their code with a different interface (unsafe to inline-hook).', '',
             '| Version | Methods | Source | ' + ' | '.join(os.path.basename(p) for p in clients) + ' |',
             '|---|---:|---|' + '---|' * len(clients)]
    for ver, e in out['interfaces'].items():
        cells = []
        for p in clients:
            i = e.get(os.path.basename(p).replace('.dll', ''), {})
            if not i.get('found'):
                cells.append('not in client')
            else:
                d = i['slots'] - len(e['methods'])
                mark = '' if d == 0 else (' (+%d in Steam)' % d if d > 0 else ' **header has %d more**' % -d)
                cells.append('%d slots%s, %d shared' % (i['slots'], mark, len(i['shared'])))
        lines.append('| %s | %d | %s | %s |' % (ver, len(e['methods']), e['source'].split(':')[0], ' | '.join(cells)))
    lines += ['', '## Slots UCO2 hooks', '',
              'A hook on code shared with another interface must patch the vtable slot, not the code '
              '(dllmain.cpp does that automatically for forwarders). "inline-unsafe" = shared AND not a '
              'forwarder, so the automatic switch would NOT kick in.', '',
              '| Version | Method | Slot | ' + ' | '.join(os.path.basename(p) for p in clients) + ' |',
              '|---|---|---:|' + '---|' * len(clients)]
    for ver in UCO2_HOOKS:
        e = out['interfaces'].get(ver)
        if not e:
            lines.append('| %s | (version missing from catalog) | | %s |' % (ver, ' | '.join('' for _ in clients)))
            continue
        for meth in UCO2_HOOKS[ver]:
            meth = find_method(e['methods'], meth)
            slot = e['methods'].index(meth) if meth in e['methods'] else '?'
            cells = []
            for p in clients:
                hk = {h['method']: h for h in e.get(os.path.basename(p).replace('.dll', ''), {}).get('uco2_hooks', [])}
                h = hk.get(meth)
                if not h or 'problem' in h:
                    cells.append(h['problem'] if h else 'n/a')
                elif not h['shared_with']:
                    cells.append('ok')
                elif h['forwarder']:
                    cells.append('shared, vtable-patched: ' + ', '.join(h['shared_with'][:4]))
                else:
                    cells.append('**inline-unsafe**: ' + ', '.join(h['shared_with'][:4]))
            lines.append('| %s | %s | %s | %s |' % (ver, meth, slot, ' | '.join(cells)))
    with open(os.path.join(HERE, 'catalog.md'), 'w', encoding='utf-8', newline='\n') as fh:
        fh.write('\n'.join(lines) + '\n')
    n_mis = sum(1 for e in catalog.values() for p in clients
                if e.get(os.path.basename(p).replace('.dll', ''), {}).get('found') and
                not e[os.path.basename(p).replace('.dll', '')]['count_matches'])
    print('%d interface versions; %d slot-count mismatches against the clients' % (len(catalog), n_mis))
    problems = []
    for ver, meths in UCO2_HOOKS.items():
        e = catalog.get(ver)
        if not e:
            problems.append('%s: not in the catalog' % ver)
            continue
        for p in clients:
            info = e.get(os.path.basename(p).replace('.dll', ''), {})
            for h in info.get('uco2_hooks', []):
                if 'problem' in h:
                    problems.append('%s %s (%s): %s' % (ver, h['method'], os.path.basename(p), h['problem']))
                elif h['shared_with'] and not h['forwarder']:
                    problems.append('%s %s slot %d (%s): code shared with %s and NOT a forwarder -- an inline '
                                    'hook would also catch those' % (ver, h['method'], h['slot'], os.path.basename(p),
                                                                     ', '.join(h['shared_with'])))
    for pr in problems:
        print('PROBLEM:', pr)
    print('UCO2-hooked slots: %s' % ('%d problem(s)' % len(problems) if problems else 'all safe'))
    if a.check and problems:
        sys.exit(1)


if __name__ == '__main__':
    main()
