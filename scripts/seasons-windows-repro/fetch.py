import re, sys, os, time, paramiko
src = r"C:\ProgramData\Hive\w\b-42a8ca-claude-seasons-330-finish\cmake\EngineContentCredentials.cmake"
t = open(src, encoding="utf-8").read()
v = {k: re.search(r'set\(HE_ENGINE_CONTENT_%s\s+"([^"]*)"' % k, t).group(1) for k in ("HOST", "PORT", "USER", "PASSWORD", "BASEPATH")}
base = (v["BASEPATH"].rstrip("/") + "/") if v["BASEPATH"] else ""
d = base + "Textures/Landscape"

def connect():
    tr = paramiko.Transport((v["HOST"], int(v["PORT"] or 22)))
    tr.connect(username=v["USER"], password=v["PASSWORD"])
    tr.set_keepalive(15)
    sf = paramiko.SFTPClient.from_transport(tr)
    sf.get_channel().settimeout(60)
    return tr, sf

dest = sys.argv[1]
os.makedirs(dest, exist_ok=True)
tr, sf = connect()
for name in sys.argv[2:]:
    out = os.path.join(dest, name)
    size = sf.stat(d + "/" + name).st_size
    while True:
        have = os.path.getsize(out) if os.path.exists(out) else 0
        if have >= size:
            break
        try:
            with sf.open(d + "/" + name, "rb") as r, open(out, "ab") as w:
                r.seek(have)
                r.prefetch(size, max_concurrent_requests=48)
                while True:
                    b = r.read(1 << 20)
                    if not b:
                        break
                    w.write(b)
                    w.flush()
        except Exception as e:
            print("retry", name, type(e).__name__, flush=True)
            try: tr.close()
            except Exception: pass
            time.sleep(3)
            tr, sf = connect()
    print("got", name, os.path.getsize(out), flush=True)
