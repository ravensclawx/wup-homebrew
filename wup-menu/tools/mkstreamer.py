#!/usr/bin/env python3
"""The Streamer (../streamer) built and put into the menu: build/streamer/streamer.wup, and streamer_app.S, which holds it
(menu/app.cfg's prebuild; the menu starts it with libwup's wup_exec_mem)."""
import os, sys, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import paths
sys.path.insert(0, os.path.join(paths.LIBWUP, 'tools'))
import wupbuild, wupack
out = os.path.join(paths.WUPMENU, 'build', 'streamer'); os.makedirs(out, exist_ok=True)
data = wupack.pack(*wupbuild.build_app(os.path.join(paths.WUPMENU, 'streamer')))
wup, s = os.path.join(out, 'streamer.wup'), os.path.join(out, 'streamer_app.S')
open(wup, 'wb').write(data)
text = '''/* tools/mkstreamer.py made it: the Streamer, %d bytes, CRC %08x */
    .section .rodata.streamer_wup, "a"
    .global streamer_wup, streamer_wup_size
    .balign 4
streamer_wup:
    .incbin "%s"
    .balign 4
streamer_wup_size:
    .word %d
''' % (len(data), zlib.crc32(data), wup.replace('\\', '/'), len(data))
if not os.path.exists(s) or open(s).read() != text: open(s, 'w').write(text)
