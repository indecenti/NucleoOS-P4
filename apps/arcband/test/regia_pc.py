"""regia_pc.py - una regia VERA di ARCADIA 32 sul PC (regia_pc.dll: arc_band + arc_rete + arc_suono) che fa da ponte e da
master, per provare il motore del P4 sulla rete di casa. Qui c'e' solo la rete (UDP 8770, broadcast): la logica e' nella DLL.

    python apps/arcband/test/regia_pc.py [--gruppo 9] [--secondi 90] [--tracce 0x70] [--wav flusso.wav] [--verso 192.168.0.255]

Il P4 deve essere nello stesso gruppo (ARCADIA Band, pagina RETE). Il gruppo 0 e' quello della band vera: rifiutato senza
--gruppo-vero. La DLL si compila da sola la prima volta (g++ e il repository ARCADIA 32, variabile ARCADIA32).
"""
import argparse
import ctypes
import os
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
PORTA = 8770


def compila():
    lib = os.path.join(os.environ.get("ARCADIA32") or os.path.join(os.path.expanduser("~"), "Documents", "arcadia32"), "firmware", "lib")
    dll = os.path.join(tempfile.gettempdir(), "arcband_regia_pc.dll")
    fonti = [os.path.join(HERE, "regia_pc.cpp"), os.path.join(lib, "arc_band", "band.cpp"), os.path.join(lib, "arc_rete", "arc_rete.cpp")]
    fonti += sorted(os.path.join(lib, "arc_suono", f) for f in os.listdir(os.path.join(lib, "arc_suono"))
                    if f.startswith("suono_") and f.endswith(".cpp") and f != "suono_dac.cpp")
    subprocess.run(["g++", "-O2", "-std=gnu++17", "-w", "-shared", "-static", "-DSUONO_SENZA_RESID",
                    "-I", os.path.join(lib, "arc_rete"), "-I", os.path.join(lib, "arc_suono"), "-I", os.path.join(lib, "arc_band"),
                    *fonti, "-o", dll], check=True)
    return dll


def ip_u32(a):
    return int.from_bytes(socket.inet_aton(a), "little")


def u32_ip(v):
    return socket.inet_ntoa(int(v).to_bytes(4, "little"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--gruppo", type=int, default=9)
    ap.add_argument("--gruppo-vero", action="store_true", help="permette il gruppo 0 (la band vera)")
    ap.add_argument("--secondi", type=float, default=90)
    ap.add_argument("--tracce", default="0x70", help="tracce da dare al P4 (bit)")
    ap.add_argument("--wav", default="", help="salva il flusso arrivato dal P4 (mono 32 kHz)")
    ap.add_argument("--verso", default="255.255.255.255", help="indirizzo di broadcast")
    ap.add_argument("--brano", default="", help="un brano .ars vero invece di quello generato")
    ap.add_argument("--campioni", default="", help="la libreria dei campioni della regia (con la barra finale)")
    ap.add_argument("--auto", action="store_true", help="il bilanciatore automatico della Band invece delle tracce fisse")
    a = ap.parse_args()
    if a.gruppo == 0 and not a.gruppo_vero:
        sys.exit("gruppo 0 = la band vera: usa --gruppo-vero se e' proprio quello che vuoi")
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass
    d = ctypes.CDLL(compila())
    MANDA = ctypes.CFUNCTYPE(ctypes.c_bool, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint8), ctypes.c_int)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.bind(("0.0.0.0", PORTA))
    sock.setblocking(False)

    @MANDA
    def manda(ip, p, n):
        dati = ctypes.string_at(p, n)
        try:
            sock.sendto(dati, (u32_ip(ip), PORTA) if ip else (a.verso, PORTA))
            return True
        except OSError:
            return False

    t0 = time.perf_counter_ns()
    ora = lambda: (time.perf_counter_ns() - t0) // 1000 + 1000000
    d.regia_avvia.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32, ctypes.c_int64, MANDA, ctypes.c_char_p]
    d.regia_ricevi.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_uint32, ctypes.c_int64]
    d.regia_passo.argtypes = [ctypes.c_int64]
    d.regia_ferma.argtypes = [ctypes.c_int64]
    d.regia_misure.argtypes = [ctypes.c_char_p, ctypes.c_int]
    d.regia_brano.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    d.regia_brano(a.brano.encode(), a.campioni.encode())
    if not d.regia_avvia(0x0C0FFEE0 + a.gruppo, a.gruppo, int(a.tracce, 0), ora(), manda, a.wav.encode()):
        sys.exit("la regia non parte")
    if a.auto:
        d.regia_auto(1)
    print(f"regia PC nel gruppo {a.gruppo}, porta {PORTA}: aspetto il P4 (tracce {a.tracce})", flush=True)
    fine = time.time() + a.secondi
    prossima = time.time() + 2
    buf = ctypes.create_string_buffer(700)
    try:
        while time.time() < fine:
            while True:
                try:
                    dati, (ip, _) = sock.recvfrom(512)
                except (BlockingIOError, OSError):
                    break
                # (i propri broadcast che tornano indietro li scarta la sessione: stesso id)
                d.regia_ricevi(dati, len(dati), ip_u32(ip), ora())
            d.regia_passo(ora())
            if d.regia_cambio():
                d.regia_misure(buf, 700)
                print(time.strftime("%H:%M:%S"), "CAMBIA", buf.value.decode(), flush=True)
            if time.time() >= prossima:
                prossima += 2
                d.regia_misure(buf, 700)
                print(time.strftime("%H:%M:%S"), buf.value.decode(), flush=True)
            time.sleep(0.001)
    finally:
        d.regia_ferma(ora())
        d.regia_misure(buf, 700)
        print("fine:", buf.value.decode(), flush=True)


if __name__ == "__main__":
    main()
