"""Verify the Realtek single-application OTA wrapper against its raw payload."""

import hashlib
import struct
import sys
from pathlib import Path


FLASH_SECTOR_SIZE = 4096


def read_payload(ota):
    package = ota.read_bytes()
    version, count, kind, header_size, checksum, size, offset, _ = struct.unpack_from("<II4s5I", package)
    if (version, count, kind, header_size, offset) != (0xFFFFFFFF, 1, b"OTA1", 24, 32):
        raise ValueError(f"{ota.name} does not contain a single Realtek application image")
    image = package[offset:]
    if size != len(image) or not image.startswith(b"81958711") or not FLASH_SECTOR_SIZE < size <= 0x100000:
        raise ValueError(f"{ota.name} has an invalid application signature or size")
    if sum(image) & 0xFFFFFFFF != checksum:
        raise ValueError(f"{ota.name} failed the Realtek payload checksum")
    return image


def verify(ota, raw):
    image = read_payload(ota)
    if image != raw.read_bytes():
        raise ValueError(f"{ota.name} does not match {raw.name}")
    size = len(image)
    print(f"{ota.name}: one verified application payload, {size} bytes")
    return image


def write_rollback_header(path, images):
    def array(name, data):
        rows = [", ".join(f"0x{byte:02x}" for byte in data[i:i + 16]) for i in range(0, len(data), 16)]
        return f"static const unsigned char {name}[] = {{\n    " + ",\n    ".join(rows) + "\n};\n"

    header = """typedef struct {
    unsigned int size;
    const unsigned char *sector;
    const unsigned char *body_sha256;
} g01pro_previous_image_t;
"""
    entries = []
    for index, image in enumerate(images):
        sector_name = f"g01pro_previous_sector_{index}"
        digest_name = f"g01pro_previous_body_sha256_{index}"
        header += array(sector_name, image[:FLASH_SECTOR_SIZE])
        header += array(digest_name, hashlib.sha256(image[FLASH_SECTOR_SIZE:]).digest())
        entries.append(f"    {{ {len(image)}u, {sector_name}, {digest_name} }},")
    header += "static const g01pro_previous_image_t g01pro_previous_images[] = {\n"
    header += "\n".join(entries) + "\n};\n"
    path.write_text(header, encoding="ascii")


if __name__ == "__main__":
    image = verify(Path(sys.argv[1]), Path(sys.argv[2]))
    if len(sys.argv) > 3:
        images = [image]
        prior_images = sys.argv[4:]
        if len(prior_images) % 2:
            raise SystemExit("Expected a SHA-256 for each prior OTA file")
        for ota_path, expected_sha256 in zip(prior_images[::2], prior_images[1::2]):
            prior_ota = Path(ota_path)
            if hashlib.sha256(prior_ota.read_bytes()).hexdigest() != expected_sha256:
                raise ValueError(f"Unexpected checksum for {prior_ota.name}")
            images.append(read_payload(prior_ota))
        write_rollback_header(Path(sys.argv[3]), images)
