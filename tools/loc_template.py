"""Russian translation templates (#43): writes the game's English text files (.int), embedded in
System\\Common.lin, to a folder, as UTF-8 with BOM, ready to translate. Copy translated files into
game\\Localization\\RUS (same names; untranslated lines can stay English or be deleted). The files
come from your own game copy; do not share or commit them.

    python tools/loc_template.py <game dir> <output dir> [--all-languages]

--all-languages also writes the French, German, Spanish and Italian files (<name>.fra etc.).
"""
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lin_inflate import inflate  # noqa: E402

NAME = re.compile(rb"(?:[ -~]\x00){3,80}\.\x00[a-zA-Z]\x00[a-zA-Z]\x00[a-zA-Z]\x00")


def text_files(data):
    """(name, bytes) for each text file in an inflated Common.lin."""
    first = data.find("Core.int".encode("utf-16-le"))
    if first < 0:
        raise SystemExit("no text file table (Core.int) in Common.lin")
    names = [(m.start(), m.group().decode("utf-16-le")) for m in NAME.finditer(data, first - 2, first + 0x10000)]
    # The table ends where the first file starts: an 8-byte big-endian header (offset, length).
    end = names[-1][0] + 2 * len(names[-1][1])
    p = next((q for q in range(end, end + 8) if data[q + 8:q + 9] == b"[" or data[q + 8:q + 10] == b"\xff\xfe"), None)
    if p is None:
        raise SystemExit("text file table layout not recognised")
    for _, name in names:
        _, length = struct.unpack_from(">II", data, p)
        if p + 8 + length > len(data):
            raise SystemExit(f"text file {name}: bad length {length}")
        yield name, data[p + 8:p + 8 + length]
        p += 8 + length


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(args) != 2:
        raise SystemExit(__doc__)
    game, out = args
    lin = os.path.join(game, "System", "Common.lin")
    if not os.path.isfile(lin):
        lin = os.path.join(game, "game", "System", "Common.lin")
    with open(lin, "rb") as f:
        data = inflate(f.read())
    os.makedirs(out, exist_ok=True)
    count = 0
    for name, body in text_files(data):
        ext = name.rsplit(".", 1)[1].lower()
        if ext != "int" and "--all-languages" not in sys.argv:
            continue
        text = body[2:].decode("utf-16-le") if body[:2] == b"\xff\xfe" else body.decode("cp1252")
        with open(os.path.join(out, name), "w", encoding="utf-8-sig", newline="") as f:
            f.write(text)
        count += 1
    print(f"{count} files written to {out}")


if __name__ == "__main__":
    main()
