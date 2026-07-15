# -*- coding: utf-8 -*-

import sys

# Récupération des arguments
source = sys.argv[1]       # ex: test_12.png
destination = sys.argv[2]  # ex: mjpeg_image_12.h

with open(source, "rb") as f:
    data = f.read()

with open(destination, "w") as out:
    out.write("#ifndef MJPEG_IMAGE_H\n#define MJPEG_IMAGE_H\n\n")
    out.write(f"static const unsigned char demo_jpeg[] = {{\n")
    for i in range(0, len(data), 16):
        chunk = data[i:i+16]
        out.write("  " + ", ".join(f"0x{b:02X}" for b in chunk) + ",\n")
    out.write("};\n\n")
    out.write(f"static const unsigned int demo_jpeg_len = {len(data)};\n\n")
    out.write("#endif\n")