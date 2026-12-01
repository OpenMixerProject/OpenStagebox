"""Loopback TCP transport for the same freestanding OCP.1 device as the S16 target."""
import argparse
import asyncio
import ctypes as c
from pathlib import Path


async def serve(port):
    lib = c.CDLL(str(Path(__file__).resolve().parent / 'build/lib-s16-oca.so'))
    lib.s16_oca_pdu.argtypes = (c.c_void_p, c.c_size_t, c.c_void_p, c.c_size_t)
    lib.s16_oca_pdu.restype = c.c_size_t
    lib.s16_oca_poll.argtypes = (c.c_uint32,)
    lib.s16_oca_reset()
    loop = asyncio.get_running_loop()

    async def client(reader, writer):
        out = c.create_string_buffer(4096)
        try:
            while True:
                header = await reader.readexactly(7)
                size = int.from_bytes(header[3:7], 'big') + 1
                if header[0] != 0x3b or not 1 <= int.from_bytes(header[1:3], 'big') <= 4 or not 10 <= size <= 4096:
                    break
                frame = header + await reader.readexactly(size - len(header))
                length = lib.s16_oca_pdu(frame, size, out, len(out))
                if length:
                    writer.write(out.raw[:length])
                    await writer.drain()
        except (asyncio.IncompleteReadError, ConnectionError):
            pass
        finally:
            writer.close()

    async with await asyncio.start_server(client, '127.0.0.1', port) as server:
        print('S16 OCP.1 simulation on 127.0.0.1:%d' % server.sockets[0].getsockname()[1], flush=True)
        while True:
            lib.s16_oca_poll(int(loop.time() * 1000))
            await asyncio.sleep(.01)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', type=int, default=65000)
    asyncio.run(serve(parser.parse_args().port))
