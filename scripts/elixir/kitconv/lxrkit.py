"""Read LXR-02 kit files (.SND): 8-byte name, then one byte per sound parameter, in the order
of Parameters.h. Values are exactly what the LXR front panel stores and sends to its engine."""
import re
from enums import par_enum

VOICES = ["Drum 1", "Drum 2", "Drum 3", "Snare", "Cymbal", "Hi-hat"]


class LxrTables:
    def __init__(self, lxr):
        self.par, order = par_enum(lxr)
        self.num_params = self.par["END_OF_SOUND_PARAMETERS"]
        self.name_of = {}
        for v, n in order:
            self.name_of.setdefault(v, n)
        # modTargets: index -> parameter number (Cc2Text.c, in its own order)
        src = open(f"{lxr}/Core/Src/menu/Cc2Text.c", encoding="latin-1").read()
        body = src[src.index("const ModTarg modTargets[]"):]
        body = body[:body.index("};")]
        body = re.sub(r"//[^\n]*", "", body)
        self.mod_targets = [self.par[p] for p in re.findall(r"\{\s*\w+\s*,\s*(PAR_\w+)\s*\}", body)]
        # which LXR voice (0..5) each parameter belongs to, from modTargetVoiceOffsets
        offs = re.findall(r"\{\s*(\d+)\s*,\s*(\d+)\s*\}", src[src.index("modTargetVoiceOffsets[6]"):][:400])
        self.voice_of_param = {}
        for voice, (a, b) in enumerate(offs):
            for i in range(int(a), int(b) + 1):
                p = self.mod_targets[i]
                if self.name_of[p].startswith("PAR_FX_"):
                    continue  # the FX bus parameters are listed under every voice
                self.voice_of_param[p] = voice

    def p(self, name):
        return self.par[name]


def read_snd(path, t):
    data = open(path, "rb").read()
    if len(data) < 8 + 1:
        raise ValueError(f"{path}: too short")
    name = data[:8].split(b"\0")[0].decode("latin-1").strip()
    params = list(data[8:8 + t.num_params])
    params += [0] * (t.num_params - len(params))  # the LXR zero-fills a short file
    # the LXR normalises out-of-range mod targets the same way when it loads a kit
    for i in range(6):
        for base in ("PAR_VEL_DEST_1", "PAR_TARGET_LFO1"):
            if params[t.p(base) + i] >= len(t.mod_targets):
                params[t.p(base) + i] = 0
    return name, params
