#!/usr/bin/env python3
"""Builds montador.html: embeds the base .nds (empty ROM slot stripped) and core.js."""
import base64, sys
base_path, out_path = sys.argv[1], sys.argv[2]
here = __file__.rsplit('/', 1)[0]
d = open(base_path, 'rb').read()
magic = b'ORDS_ROMSLOT_v1\0'
off = d.find(magic); assert off > 0 and d.count(magic) == 1
slot_len = 32 + 0x200000 + 512
assert not any(d[off + 16:off + slot_len]), 'slot not empty'
pre, suf = d[:off], d[off + slot_len:]
html = open(here + '/template.html', encoding='utf-8').read()
core = open(here + '/core.js', encoding='utf-8').read().replace("if (typeof module !== 'undefined') module.exports", "if (false) module.exports")
rep = {'/*__CORE__*/': core, '/*__PRE__*/': base64.b64encode(pre).decode(), '/*__SUF__*/': base64.b64encode(suf).decode(),
       '/*__OFF__*/0': str(off), '/*__LEN__*/0': str(slot_len), '/*__TOTAL__*/0': str(len(d))}
for k, v in rep.items():
    assert html.count(k) == 1, k
    html = html.replace(k, v)
open(out_path, 'w', encoding='utf-8').write(html)
print('ok', out_path, len(html), 'bytes; slot', hex(off), 'pre', len(pre), 'suf', len(suf))
