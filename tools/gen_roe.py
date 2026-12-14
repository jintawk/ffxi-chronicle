"""Generate Chronicle's Records of Eminence catalogue from the game client's own data.

The client ships the whole Records of Eminence system in two item-record ranges of its DAT
files, so nothing here is scraped or hand-written:

    0xD979   the menu tree       root -> 12 categories -> 112 sub-categories -> objectives,
                                 each child carrying up to four visibility requirements
    0xD978   objective records   id, date added, repeat flag, goal count, four reward values,
                                 name and description

This script takes those two ranges, already extracted to JSON by a DAT reader, and writes the
addon's `roe/` folder:

    roe/index.lua     the tree, every objective's name / goal / repeat flag, the visibility
                      gates at all three levels, the names of the records that gates name, and
                      a derived content hint per sub-category
    roe/cNN.lua       one file per category: description, rewards and cross-link per objective

The split keeps the heavy text out of the heap: the index is always loaded, a category file only
while one of its sub-categories is open.

Usage:

    python tools/gen_roe.py --tree roe_tree.json --records records.json [--out .]

`--tree` is the 0xD979 extraction, `--records` the 0xD978 one; both are produced by a DAT
reader run against an installed client, and neither ships with Chronicle.

Re-run after a game update. The November 2026 update added a whole category (Trust Ascension,
five objectives) with full names and descriptions, so the only step needed to pick up new
objectives, new sub-categories and new categories is to re-extract the two inputs and run this
again. Nothing else in the addon is touched.
"""
import argparse
import collections
import json
import os
import re
import struct
import sys

REQ = {1: 'quest_completed', 2: 'jobs_unlocked_mask', 3: 'job_level_at_least', 4: 'zone_visited',
       5: 'skill_at_least', 6: 'pkt110_byte_equals', 7: 'unity_is', 8: 'any_job_level_at_most'}

ROE_BASE = 0xE000       # objective records sit at 0xE000 + id
CAT_LO, CAT_HI = 0xF200, 0xF5FF

# An objective on a daily, weekly or monthly timer is completed and then reset. The client marks
# every one of them in its name, "(D)", "(W)", "(M)" or "(Daily)", and nothing else: the record's
# repeat flag is clear on all of them, so the name is the only test there is. They are listed in
# the index as `timed`, so the addon can hide them for a pure-progress view.
TIMED = re.compile(r'\((D|W|M|Daily|Weekly|Monthly)\)\s*$')


# Objectives that reset on a timer but carry no tag in their name. The two non-daily Ambuscade
# primers rotate with the month (BG-wiki, Ambuscade Primer Volume One: "These RoE objectives
# change from month to month"; the client's own text has named Velkk, plantoids, Mamool Ja and
# birds in turn), and a completion of either does not stay set from one month to the next.
TIMED_IDS = {3998, 3999}


def timed(name, oid=None):
    return oid in TIMED_IDS or bool(TIMED.search(name or ''))


# The Monthly Objectives rotate through three groups by calendar month (BG-wiki, Records of
# Eminence, "Monthly Objective Rotation"), with High-Tier Mission Battlefields in every month:
#
#     A  January, April, July, October      B  February, May, August, November
#     C  March, June, September, December
#
# The client carries only the current month's group (the other records are blank), so the text of
# all three is kept here; a record the installed client does carry is taken from the client. The
# addon reads the Monthly Objectives node of the player's own installed client to learn which
# records are offered now (core/roe_dat.lua), the calendar only as a fallback, so the catalogue
# need not be rebuilt every month: the node id is written into the index for it. The battlefield High-Tier Mission Battlefields asks for changes from month to month, so
# that record always gets a description that names none.
MONTHLY = {'A': (3781, 3784, 3787), 'B': (3779, 3782, 3785), 'C': (3780, 3783, 3786)}
MONTHLY_EVERY = (3788,)
MONTHLY_TEXT = {
    # id: name, description, goal, sparks, exp, capacity, accolades
    3781: ('Mog Garden Items (M)', '(Monthly) Acquire items that have washed ashore in your Mog Garden the '
           'requisite number of times.\nSpecial reward: 10 deeds of heroism, Trust Primer.', 3, 50, 500, 500, 0),
    3784: ('Coalition Assignments (M)', '(Monthly) Complete coalition assignments the requisite number of '
           'times.\nSpecial reward: 10 deeds of heroism, Trust Primer.', 1, 100, 1000, 1000, 0),
    3787: ('Delve (M)', '(Monthly) Acquire the requisite amount of mweya plasm from sources other than '
           'A.M.A.N. vouchers.\nSpecial reward: 10 deeds of heroism, Trust Primer.', 2000, 200, 2000, 2000, 0),
    3779: ('Gobbie Mystery Box (M)', '(Monthly) Spin the special dial of the Gobbie Mystery Box the '
           'requisite number of times.\nSpecial reward: 10 deeds of heroism, Trust Primer', 3, 50, 500, 500, 0),
    3782: ('Chocobo Races (M)', '(Monthly) Spectate chocobo races from the stands of the Chocobo Circuit '
           'the requisite number of times.\nSpecial reward: 10 deeds of heroism, Trust Primer', 1, 100, 1000, 1000, 0),
    3785: ('Walk of Echoes (M)', '(Monthly) Open treasure coffers in the Walk of Echoes the requisite '
           'number of times.\nSpecial reward: 10 deeds of heroism, Trust Primer.', 1, 200, 2000, 2000, 0),
    3780: ('Grow and Harvest (M)', '(Monthly) Harvest items you have grown in your Mog House the requisite '
           'number of times.\nSpecial reward: 10 deeds of heroism, Trust Primer', 1, 50, 500, 500, 0),
    3783: ('Experience Chains (M)', '(Monthly) Defeat monsters and achieve an experience chain of 5 the '
           'requisite number of times.\nSpecial reward: 10 deeds of heroism, Trust Primer', 1, 100, 1000, 1000, 0),
    3786: ('Wanted (M)', '(Monthly) Defeat monsters in Wanted battles the requisite number of times.'
           '\nSpecial reward: 10 deeds of heroism, Trust Primer.', 1, 200, 2000, 2000, 0),
}
MONTHLY_HTMB_DESC = ('(Monthly) Emerge victorious from this month\'s High-Tier Mission Battlefield, on any '
                     'difficulty level, the requisite number of times. The battlefield changes every month.'
                     '\nSpecial Reward: 10 deeds of heroism, Trust Primer.')


def monthly_merge(cats, recs):
    """Every group's records into the Monthly Objectives sub-category, with their text."""
    group_ids = set(i for g in MONTHLY.values() for i in g)
    for oid, (name, desc, goal, sp, ex, cp, ac) in MONTHLY_TEXT.items():
        if oid not in recs:
            recs[oid] = {'name': name, 'desc': desc, 'added': 0, 'rep': False, 'goal': goal,
                         'sparks': sp, 'exp': ex, 'cp': cp, 'acc': ac}
    for oid in MONTHLY_EVERY:
        if oid in recs:
            recs[oid]['desc'] = MONTHLY_HTMB_DESC
    for c in cats:
        for sub in c['subs']:
            if any(oid in group_ids for oid, _ in sub['objs']):
                gates = sub['objs'][0][1]
                ids = [i for k in sorted(MONTHLY) for i in MONTHLY[k]] + list(MONTHLY_EVERY)
                sub['objs'] = [(i, gates) for i in ids]
                return sub
    return None


# ---------------------------------------------------------------------------
# text
# ---------------------------------------------------------------------------

# The DAT text is Shift-JIS. Everything in the Records of Eminence strings is ASCII bar a
# handful of full-width punctuation marks, which are folded to their ASCII equivalent so the
# addon never has to care about a second encoding.
SJIS_FOLD = {
    '\x81\x40': ' ', '\x81\x41': ',', '\x81\x42': '.', '\x81\x43': ',', '\x81\x44': '.',
    '\x81\x45': '-', '\x81\x46': ':', '\x81\x47': ';', '\x81\x48': '?', '\x81\x49': '!',
    '\x81\x5b': '-', '\x81\x60': '~', '\x81\x6d': '[', '\x81\x6e': ']',
    '\x81\x75': '"', '\x81\x76': '"', '\x81\x9a': '*', '\x81\x99': '*',
}


def fold(s):
    """ASCII-only text: fold the few Shift-JIS punctuation pairs, drop anything else above 7 bit."""
    if all(ord(ch) < 128 for ch in s):
        return s
    for k, v in SJIS_FOLD.items():
        s = s.replace(k, v)
    return ''.join(ch if ord(ch) < 128 else '?' for ch in s)


# ---------------------------------------------------------------------------
# inputs
# ---------------------------------------------------------------------------

def load_tree(path):
    """-> categories, and the gates of every tree entry by its id.

    Every leaf of this tree sits at depth 3, so the shape is fixed: root -> category ->
    sub-category -> objective. Gates sit at all three levels and have to be ANDed along the
    whole path, so they are kept per node id rather than flattened onto the objective.
    """
    tree = json.load(open(path, encoding='utf-8'))
    root = tree.get('%04X' % CAT_LO)
    if not root:
        sys.exit('no root node %04X in %s' % (CAT_LO, path))

    def gates_of(entry):
        out = []
        for q in entry.get('reqs', []):
            t = q['type']
            if t == 0:
                continue
            out.append((t, q['value']))
        return out

    cats = []
    for c in root['entries']:
        cid = c['id']
        node = tree.get('%04X' % cid)
        if not node:
            continue
        subs = []
        for s in node['entries']:
            sid = s['id']
            leaf = tree.get('%04X' % sid)
            if not leaf:
                continue
            objs = []
            for o in leaf['entries']:
                if o['id'] & 0xF000 != ROE_BASE:
                    continue
                objs.append((o['id'] - ROE_BASE, gates_of(o)))
            subs.append({'id': sid, 'gates': gates_of(s), 'objs': objs})
        cats.append({'id': cid, 'gates': gates_of(c), 'subs': subs})
    return cats


def load_names(path):
    """Category and sub-category names: the tree ids are item records too."""
    recs = json.load(open(path, encoding='utf-8'))['records']
    out = {}
    for r in recs:
        if CAT_LO <= r['id'] <= CAT_HI:
            text = [x for x in r['text'] if isinstance(x, str)]
            if text and text[0] not in ('.', ''):
                out[r['id']] = fold(text[0])
    return out


def load_records(path):
    """id -> name, description, repeat flag, goal count, the four reward values."""
    recs = json.load(open(path, encoding='utf-8'))['records']
    out = {}
    for r in recs:
        if r['label'] != 'roe':
            continue
        text = [x for x in r['text'] if isinstance(x, str)]
        if not text or text[0] in ('.', ''):
            continue
        f = struct.unpack_from('<8I', bytes.fromhex(r['hdr']), 0)
        desc = r['text'][4] if len(r['text']) > 4 and isinstance(r['text'][4], str) else ''
        out[r['id'] - ROE_BASE] = {
            'name': fold(text[0]), 'desc': fold(desc), 'added': f[1],
            'rep': bool(f[2]), 'goal': f[3],
            'sparks': f[4], 'exp': f[5], 'cp': f[6], 'acc': f[7]}
    return out


# ---------------------------------------------------------------------------
# cross-links: the objective wraps a quest or mission Chronicle already documents
# ---------------------------------------------------------------------------

def norm(n):
    n = n.lower().strip().replace('’', "'")
    n = re.sub(r'\s*\((quest|mission)\)\s*$', '', n)
    return re.sub(r'[^a-z0-9]+', '', n)


def chronicle_entries(root):
    """Chronicle's own entries: normalised name -> (cat, area, id, name).

    meta/index.lua gives name -> areas; the per-area metadata gives each entry its id, which is
    what pages/index.lua and the navigation are keyed by. An entry whose name joins two quests
    with a slash ("Elder Memories/The Old Lady") is registered under each half as well.
    """
    idx = open(os.path.join(root, 'meta', 'index.lua'), encoding='utf-8', errors='replace').read()
    mi, qi = idx.find('mission={'), idx.find('quest={')
    halves = {'mission': idx[mi:qi], 'quest': idx[qi:]}
    want = collections.defaultdict(set)         # cat -> areas we must read
    name_areas = {}                             # (cat, lowered name) -> [areas]
    # the index writes a key either quoted or bare, whichever Lua accepts
    KEY = re.compile(r'\["([^"]+)"\]=\{([^}]*)\}|(?:^|[,{])([a-z0-9_]+)=\{([^}]*)\}')
    for cat, s in halves.items():
        for qn, qa, bn, ba in KEY.findall(s):
            name, areas = (qn, qa) if qn else (bn, ba)
            if name in ('mission', 'quest'):
                continue
            al = re.findall(r'"([^"]+)"', areas)
            if not al:
                continue
            name_areas[(cat, name)] = al
            want[cat].update(al)

    ids = {}            # (cat, area, lowered name) -> (id, display name)
    for cat, areas in want.items():
        sub = 'missions' if cat == 'mission' else 'quests'
        for area in sorted(areas):
            p = os.path.join(root, 'meta', sub, area + '.lua')
            if not os.path.exists(p):
                continue
            body = open(p, encoding='utf-8', errors='replace').read()
            for m in re.finditer(r'\["((?:[^"\\]|\\.)*)"\]=\{', body):
                start = m.end()
                depth, i = 1, start
                while i < len(body) and depth:
                    if body[i] == '{':
                        depth += 1
                    elif body[i] == '}':
                        depth -= 1
                    i += 1
                rid = re.search(r'(?:^|[,{])id=(-?\d+)', body[start:i])
                if rid:
                    ids[(cat, area, m.group(1).lower())] = (int(rid.group(1)), m.group(1))

    out = {}
    for (cat, name), areas in name_areas.items():
        for area in areas:
            hit = ids.get((cat, area, name.lower()))
            if hit is None:
                continue
            rec = (cat, area, hit[0], hit[1])
            out.setdefault(norm(name), rec)
            # a combined entry covers both quests it names
            if '/' in name:
                for half in name.split('/'):
                    out.setdefault(norm(half), rec)
            break
    return out


QUOTE = re.compile(r'[“"]([^”"]{3,70})[”"]')


# Records the game also keeps as quests of their own, under another name, which no description quotes: Nantoto's first three RoE
# quests are the Jeuno quests BG-wiki and Chronicle call Teleports by Twilight, Shifty Shades of Prey and To Kill Mocking Birds
# (Chronicle's quest jeuno 176 to 178, each with its walkthrough page). The record links to that entry, as a quoted name would.
SAME_AS = {386: 'Teleports by Twilight', 387: 'Shifty Shades of Prey', 527: 'To Kill Mocking Birds'}


def resolve(desc, entries, oid=None):
    """The Chronicle entry a description names in quotes, or None.

    Punctuation inside the quotes is already normalised away. A name that differs from
    Chronicle's only by a trailing plural s ("Smash the Orcish Scout" against Chronicle's
    "Smash the Orcish Scouts") is matched as a last resort.
    """
    if oid in SAME_AS and norm(SAME_AS[oid]) in entries:
        return entries[norm(SAME_AS[oid])]
    for q in QUOTE.findall(desc):
        k = norm(q)
        if not k:
            continue
        for cand in (k, k + 's', k[:-1] if k.endswith('s') else None):
            if cand and cand in entries:
                return entries[cand]
    return None


# ---------------------------------------------------------------------------
# the derived content hint for a sub-category
# ---------------------------------------------------------------------------

TAG = re.compile(r'\s*\((?:D|W|M|VB|VBD|UC)\)\s*$')     # daily / weekly / monthly / event tags
LEAD = re.compile(r'^(?:Level\s+\d+|Lv\.?\s*\d+)\s+', re.I)
NUMBERING = re.compile(r'^(?:Lv\.?\s*)?[0-9IVXLC]+(?:\s*-\s*[0-9IVXLC]+)?$|^[A-F]$', re.I)


def variants(names):
    """The distinct part of each name once the shared pattern is gone."""
    n = [TAG.sub('', x).strip() for x in names]
    colon = [x for x in n if ': ' in x]
    if len(colon) >= max(2, int(.6 * len(n))):
        return [x.split(': ', 1)[1].strip() for x in colon], 'after-colon'
    if sum(1 for x in n if LEAD.match(x)) >= max(2, int(.6 * len(n))):
        return [LEAD.sub('', x).strip() for x in n if LEAD.match(x)], 'ladder'
    words = [x.split() for x in n]
    if len(words) > 1:
        k = 0
        while all(len(w) > k + 1 for w in words) and len({w[k] for w in words}) == 1:
            k += 1
        if k:
            return [' '.join(w[k:]) for w in words], 'common-prefix'
    return n, 'plain'


def hint(names, limit=4):
    """A line saying what is inside a sub-category, derived from its objectives' names.

    The client's own sub-category names are often opaque ("Job Levels 1", "Quests 1"), which
    is what makes the middle navigation level hard to use; this is what fixes it.
    """
    v, how = variants(names)
    seen, out = set(), []
    for x in v:
        if x and x not in seen:
            seen.add(x)
            out.append(x)
    if not out:
        return '', how
    # a pure numbering sequence says nothing as a list; its span says the range
    if len(out) > 2 and all(NUMBERING.match(x) for x in out):
        return '%s -> %s' % (out[0], out[-1]), how + '/span'
    shown = out[:limit]
    more = len(out) - len(shown)
    return ', '.join(shown) + ((' +%d more' % more) if more > 0 else ''), how


# ---------------------------------------------------------------------------
# Lua output
# ---------------------------------------------------------------------------

def q(s):
    """A Lua string literal. Descriptions carry real newlines, which have to survive."""
    out = []
    for ch in s:
        if ch == '\\':
            out.append('\\\\')
        elif ch == '"':
            out.append('\\"')
        elif ch == '\n':
            out.append('\\n')
        elif ch == '\r':
            out.append('')
        elif ord(ch) < 32:
            out.append('\\%d' % ord(ch))
        else:
            out.append(ch)
    return '"' + ''.join(out) + '"'


def gl(gates):
    """Gates as Lua: a flat array of type * 0x10000 + value.

    One packed number a gate rather than a pair of them in a table of its own: a nested table
    for each of the 1,900-odd gates costs more heap than the whole rest of the index, and the
    client's own values are small (type 1-8, value below 4096).
    """
    return '{' + ','.join(str(t * 0x10000 + v) for t, v in gates) + '}'


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--tree', required=True, help='the 0xD979 category-tree extraction (JSON)')
    ap.add_argument('--records', required=True, help='the item-record extraction holding 0xD978 (JSON)')
    ap.add_argument('--zones', default=None,
                    help="optional: Windower's res/zones.lua, to name the zones a visibility gate asks for")
    ap.add_argument('--out', default=None, help="the addon's root (default: this script's parent)")
    a = ap.parse_args()

    root = a.out or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    outdir = os.path.join(root, 'roe')
    os.makedirs(outdir, exist_ok=True)

    cats = load_tree(a.tree)
    names = load_names(a.records)
    recs = load_records(a.records)
    monthly_sub = monthly_merge(cats, recs)
    entries = chronicle_entries(root)

    # every record a gate names, at any level: a locked objective can then say what unlocks it;
    # and every zone a gate asks for, so the one requirement Chronicle cannot evaluate can at
    # least be named
    gate_recs, gate_zones = set(), set()
    for c in cats:
        lists = [c['gates']] + [s['gates'] for s in c['subs']]
        for s in c['subs']:
            lists.extend(og for _, og in s['objs'])
        for lst in lists:
            for g in lst:
                if g[0] == 1:
                    gate_recs.add(g[1])
                elif g[0] == 4:
                    gate_zones.add(g[1])

    zones = {}
    if a.zones:
        body = open(a.zones, encoding='utf-8', errors='replace').read()
        for zid, en in re.findall(r'\[(\d+)\]\s*=\s*\{[^}]*?\ben="((?:[^"\\]|\\.)*)"', body):
            zones[int(zid)] = en

    missing, linked, total = [], 0, 0
    cat_lines, index_cats = [], []
    for n, c in enumerate(cats, 1):
        fname = 'roe/c%02d.lua' % n
        body = []
        subs = []
        for s in c['subs']:
            objs = []
            sub_names = []
            for oid, og in s['objs']:
                r = recs.get(oid)
                if not r:
                    missing.append(oid)
                    continue
                total += 1
                objs.append((oid, og, r))
                sub_names.append(r['name'])
            h, _ = hint(sub_names)
            # the hint with the timed objectives hidden, where that differs (and leaves any)
            kept = [r['name'] for oid, og, r in objs if not timed(r['name'], oid)]
            ht = hint(kept)[0] if kept and len(kept) < len(sub_names) else None
            subs.append({'name': names.get(s['id'], ''), 'hint': h, 'hint_untimed': ht,
                         'gates': s['gates'], 'objs': objs})

        for s in subs:
            for oid, _, r in s['objs']:
                w = resolve(r['desc'], entries, oid)
                wrap = ''
                if w:
                    linked += 1
                    wrap = ',w="%s|%s|%d",wn=%s' % (w[0], w[1], w[2], q(w[3]))
                body.append('[%d]={d=%s,s=%d,x=%d,c=%d,a=%d%s},'
                            % (oid, q(r['desc']), r['sparks'], r['exp'], r['cp'], r['acc'], wrap))

        with open(os.path.join(root, fname), 'w', encoding='utf-8', newline='\n') as f:
            f.write('-- Generated by tools/gen_roe.py from the game client. Do not edit.\n')
            f.write('-- %s: the text, rewards and cross-links of its objectives.\n' % names.get(c['id'], ''))
            f.write('return {\n')
            for line in body:
                f.write(line + '\n')
            f.write('}\n')
        index_cats.append((c, names.get(c['id'], ''), fname, subs))

    # ---- index ----
    with open(os.path.join(outdir, 'index.lua'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('-- Generated by tools/gen_roe.py from the game client. Do not edit.\n')
        f.write('-- The Records of Eminence menu tree, exactly as the client draws it, with every\n')
        f.write('-- objective\'s name, goal count and repeat flag, the visibility gates at all three\n')
        f.write('-- levels, and the name of every record a gate names.\n')
        f.write('return {\n')
        f.write('version = 1,\n')
        f.write('counts = {categories = %d, subcategories = %d, objectives = %d},\n'
                % (len(index_cats), sum(len(x[3]) for x in index_cats), total))
        f.write('cats = {\n')
        for c, cname, fname, subs in index_cats:
            f.write('{n=%s,f=%s,g=%s,subs={\n' % (q(cname), q(fname), gl(c['gates'])))
            for s in subs:
                ids = ','.join(str(o[0]) for o in s['objs'])
                ht = ',ht=%s' % q(s['hint_untimed']) if s['hint_untimed'] else ''
                f.write('{n=%s,h=%s%s,g=%s,o={%s}},\n' % (q(s['name']), q(s['hint']), ht, gl(s['gates']), ids))
            f.write('}},\n')
        f.write('},\n')

        # Parallel tables, not a table per objective: a table of its own for each of the 1,508
        # costs several hundred KB of heap in a 32-bit client, and only two of the three fields
        # are set for most of them anyway.
        f.write('-- objective -> name\n')
        f.write('name = {\n')
        for c, cname, fname, subs in index_cats:
            for s in subs:
                for oid, og, r in s['objs']:
                    f.write('[%d]=%s,\n' % (oid, q(r['name'])))
        f.write('},\n')

        f.write('-- objective -> goal count, when it needs more than one\n')
        f.write('goal = {\n')
        for c, cname, fname, subs in index_cats:
            for s in subs:
                for oid, og, r in s['objs']:
                    if (r['goal'] or 0) > 1:
                        f.write('[%d]=%d,\n' % (oid, r['goal']))
        f.write('},\n')

        f.write('-- the repeatable objectives\n')
        f.write('rep = {\n')
        for c, cname, fname, subs in index_cats:
            for s in subs:
                for oid, og, r in s['objs']:
                    if r['rep']:
                        f.write('[%d]=true,\n' % oid)
        f.write('},\n')

        f.write('-- objective -> its own visibility gates (its category\'s and sub-category\'s are above)\n')
        f.write('gates = {\n')
        for c, cname, fname, subs in index_cats:
            for s in subs:
                for oid, og, r in s['objs']:
                    if og:
                        f.write('[%d]=%s,\n' % (oid, gl(og)))
        f.write('},\n')

        f.write('-- the records gates name, so a locked objective can say what unlocks it\n')
        f.write('gate_names = {\n')
        for rid in sorted(gate_recs):
            r = recs.get(rid)
            f.write('[%d]=%s,\n' % (rid, q(r['name'] if r else '?')))
        f.write('},\n')

        # Records that are named but sit in no menu category: retired objectives, hidden
        # trackers, and the rotation pools the daily / weekly / monthly and limited-time slots
        # draw from. They are not part of the tree and never listed, but one can turn up in an
        # active slot, and a name there beats "Record 4018".
        in_menu = set()
        for c, cname, fname, subs in index_cats:
            for s in subs:
                for oid, og, r in s['objs']:
                    in_menu.add(oid)
        extra = sorted(oid for oid in recs if oid not in in_menu)
        tl = sorted(oid for oid in recs if timed(recs[oid]['name'], oid))
        f.write('-- objectives on a daily, weekly or monthly timer (hidden when Settings says so)\n')
        f.write('timed = {%s},\n' % ','.join('[%d]=true' % o for o in tl))
        if monthly_sub:
            f.write('-- the Monthly Objectives: the group each record belongs to (* = every month), and the\n')
            f.write('-- sub-category hint for each group; core/roe.lua keeps the current month\'s group\n')
            grp = {i: k for k, ids in MONTHLY.items() for i in ids}
            grp.update({i: '*' for i in MONTHLY_EVERY})
            f.write('monthly = {node = 0x%X, group = {%s},\n' % (monthly_sub['id'], ','.join('[%d]="%s"' % (i, grp[i]) for i in sorted(grp))))
            hints = []
            for k in sorted(MONTHLY):
                h, _ = hint([recs[i]['name'] for i in MONTHLY[k] + MONTHLY_EVERY])
                hints.append('%s=%s' % (k, q(h)))
            f.write('  hint = {%s}},\n' % ','.join(hints))
        f.write('-- named records that sit in no menu category: a slot can still hold one\n')
        f.write('extra = {\n')
        for oid in extra:
            f.write('[%d]={%s,%d},\n' % (oid, q(recs[oid]['name']), recs[oid]['goal'] or 1))
        f.write('},\n')

        f.write('-- the zones a gate asks for; no packet says which zones have been visited, so\n')
        f.write('-- these are named rather than evaluated\n')
        f.write('zone_names = {\n')
        for zid in sorted(gate_zones):
            if zones.get(zid):
                f.write('[%d]=%s,\n' % (zid, q(zones[zid])))
        f.write('},\n')
        f.write('}\n')

    print('categories %d, sub-categories %d, objectives %d'
          % (len(index_cats), sum(len(x[3]) for x in index_cats), total))
    print('objectives with no record: %d %s' % (len(missing), missing[:10]))
    print('cross-links to a Chronicle entry: %d' % linked)
    print('records named by a gate: %d' % len(gate_recs))
    print('named records outside the menu: %d' % (len(recs) - total))
    gated = collections.Counter()
    for c, cname, fname, subs in index_cats:
        for s in subs:
            for oid, og, r in s['objs']:
                gated[tuple(sorted({REQ.get(g[0], '?') for g in og})) or ('none',)] += 1
    print('objective gates:', {'+'.join(k): v for k, v in gated.most_common()})
    print('-> %s' % outdir)


if __name__ == '__main__':
    main()
