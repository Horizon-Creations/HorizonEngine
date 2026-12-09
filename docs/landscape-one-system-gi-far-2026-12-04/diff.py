import struct,sys,zlib
def bmp(p):
    d=open(p,'rb').read(); off=struct.unpack('<I',d[10:14])[0]; w,h=struct.unpack('<ii',d[18:26]); bpp=struct.unpack('<H',d[28:30])[0]//8
    return w,h,bpp,d[off:]
a,b,out=sys.argv[1:4]
w,h,bpp,A=bmp(a); _,_,_,B=bmp(b)
H=abs(h); row=(w*bpp+3)//4*4; n=0; rows=[]
for y in range(H):
    sy = y if h<0 else H-1-y
    r=bytearray([0])
    for x in range(w):
        i=sy*row+x*bpp; d=max(abs(A[i+k]-B[i+k]) for k in range(3)); n+= d>12
        v=min(255,d*8); g=(A[i]+A[i+1]+A[i+2])//9
        r+=bytes((max(v,g),g,g))
    rows.append(bytes(r))
def ch(t,d): return struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d))
open(out,'wb').write(b'\x89PNG\r\n\x1a\n'+ch(b'IHDR',struct.pack('>IIBBBBB',w,H,8,2,0,0,0))+ch(b'IDAT',zlib.compress(b''.join(rows)))+ch(b'IEND',b''))
print('px>12:',n,'of',w*H)
