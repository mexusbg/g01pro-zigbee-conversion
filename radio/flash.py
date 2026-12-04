"""Transfer a verified G01Pro ZS3L image through a local SSH tunnel."""

import argparse
import asyncio
import hashlib
from pathlib import Path
import socket
import time

from pygbl import parse_firmware_image
from universal_silabs_flasher.common import crc16_ccitt, pad_to_multiple
from universal_silabs_flasher.flasher import Flasher


BLOCK_SIZE = 128
ACK, NAK, CANCEL = b'\x06', b'\x15', b'\x18'


def load_image(path, expected_digest):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != expected_digest.lower():
        raise ValueError(f'SHA-256 mismatch for {path.name}')
    if parse_firmware_image(data).serialize() != data:
        raise ValueError(f'GBL validation failed for {path.name}')
    return data


async def radio_command(port, current_version=None):
    flasher = Flasher(device=f'socket://127.0.0.1:{port}')
    async with asyncio.timeout(16):
        async with flasher._connect_ezsp(115200) as radio:
            _, _, version = await radio.get_board_info()
            print(f'Radio replied: {version}')
            if current_version is None:
                return
            if str(version).split()[0] != current_version:
                raise RuntimeError(f'Expected the radio to be running {current_version}')
            try:
                async with asyncio.timeout(6):
                    result = await radio.launchStandaloneBootloader(mode=0x01)
            except TimeoutError:
                print('Bootloader launch timed out. Check for the Gecko menu before proceeding.')
                return
            if int(result[0]) != 0:
                raise RuntimeError(f'The radio declined bootloader launch: {result[0]}')
            print('Bootloader launch accepted')


class BootloaderLink:
    def __init__(self, connection):
        self.connection = connection
        self.buffer = bytearray()

    def receive(self, *markers, timeout):
        deadline = time.monotonic() + timeout
        while True:
            matches = [(self.buffer.find(marker), marker) for marker in markers]
            matches = [(index, marker) for index, marker in matches if index >= 0]
            if matches:
                index, marker = min(matches)
                del self.buffer[:index + len(marker)]
                return marker
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self.connection.settimeout(remaining)
            try:
                chunk = self.connection.recv(4096)
            except TimeoutError:
                break
            if not chunk:
                raise ConnectionError('The gateway closed the TCP connection')
            self.buffer.extend(chunk)
        raise TimeoutError(f'No {markers!r}. Last bytes: {bytes(self.buffer[-120:])!r}')

    def send(self, data):
        self.connection.settimeout(3)
        self.connection.sendall(data)

    def menu(self, option):
        self.send(b'\n')
        self.receive(b'Gecko Bootloader', timeout=10)
        self.receive(option, timeout=5)
        self.receive(b'BL > ', timeout=5)

    def transfer(self, packet):
        for _ in range(5):
            self.send(packet)
            try:
                reply = self.receive(ACK, NAK, CANCEL, timeout=3)
            except TimeoutError:
                continue
            if reply == ACK:
                return
            if reply == CANCEL:
                raise RuntimeError('The Gecko bootloader cancelled the transfer')
        raise TimeoutError('No Gecko acknowledgement after five attempts')

    def upload(self, payload):
        self.menu(b'1. upload gbl')
        self.send(b'1')
        self.receive(b'begin upload', timeout=5)
        self.receive(b'C', timeout=5)
        payload = pad_to_multiple(payload, BLOCK_SIZE, b'\xff')
        blocks = len(payload) // BLOCK_SIZE
        for index in range(blocks):
            start = index * BLOCK_SIZE
            block = payload[start:start + BLOCK_SIZE]
            number = (index + 1) & 255
            header = bytes((1, number, 255 - number))
            self.transfer(header + block + crc16_ccitt(block).to_bytes(2, 'big'))
            if (index + 1) % 256 == 0 or index + 1 == blocks:
                print(f'Gecko acknowledged {index + 1}/{blocks} blocks', flush=True)
        self.transfer(b'\x04')
        print('Gecko acknowledged end of transmission')
        # The WBRG1 bridge has truncated this exact message to the success prefix.
        status = self.receive(b'Serial upload comp', b'Serial upload abort', timeout=12)
        if status != b'Serial upload comp':
            raise RuntimeError('Gecko reported an aborted upload')
        print('Gecko reported upload completion. Run and probe to verify the application.')

    def run_application(self):
        self.menu(b'2. run')
        print('Gecko menu verified. Starting the radio.')
        self.send(b'2')
        time.sleep(2)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', type=int, default=38081, help='Local SSH tunnel port')
    operation = parser.add_subparsers(dest='operation', required=True)
    operation.add_parser('probe')
    operation.add_parser('run')
    enter = operation.add_parser('enter')
    enter.add_argument('--from-version', required=True, help='Expected running radio version')
    upload = operation.add_parser('upload')
    upload.add_argument('image', type=Path)
    upload.add_argument('--sha256', required=True)
    args = parser.parse_args()

    if args.operation in ('probe', 'enter'):
        asyncio.run(radio_command(args.port, getattr(args, 'from_version', None)))
        return

    payload = load_image(args.image, args.sha256) if args.operation == 'upload' else None
    with socket.create_connection(('127.0.0.1', args.port), timeout=5) as connection:
        connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        bootloader = BootloaderLink(connection)
        if payload is None:
            bootloader.run_application()
        else:
            bootloader.upload(payload)


if __name__ == '__main__':
    main()
