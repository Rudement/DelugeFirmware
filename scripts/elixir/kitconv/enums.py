"""Parse the LXR-02 firmware's enums: Parameters.h (PAR_*, the kit-file layout) and
MidiMessages.h (the CC / CC2 numbers the sound engine's parser switches on)."""
import re


def parse_enum_body(body):
    body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
    body = re.sub(r'//[^\n]*', '', body)
    vals, order, cur = {}, [], -1
    for tok in body.split(','):
        tok = tok.strip()
        if not tok:
            continue
        if '=' in tok:
            n, v = [x.strip() for x in tok.split('=', 1)]
            cur = vals[v] if v in vals else int(v, 0)
        else:
            n = tok
            cur += 1
        vals[n] = cur
        order.append((cur, n))
    return vals, order


def enum_after(text, pos):
    i = text.index('{', pos)
    j = text.index('}', i)
    return parse_enum_body(text[i + 1:j])


def par_enum(lxr):
    t = open(f"{lxr}/Core/Inc/Parameters.h").read()
    return enum_after(t, t.index('enum ParamEnums'))


def midi_enums(lxr):
    t = open(f"{lxr}/Core/Inc/Soundengine/MIDI/MidiMessages.h").read()
    # the two typedef'd enums: CC numbers (params 0..127) and CC2 numbers (params 128..)
    return [enum_after(t, m.start()) for m in re.finditer(r'typedef enum', t)]
