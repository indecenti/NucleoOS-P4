"""Regression tests for the PinUP Popper bridge (tools/popper_bridge/nucleo_bridge.py), no cabinet needed:

  * every table's second-screen composition (s2all): kept, written at a table's start only when it changed,
    put back as it came, never over a table's own choice, nothing for a table without a .directb2s
  * the layouts the bridge makes by itself match dmd_s2_layout (dmd_core.c)
  * a 'D' picture (the board's DMD drawn by the bridge) goes once more after a quiet second
  * a game that draws its DMD itself (Popper's hook with dmdrect / dmdwin): the hook's values reach the copy, the
    port stays with the bridge, a wrong value never does harm, and with nothing given a start is as it always was

  python -m unittest discover -s tests/tools -v
"""
import importlib.util
import json
import os
import shutil
import socket
import sys
import tempfile
import threading
import time
import unittest
import urllib.parse
import urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BRIDGE = os.path.join(ROOT, "tools", "popper_bridge")
sys.path.insert(0, BRIDGE)


def load():
    spec = importlib.util.spec_from_file_location("nucleo_bridge", os.path.join(BRIDGE, "nucleo_bridge.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


nb = load()


class FakePopper:
    def __init__(self, root):
        self.root = os.path.join(root, "PinUPSystem")

    def b2s_for(self, gid):
        return None if gid == 9 else "C:/t/%d.directb2s" % gid

    def q(self, sql, args):
        return [{"ROM": "rom%d" % args[0]}]

    def id_for_file(self, n):
        return {"a.vpx": 1, "b.vpx": 2, "nob2s.vpx": 9}.get(n)


class EveryTable(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        os.makedirs(os.path.join(self.tmp, "VisualPinball", "VPinMAME"))
        open(os.path.join(self.tmp, "VisualPinball", "VPinMAME", "DmdDevice.ini"), "w").close()
        self.calls = []
        self.saved = nb.b2s_info, nb.s2_apply, nb.s2_restore, nb.log
        nb.b2s_info = lambda b2s: {"bw": 1280, "bh": 1124, "grill": 100}
        nb.s2_apply = lambda b2s, ini, rom, comp, section=None: self.calls.append(("apply", rom, comp))
        nb.s2_restore = lambda b2s, ini, rom, dmd_key=None: self.calls.append(("restore", rom))
        nb.log = lambda *a: None
        self.link = nb.Link.__new__(nb.Link)
        self.link.s2_store = os.path.join(self.tmp, "s2.json")
        self.link.s2 = [1920, 0, 1280, 1024]
        self.link.popper = FakePopper(self.tmp)

    def tearDown(self):
        nb.b2s_info, nb.s2_apply, nb.s2_restore, nb.log = self.saved
        shutil.rmtree(self.tmp, ignore_errors=True)

    def store(self):
        with open(self.link.s2_store, encoding="utf-8") as f:
            return json.load(f)

    def test_nothing_chosen_touches_nothing(self):
        self.link.s2_on_start(["a.vpx"])
        self.assertEqual(self.calls, [])
        self.assertFalse(os.path.exists(self.link.s2_store))

    def test_backglass_only(self):
        self.assertEqual(self.link.set_s2_all({"mode": 1}), (True, ""))
        self.assertFalse(self.link.set_s2_all({"mode": 5})[0])
        self.link.s2_on_start(["not a table", "a.vpx"])   # the first reading that names a table
        kind, rom, comp = self.calls[-1]
        self.assertEqual((kind, rom), ("apply", "rom1"))
        self.assertEqual(comp["bg"], [0, 0, 1280, 1024])   # 1280x1024 without its grill: the whole screen
        self.assertIsNone(comp["vdmd"])                     # the DMD only on the board
        self.assertFalse(comp["grill"])
        self.assertEqual((comp["x0"], comp["y0"]), (1920, 0))
        self.assertEqual(self.store()["auto"], {"1": 1})
        n = len(self.calls)
        self.link.s2_on_start(["a.vpx"])
        self.assertEqual(len(self.calls), n, "written again although nothing changed")

    def test_own_choice_kept_and_given_back(self):
        self.link.set_s2_all({"mode": 1})
        self.assertEqual(self.link.apply_s2({"id": 2, "mode": 0}), (True, ""))
        n = len(self.calls)
        self.link.s2_on_start(["b.vpx"])
        self.assertEqual(len(self.calls), n, "a table's own choice overwritten")
        self.assertEqual(self.link.apply_s2({"id": 2, "follow": True}), (True, ""))
        self.assertEqual(self.calls[-1][:2], ("apply", "rom2"))
        self.assertNotIn("2", self.store())
        self.assertEqual(self.store()["auto"]["2"], 1)
        self.link.apply_s2({"id": 2, "mode": 1, "bg": [0, 0, 1280, 1024], "dmd": None})
        self.assertEqual(self.store()["2"], {"mode": 1, "dmd": False})
        self.assertNotIn("2", self.store()["auto"])

    def test_backglass_above_dmd(self):
        self.link.set_s2_all({"mode": 2})
        self.link.s2_on_start(["a.vpx"])
        comp = self.calls[-1][2]
        bg, dmd = comp["bg"], comp["vdmd"]
        self.assertEqual(dmd[2:], [1280, 320])          # a 4:1 DMD the whole width
        self.assertEqual(bg[1] + bg[3], dmd[1])         # right under the backglass
        self.assertTrue(self.link.vdmd_wanted(1))
        self.assertFalse(self.link.vdmd_wanted(2))

    def test_as_it_came_restores_once(self):
        self.link.set_s2_all({"mode": 1})
        self.link.s2_on_start(["a.vpx"])
        self.link.set_s2_all({"mode": 0})
        self.link.s2_on_start(["a.vpx"])
        self.assertEqual(self.calls[-1], ("restore", "rom1"))
        self.assertNotIn("1", self.store()["auto"])
        n = len(self.calls)
        self.link.s2_on_start(["a.vpx"])
        self.assertEqual(len(self.calls), n)

    def test_no_directb2s(self):
        self.link.set_s2_all({"mode": 1})
        self.assertEqual(self.link.s2_follow(9), (True, ""))
        self.link.s2_on_start(["nob2s.vpx"])
        self.assertEqual(self.calls, [])


class Layout(unittest.TestCase):
    def test_as_dmd_core(self):
        info = {"bw": 3000, "bh": 2915, "grill": 820}   # TMNT: 3000x2095 without its grill, 13% short of 1280x1024
        self.assertEqual(nb.s2_layout(1, info, 1280, 1024)["bg"], [0, 0, 1280, 1024])   # within 16%: the screen
        wide = {"bw": 3000, "bh": 1500, "grill": 0}       # far wider than the screen: full width, centred
        self.assertEqual(nb.s2_layout(1, wide, 1280, 1024)["bg"], [0, 192, 1280, 640])
        info = {"bw": 3000, "bh": 2915, "grill": 820}
        self.assertIsNone(nb.s2_layout(1, {"bw": 0, "bh": 0, "grill": 0}, 1280, 1024))
        self.assertIsNone(nb.s2_layout(3, info, 1280, 1024))
        # within DMD_S2_STRETCH: the whole screen
        self.assertEqual(nb.s2_fit(1280, 960, [0, 0, 1280, 1024], 16), [0, 0, 1280, 1024])


class DAgain(unittest.TestCase):
    def test_once_after_a_quiet_second(self):
        sent = []
        link = nb.Link.__new__(nb.Link)
        link.d_last, link.d_again = None, 0.0
        link.send = lambda t, p, wait=True: sent.append((t, p)) or True
        self.assertTrue(link.send_d(b"one"))
        link.d_tick()
        self.assertEqual(len(sent), 1, "sent again before its second")
        link.d_again = time.time() - 0.01
        link.d_tick()
        link.d_tick()
        self.assertEqual(sent, [("D", b"one"), ("D", b"one")])


class FakeGames:
    """Popper's side of a game's start: table 801 is a PC game (EMUID 8), 772 a VPX table (EMUID 1)."""
    web_port = 1

    def id_for_file(self, n):
        return {"C:/g/HAKKEN.hakken": 801, "C:/t/T2.vpx": 772}.get(n)

    def table(self, gid):
        return {"name": "table %d" % gid}

    def emu_of(self, gid):
        return 1 if gid == 772 else 8

    def showcase(self, gid):
        return []


class GameDmd(unittest.TestCase):
    """The DMD a game draws itself, copied off the screen (Popper's hook: dmdrect, dmdwin, dmdfit, dmdsize)."""

    def start(self, names, **kw):
        link = nb.Link.__new__(nb.Link)
        link.popper, link.game, link.game_token, link.show_id = FakeGames(), None, None, 0
        link.board_fulldmd, link.want_open, link.sp, link.closed = False, True, object(), False
        link.vdmd_wanted = lambda gid: False
        link.watch_game = lambda token: None
        link.send_json = lambda t, o: True
        link.image = lambda q: None
        link.close = lambda: setattr(link, "closed", True)
        seen, done = [], threading.Event()

        def rect_view(lk, rect, alive, stretch, win, size, wait):
            seen.append((rect, stretch, win, size, alive(), wait))
            done.set()
        old, nb.rect_view = nb.rect_view, rect_view
        try:
            link.game_start(names, **kw)
            if kw.get("rect") or kw.get("win"):
                self.assertTrue(done.wait(5), "the copy never started")
        finally:
            nb.rect_view = old
        return link, seen

    def test_rect_keeps_the_port(self):
        link, seen = self.start(["C:/g/HAKKEN.hakken"], rect=[1378, 673, 1257, 339], stretch=True, wait="HAKKEN - Dmd")
        self.assertEqual(seen, [([1378, 673, 1257, 339], True, None, (256, 64), True, "HAKKEN - Dmd")])
        self.assertFalse(link.closed)
        self.assertTrue(link.want_open)
        self.assertEqual((link.game["id"], link.game["dmd"]), (801, False))

    def test_rect_wins_over_a_dmdext_emulator(self):
        link, seen = self.start(["C:/t/T2.vpx"], rect=[0, 0, 10, 10])
        self.assertEqual(len(seen), 1)
        self.assertFalse(link.closed, "the port given away while the copy needs it")

    def test_window_by_title(self):
        _, seen = self.start(["C:/g/HAKKEN.hakken"], win="Dotmatrix", stretch=True)
        self.assertEqual(seen[0][1:4], (True, "Dotmatrix", (256, 64)))

    def test_without_it_as_before(self):
        link, seen = self.start(["C:/g/HAKKEN.hakken"])
        self.assertEqual((seen, link.closed), ([], False))
        link, seen = self.start(["C:/t/T2.vpx"])   # a VPX table: dmdext takes the port
        self.assertEqual((seen, link.closed, link.want_open), ([], True, False))
        link, seen = self.start(["C:/g/HAKKEN.hakken"], dmd=True)   # a game that speaks ZeDMD itself (GRAVEFLIP)
        self.assertEqual((seen, link.closed), ([], True))

    def test_values(self):
        self.assertEqual(nb.parse_rect("1378,673,1257,339"), [1378, 673, 1257, 339])
        self.assertEqual(nb.parse_rect("-1280, 0, 1280.4, 339"), [-1280, 0, 1280, 339])
        for bad in ("", "1,2,3", "1,2,0,4", "1,2,3,-4", "a,b,c,d", None):
            self.assertIsNone(nb.parse_rect(bad), bad)
        self.assertEqual(nb.parse_size("256x64"), (256, 64))
        for bad in ("", "512x215", "x", "12", None):
            self.assertEqual(nb.parse_size(bad), (nb.SCORE_W, nb.SCORE_H), bad)

    def test_the_hook(self):
        """The whole way in, as curl sends it: the second screen first, then the start with every value."""
        calls, done = [], threading.Event()

        class L:
            sp, game = None, None

            def s2_on_start(self, names):
                calls.append(("s2", names))

            def game_start(self, *a):
                calls.append(("start", a))
                done.set()

            def game_end(self):
                pass
        with socket.socket() as s:   # a port of our own: the real bridge may be running on this PC
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        old, nb.HOOK_PORT = nb.HOOK_PORT, port
        try:
            nb.hook_server(L())
            q = urllib.parse.urlencode({"name": "C:/g/HAKKEN.hakken", "dmdrect": "1378,673,1257,339", "dmdfit": "stretch",
                                        "dmdwait": "HAKKEN - Dmd"})
            with urllib.request.urlopen("http://127.0.0.1:%d/game/start?%s" % (port, q), timeout=5) as r:
                self.assertEqual(json.load(r)["bridge"], nb.VERSION)
        finally:
            nb.HOOK_PORT = old
        self.assertTrue(done.wait(5))
        self.assertEqual(calls, [("s2", ["C:/g/HAKKEN.hakken"]), ("start", (["C:/g/HAKKEN.hakken"], False,
                                 [1378, 673, 1257, 339], True, None, (256, 64), "HAKKEN - Dmd"))])

    def test_waits_for_the_window(self):
        """Nothing is copied before the game's DMD window is there and drawn, nor after it has gone."""
        shown, blank, sent, made = [None], [True], [], []

        class Copy:   # the screen: the copy is counted, no GDI
            u = scr = None

            def __init__(self):
                made.append(1)
                self.ct, self.g = self, self

            def surface(self, w, h):
                self.n = w * h * 4
                return 0, 0

            def string_at(self, bits, n):
                return bytes(n) if blank[0] else bytes([len(sent) % 250, 9, 9, 9]) + bytes(n - 4)   # a new one each time

            class PatBlt:
                argtypes = None

                def __new__(cls, *a):
                    return None

            def StretchBlt(self, *a):
                pass

            def close(self):
                pass
        link = nb.Link.__new__(nb.Link)
        link.d_last, link.d_again = None, 0.0
        link.send = lambda t, p, wait=True: sent.append(t) or True
        old = nb.window_shown, nb.ScreenCopy, nb.cache_dir
        nb.window_shown, nb.ScreenCopy = lambda title: shown[0], Copy
        tmp = tempfile.mkdtemp()
        nb.cache_dir = lambda: tmp
        on = [True]
        th = threading.Thread(target=nb.rect_view, args=(link, [0, 0, 64, 16], lambda: on[0], True), kwargs={"wait": "X"})
        try:
            th.start()
            time.sleep(4)
            self.assertEqual((made, sent), ([], []), "copied while the game was loading")
            shown[0] = 1
            time.sleep(1.2)
            self.assertEqual((made, sent), ([1], []), "the window's first, empty picture was sent")
            blank[0] = False
            time.sleep(1.5)
            self.assertGreater(len(sent), 2, "the window is there and nothing was sent")
            shown[0] = None
            th.join(3)
            self.assertFalse(th.is_alive(), "still copying with the window gone")
        finally:
            on[0] = False
            th.join(5)
            nb.window_shown, nb.ScreenCopy, nb.cache_dir = old
            shutil.rmtree(tmp, ignore_errors=True)

    def test_boxes(self):
        w, h = 64, 32
        a = bytearray(w * h * 4)
        self.assertIsNone(nb.lit_box(bytes(a), w, h))
        for y in range(8, 20):
            for x in range(16, 40):
                a[(y * w + x) * 4] = 200
        x, y, bw, bh = nb.lit_box(bytes(a), w, h)
        self.assertTrue(x <= 16 and y <= 8 and x + bw >= 40 and y + bh >= 20, (x, y, bw, bh))
        self.assertIsNone(nb.changed_box(bytes(a), bytes(a), w, h))
        b2 = bytearray(a)
        b2[(12 * w + 20) * 4] = 0
        x, y, bw, bh = nb.changed_box(bytes(a), bytes(b2), w, h)
        self.assertTrue(x <= 20 < x + bw and y <= 12 < y + bh, (x, y, bw, bh))


if __name__ == "__main__":
    unittest.main()
