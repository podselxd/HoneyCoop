"""Appends the payload zip and a trailer to the launcher stub: python pack.py <stub.exe> <payload.zip> <version> <out.exe>"""
import struct
import sys

stub, payload, version, out = sys.argv[1:5]
data = open(payload, "rb").read()
v = version.encode("ascii")
assert len(v) < 32, "version too long"
with open(out, "wb") as f:
    f.write(open(stub, "rb").read())
    f.write(data)
    f.write(v.ljust(32, b"\0") + struct.pack("<Q", len(data)) + b"HCOOPPK1")
print(f"{out}: version {version}, payload {len(data)} bytes")
