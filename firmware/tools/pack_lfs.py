import os, sys
from littlefs import LittleFS
data_dir, out, part_size = sys.argv[1], sys.argv[2], int(sys.argv[3], 0)
block_size = 4096
block_count = part_size // block_size
fs = LittleFS(block_size=block_size, block_count=block_count,
              read_size=128, prog_size=128, cache_size=512, lookahead_size=128)
for fn in sorted(os.listdir(data_dir)):
    p = os.path.join(data_dir, fn)
    if not os.path.isfile(p):
        continue
    with open(p, 'rb') as f:
        data = f.read()
    with fs.open('/' + fn, 'wb') as ff:
        ff.write(data)
    print(f"  + /{fn} ({len(data)} B)")
img = bytes(fs.context.buffer)
with open(out, 'wb') as f:
    f.write(img)
print(f"image: {out}  size={len(img)} ({block_count} blocks x {block_size})")
