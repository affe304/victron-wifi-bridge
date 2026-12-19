#!/usr/bin/env python3
"""index.html + ocr.js + ocr_net.js -> ../src/web_ui.h (gzip)"""
import gzip, os
D = os.path.dirname(os.path.abspath(__file__))
rd = lambda n: open(os.path.join(D, n), encoding="utf8").read()
def page():
    js = "\n".join(l for l in rd("ocr.js").splitlines() if not l.strip().startswith("//"))
    return rd("index.html").replace("/*OCR*/", js + "\n" + rd("ocr_net.js"))
if __name__ == "__main__":
    z = gzip.compress(page().encode(), 9, mtime=0)
    rows = ["  " + ",".join(str(b) for b in z[i:i + 24]) for i in range(0, len(z), 24)]
    open(os.path.join(D, "../src/web_ui.h"), "w").write(
        "// Made by web/build_web.py from web/index.html. Do not edit.\n#pragma once\n#include <Arduino.h>\n"
        "static const uint8_t INDEX_GZ[] PROGMEM = {\n" + ",\n".join(rows) + "};\n")
    print(len(page()), "->", len(z), "bytes")
