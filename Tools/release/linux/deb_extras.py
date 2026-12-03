#!/usr/bin/env python3
"""The Debian-only files of the zamin .deb, written into CPack's staging folder (cmake/CPackDebian.cmake):

    deb_extras.py --stage <staging root> --version V --license LICENSE [--date "Thu, 03 Dec 2026 10:00:00 +0000"]

  usr/share/doc/zamin/copyright      the machine-readable copyright file (the engine's MIT licence; the bundled
                                     components' licences are /opt/zamin/THIRD_PARTY_LICENSES)
  usr/share/doc/zamin/changelog.gz   a one-entry Debian changelog (gzip -9, no time stamp in the header)
  usr/share/man/man1/*.1.gz          the manual pages of Tools/release/linux/man (--man)
Standard library only.
"""
import argparse
import email.utils
import gzip
import os
import re

HOMEPAGE = "https://github.com/abbosjon-dev/Zamin-Game-Engine"


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--stage", required=True)
    p.add_argument("--version", required=True)
    p.add_argument("--license", required=True)
    p.add_argument("--maintainer", default="Zamin Engine <abbosjon-dev@users.noreply.github.com>")
    p.add_argument("--date", default=email.utils.formatdate(usegmt=False, localtime=False))
    p.add_argument("--man", help="a folder of manual pages (*.1)")
    a = p.parse_args()
    doc = os.path.join(a.stage, "usr", "share", "doc", "zamin")
    os.makedirs(doc, exist_ok=True)
    text = open(a.license, encoding="utf-8").read()
    holder = re.search(r"Copyright \(c\) (.+)", text)
    body = "\n".join(" " + (line if line.strip() else ".") for line in text.strip().splitlines()[2:]).replace(" \n", "\n")
    with open(os.path.join(doc, "copyright"), "w", encoding="utf-8") as f:
        f.write("Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/\n"
                "Upstream-Name: Zamin Engine\n"
                f"Source: {HOMEPAGE}\n"
                "Comment: The third-party components compiled into the engine, with their licence texts, are listed in\n"
                " /opt/zamin/THIRD_PARTY_LICENSES.\n\n"
                "Files: *\n"
                f"Copyright: {holder.group(1).strip() if holder else 'Zamin Engine contributors'}\n"
                "License: MIT\n" + body + "\n")
    os.chmod(os.path.join(doc, "copyright"), 0o644)
    entry = (f"zamin ({a.version}) unstable; urgency=medium\n\n"
             f"  * Zamin Engine {a.version}; the full history is the project's CHANGELOG.md.\n\n"
             f" -- {a.maintainer}  {a.date}\n")
    path = os.path.join(doc, "changelog.gz")
    with open(path, "wb") as raw:
        with gzip.GzipFile(filename="", mode="wb", fileobj=raw, compresslevel=9, mtime=0) as z:
            z.write(entry.encode())
    os.chmod(path, 0o644)
    if a.man:
        man = os.path.join(a.stage, "usr", "share", "man", "man1")
        os.makedirs(man, exist_ok=True)
        for name in sorted(os.listdir(a.man)):
            if name.endswith(".1"):
                out = os.path.join(man, name + ".gz")
                with open(out, "wb") as raw:
                    with gzip.GzipFile(filename="", mode="wb", fileobj=raw, compresslevel=9, mtime=0) as z:
                        z.write(open(os.path.join(a.man, name), "rb").read())
                os.chmod(out, 0o644)
    print(f"deb extras: {doc}/copyright, changelog.gz")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
