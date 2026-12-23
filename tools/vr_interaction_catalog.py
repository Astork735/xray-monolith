"""Weapon sections and their real HUD models, for the VR interactions database.

Resolves every weapon section of a game setup the way the engine loads it:
the configs archive, then loose files by priority (an MO2 profile's enabled
mods, or a game folder's gamedata), system.ltx's include tree, and DLTX
(configs\\mod_system_*.ltx: ![section], @[section], -[section], !key, >key,
<key). Each wpn_* section with a class and a hud whose section has an
item_visual is listed with that model and its display name.

  vr_interaction_catalog.py csv   --setup gamma|anomaly --out weapons.csv
  vr_interaction_catalog.py write --out mods\\VR_Settings_MCM\\gamedata\\configs\\vr\\vr_weapon_interactions.ltx

`write` resolves both setups and writes one entry per section whose model is
in REVIEWED below, listing that section's models in both games. Game files
are only read. Needs the archive decoder (tools\\vr_audit_pm.py builds it).
"""
import argparse
import csv
import fnmatch
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import vr_audit_pm  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
ANOMALY = Path(r'F:\Games\stalker2')
MO2 = Path(r'F:\Games\stalkergamma')
PROFILE = 'G.A.M.M.A'


def decoder():
    path = REPO / '_build' / 'vr-asset-decoder' / 'decoder.dll'
    if not path.exists():
        return vr_audit_pm.build_decoder(None)
    return vr_audit_pm.load_decoder(path)


class Files:
    """A virtual gamedata: lower-case relative path -> a reader, the last
    layer added winning."""

    def __init__(self):
        self.files = {}

    def add_archive(self, path, dll):
        archive = vr_audit_pm.Archive(path, dll)
        for name in archive.entries:
            if not name.endswith('\\'):
                self.files[name.lower()] = (lambda n=name: archive.read(n))

    def add_folder(self, gamedata):
        if not gamedata.is_dir():
            return
        for path in gamedata.rglob('*'):
            if path.is_file():
                rel = path.relative_to(gamedata).as_posix().replace('/', '\\').lower()
                self.files[rel] = (lambda p=path: p.read_bytes())

    def read(self, rel):
        reader = self.files.get(rel.lower())
        return reader().decode('cp1251', 'replace') if reader else None

    def glob(self, pattern):
        pattern = pattern.lower()
        return sorted(name for name in self.files if fnmatch.fnmatchcase(name, pattern))


def setup_files(name, dll):
    files = Files()
    files.add_archive(ANOMALY / 'db' / 'configs' / 'configs.db0', dll)
    files.add_archive(ANOMALY / 'db' / 'mods' / '00_modded_exes_gamedata.db0', dll)
    files.add_folder(ANOMALY / 'gamedata')
    if name == 'gamma':
        modlist = (MO2 / 'profiles' / PROFILE / 'modlist.txt').read_text(encoding='utf-8', errors='replace')
        enabled = [line[1:].strip() for line in modlist.splitlines() if line.startswith('+')]
        for mod in reversed(enabled):  # the top line wins: added last
            files.add_folder(MO2 / 'mods' / mod / 'gamedata')
    return files


BLANK = ''.join(map(chr, range(0x21)))


def trim(text):
    """The engine's _Trim (src/xrCore/xr_trims.cpp): every character up to
    the space, control characters included, which strip() keeps. GAMMA has
    parents written with a stray one in front."""
    return text.strip(BLANK)


class Section:
    def __init__(self, name, parents):
        self.name, self.parents, self.items = name, parents, {}


class Ltx:
    """The engine's view of system.ltx: sections with their own keys and
    parents (inheritance resolved on lookup, after every override)."""

    HEADER = re.compile(r'^([!@-]?)\[([^\]]+)\]\s*(?::\s*(.*))?$')

    def __init__(self, files):
        self.files, self.sections, self.loading = files, {}, set()

    def load(self, rel):
        text = self.files.read(rel)
        if text is None or rel in self.loading:
            return
        self.loading.add(rel)
        folder = rel.rsplit('\\', 1)[0] + '\\' if '\\' in rel else ''
        current = None
        for raw in text.splitlines():
            line = raw.split(';', 1)[0].split('//', 1)[0].strip(BLANK)
            if not line:
                continue
            if line.lower().startswith('#include'):
                m = re.search(r'"([^"]+)"', line)
                if m:
                    target = (folder + m.group(1)).replace('/', '\\')
                    for name in self.files.glob(target) if any(ch in target for ch in '*?') else [target.lower()]:
                        self.load(name)
                continue
            m = self.HEADER.match(line)
            if m:
                mode, name, parents = m.group(1), trim(m.group(2)).lower(), m.group(3)
                plist = [trim(p).lower() for p in parents.split(',') if trim(p)] if parents else None
                if mode == '-':
                    self.sections.pop(name, None)
                    current = None
                    continue
                existing = self.sections.get(name)
                if mode in ('!', '@') and existing:
                    current = existing
                    # DLTX: parents named on an override are added to the
                    # section's own (3DSS's ![wpn_9a91_1p29]:1p29_s).
                    for parent in plist or []:
                        if parent not in current.parents:
                            current.parents.append(parent)
                elif mode == '!':
                    current = None  # overriding a section that does not exist: ignored
                else:
                    current = Section(name, plist or [])
                    self.sections[name] = current
                continue
            if current is None:
                continue
            if '=' not in line:
                # A key with no value; !key deletes one.
                if line.startswith('!'):
                    current.items.pop(trim(line[1:]).lower(), None)
                else:
                    current.items[line.lower()] = ''
                continue
            key, _, value = line.partition('=')
            key, value = trim(key), trim(value)
            if key.startswith('!'):
                current.items.pop(trim(key[1:]).lower(), None)
            elif key.startswith('>'):
                k = trim(key[1:]).lower()
                old = current.items.get(k, '')
                current.items[k] = (old + ',' if old else '') + value
            elif key.startswith('<'):
                k = trim(key[1:]).lower()
                drop = {v.strip() for v in value.split(',')}
                current.items[k] = ','.join(v for v in current.items.get(k, '').split(',') if v.strip() not in drop)
            else:
                current.items[key.lower()] = value
        self.loading.discard(rel)

    def load_system(self):
        self.load('configs\\system.ltx')
        for mod in self.files.glob('configs\\mod_system_*.ltx'):
            self.load(mod)

    def get(self, name, key, depth=0):
        section = self.sections.get(name.lower())
        if not section or depth > 32:
            return None
        if key in section.items:
            return section.items[key]
        for parent in reversed(section.parents):
            value = self.get(parent, key, depth + 1)
            if value is not None:
                return value
        return None


def strings(files):
    """Display names: configs\\text\\eng\\*.xml, the last file loaded winning."""
    found = {}
    pattern = re.compile(r'<string\s+id\s*=\s*"([^"]+)"\s*>\s*<text>(.*?)</text>', re.S)
    for name in files.glob('configs\\text\\eng\\*.xml'):
        text = files.read(name) or ''
        for sid, value in pattern.findall(text):
            found[sid] = ' '.join(value.split())
    return found


def normalize_model(path):
    path = (path or '').replace('/', '\\').strip().strip('\\').lower()
    return path[:-4] if path.endswith('.ogf') else path


def weapons(setup, dll):
    files = setup_files(setup, dll)
    ltx = Ltx(files)
    ltx.load_system()
    text = strings(files)
    rows = []
    for name in sorted(ltx.sections):
        if not name.startswith('wpn_') or '_hud' in name:
            continue
        if ltx.get(name, 'class') is None:
            continue
        hud = ltx.get(name, 'hud')
        if not hud or hud.lower() not in ltx.sections:
            continue
        visual = ltx.get(hud, 'item_visual')
        if not visual:
            continue
        inv = ltx.get(name, 'inv_name') or ''
        rows.append(dict(section=name, model=normalize_model(visual), hud=hud.lower(),
                         cls=ltx.get(name, 'class') or '', inv_name=inv, display=text.get(inv, inv),
                         parent=ltx.get(name, 'parent_section') or ''))
    return rows


# ---------------------------------------------------------------------------
# Reviewed HUD models: the real weapon each one is, and the interaction its
# real controls have. A model is listed only when its display names show
# which weapon it is; nothing follows from a section's name or class.
#
# support_mag_release: the magazine release is a paddle or lever behind or
#   beside the magazine that the support hand reaches (AK pattern and its
#   derivatives, SVD, vz. 61, FAL, M14, SIG 550, Galil, G36, UMP), or the
#   play test decided it is worked like one (FN F2000, L85).
# weapon_mag_release: a button by the trigger, worked by the weapon hand (an
#   AR-15's), the magazine dropping free or drawn out by the support hand.
# slide_lock: a pistol with a manually operable slide stop on the frame, or an
#   SKS, whose bolt the player may lock back to top up its magazine (user's
#   decision 2026-12-22).
# bolt_catch_slap: an AR-15 or AR-10 lower's bolt catch on the left side.
# A model may have a magazine release and one of the others, joined by "+"
# (support_mag_release+bolt_catch_slap: a UMP45).
# The reviewed list is data: tools\vr_interaction_models.csv.
REVIEW_FILE = Path(__file__).resolve().parent / 'vr_interaction_models.csv'


def load_reviewed():
    """tools\\vr_interaction_models.csv: model, profile, weapon, note."""
    reviewed = {}
    if REVIEW_FILE.exists():
        with REVIEW_FILE.open(encoding='utf-8', newline='') as f:
            for row in csv.DictReader(line for line in f if not line.startswith('#')):
                reviewed[normalize_model(row['model'])] = (row['profile'].strip(), row['weapon'].strip(),
                                                           row.get('note', '').strip())
    return reviewed


HEADER_TEXT = """; VR weapon interactions: what a weapon's real controls let VR do with them.
; Generated by tools\\vr_interaction_catalog.py from the reviewed models in
; tools\\vr_interaction_models.csv; edit those and run it again.
;
; Each entry is one weapon section, and applies to that section only: never
; to its _variants or to sections that name it as their parent. It applies
; only when the weapon's actual HUD model (its hud section's item_visual) is
; one of model_variant's, and only when that model shows the part the
; interaction works. Anything else (no entry, not verified, another model)
; keeps the weapon's usual controls. The game log says, per weapon:
;   * [VR interactions] wpn_akm (dynamics\\...): support_mag_release on
;   ! [VR interactions] wpn_x (...): slide_lock off: the model is ..., the entry lists ...
;
; supports_mag_interaction            = true | false  (support_mag_release, weapon_mag_release)
; supports_secondary_hand_interaction = true | false  (slide_lock, bolt_catch_slap)
; interaction_profile = one of these, or a magazine release with slide_lock or
;                       bolt_catch_slap (then both flags are true)
;                       support_mag_release  the support trigger grips the
;                         seated magazine, its lower button (X) presses the
;                         release, the hand draws it out; A does not drop it
;                     | weapon_mag_release   the support trigger grips the
;                         seated magazine, and it comes out with that hand
;                         only while the weapon hand's lower button (A) is
;                         held; A with no hand on it drops it free
;                     | slide_lock           B held while the support hand
;                         racks the slide locks it back; B again releases it
;                         (an SKS's bolt: a short pull lets it go home)
;                     | bolt_catch_slap      the free support hand slapping
;                         the bolt catch sends a held-open bolt home
; verification_status = verified | pending | rejected  (only verified is used)
; model_variant       = exact HUD models, comma-separated (GAMMA's and plain
;                       Anomaly's when they differ)
"""


def write(out, dll):
    reviewed = load_reviewed()
    by_section = {}
    names = {}
    for setup in ('gamma', 'anomaly'):
        for row in weapons(setup, dll):
            entry = by_section.setdefault(row['section'], {})
            entry[setup] = row['model']
            names.setdefault(row['section'], row['display'])
    blocks = []
    counts = {}
    for section in sorted(by_section):
        models = []
        for setup in ('gamma', 'anomaly'):
            model = by_section[section].get(setup)
            if model and model not in models:
                models.append(model)
        hits = [reviewed[m] for m in models if m in reviewed]
        if not hits:
            continue
        profiles = {h[0] for h in hits}
        listed = [m for m in models if m in reviewed]
        if len(profiles) != 1:
            print(f'! {section}: its models are reviewed as different interactions ({", ".join(sorted(profiles))}): left out')
            continue
        profile = profiles.pop()
        parts = profile.split('+')
        mag = any(p.endswith('_mag_release') for p in parts)
        action = any(not p.endswith('_mag_release') for p in parts)
        counts[profile] = counts.get(profile, 0) + 1
        blocks.append('\n'.join([
            f'; {names.get(section, "")} ({hits[0][1]})',
            f'[{section}]',
            f'supports_mag_interaction = {"true" if mag else "false"}',
            f'supports_secondary_hand_interaction = {"true" if action else "false"}',
            f'interaction_profile = {", ".join(parts)}',
            'verification_status = verified',
            f'model_variant = {", ".join(listed)}',
        ]))
    Path(out).write_text(HEADER_TEXT + '\n' + '\n\n'.join(blocks) + '\n', encoding='cp1251', errors='replace', newline='\r\n')
    print('written', out, ', '.join(f'{k}: {v}' for k, v in sorted(counts.items())))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('mode', choices=['csv', 'write'])
    parser.add_argument('--setup', choices=['gamma', 'anomaly'], default='gamma')
    parser.add_argument('--out', required=True)
    args = parser.parse_args()
    dll = decoder()
    if args.mode == 'csv':
        rows = weapons(args.setup, dll)
        with open(args.out, 'w', encoding='utf-8', newline='') as f:
            w = csv.DictWriter(f, fieldnames=list(rows[0]))
            w.writeheader()
            w.writerows(rows)
        print(len(rows), 'weapon sections,', len({r['model'] for r in rows}), 'models')
    else:
        write(args.out, dll)


if __name__ == '__main__':
    main()
