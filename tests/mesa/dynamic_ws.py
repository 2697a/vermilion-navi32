# SPDX-License-Identifier: MIT
import ctypes as c
import sys
d=c.CDLL(sys.argv[1],mode=c.RTLD_LOCAL)
begin=d.radv_darwin_ws_texture_begin
begin.argtypes=[c.c_uint64]
end=d.radv_darwin_private_end
end.argtypes=[]
alloc=d.test_ws
alloc.argtypes=[c.c_int,c.c_uint64,c.c_uint64,c.c_uint64]
count=0
for domain in (4,6):
    for size in (65536,22<<20,34<<20,64<<20):
        for hints in (0,0x40,0x80,0xc0):
            for i,bits in enumerate((30,11,11,11,3,11,11,11)):
                assert begin(size)==1
                assert alloc(i,size,domain,hints)==bits
                assert end()==int(i==0)
                count+=1
print('PASS', count, 'WS joint simulations with b174 placement and budget helpers')
