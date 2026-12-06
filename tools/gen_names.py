#!/usr/bin/env python3
"""
Makes src/msgnames_gen.h from the headers of a QNX SDP.

  python3 tools/gen_names.py <QNX_TARGET>/usr/include src/msgnames_gen.h

It reads names and numbers only:
  - message types: the enum that starts at _IO_CONNECT in sys/iomsg.h, and the
    ones that start at _SYS_CONF, _PROC_SPAWN, _MEM_MAP and _PATH_RESOLVE
  - the subtypes of _IO_CONNECT
  - error numbers: the #define E... lines of errno.h

The written file is kept in the repo, so a normal build needs neither Python
nor, on a laptop, the SDP. Run this again for a new SDP: `make names`.
"""
import os, re, sys

inc, out_path = sys.argv[1], sys.argv[2]

def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)

def enums(path):
    """Every enum body in the file, as a list of (name, value-text or None)."""
    text = strip_comments(open(os.path.join(inc, path), errors='replace').read())
    found = []
    for body in re.findall(r'\benum\b[^{;]*\{([^}]*)\}', text):
        members = []
        for part in body.split(','):
            part = part.strip()
            if not part: continue
            m = re.match(r'^(\w+)\s*(?:=\s*(.+))?$', part, flags=re.S)
            if m: members.append((m.group(1), m.group(2).strip() if m.group(2) else None))
        found.append(members)
    return found

known = {}          # every enum name seen so far -> its number

def number(text):
    text = text.strip()
    if text in known: return known[text]
    return int(text, 0)

def walk(members):
    """Gives each member its number, the way a C compiler does."""
    rows, nxt = [], 0
    for name, val in members:
        v = number(val) if val is not None else nxt
        known[name] = v
        rows.append((name, v))
        nxt = v + 1
    return rows

def enum_starting(path, first):
    for members in enums(path):
        rows = None
        try: rows = walk(members)
        except (ValueError, KeyError): continue        # an enum this script has no use for
        if members and members[0][0] == first: return rows
    sys.exit("gen_names: no enum starting with %s in %s" % (first, path))

# The bases first: the type enums are written as "_PROC_SPAWN = _PROCMGR_BASE".
for path in ('sys/sysmsg.h', 'sys/iomsg.h'):
    for members in enums(path):
        try: walk(members)
        except (ValueError, KeyError): pass

types = []
for path, first in (('sys/sysmsg.h', '_SYS_CONF'), ('sys/procmsg.h', '_PROC_SPAWN'), ('sys/memmsg.h', '_MEM_MAP'),
                    ('sys/pathmsg.h', '_PATH_RESOLVE'), ('sys/iomsg.h', '_IO_CONNECT')):
    types += enum_starting(path, first)
subtypes = enum_starting('sys/iomsg.h', '_IO_CONNECT_COMBINE')

def keep(name):          # placeholders and end markers are not message types
    return not (name.startswith('__') or 'UNUSED' in name or name.endswith('_LAST') or name.endswith('_MAX'))

types = [(n, v) for n, v in types if keep(n) and v <= 0x1ff]
subtypes = [(n, v) for n, v in subtypes if keep(n)]

def brief(name):
    """The name the lines view shows: lower case, no leading _IO_ or _."""
    s = name[len('_IO_CONNECT_'):] if name.startswith('_IO_CONNECT_') else name[len('_IO_'):] if name.startswith('_IO_') else name.lstrip('_')
    return s.lower()

errnos, seen = [], set()
for line in open(os.path.join(inc, 'errno.h'), errors='replace'):
    m = re.match(r'#define\s+(E[A-Z0-9]+)\s+(\d+)\b', line)
    if m and int(m.group(2)) not in seen:              # two names for one number: the first one stands
        seen.add(int(m.group(2)))
        errnos.append((m.group(1), int(m.group(2))))

# A few numbers measured in real traces. If the headers ever read differently, stop here.
t, e = dict(types), dict(errnos)
want_t = {'_IO_CONNECT': 0x100, '_IO_READ': 0x101, '_IO_WRITE': 0x102, '_IO_DEVCTL': 0x106, '_IO_MSG': 0x113,
          '_IO_CLOSE': 0x116, '_SYS_CONF': 0x000, '_PROC_SPAWN': 0x010, '_MEM_MAP': 0x040, '_MEM_CTRL': 0x041,
          '_PATH_RESOLVE': 0x070}
want_e = {'EOK': 0, 'ENOENT': 2, 'ESRCH': 3, 'EINTR': 4, 'EBADF': 9, 'ENOSYS': 89, 'ETIMEDOUT': 260}
for name, v in want_t.items():
    if t.get(name) != v: sys.exit("gen_names: %s is %r, expected 0x%x" % (name, t.get(name), v))
for name, v in want_e.items():
    if e.get(name) != v: sys.exit("gen_names: %s is %r, expected %d" % (name, e.get(name), v))
if dict(subtypes).get('_IO_CONNECT_OPEN') != 2: sys.exit("gen_names: _IO_CONNECT_OPEN is not 2")

with open(out_path, 'w', newline='\n') as f:
    f.write("/*\n * Names of QNX message types and error numbers.\n"
            " * Made by tools/gen_names.py from the headers of the QNX SDP. Do not edit: run `make names`.\n */\n")
    f.write("static const struct { unsigned type; const char *name, *brief; } MSG_TYPES[] = {\n")
    for name, v in sorted(types, key=lambda x: x[1]):
        f.write('    { 0x%03x, "%s", "%s" },\n' % (v, name, brief(name)))
    f.write("};\n\nstatic const struct { unsigned sub; const char *name, *brief; } CONNECT_SUBTYPES[] = {\n")
    for name, v in sorted(subtypes, key=lambda x: x[1]):
        f.write('    { %d, "%s", "%s" },\n' % (v, name, brief(name)))
    f.write("};\n\nstatic const struct { int num; const char *name; } ERRNO_NAMES[] = {\n")
    for name, v in sorted(errnos, key=lambda x: x[1]):
        f.write('    { %d, "%s" },\n' % (v, name))
    f.write("};\n")
print("gen_names: %d message types, %d connect subtypes, %d error names -> %s" % (len(types), len(subtypes), len(errnos), out_path))
print("  longest short name: %s" % max((brief(n) for n, _ in types + subtypes), key=len))
