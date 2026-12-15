"""costruisci.py - ARCADIA Band CON il motore audio: app.wasm (WASI, C + C++) e app.aot (RISC-V del P4).

    python apps/arcband/costruisci.py [--senza-aot] [--senza-filo]

Di serie (1.5, manifest "abi": 21, firmware NucleoOS coi thread delle app) il motore gira in un thread suo sul secondo
core: target wasm32-wasip1-threads, -DAM_FILO, memoria importata e condivisa grande quanto il ram_budget del manifest.
--senza-filo: tutto nel thread dell'app (wasm32-wasip1, per il firmware senza thread: manifest con "abi": 15).

L'interfaccia (main.c, rete.c) e' C; il motore e' il codice di ARCADIA 32 in C++ (arc_suono senza reSID, arc_band,
arc_rete) dietro motore/am.cpp: insieme fanno un reactor WASI che esporta `run` (come le app ABI 15), con wasi-libc e
libc++ senza eccezioni. Poi wamrc (compilato in WSL dallo stesso WAMR del firmware) ne fa app.aot: senza AOT il motore
e' troppo lento e l'app resta solo superficie di controllo (lo decide da sola all'avvio, vedi AUDIO.md).

Dove cerca gli strumenti (variabili d'ambiente per cambiarli):
  ARCADIA32     repository ARCADIA 32 (di serie ~/Documents/arcadia32): firmware/lib/arc_{suono,band,rete}
  CLANG         clang con il backend wasm32 (di serie C:/emsdk/upstream/bin/clang.exe, poi clang nel PATH)
  WASI_SDK      cartella con wasi-sysroot-34.0 e libclang_rt-34.0 (di serie C:/esp/wasi-sdk-34, poi D:/esp/wasi-sdk-34)
  WAMRC         wamrc dentro WSL (di serie /root/wamrc-build/wamrc), distro WSL_DISTRO (Ubuntu-24.04)
La build senza motore (solo C, freestanding) resta: sdk/build_app.ps1 -AppDir apps/arcband.
"""
import os
import shutil
import subprocess
import sys
import tempfile

APP = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(APP, "..", ".."))


def trova(var, candidati, che):
    for c in [os.environ.get(var, "")] + candidati:
        if c and os.path.exists(c):
            return c
    sys.exit(f"{che} non trovato: imposta {var}")


def esegui(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0 or r.stderr.strip():
        sys.stderr.write(r.stdout + r.stderr)
        if r.returncode != 0:
            sys.exit(f"fallito: {os.path.basename(cmd[0])} ({r.returncode})")
    return r


def wsl_path(p):
    p = os.path.abspath(p).replace("\\", "/")
    return f"/mnt/{p[0].lower()}{p[2:]}" if len(p) > 1 and p[1] == ":" else p


def main():
    arcadia = trova("ARCADIA32", [os.path.join(os.path.expanduser("~"), "Documents", "arcadia32")], "ARCADIA 32")
    lib = os.path.join(arcadia, "firmware", "lib")
    clang = trova("CLANG", ["C:/emsdk/upstream/bin/clang.exe", shutil.which("clang") or ""], "clang")
    clangxx = os.path.join(os.path.dirname(clang), "clang++" + (".exe" if clang.endswith(".exe") else ""))
    wasi = trova("WASI_SDK", ["C:/esp/wasi-sdk-34", "D:/esp/wasi-sdk-34"], "wasi-sdk 34")
    sysroot = os.path.join(wasi, "wasi-sysroot-34.0")
    builtins = os.path.join(wasi, "libclang_rt-34.0", "wasm32-unknown-wasip1", "libclang_rt.builtins.a")
    obj = tempfile.mkdtemp(prefix="arcband_")             # i file oggetto fuori dal repository
    import json
    manifest = json.load(open(os.path.join(APP, "manifest.json"), encoding="utf-8"))
    filo = "--senza-filo" not in sys.argv
    if filo and manifest.get("abi", 0) < 21:
        sys.exit('il motore nel suo thread vuole il firmware coi thread: "abi": 21 nel manifest (o --senza-filo)')
    if not filo and manifest.get("abi", 0) >= 21:
        sys.exit('--senza-filo e "abi" >= 21: il manifest chiederebbe un firmware che non serve')
    bersaglio = "wasm32-wasip1-threads" if filo else "wasm32-wasip1"
    libdir = os.path.join(sysroot, "lib", bersaglio)
    builtins = os.path.join(wasi, "libclang_rt-34.0", bersaglio.replace("wasm32-", "wasm32-unknown-"), "libclang_rt.builtins.a")

    base = [f"--target={bersaglio}", f"--sysroot={sysroot}", "-O2", "-c"] + (["-pthread"] if filo else [])
    oggetti = []
    # l'interfaccia: C, con gli avvisi come errori (come build_app.ps1)
    for f in ("main.c", "rete.c"):
        o = os.path.join(obj, f + ".o")
        esegui([clang] + base + ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-DARC_MOTORE", f"-I{REPO}/sdk/include", f"-I{APP}",
                                 os.path.join(APP, f), "-o", o])
        oggetti.append(o)
    o = os.path.join(obj, "nucleo_sdk_wasi.o")
    esegui([clang] + base + ["-std=gnu11", "-Wall", f"-I{REPO}/sdk/include", os.path.join(REPO, "sdk", "src", "nucleo_sdk_wasi.c"), "-o", o])
    oggetti.append(o)
    # il motore: C++ di ARCADIA 32 cosi' com'e' (senza le onde del SID di reSID: l'app e' MIT; senza suono_dac.cpp)
    cxx = base + ["-std=gnu++17", "-fno-exceptions", "-fno-rtti", "-DSUONO_SENZA_RESID", "-Wno-misleading-indentation"] + (["-DAM_FILO"] if filo else []) + [
                  f"-I{lib}/arc_rete", f"-I{lib}/arc_suono", f"-I{lib}/arc_band"]
    sorgenti = [os.path.join(APP, "motore", "am.cpp"), os.path.join(lib, "arc_band", "band.cpp"), os.path.join(lib, "arc_rete", "arc_rete.cpp")]
    sorgenti += sorted(os.path.join(lib, "arc_suono", f) for f in os.listdir(os.path.join(lib, "arc_suono"))
                       if f.startswith("suono_") and f.endswith(".cpp") and f != "suono_dac.cpp")
    for f in sorgenti:
        o = os.path.join(obj, os.path.basename(f) + ".o")
        avvisi = ["-Wall", "-Wextra", "-Werror"] if f.endswith("am.cpp") else ["-w"]   # il codice di ARCADIA 32 com'e'
        esegui([clangxx] + cxx + avvisi + [f, "-o", o])
        oggetti.append(o)
    # reactor che esporta run; pila C di 128 KB nella memoria lineare; il resto cresce a richiesta (motore ~700 KB)
    wasm = os.path.join(APP, "app.wasm")
    memoria = []
    if filo:   # memoria condivisa: importata e allocata intera all'avvio (non si puo' spostare), grande quanto il ram_budget.
        # E NASCE intera (--initial-memory = --max-memory): sul P4 (NucleoOS 1.2.198 + thread) memory.grow su una memoria
        # condivisa resta bloccato nel runtime (provato con l'app minima arcfilo, AOT e interpretata; su Linux lo stesso WAMR
        # va). Con la memoria gia' intera la malloc di wasi-libc usa lo spazio iniziale e non la fa mai crescere.
        tutta = int(manifest.get('ram_budget', 4194304)) // 65536 * 65536
        memoria = ["-pthread", "-Wl,--import-memory,--export-memory,--shared-memory",
                   f"-Wl,--initial-memory={tutta}", f"-Wl,--max-memory={tutta}"]
    esegui([clangxx, f"--target={bersaglio}", f"--sysroot={sysroot}", "-nodefaultlibs", "-mexec-model=reactor",
            "-Wl,--export=run", "-Wl,-z,stack-size=131072", "-Wl,--strip-all"] + memoria + ["-o", wasm] + oggetti +
           [f"-L{libdir}/noeh", "-lc++", "-lc++abi", f"-L{libdir}", "-lc", builtins])
    git = subprocess.run(["git", "-C", arcadia, "rev-parse", "--short", "HEAD"], capture_output=True, text=True).stdout.strip()
    sporco = subprocess.run(["git", "-C", arcadia, "status", "--porcelain", "firmware/lib"], capture_output=True, text=True).stdout.strip()
    print(f"app.wasm {os.path.getsize(wasm)} byte ({'motore nel suo thread' if filo else 'un solo thread'}; motore da ARCADIA 32 {git}{' + modifiche non committate' if sporco else ''})")
    if "--senza-aot" in sys.argv:
        return
    aot = os.path.join(APP, "app.aot")
    distro = os.environ.get("WSL_DISTRO", "Ubuntu-24.04")
    wamrc = os.environ.get("WAMRC", "/root/wamrc-build/wamrc")
    esegui(["wsl", "-d", distro, "-u", "root", "--", wamrc, "--target=riscv32", "--target-abi=ilp32f", "--cpu=generic-rv32",
            "--cpu-features=+m,+a,+c,+f", "--enable-multi-thread", "-o", wsl_path(aot), wsl_path(wasm)])
    with open(aot, "rb") as fh:
        testa = fh.read(8)
    versione = int.from_bytes(testa[4:8], "little")
    if testa[:4] != b"\0aot" or versione != 6:
        sys.exit(f"app.aot: formato {versione}, il firmware vuole il 6 (wamrc dallo stesso WAMR del firmware)")
    print(f"app.aot {os.path.getsize(aot)} byte (formato AOT {versione})")


if __name__ == "__main__":
    main()
