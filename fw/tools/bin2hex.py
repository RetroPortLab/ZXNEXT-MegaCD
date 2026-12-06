#!/usr/bin/env python3
"""bin2hex.py in.bin out.hex words  ->  $readmemh file, one LE 32-bit word per line"""
import sys
data = open(sys.argv[1], 'rb').read()
words = int(sys.argv[3])
if len(data) > words * 4:
    sys.exit(f"firmware too big: {len(data)} > {words*4}")
data += bytes(words * 4 - len(data))
with open(sys.argv[2], 'w') as f:
    for i in range(0, len(data), 4):
        f.write('%08x\n' % int.from_bytes(data[i:i+4], 'little'))
