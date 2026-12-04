"""Check that a GBL3 writes only the G01Pro application flash region."""

import struct
import sys
import zlib
from pathlib import Path


HEADER = 0x03A617EB
APPLICATION = 0xF40A0AF4
PROGRAM = 0xFD0303FD
END = 0xFC0404FC
APP_START, NVM_START = 0x4000, 0xB6000
CRC_RESIDUE = 0x2144DF1C


def verify(path):
    image = path.read_bytes()
    if zlib.crc32(image) != CRC_RESIDUE:
        raise ValueError(f"Invalid GBL CRC in {path.name}")

    tags = []
    ranges = []
    offset = 0
    while offset < len(image):
        tag, size = struct.unpack_from("<II", image, offset)
        start = offset + 8
        offset = start + size
        if offset > len(image):
            raise ValueError(f"Truncated GBL tag in {path.name}")
        tags.append(tag)
        if tag == HEADER and (size != 8 or struct.unpack_from("<II", image, start) != (0x03000000, 0)):
            raise ValueError(f"Expected a plain GBL3 header in {path.name}")
        if tag == APPLICATION and size != 28:
            raise ValueError(f"Unexpected application information in {path.name}")
        if tag == PROGRAM:
            if size <= 4:
                raise ValueError(f"Empty application data in {path.name}")
            address, = struct.unpack_from("<I", image, start)
            end = address + size - 4
            if not APP_START <= address < end <= NVM_START:
                raise ValueError(f"Program range {address:#x}–{end:#x} is outside application flash")
            ranges.append((address, end))
        if tag == END and size != 4:
            raise ValueError(f"Unexpected end tag in {path.name}")

    if len(tags) < 4 or tags[:2] != [HEADER, APPLICATION] or tags[-1] != END:
        raise ValueError(f"Unexpected GBL tag sequence in {path.name}")
    if any(tag != PROGRAM for tag in tags[2:-1]):
        raise ValueError(f"Unexpected upgrade or metadata tag in {path.name}")
    first_address = min(start for start, _ in ranges)
    if first_address != APP_START:
        raise ValueError(f"Unexpected application start at {first_address:#x}")

    last_address = max(end for _, end in ranges) - 1
    print(f"{path.name}: valid GBL3 CRC, application writes {first_address:#07x}–{last_address:#07x}")


if __name__ == "__main__":
    for argument in sys.argv[1:]:
        verify(Path(argument))
