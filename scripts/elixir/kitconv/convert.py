#!/usr/bin/env python3
"""Convert LXR-02 kits (.SND) into Deluge kits that play them on Elixir Drums.

    python3 convert.py --lxr /path/to/lxr-desktop-app --out OUTDIR "Pack name=/path/to/kits" ...

Each LXR kit becomes one Deluge kit with seven rows: Drum 1-3, Snare, Cymbal, Closed Hat, Open
Hat (the LXR's one hi-hat voice, struck closed or open; the two rows choke each other). Every
voice setting is carried over as the LXR byte the Elixir voice takes, so a row sounds like the
LXR voice. The voice LFOs and velocity modulators are carried over too (as Elixir mod slots on the
row they modulate; those aimed at the FX bus ride on the row that triggers them). The FX bus comes across as the kit's LXR FX slot, with each voice the LXR sends
to it ("FX" output) switched to it. What does not come across: LFOs aimed at another LFO
-- those are listed in the report.
"""
import argparse
import hashlib
import os
import re
import sys

from lxrkit import LxrTables, read_snd

# --- the Elixir patch (dsp/elixir/elixir_voice.h) -------------------------------------------
MODELS = {"DRUM": 0, "SNARE": 1, "CYMBAL": 2, "HIHAT": 3}
REF_NOTE = {0: 31, 1: 45, 2: 127, 3: 50}  # referenceNoteFor()
TARGETS = ["NONE", "WAVE", "MOD_WAVE", "MOD2_WAVE", "PWM", "COARSE", "FINE", "MOD_COARSE", "MOD2_COARSE",
           "ATTACK", "DECAY", "SLOPE", "REPEAT", "PITCH_DECAY", "PITCH_SLOPE", "PITCH_MOD", "FM_AMOUNT",
           "MOD2_GAIN", "MIX_MODE", "NOISE_FREQ", "MIX", "TRANS_WAVE", "TRANS_VOL", "TRANS_FREQ", "CUTOFF",
           "RESO", "FILTER_TYPE", "FILTER_DRIVE", "DRIVE", "VOLUME", "DECIMATION",
           "FX_P1", "FX_P2", "FX_P3", "FX_P4",  # the kit's LXR FX, applied by the kit (Target::FxP1..)
           "PAN"]  # the row's pan, applied by the Deluge (Target::Pan)
TGT = {n: i for i, n in enumerate(TARGETS)}
PITCH_TARGETS = {"COARSE", "MOD_COARSE", "MOD2_COARSE"}
NUM_MODS = 4
FILE_FORMAT_VERSION = 2


def voice_params(v):
    """role -> LXR parameter name, for LXR voice v (0-2 drums, 3 snare, 4 cymbal, 5 hat)."""
    if v <= 2:
        n = v + 1
        return {
            "WAVE": "PAR_MOD_WHEEL" if n == 1 else f"PAR_OSC_WAVE_DRUM{n}",  # param 1 is drum 1's wave
            "MOD_WAVE": f"PAR_MOD_WAVE_DRUM{n}", "PWM": f"PAR_PWM_{n}", "COARSE": f"PAR_COARSE{n}",
            "FINE": f"PAR_FINE{n}", "MOD_COARSE": f"PAR_FM_FREQ{n}", "ATTACK": f"PAR_VELOA{n}",
            "DECAY": f"PAR_VELOD{n}", "SLOPE": f"PAR_VOL_SLOPE{n}", "PITCH_DECAY": f"PAR_MOD_EG{n}",
            "PITCH_SLOPE": f"PAR_PITCH_SLOPE{n}", "PITCH_MOD": f"PAR_MODAMNT{n}", "FM_AMOUNT": f"PAR_FMAMNT{n}",
            "MIX_MODE": f"PAR_MIX_MOD_{n}", "DRIVE": f"PAR_DRIVE{n}", **common(n)}
    if v == 3:
        return {
            "WAVE": "PAR_OSC_WAVE_SNARE", "PWM": "PAR_PWM_4", "COARSE": "PAR_COARSE4", "FINE": "PAR_FINE4",
            "NOISE_FREQ": "PAR_NOISE_FREQ1", "MIX": "PAR_MIX1", "ATTACK": "PAR_VELOA4", "DECAY": "PAR_VELOD4",
            "SLOPE": "PAR_VOL_SLOPE4", "REPEAT": "PAR_REPEAT4", "PITCH_DECAY": "PAR_MOD_EG4",
            "PITCH_SLOPE": "PAR_PITCH_SLOPE4", "PITCH_MOD": "PAR_MODAMNT4", "DRIVE": "PAR_SNARE_DISTORTION",
            **common(4)}
    if v == 4:
        return {
            "WAVE": "PAR_WAVE1_CYM", "MOD_WAVE": "PAR_WAVE2_CYM", "MOD2_WAVE": "PAR_WAVE3_CYM", "PWM": "PAR_PWM_5",
            "COARSE": "PAR_COARSE5", "FINE": "PAR_FINE5", "MOD_COARSE": "PAR_MOD_OSC_F1_CYM",
            "MOD2_COARSE": "PAR_MOD_OSC_F2_CYM", "FM_AMOUNT": "PAR_MOD_OSC_GAIN1_CYM",
            "MOD2_GAIN": "PAR_MOD_OSC_GAIN2_CYM", "ATTACK": "PAR_VELOA5", "DECAY": "PAR_VELOD5",
            "SLOPE": "PAR_VOL_SLOPE5", "REPEAT": "PAR_REPEAT5", "DRIVE": "PAR_CYMBAL_DISTORTION", **common(5)}
    return {
        "WAVE": "PAR_WAVE1_HH", "MOD_WAVE": "PAR_WAVE2_HH", "MOD2_WAVE": "PAR_WAVE3_HH", "PWM": "PAR_PWM_6",
        "COARSE": "PAR_COARSE6", "FINE": "PAR_FINE6", "MOD_COARSE": "PAR_MOD_OSC_F1",
        "MOD2_COARSE": "PAR_MOD_OSC_F2", "FM_AMOUNT": "PAR_MOD_OSC_GAIN1", "MOD2_GAIN": "PAR_MOD_OSC_GAIN2",
        "ATTACK": "PAR_VELOA6", "DECAY": "PAR_VELOD6_CLOSED", "SLOPE": "PAR_VOL_SLOPE6",
        "DRIVE": "PAR_HAT_DISTORTION", **common(6)}


def common(n):
    return {"TRANS_WAVE": f"PAR_TRANS{n}_WAVE", "TRANS_VOL": f"PAR_TRANS{n}_VOL", "TRANS_FREQ": f"PAR_TRANS{n}_FREQ",
            "CUTOFF": f"PAR_FILTER_FREQ_{n}", "RESO": f"PAR_RESO_{n}", "FILTER_TYPE": f"PAR_FILTER_TYPE_{n}",
            "FILTER_DRIVE": f"PAR_FILTER_DRIVE_{n}", "VOLUME": f"PAR_VOL{n}",
            "DECIMATION": f"PAR_VOICE_DECIMATION{n}",
            "FX_P1": "PAR_FX_P1", "FX_P2": "PAR_FX_P2", "FX_P3": "PAR_FX_P3", "FX_P4": "PAR_FX_P4",
            "PAN": f"PAR_PAN{n}"}


# Rows: (name, LXR voice, model, hat decay param override)
ROWS = [("Drum 1", 0, "DRUM", None), ("Drum 2", 1, "DRUM", None), ("Drum 3", 2, "DRUM", None),
        ("Snare", 3, "SNARE", None), ("Cymbal", 4, "CYMBAL", None),
        ("Closed Hat", 5, "HIHAT", "PAR_VELOD6_CLOSED"), ("Open Hat", 5, "HIHAT", "PAR_VELOD6_OPEN")]


VOICE_NAMES = ["Drum 1", "Drum 2", "Drum 3", "Snare", "Cymbal", "Hats"]
FX_NAMES = ["off", "distortion", "ring mod", "compressor", "delay", "reverb"]


def s8(x):
    return max(-128, min(127, int(x)))


class Converter:
    def __init__(self, lxr):
        self.t = LxrTables(lxr)
        self.notes = []
        self.samples = []

    def b(self, params, name):
        return params[self.t.p(name)]

    def tone_role(self, model):
        return {"DRUM": "PITCH_MOD", "SNARE": "MIX", "CYMBAL": "FM_AMOUNT", "HIHAT": "FM_AMOUNT"}[model]

    def row(self, params, voice, model, decay_par):
        """-> (patch bytes, decay, tone, transpose, pan byte, dropped-mod notes)"""
        t = self.t
        roles = voice_params(voice)
        if decay_par:
            roles = dict(roles, DECAY=decay_par)
        val = {r: self.b(params, p) for r, p in roles.items()}
        for r in ("WAVE", "MOD_WAVE", "MOD2_WAVE"):
            if r in val and val[r] >= 6:  # 6 and up are the LXR's user samples, which a kit file doesn't hold
                self.samples.append(f"{r.lower().replace('_', ' ')} plays LXR user sample {val[r] - 6}: sine instead")
                val[r] = 0
        coarse = val["COARSE"]
        g = lambda r, d=0: val.get(r, d)
        m = MODELS[model]
        ratio = lambda r: s8(g(r) - coarse) if r in val else 0
        patch = [m, g("WAVE"), g("PWM"), g("ATTACK"), g("SLOPE"), g("REPEAT"), g("PITCH_DECAY"), g("PITCH_SLOPE"),
                 g("PITCH_MOD") if model == "SNARE" else 0, g("MOD_WAVE") if model == "DRUM" else 0,
                 ratio("MOD_COARSE") if model == "DRUM" else 0, g("FM_AMOUNT") if model == "DRUM" else 0,
                 1 if g("MIX_MODE") else 0, g("NOISE_FREQ", 127),
                 g("MOD_WAVE") if model in ("CYMBAL", "HIHAT") else 0,
                 ratio("MOD_COARSE") if model in ("CYMBAL", "HIHAT") else 0,
                 g("MOD2_WAVE"), ratio("MOD2_COARSE"), g("MOD2_GAIN"),
                 g("TRANS_WAVE"), g("TRANS_VOL"), g("TRANS_FREQ"), g("FILTER_TYPE"), g("CUTOFF"), g("RESO"),
                 g("FILTER_DRIVE"), g("DRIVE"),
                 # appended fields
                 g("FINE"), g("VOLUME"), 1 if self.b(params, f"PAR_VOLUME_MOD_ON_OFF{voice + 1}") else 0,
                 g("DECIMATION"), self.b(params, "PAR_VOICE_DECIMATION_ALL")]
        mods, dropped = self.mods(params, voice, roles, coarse)
        for i in range(NUM_MODS):
            patch += mods[i] if i < len(mods) else [0] * 9
        patch = [x & 0xFF for x in patch]
        assert len(patch) == 32 + 9 * NUM_MODS
        tone = g(self.tone_role(model))
        return patch, g("DECAY"), tone, coarse - REF_NOTE[m], self.b(params, f"PAR_PAN{voice + 1}"), dropped

    def mods(self, params, voice, roles, coarse):
        """The modulators that land on this voice, in the order the LXR applies them every block:
        the six velocity modulators, then the six LFOs (each in voice order)."""
        t = self.t
        by_param = {t.p(p): r for r, p in roles.items()}
        out, dropped = [], []

        def add(entry, target_param, what):
            role = by_param.get(target_param)
            if role is None and t.name_of[target_param] in ("PAR_VELOD6_CLOSED", "PAR_VELOD6_OPEN"):
                return  # the other hat row's decay
            if role is None:
                dropped.append(f"{what} -> {t.name_of[target_param][4:]}")
                return
            orig = params[target_param] if role in PITCH_TARGETS else 0
            entry[1] = TGT[role]
            entry[2] = orig
            if len(out) >= NUM_MODS:
                dropped.append(f"{what} -> {role} (more than {NUM_MODS} modulators on one row)")
                return
            out.append(entry)

        # velocity modulator i belongs to (and is triggered by) voice i
        idx = self.b(params, f"PAR_VEL_DEST_{voice + 1}")
        amt = self.b(params, f"PAR_VELO_MOD_AMT_{voice + 1}")
        if idx and amt:
            add([2, 0, 0, amt, 0, 0, 0, 0, 0], t.mod_targets[idx], "velocity")
        for lfo in range(6):
            n = lfo + 1
            amt = self.b(params, f"PAR_AMOUNT_LFO{n}")
            idx = self.b(params, f"PAR_TARGET_LFO{n}")
            if not amt or not idx:
                continue
            target_param = t.mod_targets[idx]
            retr = self.b(params, f"PAR_RETRIGGER_LFO{n}")
            if t.name_of[target_param] in ("PAR_FX_P1", "PAR_FX_P2", "PAR_FX_P3", "PAR_FX_P4"):
                # aimed at the FX bus: it rides on the row that retriggers it, else on its own voice's row
                owner = retr - 1 if 1 <= retr <= 6 else lfo
                if owner != voice:
                    continue
                entry = [1, 0, 0, amt, self.b(params, f"PAR_WAVE_LFO{n}") & 7, self.b(params, f"PAR_FREQ_LFO{n}"),
                         min(self.b(params, f"PAR_SYNC_LFO{n}"), 11), self.b(params, f"PAR_OFFSET_LFO{n}"),
                         1 if retr == voice + 1 else 0]
                add(entry, target_param, f"LFO {n}")
                continue
            if target_param not in t.voice_of_param:
                if voice == 0:
                    self.notes.append(f"LFO {n} -> {t.name_of[target_param][4:]}: not carried over")
                continue
            if t.voice_of_param[target_param] != voice:
                continue
            entry = [1, 0, 0, amt, self.b(params, f"PAR_WAVE_LFO{n}") & 7, self.b(params, f"PAR_FREQ_LFO{n}"),
                     min(self.b(params, f"PAR_SYNC_LFO{n}"), 11), self.b(params, f"PAR_OFFSET_LFO{n}"),
                     1 if retr == voice + 1 else 0]
            if retr and retr != voice + 1:
                self.notes.append(f"LFO {n} restarts on voice {retr}'s note: runs free on the row")
            add(entry, target_param, f"LFO {n}")
        return out, dropped


# --- Deluge kit XML -----------------------------------------------------------------------
def q31(x):
    return f"0x{x & 0xFFFFFFFF:08X}"


def decay_param(lxr):  # dsp/elixir_adapter.cpp decayParamValueFor (format 2: full range, like Tone)
    return tone_param(lxr)


def tone_param(lxr):  # toneParamValueFor
    unit = max(0.0, min(1.0, lxr / 127.0))
    return max(-2147483648, min(2147483647, int((unit - 0.5) * 4294967296.0)))


def pan_param(lxr_pan):
    x = (lxr_pan - 63.5) / 63.5
    return max(-2147483648, min(2147483647, int(x * 2147483647)))


def xml_escape(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace('"', "&quot;")


LXR_FX_FORMAT = 1  # Kit "lxrFx" attribute: this byte, then the FX slot's settings (Kit::writeDataToFile)


def lxr_fx_bytes(conv, params):
    """The kit's LXR FX slot, or None if it is off. Reverb (5) is switched off in the LXR's own
    firmware (USE_REVERB 0), so a kit set to it plays dry there, as with Off here."""
    fx_type = conv.b(params, "PAR_FX_TYPE")
    if not 1 <= fx_type <= 4:
        return None
    return [LXR_FX_FORMAT, fx_type, min(conv.b(params, "PAR_FX_DRY_WET"), 100)] + \
        [conv.b(params, f"PAR_FX_P{i}") for i in range(1, 5)] + \
        [conv.b(params, n) for n in ("PAR_FX_DIST_TYPE", "PAR_FX_RATIO", "PAR_FX_WAVE", "PAR_FX_DELAY_TYPE")]


def sound_xml(name, patch, decay, tone, transpose, pan, choke, fx_send=False):
    hexbytes = "".join(f"{b:02X}" for b in [FILE_FORMAT_VERSION] + patch)
    fx_attr = '\n\t\t\t\telixirFx="1"' if fx_send else ""
    # (no clamp: the Deluge reads any transpose, and the cymbal's reference note is 127, so its
    # low tunings need more than the menu's -96)
    return f'''		<sound
			name="{xml_escape(name)}"
			polyphonic="{"choke" if choke else "auto"}"
			voicePriority="2"
			mode="subtractive"
			maxVoices="8">
			<osc1
				type="elixir"
				transpose="{transpose}"
				cents="0"
				elixir="{hexbytes}"{fx_attr} />
			<osc2
				type="square"
				transpose="0"
				cents="0" />
			<lfo1 type="triangle" syncLevel="0" />
			<lfo2 type="triangle" />
			<unison num="1" detune="8" />
			<defaultParams
				oscAVolume="0x7FFFFFFF"
				oscAPulseWidth="{q31(decay_param(decay))}"
				oscAWavetablePosition="{q31(tone_param(tone))}"
				oscBVolume="0x80000000"
				noiseVolume="0x80000000"
				pan="{q31(pan_param(pan))}"
				lpfFrequency="0x7FFFFFFF"
				lpfResonance="0x80000000"
				hpfFrequency="0x80000000"
				hpfResonance="0x80000000">
				<envelope1
					attack="0x80000000"
					decay="0xE6666654"
					sustain="0x7FFFFFFF"
					release="0x80000000" />
			</defaultParams>
		</sound>
'''


def kit_xml(sounds, fx=None):
    fx_attr = "" if fx is None else '\n\tlxrFx="' + "".join(f"{b:02X}" for b in fx) + '"'
    return ('<?xml version="1.0" encoding="UTF-8"?>\n'
            '<kit\n\tfirmwareVersion="c1.3.0"\n\tearliestCompatibleFirmware="4.1.0-alpha"\n'
            '\tlpfMode="24dB"\n\tmodFXType="none"' + fx_attr + '>\n'
            '\t<soundSources>\n' + "".join(sounds) + '\t</soundSources>\n'
            '\t<selectedDrumIndex>0</selectedDrumIndex>\n'
            '\t<defaultParams\n\t\treverbAmount="0x80000000"\n\t\tvolume="0x3851EB64"\n\t\tpan="0x00000000"\n'
            '\t\tlpfFrequency="0x7FFFFFFF"\n\t\tlpfResonance="0x80000000"\n\t\thpfFrequency="0x80000000"\n'
            '\t\thpfResonance="0x80000000" />\n'
            '</kit>\n')


def safe_name(name):
    name = re.sub(r"[^A-Za-z0-9 _\-+!#()]", "_", name).strip(" _")
    return name or "KIT"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lxr", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--kits-folder", default="Elixir Drums", help="folder inside KITS that holds the packs")
    ap.add_argument("packs", nargs="+", help='"Folder name=/path/with/.SND files"')
    a = ap.parse_args()
    conv = Converter(a.lxr)
    seen = {}
    report = []
    fx_kits = []
    total = 0
    for spec in a.packs:
        folder, root = spec.split("=", 1)
        files = []
        for dp, dn, fn in os.walk(root):
            dn[:] = sorted(d for d in dn if d != "__MACOSX")
            files += [os.path.join(dp, f) for f in sorted(fn) if f.upper().endswith(".SND") and not f.startswith("._")]
        outdir = os.path.join(a.out, "KITS", a.kits_folder, folder)
        os.makedirs(outdir, exist_ok=True)
        used = set()
        for path in files:
            raw = open(path, "rb").read()
            digest = hashlib.sha1(raw[8:]).hexdigest()
            name, params = read_snd(path, conv.t)
            if digest in seen:
                report.append(f"skip {os.path.relpath(path, root)} ({name}): same as {seen[digest]}")
                continue
            if not name or name.lower().startswith("init"):
                report.append(f"skip {os.path.relpath(path, root)} ({name!r}): an init kit")
                seen[digest] = name
                continue
            seen[digest] = f"{folder}/{name}"
            conv.notes = []
            sounds, dropped = [], []
            for row_name, voice, model, decay_par in ROWS:
                conv.samples = []
                patch, decay, tone, transpose, pan, drop = conv.row(params, voice, model, decay_par)
                drop += conv.samples
                fx_send = conv.b(params, f"PAR_AUDIO_OUT{voice + 1}") == 6  # the LXR's "FX" output
                sounds.append(sound_xml(row_name, patch, decay, tone, transpose, pan, model == "HIHAT", fx_send))
                dropped += [f"{row_name}: {d}" for d in drop]
            base = safe_name(name)
            fname, k = base, 2
            while fname.upper() in used:
                fname = f"{base} {k}"
                k += 1
            used.add(fname.upper())
            with open(os.path.join(outdir, fname + ".XML"), "w", newline="\r\n") as f:
                f.write(kit_xml(sounds, lxr_fx_bytes(conv, params)))
            total += 1
            extra = sorted(set(dropped)) + sorted(set(conv.notes))
            fx_type = conv.b(params, "PAR_FX_TYPE")
            routed = [VOICE_NAMES[v] for v in range(6) if conv.b(params, f"PAR_AUDIO_OUT{v + 1}") == 6]
            if routed and fx_type:
                fx_name = FX_NAMES[fx_type] if fx_type < len(FX_NAMES) else str(fx_type)
                if fx_type > 4:
                    extra.append(f"FX bus {fx_name} on {', '.join(routed)}: off in the LXR's own firmware, plays dry")
                fx_kits.append(f"{folder}/{fname}: {fx_name} on {', '.join(routed)}")
            report.append(f"{folder}/{fname}.XML  <- {os.path.relpath(path, root)}"
                          + "".join(f"\n      {e}" for e in extra))
    with open(os.path.join(a.out, "conversion-report.txt"), "w", newline="\r\n") as f:
        f.write("\n".join(report) + "\n")
    with open(os.path.join(a.out, "fx-kits.txt"), "w", newline="\r\n") as f:
        f.write("\n".join(fx_kits) + "\n")
    print(f"{total} kits written", file=sys.stderr)


if __name__ == "__main__":
    main()
