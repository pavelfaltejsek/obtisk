#!/usr/bin/env python3
"""Read the S3 UART log: serlog.py <port> <seconds> [--reset] [line to send]"""
import fcntl, os, struct, sys, termios, time

port, secs = sys.argv[1], float(sys.argv[2])
args = sys.argv[3:]
reset = "--reset" in args
line = " ".join(a for a in args if a != "--reset")
fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
a = termios.tcgetattr(fd)
a[4] = a[5] = termios.B115200
a[0] = a[1] = a[3] = 0
a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
termios.tcsetattr(fd, termios.TCSANOW, a)
TIOCMBIS, TIOCMBIC, DTR, RTS = 0x8004746C, 0x8004746B, 0x002, 0x004
fcntl.ioctl(fd, TIOCMBIC, struct.pack("I", DTR))
if reset:  # RTS drives EN on the DevKitC auto-reset circuit
    fcntl.ioctl(fd, TIOCMBIS, struct.pack("I", RTS))
    time.sleep(0.15)
fcntl.ioctl(fd, TIOCMBIC, struct.pack("I", RTS))
if line:
    time.sleep(2.5)  # opening the port resets the board - let it boot and enumerate USB
    os.write(fd, (line + "\n").encode())
end, buf = time.time() + secs, b""
while time.time() < end:
    try:
        buf += os.read(fd, 4096)
    except BlockingIOError:
        time.sleep(0.05)
print(buf.decode(errors="replace"))
