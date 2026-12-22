#!/usr/bin/env python3
# Writes stripped/<name> for every Photoshop file in this directory:
#
#   python3 Tests/fixtures/layered/app-saved/make-stripped-fixtures.py
#
# A stripped copy is the same file with the version info resource's "has real merged data" byte
# cleared, so the reader ignores the stored composite and flattens the layers instead. Nothing
# else changes: the copy is never composited here, so the stored composite stays the only
# reference the flatten is compared with.
import os
import struct
import sys

VERSION_INFO = 0x0421


def stripped(data, name):
    if data[:4] != b"8BPS":
        raise ValueError(name + " is not a Photoshop file")
    offset = 26
    (mode_length,) = struct.unpack_from(">I", data, offset)
    offset += 4 + mode_length
    (resources_length,) = struct.unpack_from(">I", data, offset)
    offset += 4
    end = offset + resources_length
    while offset + 12 <= end:
        (resource_id,) = struct.unpack_from(">H", data, offset + 4)
        name_length = data[offset + 6]
        offset += 7 + name_length + ((name_length + 1) % 2)
        (size,) = struct.unpack_from(">I", data, offset)
        offset += 4
        if resource_id == VERSION_INFO and size >= 5:
            out = bytearray(data)
            out[offset + 4] = 0
            return bytes(out)
        offset += size + (size & 1)
    raise ValueError(name + " has no version info resource, so its composite cannot be stripped")


def main(directory):
    os.makedirs(os.path.join(directory, "stripped"), exist_ok=True)
    for name in sorted(os.listdir(directory)):
        if os.path.splitext(name)[1].lower() not in (".psd", ".psb"):
            continue
        with open(os.path.join(directory, name), "rb") as f:
            data = f.read()
        with open(os.path.join(directory, "stripped", name), "wb") as f:
            f.write(stripped(data, name))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__)))
