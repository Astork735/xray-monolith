#!/usr/bin/env python3
"""Fire selectors VR draws moving: which piece of each HUD model is the
selector, what it turns about, and where it is for every fire mode.

Few weapon models have a bone for the selector, and where a lever is drawn
and where its marks are painted differs from model to model. So each shape of
selector was looked at once on a textured model (REFERENCES below), its marks
read off, and that very piece is looked for in every HUD model of a weapon
with two or more fire modes, in plain Anomaly and in GAMMA. A model without
it is reported and left out: it is drawn as it is.

  python -B tools/vr_fire_selectors.py [--jobs 8] [--report file]

writes mods/VR_Settings_MCM/gamedata/configs/vr/vr_fire_selectors.ltx. Only
reads the game's files.
"""
import argparse
import collections
import json
import math
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import vr_audit_pm as pm  # noqa: E402
import vr_interaction_catalog as cat  # noqa: E402

OUT = Path(__file__).resolve().parent.parent / 'mods/VR_Settings_MCM/gamedata/configs/vr/vr_fire_selectors.ltx'

# ---------------------------------------------------------------------------
# One entry per shape of selector:
#   setup, model it was measured on,
#   pieces: (up, forward, side) in mm from the trigger's middle, side -1 left,
#   how it moves: 'turn' about x (an axis across the weapon; degrees, from
#     forward up to the rear, the same seen from either side) or y (upright;
#     degrees, a lever pointing back swings to the weapon's right), or
#     'slide' along x (right), y (up) or z (forward) in mm,
#   pivot: (up, forward) in mm from the trigger's middle; None: the middle of
#     the first piece,
#   where it is on semi, on a burst and on auto, from where it is modelled.
A = 'anomaly_weapons\\'
D = 'dynamics\\weapons\\'
REFERENCES = {
    # A lever on the right pointing at one dot (back) or three (forward).
    '9A-91': ('anomaly', A + r'wpn_9a91\wpn_9a91_hud', [(30.0, -11.0, 1)], 'turn x', (29.7, -19.4), 180, 0, 0),
    'VSK-94': ('anomaly', A + r'wpn_vsk94\wpn_vsk94_hud', [(37.7, -19.8, 1)], 'turn x', (27.4, -19.4), 90, -90, -90),
    # The cross-push selector behind the trigger: the dot side is semi. The
    # long lever on the right is the safety.
    'AS Val': ('anomaly', A + r'wpn_val\wpn_val_hud', [(4.1, -9.9, 0)], 'slide x', None, 3, -3, -3),
    'VSS': ('anomaly', A + r'wpn_vintorez\wpn_vintorez_hud', [(2.9, -10.6, -1)], 'slide x', None, 3, -3, -3),
    'SR-3 Vikhr': ('anomaly', A + r'wpn_vihr\wpn_vihr_hud', [(3.6, -14.8, -1)], 'slide x', None, 3, -3, -3),
    # Drawn on semi, the auto mark one step up.
    'OTs-14 Groza': ('anomaly', A + r'wpn_groza\wpn_groza_hud', [(29.8, -289.6, 1)], 'turn x', (36.0, -338.4), 0, 6.5, 6.5),
    'SVU': ('anomaly', A + r'wpn_svu\wpn_svu_hud', [(28.7, -274.8, 1)], 'turn x', (25.6, -321.4), 0, 5, 5),
    # The marks are the baked line on the boss against the pictograms.
    'G36': ('anomaly', A + r'wpn_g36\wpn_g36_hud', [(27.8, -15.3, -1), (27.8, -15.3, 1)], 'turn x', (34.75, -15.6), -31, 0, 0),
    'UMP45': ('anomaly', A + r'wpn_ump45\wpn_ump45_hud', [(35.8, -27.9, -1), (35.8, -27.9, 1)], 'turn x', (35.9, -18.6), 44, 83, 83),
    'XM8': ('anomaly', A + r'wpn_xm8\wpn_xm8_hud', [(42.4, -22.4, -1), (42.4, -22.4, 1)], 'turn x', (42.5, -15.7), 42, 62, 62),
    'MP5': ('anomaly', A + r'wpn_mp5\wpn_mp5_hud', [(36.8, -20.7, -1), (36.8, -20.7, 1)], 'turn x', (39.0, -17.8), -60, 0, 0),
    # The lever's tip against S, E and F.
    'MP5SD': ('anomaly', A + r'wpn_mp5sd\wpn_mp5sd_hud', [(43.8, -24.7, -1)], 'turn x', (40.3, -17.8), 40, 74, 74),
    'G3': ('anomaly', A + r'wpn_g3\wpn_g3_hud', [(33.4, -18.1, -1)], 'turn x', (44.2, -15.6), -73, -33, -33),
    'G3SG1': ('anomaly', A + r'wpn_g3sg1\wpn_g3sg1_hud', [(45.9, -23.9, -1), (40.5, -16.1, -1)], 'turn x', (40.3, -16.5), 33, 65, 65),
    'MP7': ('anomaly', A + r'wpn_mp7\wpn_mp7_hud', [(20.7, -28.9, -1), (16.5, -26.7, 1)], 'turn x', (16.0, -16.5), 18, 33, 33),
    # The lever's front end against its marks.
    'SIG 550': ('anomaly', A + r'wpn_sig550\wpn_sig550_hud', [(33.2, -37.0, -1), (33.2, -37.0, 1)], 'turn x', (33.4, -31.4), 85, 133, 133),
    'SIG 552': ('anomaly', A + r'wpn_sig552\wpn_sig552_hud', [(32.7, -22.1, -1), (32.7, -22.1, 1)], 'turn x', (38.0, -22.0), -37, 0, 52),
    'FNC': ('anomaly', A + r'wpn_fnc\wpn_fnc_hud', [(31.5, -12.8, -1)], 'turn x', (29.6, -20.8), -181, -42, 0),
    'USAS-12': ('anomaly', A + r'wpn_usas12\wpn_usas12_hud', [(32.1, -26.4, -1)], 'turn x', (32.7, -34.8), -90, 0, 0),
    # Safe up and back; auto is all the way round, its own stop in front.
    'FAL': ('anomaly', A + r'wpn_fal\wpn_fal_hud', [(18.5, -27.8, -1)], 'turn x', (18.2, -20.9), 0, 154, 154),
    'ASh-12': ('anomaly', A + r'wpn_ash12\wpn_ash12_hud', [(32.1, -42.9, -1), (30.9, -35.3, 1)], 'turn x', (32.7, -33.1), 0, 20, 20),
    'AEK-971': ('anomaly', A + r'wpn_aek971\wpn_aek971_hud', [(33.8, -37.2, -1)], 'turn x', (34.7, -33.1), 0, 50, 100),
    # A handle over an arc with four ticks.
    'AK-12': ('anomaly', A + r'wpn_ak12\wpn_ak12_hud', [(29.4, -30.3, -1), (29.4, -30.3, 1)], 'turn x', (37.6, -30.4), -16, 6, 28),
    # A thumb button on the grip pointing at R, A or S.
    'Galil ACE': ('anomaly', A + r'wpn_ace21\wpn_ace21_hud', [(0.1, -26.5, -1)], 'turn x', (-3.0, -26.6), -28, 0, 0),
    # A pad in a slot above the grip.
    'AN-94': ('anomaly', A + r'wpn_abakan\wpn_abakan_hud', [(6.6, -29.8, -1)], 'slide z', None, 10, 5, 0),
    # The tab in the trigger guard: back is semi.
    'PPSh-41': ('anomaly', A + r'wpn_ppsh41\wpn_ppsh41_hud', [(7.9, 35.2, -1)], 'slide z', None, -9, 0, 0),
    # The lever ahead of the trigger: 1 to the right, R to the left.
    'FAMAS': ('anomaly', A + r'wpn_famas\wpn_famas3_hud', [(4.3, 25.7, 0)], 'turn y', (0.0, 34.0), 25, -25, -25),
    # The dial under the trigger.
    'FN F2000': ('anomaly', A + r'wpn_fn2000\wpn_fn2000_hud', [(-16.6, 7.0, 0)], 'turn y', None, 0, 20, 40),
    'FN P90': ('anomaly', A + r'wpn_p90\wpn_p90_hud', [(-21.7, -15.0, 0)], 'turn y', None, 0, 20, 40),
    'PP-2000': ('anomaly', A + r'wpn_pp2000\wpn_pp2000_hud', [(17.5, -85.3, -1)], 'turn x', (27.4, -95.6), 14, 7, 0),
    'vz. 61': ('anomaly', A + r'wpn_vz61\wpn_vz61_hud', [(33.5, -41.0, -1)], 'turn x', (39.2, -29.75), 0, 108, 108),
    'Kiparis': ('anomaly', A + r'wpn_kiparis\wpn_kiparis_hud', [(25.4, -18.0, -1)], 'turn x', (28.1, -29.3), 51, 0, 0),
    # Pistols: on the slide or the frame.
    'APS': ('anomaly', A + r'wpn_aps\wpn_aps_hud', [(37.9, -46.4, -1)], 'turn x', (41.5, -47.2), 0, -73, -73),
    'OTs-33': ('anomaly', A + r'wpn_oc33\wpn_oc33_hud', [(32.1, -45.8, -1), (32.1, -45.8, 1)], 'turn x', (32.1, -49.4), -16.5, -36, -36),
    'CZ 75 Auto': ('anomaly', A + r'wpn_cz75\wpn_cz75_auto_hud', [(26.1, -46.6, -1)], 'turn x', (25.1, -52.3), 0, -22, -22),

    # GAMMA's models. A selector on a bone of its own is measured from the
    # stored mesh, as VR draws it, not from where the idle animation has it
    # (an MP5's idle turns it 159 degrees, to auto).
    'GAMMA 9A-91': ('gamma', A + r'wpn_9a91\wpn_9a91_hud', [(10.7, -6.7, 0)], 'turn x', (10.9, -12.2), 180, 0, 0),
    'GAMMA VSK-94': ('gamma', A + r'wpn_vsk94\wpn_vsk94_hud', [(27.5, -10.4, 1)], 'turn x', (27.5, -18.7), 180, 0, 0),
    # As plain Anomaly's: the cross-push selector.
    'GAMMA AS Val': ('gamma', A + r'wpn_val\wpn_val_hud', [(-12.9, -8.3, 0)], 'slide x', None, 3, -3, -3),
    'GAMMA SR-3': ('gamma', A + r'wpn_vihr\wpn_vihr_hud', [(-10.7, -6.3, 0)], 'slide x', None, 2.3, -2.3, -2.3),
    'GAMMA VSS': ('gamma', D + r'wpn_vintorez_isg\wpn_vintorez_isg_hud', [(-9.0, -8.0, 0)], 'slide x', None, 2.6, -2.6, -2.6),
    'GAMMA VSS M1': ('gamma', D + r'wpn_vintorez_m1\wpn_vintorez_m1_hud', [(-1.3, -16.0, 0)], 'slide x', None, 3, -3, -3),
    # Drawn on safe; its middle over the marks.
    'GAMMA Groza': ('gamma', A + r'wpn_groza\wpn_groza_hud', [(31.7, -231.2, 1)], 'turn x', (26.3, -272.5), -19, -13, -13),
    # The line on the boss against the pictograms' lines, drawn on safe.
    'GAMMA MP5': ('gamma', A + r'wpn_mp5\wpn_mp5_hud', [(33.5, -15.6, -1), (33.5, -15.6, 1)], 'turn x', (30.6, -12.7), 40, 86, 159),
    'GAMMA MP5 Nimble': ('gamma', A + r'wpn_mp5_nimble\wpn_mp5_nimble_hud', [(35.3, -19.1, -1), (30.6, -12.7, 1)], 'turn x', (30.6, -12.7), 56, 116, 116),
    'GAMMA UMP45': ('gamma', A + r'wpn_ump45\wpn_ump45_hud', [(34.7, -26.9, -1), (34.7, -26.9, 1)], 'turn x', (34.7, -17.7), 47, 86, 86),
    # Its older model, drawn on safe: the white stripe on the boss is the pointer.
    'GAMMA UMP45 older': ('gamma', A + r'wpn_ump45\wpn_ump45_sk1_hud', [(31.5, -24.7, -1), (31.5, -24.7, 1)], 'turn x', (31.5, -17.9), 54, 100, 100),
    'GAMMA G36': ('gamma', A + r'wpn_g36\wpn_g36_hud', [(23.2, -5.7, 0)], 'turn x', (27.1, -11.5), -86, -46, 0),
    'GAMMA G36K': ('gamma', D + r'wpn_g36k_rwap\wpn_g36k_rwap_hud', [(28.6, -17.2, -1), (28.6, -17.2, 1)], 'turn x', (35.1, -19.4), -52, 0, 0),
    # The handle's end against the marks, drawn on safe.
    'GAMMA HK21': ('gamma', A + r'wpn_hk21\wpn_hk21_hud', [(25.4, -12.1, 0)], 'turn x', (30.9, -12.2), 54, 99, 173),
    'GAMMA MP7': ('gamma', A + r'wpn_mp7\wpn_mp7_c79_hud', [(13.7, -29.0, -1), (11.1, -26.2, 1)], 'turn x', (11.3, -14.5), 1, 16, 16),
    'GAMMA MP9': ('gamma', A + r'wpn_mp9\wpn_mp9_hud', [(7.6, -18.5, -1), (7.1, -21.4, 1)], 'turn x', (6.9, -25.9), -195, 0, 0),
    'GAMMA SIG 550': ('gamma', A + r'wpn_sig550\wpn_sig550_hud', [(29.1, -26.0, -1), (29.1, -26.0, 1)], 'turn x', (33.4, -29.1), -90, -45, 0),
    'GAMMA FAL SA58': ('gamma', D + r'wpn_fal_aus\wpn_fal_aus_hud', [(13.3, -26.7, -1)], 'turn x', (13.4, -17.7), 0, 154, 154),
    # The small lever at the back with the marks; the one over the grip is
    # the safety.
    'GAMMA ASh-12': ('gamma', A + r'wpn_ash12\wpn_ash12_hud', [(8.6, -256.1, -1), (8.1, -248.3, 1)], 'turn x', (11.8, -246.2), -17, 0, 0),
    'GAMMA ShAK-12': ('gamma', A + r'wpn_shak12\wpn_shak12_hud', [(17.1, -236.8, -1), (18.1, -235.8, 1)], 'turn x', (18.1, -226.8), 0, 14, 14),
    'GAMMA AN-94': ('gamma', D + r'wpn_abakan_n\wpn_abakan_n_hud', [(7.1, -31.6, 0)], 'slide z', None, 12.8, 5, 0),
    'GAMMA AK-12': ('gamma', D + r'wpn_ak12_custom\wpn_ak12_custom_hud', [(28.1, -19.6, -1), (28.1, -19.6, 1)], 'turn x', (30.8, -21.3), -37, -20, 0),
    'AM-17': ('gamma', D + r'wpn_am17\wpn_am17_hud', [(21.7, -24.3, -1), (21.7, -24.3, 1)], 'turn x', (21.6, -24.9), 0, -22, -22),
    'Komrad': ('gamma', D + r'wpn_akm_alfa\wpn_akm_alfa_hud', [(16.9, -25.4, -1), (16.9, -25.4, 1)], 'turn x', (22.3, -25.4), 0, 120, 120),
    'AK 5C': ('gamma', D + r'wpn_ak5c_bas\wpn_ak5c_hud', [(34.3, -24.7, -1), (31.5, -22.5, 1)], 'turn x', (30.0, -17.1), 0, 15, 30),
    'AK 5C ISG': ('gamma', D + r'wpn_ak5c_isg\wpn_ak5c_isg_hud', [(28.4, -21.3, -1), (23.5, -13.2, -1), (24.2, -19.7, 1)], 'turn x', (23.7, -13.0), 0, 15, 30),
    'GROT': ('gamma', D + r'wpn_grot\wpn_grot_hud', [(20.5, -24.9, 0)], 'turn x', (20.5, -22.0), 45, 90, 90),
    # Drawn on safe.
    'Howa Type 20': ('gamma', D + r'wpn_howa20\wpn_howa20_hud', [(32.6, -31.1, -1), (32.6, -31.1, 1)], 'turn x', (32.4, -25.7), 45, 135, 135),
    # Up is semi; the auto detent is modelled below it.
    'L85A1': ('gamma', D + r'wpn_l85_m1\wpn_l85_m1_hud', [(14.2, -273.3, -1)], 'turn x', (12.0, -265.7), 0, 46, 46),
    'L85A3': ('gamma', D + r'wpn_l85_m3\wpn_l85_m3_hud', [(12.2, -235.6, -1)], 'turn x', (10.3, -229.0), 0, 46, 46),
    'GAMMA F2000': ('gamma', A + r'wpn_fn2000\wpn_fn2000_hud', [(-26.0, -14.0, 0)], 'turn y', None, 0, 20, 40),
    'GAMMA PP-2000': ('gamma', A + r'wpn_pp2000\wpn_pp2000_hud', [(10.7, -76.2, 0)], 'turn x', (21.5, -85.9), 14, 7, 0),
    'GAMMA vz. 61': ('gamma', A + r'wpn_vz61\wpn_vz61_hud', [(24.6, -31.1, 0)], 'turn x', (29.1, -22.4), 0, 103, 103),
    'GAMMA Kiparis': ('gamma', A + r'wpn_kiparis\wpn_kiparis_hud', [(15.4, 37.8, -1), (9.2, 26.6, -1), (9.2, 26.6, 1)], 'turn x', (9.2, 26.6), 0, -41, -41),
    # On the left, three dots over one; the right one is the safety.
    'SR-2': ('gamma', D + r'wpn_sr2_m1\wpn_sr2_m1_hud', [(65.2, 8.7, -1)], 'turn x', (63.0, -16.8), -9, 0, 0),
    'KRISS Vector': ('gamma', D + r'wpn_kriss_vector\wpn_kriss_vector_hud', [(11.8, 76.7, -1), (11.7, 76.2, 1)], 'turn x', (17.7, 76.1), -108, -65, 0),
    'Desert Tech MDR': ('gamma', D + r'wpn_dtmdr\wpn_dtmdr_hud', [(27.4, -31.8, -1), (27.4, -31.8, 1)], 'turn x', (28.3, -32.3), -76, 0, 0),
    'RAPTR': ('gamma', D + r'wpn_raptr\wpn_raptr_hud', [(23.8, -29.7, -1)], 'turn x', (23.4, -26.2), -83, 0, 0),
    # Slides between S, R and A, stored on R.
    'Uzi': ('gamma', A + r'wpn_uzi\wpn_uzi_hud', [(7.1, -33.1, -1)], 'slide z', None, 0, 5.1, 5.1),
    'MAC-10': ('gamma', A + r'wpn_mac-10\wpn_mac10_hud', [(17.9, 40.8, -1)], 'turn x', (18.1, 34.6), 180, 0, 0),
    'M1A1 Thompson': ('gamma', D + r'wpn_m1a1\wpn_m1a1_hud', [(18.0, -25.8, -1), (18.0, -16.6, -1)], 'turn x', (18.0, -25.8), 180, 0, 0),
    'GAMMA APS': ('gamma', D + r'wpn_aps_bas\wpn_aps_bas_hud', [(37.1, -45.0, -1)], 'turn x', (41.3, -45.8), 0, -73, -73),
    'GAMMA OTs-33': ('gamma', A + r'wpn_oc33\wpn_oc33_hud', [(30.0, -46.2, -1), (30.0, -46.2, 1)], 'turn x', (31.9, -48.5), 20, 0, 0),
    'GAMMA CZ 75 Auto': ('gamma', A + r'wpn_cz75\wpn_cz75_auto_hud', [(23.3, -43.8, -1)], 'turn x', (25.6, -49.8), 20, 0, 0),
    'Glock 18': ('gamma', A + r'wpn_glock\wpn_glock_sk2_hud', [(35.0, -56.8, -1)], 'turn x', (35.0, -56.8), 0, -58, -58),
}
# Models without a trigger bone: where their places are from instead.
ORIGIN = {'GAMMA SIG 550': (0.083, -0.145, 0.297), 'SR-2': (-0.009, -0.060, 0.300),
          'GAMMA UMP45 older': (0.0, 0.003, 0.048)}
# The same for AKs, whose lever is found from the trigger: by folder.
AK_ORIGIN = {A + 'wpn_akm': (0.0, 0.0, 0.035)}

# The AK's long lever on the right, by its place and size: one step (6 degrees
# at the detent, read off the marks) between auto and, below it, semi. Which
# of them a model draws shows in how far it hangs down: on the 20 looked at,
# to 6.6 degrees it is on auto (the semi mark is clear below it), from 7.1 on
# semi, and one pointing up is on safe.
AK_STEP = 6.0
AK_SEMI, AK_SAFE = -6.9, 2.5
AK_FAMILIES = ('AK family', 'RPK family', 'Rifle Dynamics AKs', 'Galil', 'PP-19 Bizon / Vityaz')

# AR-15 kinds: the lever's boss and its three places are measured by the game
# (vr::FindSelector), whichever place it is drawn in.
AR_FAMILIES = ('AR-15 family', 'AR-10 family', 'CAR-15', 'BRN-180', 'FN SCAR', 'CMMG Mk47 Mutant')

# ---------------------------------------------------------------------------


def chunks(d):
    o = 0
    while o + 8 <= len(d):
        k, s = struct.unpack_from('<II', d, o)
        yield k & 0x7fffffff, d[o + 8:o + 8 + s]
        o += 8 + s


def read_model(d):
    """Bones and, per mesh, positions, main bones and triangle corners."""
    top = dict(chunks(d))
    t = top[13]
    c = 4
    bones = []
    for _ in range(struct.unpack_from('<I', t)[0]):
        e = t.index(0, c)
        n = t[c:e].decode('cp1251')
        c = e + 1
        e = t.index(0, c)
        c = e + 61
        bones.append(n.lower())
    meshes = []
    for _, child in chunks(top[9]):
        child = dict(chunks(child))
        v = child[3]
        f, n = struct.unpack_from('<II', v)
        pos, main = [], []
        if f in (0x12071980, 1):
            for o in range(8, 8 + n * 60, 60):
                pos.append(struct.unpack_from('<3f', v, o))
                main.append(struct.unpack_from('<I', v, o + 56)[0])
        elif f in (0x240e3300, 2):
            for o in range(8, 8 + n * 64, 64):
                a, b = struct.unpack_from('<2H', v, o)
                pos.append(struct.unpack_from('<3f', v, o + 4))
                main.append(b if struct.unpack_from('<f', v, o + 52)[0] > .5 else a)
        elif f in (3, 4):
            size = 70 if f == 3 else 76
            for o in range(8, 8 + n * size, size):
                q = struct.unpack_from('<%dH' % f, v, o)
                pos.append(struct.unpack_from('<3f', v, o + 2 * f))
                w = list(struct.unpack_from('<%df' % (f - 1), v, o + 2 * f + 48))
                w.append(1 - sum(w))
                main.append(q[w.index(max(w))])
        else:
            continue
        ni = struct.unpack_from('<I', child[4])[0]
        meshes.append((pos, main, struct.unpack_from('<%dH' % ni, child[4], 4)))
    return bones, meshes


class Piece:
    __slots__ = ('n', 'lo', 'hi', 'tris')

    def __init__(self, tris):
        self.tris = tris
        self.n = len(tris)
        self.lo = [min(p[k] for t in tris for p in t) for k in range(3)]
        self.hi = [max(p[k] for t in tris for p in t) for k in range(3)]

    def size(self):
        return [self.hi[k] - self.lo[k] for k in range(3)]

    def centre(self):
        return [(self.hi[k] + self.lo[k]) / 2 for k in range(3)]


def pieces(meshes):
    """As vr::MeshPieces: triangles joined by shared corners, whatever their
    bones."""
    out = []
    ids, parent, tris = {}, [], []

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a
    for pos, _, idx in meshes:
        corner = []
        for p in pos:
            k = (round(p[0] * 1e5), round(p[1] * 1e5), round(p[2] * 1e5))
            i = ids.get(k)
            if i is None:
                i = ids[k] = len(parent)
                parent.append(i)
            corner.append(i)
        for t in range(0, len(idx) - 2, 3):
            a, b, c = idx[t], idx[t + 1], idx[t + 2]
            ra = find(corner[a])
            parent[find(corner[b])] = ra
            parent[find(corner[c])] = ra
            tris.append((corner[a], (pos[a], pos[b], pos[c])))
    group = collections.defaultdict(list)
    for c, t in tris:
        group[find(c)].append(t)
    for g in group.values():
        if len(g) >= 10:
            out.append(Piece(g))
    return out


def trigger_of(bones, meshes):
    want = [i for i, n in enumerate(bones) if n in ('trigger', 'spusk', 'wpn_trigger')] or \
        [i for i, n in enumerate(bones) if 'trigger' in n and 'gl' not in n]
    for i in want:
        v = [p for pos, main, _ in meshes for p, w in zip(pos, main) if w == i]
        if v:
            return [sum(p[k] for p in v) / len(v) for k in range(3)]
    return None


# ---------------------------------------------------------------------------
_state = {}


def start():
    dll = cat.decoder()
    base = {}
    for a in sorted(cat.ANOMALY.glob('db/**/*.db*')):
        if 'mesh' not in a.name and a.parent.name not in ('patches', 'mods', 'addons'):
            continue
        try:
            ar = pm.Archive(a, dll)
        except Exception:  # not an archive of ours
            continue
        for n in ar.entries:
            if n.lower().endswith('.ogf'):
                base[n.lower()] = (ar, n)
    _state['base'] = base
    _state['gamma'] = cat.setup_files('gamma', dll).files
    _state['refs'] = {name: reference(name) for name in REFERENCES}


def model_bytes(setup, model):
    k = 'meshes\\' + model + '.ogf'
    if setup == 'gamma' and k in _state['gamma']:
        return _state['gamma'][k]()
    loose = cat.ANOMALY / 'gamedata' / 'meshes' / (model + '.ogf')
    if loose.exists():
        return loose.read_bytes()
    for key in (k, model + '.ogf'):
        if key in _state['base']:
            ar, n = _state['base'][key]
            return ar.read(n)
    return None


def reference(name):
    setup, model, seeds = REFERENCES[name][:3]
    data = model_bytes(setup, model)
    if data is None:
        return None
    bones, meshes = read_model(data)
    t = trigger_of(bones, meshes) or ORIGIN[name]
    parts = pieces(meshes)
    found = []
    for up, forward, side in seeds:
        def off(p):
            c = p.centre()
            return math.hypot((c[1] - t[1]) * 1e3 - up, (c[2] - t[2]) * 1e3 - forward)
        near = [p for p in parts if off(p) < 0.6 and (not side or (p.centre()[0] > t[0]) == (side > 0))]
        if not near:
            print(f'! {name}: nothing at {up}, {forward}, {side} on {model}', file=sys.stderr)
            return None
        found.append(max(near, key=lambda p: p.n))
    return t, found


def match(name, parts, trigger):
    """The reference's pieces in another model: the same size, in the same
    place to each other and to the trigger. Not the same triangle count: the
    copies made for a scope also store their lower levels of detail."""
    ref = _state['refs'][name]
    if ref is None:
        return None
    t, seeds = ref
    first = seeds[0]

    def like(p, r):
        return all(abs(a - b) < 0.0004 for a, b in zip(p.size(), r.size()))
    for p in parts:
        if not like(p, first):
            continue
        shift = [a - b for a, b in zip(p.centre(), first.centre())]
        if trigger and any(abs(trigger[k] - t[k] - shift[k]) > 0.004 for k in range(1, 3)):
            continue
        if not trigger and any(abs(s) > 0.004 for s in shift):  # nothing to measure from: only the same place
            continue
        got = [p]
        for s in seeds[1:]:
            want = [a + b for a, b in zip(s.centre(), shift)]
            q = [x for x in parts if like(x, s) and all(abs(a - b) < 0.0008 for a, b in zip(x.centre(), want))]
            if not q:
                break
            got.append(q[0])
        if len(got) == len(seeds):
            return shift, got
    return None


def num(v):
    return ('%.1f' % (v + 0.0)).rstrip('0').rstrip('.').replace('-0', '0') if abs(v) < 0.05 else ('%.1f' % v).rstrip('0').rstrip('.')


def value(kind, pivot, places, got):
    out = [kind]
    if kind.startswith('turn'):
        out += [num(v * 1e3) for v in pivot]
    out += [num(v) for v in places]
    for p in got:
        out += [num(v * 1e3) for v in p.centre()]
    return ', '.join(out)


def ak_lever(parts, trigger):
    if not trigger:
        return None
    best = None
    for p in parts:
        s, c = p.size(), p.centre()
        up, forward = c[1] - trigger[1], c[2] - trigger[2]
        if (p.n < 30 or p.lo[0] < 0.003 or s[0] > 0.016 or not 0.070 <= s[2] <= 0.125 or
                not 0.016 <= s[1] <= 0.041 or not 0 <= forward <= 0.035 or not 0 <= up <= 0.060):
            continue
        if best is None or p.n > best.n:
            best = p
    if best is None:
        return None

    def section(z):
        lo, hi = 1e9, -1e9
        for t in best.tris:
            for i in range(3):
                a, b = t[i], t[(i + 1) % 3]
                da, db = a[2] - z, b[2] - z
                if da * db > 0 or da == db:
                    continue
                y = a[1] + (b[1] - a[1]) * da / (da - db)
                lo, hi = min(lo, y), max(hi, y)
        return lo, hi
    length = best.size()[2]
    lo, hi = section(best.lo[2] + 0.1 * length)
    tip = section(best.lo[2] + 0.9 * length)
    pivot = (0.0, (lo + hi) / 2, best.lo[2] + min((hi - lo) / 2, 0.15 * length))
    rest = math.degrees(math.atan2(sum(tip) / 2 - pivot[1], best.lo[2] + 0.9 * length - pivot[2]))
    return (best, pivot, rest) if -20 <= rest <= 8 else None


def work(job):
    setup, model, family = job
    try:
        data = model_bytes(setup, model)
        if data is None:
            return job, None, 'no file'
        bones, meshes = read_model(data)
        # One lever for each mode, on bones a script of GAMMA's shows and hides.
        used = {bones[i] for _, main, _ in meshes for i in main}
        if len(used & {'semi', 'burst', 'h_burst', 'full', 'firemode_single', 'firemode_triple', 'firemode_auto'}) > 1:
            return job, None, 'the game switches it'
        if any(b in ('fire_select', 'fireselector', 'wpn_selector', 'selector') for b in bones) and family in AR_FAMILIES:
            return job, 'ar', 'AR, its own bone'
        if family in AR_FAMILIES:
            return job, 'ar', 'AR'
        trigger = trigger_of(bones, meshes)
        parts = pieces(meshes)
        for name, (_, _, _, kind, pivot, semi, burst, auto) in REFERENCES.items():
            hit = match(name, parts, trigger)
            if not hit:
                continue
            shift, got = hit
            t = _state['refs'][name][0]
            if pivot is None:
                at = got[0].centre()
            elif kind == 'turn y':
                at = (got[0].centre()[0], got[0].centre()[1], t[2] + pivot[1] * 1e-3 + shift[2])
            else:
                at = (0.0, t[1] + pivot[0] * 1e-3 + shift[1], t[2] + pivot[1] * 1e-3 + shift[2])
            return job, value(kind, at, (semi, burst, auto), got), name
        if family in AK_FAMILIES:
            lever = ak_lever(parts, trigger or AK_ORIGIN.get(model.rpartition('\\')[0]))
            if lever:
                p, pivot, rest = lever
                auto = AK_STEP if rest < AK_SEMI else -AK_STEP if rest > AK_SAFE else 0
                places = (auto - AK_STEP, auto - AK_STEP / 2, auto)
                return job, value('turn x', pivot, places, [p]), 'AK lever, rest %.0f' % rest
        return job, None, 'no trigger' if not trigger else 'not found'
    except (KeyError, ValueError, struct.error, IndexError) as e:
        return job, None, repr(e)[:80]


def worker():
    """Jobs as JSON on stdin, results as JSON on stdout."""
    jobs = json.load(sys.stdin)
    start()
    json.dump([work(tuple(j)) for j in jobs], sys.stdout)


def run(jobs, count):
    shards = [subprocess.Popen([sys.executable, '-B', __file__, '--worker'], stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, text=True) for _ in range(count)]
    for i, p in enumerate(shards):
        p.stdin.write(json.dumps(jobs[i::count]))
        p.stdin.close()
    for p in shards:
        text = p.stdout.read()
        if p.wait():
            sys.exit('a worker failed')
        yield from json.loads(text)


HEADER = """; Fire selectors VR draws moving with the fire mode, by HUD model. Drawing
; only: the weapon fires the same without it.
; Generated by tools\\vr_fire_selectors.py from selectors measured on the
; models themselves; edit that and run it again, or add a model by hand.
;
; [fire_selectors]
; <HUD model> = <selector> | <selector for the model's other version> ...
;
; <selector> is "ar" (an AR-15's: the game finds the lever and its places), or
;   turn x, px, py, pz, semi, burst, auto, x, y, z [, x, y, z ...]
;   turn y, px, py, pz, semi, burst, auto, x, y, z [, x, y, z ...]
;   slide x|y|z, semi, burst, auto, x, y, z [, x, y, z ...]
; in the model's own millimetres (x right, y up, z forward) and degrees:
;   px, py, pz   a point on the axis it turns about
;   semi, burst, auto  where it is then, from where the model has it.
;                turn x: up from forward and over to the rear; turn y: a lever
;                pointing back swings to the weapon's right
;   x, y, z      the middle of each piece of the mesh that moves (of the box
;                round it); a model with none there keeps its selector still
"""


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--jobs', type=int, default=8)
    ap.add_argument('--report', help='what was found, by folder')
    ap.add_argument('--worker', action='store_true', help=argparse.SUPPRESS)
    args = ap.parse_args()
    if args.worker:
        return worker()
    reviewed = cat.load_reviewed()
    dll = cat.decoder()
    jobs = {}
    for setup in ('gamma', 'anomaly'):
        ltx = cat.Ltx(cat.setup_files(setup, dll))
        ltx.load_system()
        for name in ltx.sections:
            if not name.startswith('wpn_') or '_hud' in name or ltx.get(name, 'class') is None:
                continue
            modes = [m for m in (ltx.get(name, 'fire_modes') or '').split(',') if m.strip()]
            hud = ltx.get(name, 'hud')
            visual = hud and hud.lower() in ltx.sections and ltx.get(hud, 'item_visual')
            if len(modes) < 2 or not visual:
                continue
            model = cat.normalize_model(visual)
            jobs[(setup, model)] = reviewed.get(model, ('', '', ''))[1]
    found = collections.defaultdict(list)
    report = collections.defaultdict(collections.Counter)
    for (setup, model, family), text, why in run([(s, m, f) for (s, m), f in sorted(jobs.items())], args.jobs):
        report[(setup, model.split('\\')[-2] if '\\' in model else '')][why] += 1
        if text:
            found[model].append((setup, text))
    lines = []
    for model in sorted(found):
        values = []
        for _, text in sorted(found[model], reverse=True):  # GAMMA's first
            if text not in values:
                values.append(text)
        lines.append(f'{model} = {" | ".join(values)}')
    OUT.write_text(HEADER + '\n[fire_selectors]\n' + '\n'.join(lines) + '\n', encoding='cp1251', newline='\r\n')
    rows = [f'{s} {f}: ' + ', '.join(f'{w} {n}' for w, n in sorted(c.items())) for (s, f), c in sorted(report.items())]
    if args.report:
        Path(args.report).write_text('\n'.join(rows) + '\n', encoding='utf-8')
    print(len(lines), 'models of', len({m for _, m in jobs}), 'written to', OUT, OUT.stat().st_size, 'bytes')


if __name__ == '__main__':
    main()
