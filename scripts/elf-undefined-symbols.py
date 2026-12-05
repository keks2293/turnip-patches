#!/usr/bin/env python3
"""List undefined dynamic symbols of an ELF64 shared object, with no binutils needed.

Used to answer "is this code path compiled into the library we ship?" when the path reaches
outside the library: a driver built for Android must import `__system_property_get` to read
`debug.mesa.tu.debug`, and one built for Linux must not. `nm -D` says the same thing but is not
installed here, and a `strings` search is not the same thing at all - the name of a function can
sit in a binary that never calls it. This reads `.dynsym` and reports the binding and the section
index, so `UND` means the loader has to resolve it, which only happens if someone calls it.

Usage:
  scripts/elf-undefined-symbols.py out/android-both-sdk36/libvulkan_freedreno.so
  scripts/elf-undefined-symbols.py lib.so --want __system_property_get --want __android_log_write
  scripts/elf-undefined-symbols.py lib.so --all          # every undefined symbol, sorted
"""
import argparse
import struct
import sys

STT = {0: "NOTYPE", 1: "OBJECT", 2: "FUNC", 3: "SECTION", 4: "TLS", 10: "GNU_IFUNC"}


def dynsym(path):
    """(name, kind, defined) for every entry of .dynsym, plus the section count for sanity."""
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF":
        raise ValueError("%s is not an ELF file" % path)
    if data[4] != 2 or data[5] != 1:
        raise ValueError("%s is not ELF64 little-endian" % path)
    e_shoff, = struct.unpack_from("<Q", data, 0x28)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 0x3A)

    def section(index):
        return struct.unpack_from("<IIQQQQIIQQ", data, e_shoff + index * e_shentsize)

    shstr = section(e_shstrndx)[4]

    def cstr(base, offset):
        end = data.index(b"\0", base + offset)
        return data[base + offset:end].decode("utf-8", "replace")

    found = []
    for i in range(e_shnum):
        name, _type, _flags, _addr, offset, size, link, _info, _align, entsize = section(i)
        if cstr(shstr, name) != ".dynsym" or not entsize:
            continue
        strtab = section(link)[4]
        for j in range(size // entsize):
            st_name, st_info, _other, st_shndx = struct.unpack_from("<IBBH", data, offset + j * entsize)
            found.append((cstr(strtab, st_name), STT.get(st_info & 0xF, str(st_info & 0xF)),
                          st_shndx != 0))
    if not found:
        raise ValueError("%s has no .dynsym (static executable?)" % path)
    return found


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("lib", nargs="+")
    ap.add_argument("--want", action="append", default=[],
                    help="report this symbol in every library, defined or not")
    ap.add_argument("--all", action="store_true", help="print every undefined symbol")
    args = ap.parse_args()

    for path in args.lib:
        entries = dynsym(path)
        undef = sorted(n for n, _k, defined in entries if not defined)
        print("%s: %d dynamic symbols, %d undefined" % (path, len(entries), len(undef)))
        table = {n: (k, defined) for n, k, defined in entries}
        for want in args.want:
            if want in table:
                kind, defined = table[want]
                print("  %-28s %s %s" % (want, "UND" if not defined else "DEF", kind))
            else:
                print("  %-28s absent" % want)
        if args.all:
            for n in undef:
                print("    %s" % n)
    return 0


if __name__ == "__main__":
    sys.exit(main())
