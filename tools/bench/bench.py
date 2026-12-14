#!/usr/bin/env python3
"""bench.py (samsungurface, Claude 13/12/2026) : banc de test a distance pour la
SM-T700 sous Windows RT, via le canal usbdbg (PING/READ/WRITE32/RESET).

  bench.py status            ping, frequence A15, temperatures TMU, journal
  bench.py shot [fichier]    capture de l ecran (framebuffer 0x67000000) en PNG
  bench.py put local C:\\chemin   envoie un fichier vers Windows (agent.exe)
  bench.py time              remet Windows a l heure de la PS5
  bench.py run "commande"    execute une commande sous Windows (agent.exe)
  bench.py watch [--reset]   surveillance : vivacite, blocages, temperatures,
                             sauvegarde des logs ; --reset : RESET si Windows
                             repond encore au ping mais n avance plus

Lecture seule, sauf : activation du capteur TMU (bit CORE_EN, sans coupure
thermique) et RESET (option explicite). Jamais de flash, tension ni partition.
"""
import os, sys, time, struct, datetime
sys.path.insert(0, "/home/ps5/usbtools")
import usbdbg

TMU = {"cpu0": 0x10060000, "cpu1": 0x10064000, "cpu2": 0x10068000,
       "cpu3": 0x1006C000, "gpu": 0x100A0000}
APLL_CON0 = 0x10010100
FB, FB_W, FB_H = 0x67000000, 1600, 2560
LOGDIR = "/home/ps5/logusb"
OUTDIR = "/home/ps5/sgbench"

def dbg():
    """Ouvre le canal ; si un autre processus (watch) le tient, on reessaie."""
    last = None
    for _ in range(40):
        try:
            return usbdbg.Dbg()
        except SystemExit as e:
            last = e
            if "BUSY" not in str(e):
                raise
            time.sleep(0.25)
    raise last

def rd32(d, a):
    return struct.unpack("<I", d.call(usbdbg.READ, a, 4, expect=4))[0]

def ping():
    try:
        d = dbg(); d.call(usbdbg.PING); d.close(); return True
    except BaseException:
        return False

def cpu_mhz(d):
    c = rd32(d, APLL_CON0)
    m, p, s = (c >> 16) & 0x3FF, (c >> 8) & 0x3F, c & 7
    return 24 * m // (p << s) if p else 0

def temps(d):
    out = {}
    for name, base in TMU.items():
        ctrl = rd32(d, base + 0x20)
        if not ctrl & 1:                      # CORE_EN : activer la mesure seule
            d.call(usbdbg.WRITE32, base + 0x20, ctrl | 1)
            time.sleep(0.05)
        trim = rd32(d, base) & 0xFF
        code = rd32(d, base + 0x40) & 0xFF
        out[name] = (code - trim + 25) if code else None
    return out

CMDPUT = 5
WATCH_TIMEOUT = None

def run(cmd, timeout=150):
    timeout = WATCH_TIMEOUT or timeout
    """Envoie une commande a agent.exe (via exynosdwc3 USBDBG_CMDPUT) et renvoie sa sortie."""
    data = cmd.encode("utf-8", "replace")
    if len(data) > 1000:
        raise SystemExit("commande trop longue (1000 octets max)")
    d = dbg()
    seq = None
    for off in range(0, max(len(data), 1), 48):
        part = data[off:off + 48]
        final = 1 if off + 48 >= len(data) else 0
        rsp = d.call(CMDPUT, off, final, expect=4, payload=part)
        if final:
            seq = struct.unpack("<I", rsp[:4])[0]
    d.close()
    latest = os.path.join(LOGDIR, "latest.log")
    begin, end = "@@BEGIN %d" % seq, "@@END %d " % seq
    t0 = time.time()
    while time.time() - t0 < timeout:
        txt = open(latest, "rb").read().decode("utf-8", "replace")
        i = txt.rfind(begin)
        if i >= 0:
            j = txt.find(end, i)
            if j >= 0:
                k = txt.find("\n", j)
                return txt[i + len(begin):j].strip("\n"), txt[j:k if k > 0 else None].strip()
        time.sleep(0.5)
    raise SystemExit("pas de reponse de l'agent en %d s (agent lance ? Windows vivant ?)" % timeout)

def put(local, remote):
    """Envoie un fichier vers Windows (agent.exe @new/@put), puis verifie la taille."""
    data = open(local, "rb").read()
    out, tail = run("@new " + remote)
    print("  " + out.strip())
    step, t0 = 480, time.time()
    for off in range(0, len(data), step):
        out, tail = run("@put %s %s" % (remote, data[off:off + step].hex()))
        if "ok" not in out:
            raise SystemExit("echec a l octet %d : %s" % (off, out))
        if off // step % 20 == 0:
            print("  %d / %d octets" % (off + step, len(data)))
    out, tail = run('for %%I in ("%s") do @echo %%~zI' % remote)
    print("taille sur la tablette : %s (attendu %d) en %.0f s" % (out.strip(), len(data), time.time() - t0))

def synctime():
    """Met l horloge de Windows a l heure de la PS5 (locale FR : jj/mm/aaaa)."""
    n = datetime.datetime.now()
    run("date %s & time %s" % (n.strftime("%d/%m/%Y"), n.strftime("%H:%M:%S"))); out, tail = run("echo %DATE% %TIME%")
    print("Windows :", out.strip().splitlines()[-1] if out.strip() else "?")

def status():
    d = dbg()
    t = temps(d)
    print("Windows : vivant (PONG)")
    print("A15     : %d MHz" % cpu_mhz(d))
    print("Temp.   : " + "  ".join("%s=%s" % (k, ("%d C" % v) if v is not None else "?") for k, v in t.items()))
    d.close()

def shot(path=None):
    from PIL import Image
    os.makedirs(OUTDIR, exist_ok=True)
    path = path or os.path.join(OUTDIR, datetime.datetime.now().strftime("ecran-%Y%m%d-%H%M%S.png"))
    d = dbg(); t0 = time.time()
    raw = bytearray()
    total = FB_W * FB_H * 4
    while len(raw) < total:
        n = min(4096, total - len(raw))
        raw += d.call(usbdbg.READ, FB + len(raw), n, expect=n)
    d.close()
    img = Image.frombuffer("RGBA", (FB_W, FB_H), bytes(raw), "raw", "BGRA", 0, 1).convert("RGB")
    if "--portrait" not in sys.argv:          # Windows est en paysage chez tao
        img = img.rotate(-90, expand=True)
    img.save(path)
    print("capture %s (%.1f s)" % (path, time.time() - t0))

def download():
    """Redemarre en Download Mode : INFORM2=0x12345678, INFORM3=0x12345671
    (mode download de S-Boot), puis redemarrage propre de Windows."""
    d = dbg()
    d.call(usbdbg.WRITE32, 0x10040808, 0x12345678)
    d.call(usbdbg.WRITE32, 0x1004080C, 0x12345671)
    d.close()
    print("INFORM2/3 armes (download), shutdown /r")
    try:
        run("shutdown /r /t 2 /f", timeout=30)
    except Exception as e:
        print("run:", e)

def watch(do_reset=False, period=10, hang_after=90):
    os.makedirs(OUTDIR, exist_ok=True)
    journal = os.path.join(OUTDIR, "watch.log")
    def note(msg):
        line = "%s %s" % (datetime.datetime.now().strftime("%H:%M:%S"), msg)
        print(line); open(journal, "a").write(line + "\n")
    last_ok, last_size, stalled_since, state = 0, -1, None, "?"
    synced = False
    while True:
        alive = ping()
        latest = os.path.join(LOGDIR, "latest.log")
        size = os.path.getsize(latest) if os.path.exists(latest) else 0
        if alive:
            if state != "vivant":
                note("Windows vivant")
                synced = False
            state, last_ok = "vivant", time.time()
            if not synced:
                try:
                    synctime(); synced = True; note("horloge Windows resynchronisee")
                except BaseException as e:
                    pass   # agent pas encore pret : on reessaie au tour suivant
            try:
                d = dbg(); t = temps(d); mhz = cpu_mhz(d); d.close()
                hot = max([v for v in t.values() if v is not None] or [0])
                if hot >= 85: note("ALERTE temperature %d C" % hot)
            except BaseException as e:
                note("lecture capteurs : %s" % e)
        else:
            if state == "vivant": note("plus de PONG (reboot, arret ou blocage)")
            state = "muet"
            if time.time() - last_ok > hang_after and last_ok:
                note("muet depuis %d s : blocage probable, sauvegarde du log" % (time.time() - last_ok))
                if os.path.exists(latest):
                    os.system("cp -L %s %s/bloque-%s.log" % (latest, OUTDIR, datetime.datetime.now().strftime("%Y%m%d-%H%M%S")))
                last_ok = 0
        last_size = size
        time.sleep(period)

if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else "status"
    if cmd == "status": status()
    elif cmd == "shot": shot(next((a for a in sys.argv[2:] if not a.startswith("--")), None))
    elif cmd == "watch":
        WATCH_TIMEOUT = 20
        watch("--reset" in sys.argv)
    elif cmd == "time": synctime()
    elif cmd == "download": download()
    elif cmd == "put": put(sys.argv[2], sys.argv[3])
    elif cmd == "run":
        out, tail = run(" ".join(sys.argv[2:]))
        print(out); print("[%s]" % tail)
    else: print(__doc__)
