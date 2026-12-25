#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""StopWatch robot10 RAM badges. Use the ESP-IDF Python environment on macOS.

  python badge_usb.py status
  python badge_usb.py put 1 picture.bin
  python badge_usb.py clear 1

A picture has 256 little-endian RGB565 palette entries then 240 x 240 indices.
No firmware, persistent settings or flash files are written.
"""
import argparse
import os
from pathlib import Path
import re
import stat
import sys
import time
import zlib

USB_ID = (0x303A, 0x1001)
FIRMWARE = b'1.0.0+gc1e974ef.robot10'
SIZE = 512 + 240 * 240
BLOCKS = 128
STEP = SIZE // BLOCKS
assert BLOCKS * STEP == SIZE


class BadgeError(Exception):
    pass


def require_usb(ports, expected=None):
    found = [x.device for x in ports if (x.vid, x.pid) == USB_ID]
    if (len(found) != 1 or not re.fullmatch(r"/dev/cu[.]usbmodem[A-Za-z0-9._]+", found[0])
            or (expected is not None and found[0] != expected)):
        raise BadgeError('StopWatch のUSB接続先を特定できません。対象の1台だけを接続してください。')
    return found[0]


def exchange(link, command, prefix):
    # Uppercase hex keeps all image bytes inside one console command.
    frame = b'>' + command + b'\n'
    if len(frame) >= 1024 or link.write(frame) != len(frame):
        raise BadgeError('USB送信が中断されました。')
    until = time.monotonic() + 3.0
    while time.monotonic() < until:
        raw = link.read_until(b'\n', size=256)
        if raw.startswith(prefix) and raw.endswith(b'\n'):
            return raw.rstrip(b'\r\n')
        # Discard unrelated serial traffic. Never print or persist device logs.
    raise BadgeError('応答を確認できません。接続を確認して status で再確認してください。')


def transfer(link, action, slot=None, data=None):
    if action not in ('put', 'clear', 'status'):
        raise BadgeError('操作を指定してください。')
    if action != 'status' and (type(slot) is not int or slot not in (1, 2, 3)):
        raise BadgeError('画像枠は 1、2、3 のいずれかです。')
    if action == 'put' and (not isinstance(data, bytes) or len(data) != SIZE):
        raise BadgeError('画像の形式が違います。58,112バイトの専用画像を指定してください。')

    if exchange(link, b'version', b'@version ') != b'@version ' + FIRMWARE:
        raise BadgeError('専用ファームウェア robot10 を確認できません。')
    ready = exchange(link, b'B5?', b'@B5 READY ')
    match = re.fullmatch(rb'@B5 READY ' + re.escape(FIRMWARE) + rb' ([0-7]) ([0-9A-F]{8})', ready)
    if not match or match[2] == b'00000000':
        raise BadgeError('専用のUSB転送機能を確認できません。')
    mask, token = int(match[1]), match[2]
    if action == 'status':
        return mask

    def request(body, expected):
        prefix = b'@B5 ' + token + b' '
        reply = exchange(link, b'B5=' + token + body, prefix)
        if reply == prefix + expected:
            return
        errors = {b'RAM': '本体の空きメモリが足りません。',
                  b'BUSY': '画面の更新中です。少し待って再度お試しください。',
                  b'CRC': '受信データが一致しません。元の画像を維持しました。'}
        raise BadgeError(errors.get(reply[len(prefix):].split(b' ', 1)[0],
                                    '転送を確認できません。status で状態を確認してください。'))

    if action == 'clear':
        request(f'C{slot}'.encode(), b'CLEAR 0')
        return mask & ~(1 << (slot - 1))

    try:
        request(f'B{slot}{zlib.crc32(data):08X}'.encode(), b'OK 0')
        for i in range(BLOCKS):
            piece = data[i * STEP:(i + 1) * STEP].hex().upper().encode()
            request(f'D{i:02X}'.encode() + piece, f'OK {i + 1}'.encode())
        request(b'E', f'DONE {BLOCKS}'.encode())
    except (BadgeError, KeyboardInterrupt, OSError):
        # Drop an in-progress upload if the wire still works. A fresh B5?
        # also discards any abandoned staging buffer, e.g. after an unplug.
        try:
            link.write(b'>B5=' + token + b'X\n')
        except (KeyboardInterrupt, OSError):
            pass
        raise
    return mask | (1 << (slot - 1))


def main():
    parser = argparse.ArgumentParser(description='StopWatch robot10 の一時画像をUSBで設定します。再起動で消えます。')
    commands = parser.add_subparsers(dest='action', required=True)
    commands.add_parser('status', help='一時画像が入っている枠を確認')
    for name in ('put', 'clear'):
        cmd = commands.add_parser(name, help='画像を設定' if name == 'put' else '一時画像を消去')
        cmd.add_argument('slot', type=int, choices=(1, 2, 3))
        if name == 'put':
            cmd.add_argument('picture', type=Path)
    args = parser.parse_args()
    data = None
    if args.action == 'put':
        if not args.picture.is_file() or args.picture.stat().st_size != SIZE:
            raise BadgeError('58,112バイトの専用画像を指定してください。')
        with args.picture.open('rb') as fp:
            data = fp.read(SIZE + 1)

    if sys.platform != 'darwin':
        raise BadgeError('この転送ツールはMac専用です。')
    import serial
    from serial.tools.list_ports import comports
    port = require_usb(comports())
    if not stat.S_ISCHR(os.lstat(port).st_mode):
        raise BadgeError('USBポートを確認できません。')
    with serial.Serial(port=None, baudrate=115200, timeout=0.25, write_timeout=2.0, exclusive=True) as link:
        link.port = port
        link.dtr = False
        link.rts = False
        link.open()
        require_usb(comports(), port)
        link.reset_input_buffer()
        mask = transfer(link, args.action, getattr(args, 'slot', None), data)
    print('一時画像の設定状況（再起動で初期状態に戻ります）')
    for i in range(3):
        print(f"枠 {i + 1}　{'設定済み' if mask & (1 << i) else '初期状態'}")


if __name__ == '__main__':
    try:
        main()
    except BadgeError as exc:
        sys.exit(str(exc))
    except ImportError:
        sys.exit('ESP-IDF の Python 環境を使用してください。')
    except OSError:
        sys.exit('画像またはUSBを開けません。接続先や他のモニターを確認してください。')
    except KeyboardInterrupt:
        sys.exit('中断しました。status で状態を確認してください。')
