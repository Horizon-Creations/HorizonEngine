# Wegwerf-Messversuch Thema 334: Speicherbedarf einer 512-m-Landschaftskachel als Voxel-Oberflaeche
# (hohle Schale, wie sie ein SVO/Brick-Renderer braucht) gegen den Hoehen-/Gewichtsdatensatz der Engine.
import numpy as np, sys, time
rng = np.random.default_rng(1)
TILE = 512.0
def fbm(n, cell):
    # spektrale fBm: Rauheit wie terrainFbm (kleinste Wellenlaenge ~8 m), Hoehenspanne ~300 m
    k = np.fft.fftfreq(n, d=cell)
    kx, ky = np.meshgrid(k, k)
    kk = np.sqrt(kx**2 + ky**2); kk[0,0] = 1
    amp = kk**-2.0; amp[kk > 1/8.0] = 0; amp[0,0] = 0
    ph = np.exp(2j*np.pi*rng.random((n,n)))
    h = np.real(np.fft.ifft2(amp*ph)); h -= h.min(); h *= 300.0/h.max()
    return h
for vs in (2.0, 1.0, 0.5, 0.25):
    n = int(TILE/vs)
    h = fbm(n, vs)
    t0 = time.time()
    hz = np.floor(h/vs).astype(np.int64)
    # Schale: je Saeule die Voxel von min(Nachbarhoehe) bis eigene Hoehe
    p = np.pad(hz, 1, mode='edge')
    nmin = np.minimum.reduce([p[:-2,1:-1], p[2:,1:-1], p[1:-1,:-2], p[1:-1,2:], hz])
    cnt = (hz - nmin + 1)
    leaves = int(cnt.sum())
    # Knoten je Ebene des Octrees: belegte Zellen bei 2^l Zusammenfassung
    xs, ys = np.meshgrid(np.arange(n), np.arange(n), indexing='ij')
    lo = nmin.ravel(); hi = hz.ravel(); X = xs.ravel(); Y = ys.ravel()
    nodes_total = 0; bricks8 = 0; level = 1
    while (1 << level) <= n:
        s = 1 << level
        cells = set()
        # Zellen (X/s, Y/s, z/s) fuer z in [lo,hi]
        zl = lo // s; zh = hi // s
        span = zh - zl + 1
        rep = np.repeat(np.arange(len(lo)), span)
        off = np.arange(span.sum()) - np.repeat(np.cumsum(span) - span, span)
        key = (X[rep]//s).astype(np.int64)*(1<<40) + (Y[rep]//s).astype(np.int64)*(1<<20) + (zl[rep]+off)
        u = np.unique(key).size
        nodes_total += u
        if s == 8: bricks8 = u
        level += 1
    dt = time.time()-t0
    svo = nodes_total*8 + leaves*8          # 64-Bit-Kinddeskriptor je inneren Knoten + 8 B Attribut (Farbe+Normale) je Blatt
    brick = bricks8*(512*8) + bricks8*16    # dichte 8^3-Bricks mit 8 B je Voxel + Index
    print(f"voxel {vs:5.2f} m | Blaetter {leaves/1e6:8.2f} M | Knoten {nodes_total/1e6:6.2f} M | SVO {svo/2**20:8.1f} MB | 8^3-Bricks {bricks8:7d} = {brick/2**20:8.1f} MB | {dt:.1f}s", flush=True)
