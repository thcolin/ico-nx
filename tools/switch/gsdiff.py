#!/usr/bin/env python3
"""gsdiff.py <reference> <image> [difference.png] [threshold=16]

Mean absolute error (0..255), share of the pixels with a channel over the threshold, largest
difference, and signed mean bias. The picture written stacks the reference, the image and the
difference times 4."""
import sys
import numpy as np
from PIL import Image

ref, img = (Image.open(p).convert('RGB') for p in sys.argv[1:3])
if img.size != ref.size:
    img = img.resize(ref.size, Image.BOX)
a, b = np.asarray(ref, np.int16), np.asarray(img, np.int16)
d = np.abs(a - b)
limit = int(sys.argv[4]) if len(sys.argv) > 4 else 16
print(f'mean {d.mean():.2f}  over {limit}: {(d.max(2) > limit).mean() * 100:.2f} %  max {d.max()}  bias {(b - a).mean():+.2f}')
if len(sys.argv) > 3 and sys.argv[3] != '-':
    out = np.concatenate([a, b, np.minimum(d * 4, 255)], 0).astype(np.uint8)
    Image.fromarray(out).save(sys.argv[3])
