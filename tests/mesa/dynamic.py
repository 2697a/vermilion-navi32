# SPDX-License-Identifier: MIT
"""Lookup like the plugin, but use a local simulated transport with the new kext helpers."""
import ctypes
import sys

lib = ctypes.CDLL(sys.argv[1], mode=ctypes.RTLD_LOCAL)
begin, end = lib.radv_darwin_private_begin, lib.radv_darwin_private_end
begin.argtypes = end.argtypes = []
allocate = lib.test_allocate
allocate.argtypes = [ctypes.c_int]
for i, expected in enumerate([30, 14, 14, 14, 6]):
    assert begin() == 1
    assert allocate(i) == expected
    assert end() == int(i == 0)
print("PASS dynamic exports and paired kext helper checks, placement / denied / pool exhausted / clear failed / legacy")
