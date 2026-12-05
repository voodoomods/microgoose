# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The eFuse file `--emulate` gives Espressif's QEMU for the S3, and the
command line that hands it over; the build and flash image picoem gets for
the Pico 2 W. No emulator runs here."""
import csv

import pytest

import microgoose.core as mg

S3 = mg.TARGETS["s3"]["emulator"]


def field_bits(image: bytes, block: int, first: int, width: int) -> int:
    bits = int.from_bytes(image, "little") >> (mg.EFUSE_BLOCK_OFFSET[block] * 8 + first)
    return bits & ((1 << width) - 1)


def test_the_s3_image_is_a_blank_chip_but_for_its_block_version():
    image = mg.efuse_image(S3["efuse"]["fields"])
    assert len(image) == mg.EFUSE_IMAGE_SIZE == 1024
    # BLK_VERSION_MAJOR is BLOCK2 bits 128-129; BLOCK2 starts at byte 48.
    assert field_bits(image, 2, 128, 2) == 1
    assert image[64] == 0x01
    assert image[:64] == bytes(64) and image[65:] == bytes(1024 - 65)


def test_the_s3_image_leaves_mac_and_security_as_a_blank_chips():
    """Bit places from ESP-IDF 6.1's components/efuse/esp32s3/esp_efuse_table.csv."""
    image = mg.efuse_image(S3["efuse"]["fields"])
    assert field_bits(image, 0, 0, 32) == 0       # WR_DIS
    assert field_bits(image, 0, 32, 7) == 0       # RD_DIS
    assert field_bits(image, 0, 82, 3) == 0       # SPI_BOOT_CRYPT_CNT: flash encryption off
    assert field_bits(image, 0, 116, 1) == 0      # SECURE_BOOT_EN
    assert field_bits(image, 0, 161, 1) == 0      # DISABLE_BLK_VERSION_MAJOR
    assert field_bits(image, 1, 40, 48) == 0      # MAC
    assert field_bits(image, 1, 120, 3) == 0      # BLK_VERSION_MINOR
    assert field_bits(image, 1, 184, 2) == 0      # WAFER_VERSION_MAJOR


def test_blocks_sit_where_qemu_reads_them():
    # BLOCK0 and BLOCK1 are 6 words, BLOCK2 to BLOCK10 8 words, back to back.
    assert mg.EFUSE_BLOCK_OFFSET == (0, 24, 48, 80, 112, 144, 176, 208, 240, 272, 304)
    image = mg.efuse_image([("first", 1, 0, 8, 0xAB), ("last", 10, 255, 1, 1)])
    assert image[24] == 0xAB
    assert image[335] == 0x80
    assert sum(1 for b in image if b) == 2


def test_a_field_that_spans_bytes():
    image = mg.efuse_image([("f", 2, 4, 12, 0xABC)])
    assert image[48:50] == bytes([0xC0, 0xAB])


@pytest.mark.parametrize("field", [("too big", 2, 128, 2, 4),
                                   ("negative", 2, 128, 2, -1),
                                   ("past BLOCK0", 0, 190, 4, 1),
                                   ("past BLOCK2", 2, 255, 2, 1)])
def test_a_field_that_doesnt_fit_is_refused(field):
    with pytest.raises(ValueError, match=field[0]):
        mg.efuse_image([field])


def test_the_field_matches_esp_idfs_table():
    """The same field in the ESP-IDF PlatformIO installed, when it's there."""
    table = mg.PIO_HOME / "packages/framework-espidf/components/efuse/esp32s3/esp_efuse_table.csv"
    if not table.is_file():
        pytest.skip(f"no ESP-IDF at {table}")
    rows = {r[0].strip(): [c.strip() for c in r[1:4]]
            for r in csv.reader(table.read_text(encoding="utf-8").splitlines())
            if r and not r[0].startswith("#") and len(r) >= 4}
    name, block, first, width, _ = mg.S3_BLK_VERSION_MAJOR
    assert rows[name] == [f"EFUSE_BLK{block}", str(first), str(width)]


@pytest.fixture
def work(tmp_path, monkeypatch):
    monkeypatch.setattr(mg, "flash_image", lambda target: b"\xff" * 16)
    return tmp_path


def test_qemu_gets_the_s3s_efuse_file(work):
    cmd = mg._qemu_cmd("s3", S3, "qemu-system-xtensa", work, work / "s3.console.txt")
    assert (work / "s3.efuse.bin").read_bytes() == mg.efuse_image(S3["efuse"]["fields"])
    i = cmd.index("file=s3.efuse.bin,if=none,format=raw,id=efuse")
    assert cmd[i - 1] == "-drive"
    assert cmd[i + 1:i + 3] == ["-global", "driver=nvram.esp32s3.efuse,property=drive,value=efuse"]


def test_the_classic_esp32_keeps_qemus_default_efuses(work):
    spec = mg.TARGETS["esp32"]["emulator"]
    cmd = mg._qemu_cmd("esp32", spec, "qemu-system-xtensa", work, work / "esp32.console.txt")
    assert not any("efuse" in a for a in cmd)
    assert not (work / "esp32.efuse.bin").exists()


def test_the_pico_builds_its_uart_console_firmware_for_picoem():
    assert mg.pio_env("pico2w") == "pico2w"
    assert mg.pio_env("pico2w", emulate=True) == "pico2w_uart"
    assert mg.elf("pico2w", emulate=True).parent.name == "pico2w_uart"
    # targets whose emulator runs the board's own build keep its environment
    assert mg.pio_env("s3", emulate=True) == mg.TARGETS["s3"]["env"]


def test_picoem_gets_the_flash_image_by_a_path_in_work(work, monkeypatch):
    build = work / "build"
    build.mkdir()
    (build / "firmware.bin").write_bytes(b"\x00\x20\x08\x20image")
    monkeypatch.setattr(mg, "elf", lambda target, emulate=False: build / "firmware.elf")
    spec = mg.TARGETS["pico2w"]["emulator"]
    cmd = mg._picoem_cmd("pico2w", spec, "mg-picoem", work, work / "pico2w.console.txt")
    assert (work / "pico2w.flash.bin").read_bytes() == b"\x00\x20\x08\x20image"
    assert cmd[:4] == ["mg-picoem", "pico2w.flash.bin", "--console", "pico2w.console.txt"]
