#!/usr/bin/env python3
"""Read and set OpenStagebox S16 preamps over AES70/OCP.1 UDP."""

import argparse
import socket
import struct
import sys
import time


# Firmware object bases: desired gain, desired 48 V, applied gain, applied 48 V.
GAIN, PHANTOM, GAIN_APPLIED, PHANTOM_APPLIED = 1000, 1016, 1032, 1048
PDU = struct.Struct('!BHIBH')
RESPONSE = struct.Struct('!IIBB')
STATUS = {2: 'device error', 5: 'unknown object', 6: 'bad parameter',
          7: 'out of range', 8: 'not implemented', 11: 'unknown method'}


class OcpError(Exception):
    pass


class S16:
    def __init__(self, sock):
        self.sock = sock
        self.handle = 0

    def call(self, obj, value=None, results=0):
        self.handle += 1
        setting = value is not None
        command = struct.pack('!IIIHHB', 17 + setting, self.handle, obj,
                              5, 2 if setting else 1, int(setting))
        if setting:
            command += bytes([value])
        request = PDU.pack(0x3b, 1, len(command) + 9, 1, 1) + command
        for _ in range(2):
            self.sock.send(request)  # Exact retry; the firmware replays the result.
            deadline = time.monotonic() + 0.4
            while (remaining := deadline - time.monotonic()) > 0:
                self.sock.settimeout(remaining)
                try:
                    reply = self.sock.recv(2048)
                except socket.timeout:
                    break
                if len(reply) < 20 or PDU.unpack_from(reply) != (0x3b, 1, len(reply) - 1, 3, 1):
                    continue
                size, handle, status, count = RESPONSE.unpack_from(reply, 10)
                if handle != self.handle:
                    continue
                if size != len(reply) - 10 or (status and (count or len(reply) != 20)):
                    raise OcpError(f'malformed response from object {obj}')
                if status:
                    raise OcpError(f'object {obj}: {STATUS.get(status, "AES70 status " + str(status))}')
                if count != results or len(reply) != 20 + results:
                    raise OcpError(f'unexpected result from object {obj}')
                return reply[20:]
        raise OcpError(f'no reply for object {obj}' + ('; write outcome unknown' if setting else ''))

    def read(self, channel):
        offset = channel - 1
        gain, minimum, maximum = self.call(GAIN + offset, results=3)
        phantom, = self.call(PHANTOM + offset, results=1)
        applied, _, _ = self.call(GAIN_APPLIED + offset, results=3)
        applied_phantom, = self.call(PHANTOM_APPLIED + offset, results=1)
        return (f'{channel:>2}    {gain:>2} ({minimum}–{maximum})    {applied:>2}'
                f'       {"on" if phantom else "off":<3}           {"on" if applied_phantom else "off"}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('host', help='S16 IPv4 address or S16-xxxx.local hostname')
    parser.add_argument('--port', type=int, default=65000)
    commands = parser.add_subparsers(dest='command', required=True)
    status = commands.add_parser('status', help='read desired and firmware-applied settings')
    status.add_argument('input', type=int, choices=range(1, 17), nargs='?', metavar='INPUT')
    gain = commands.add_parser('gain', help='set gain as a firmware step, not dB')
    gain.add_argument('input', type=int, choices=range(1, 17), metavar='INPUT')
    gain.add_argument('step', type=int, choices=range(20), metavar='STEP')
    phantom = commands.add_parser('phantom', help='switch 48 V for one input')
    phantom.add_argument('input', type=int, choices=range(1, 17), metavar='INPUT')
    phantom.add_argument('state', choices=('on', 'off'))
    phantom.add_argument('--confirm-48v', action='store_true', help='required when enabling 48 V')
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error('--port must be in 1–65535')
    if args.command == 'phantom' and args.state == 'on' and not args.confirm_48v:
        parser.error('enabling 48 V requires --confirm-48v; check what is connected first')

    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.connect((args.host, args.port))
            s16 = S16(sock)
            if args.command == 'gain':
                s16.call(GAIN + args.input - 1, args.step)
            elif args.command == 'phantom':
                s16.call(PHANTOM + args.input - 1, int(args.state == 'on'))
            print(' In   Gain (range)  Applied   48 V desired  Applied')
            for channel in (args.input,) if args.input else range(1, 17):
                print(s16.read(channel))
    except (OSError, OcpError) as exc:
        print(f'{args.host}:{args.port}: {exc}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
