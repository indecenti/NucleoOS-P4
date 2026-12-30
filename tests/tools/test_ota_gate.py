"""The hands-free update channel against every kind of board in the field (no board, no network):

  * a simulator of what a board does with the channel (docs/OTA.md, "Boards that cannot install"), run for each
    firmware generation x card format x publishing option: who is updated, who restarts for nothing and how often
  * server/ota_gate/nv_ota_gate.py: its rules, and the service itself over HTTP on 127.0.0.1

  python -m unittest discover -s tests/tools -v
"""
import http.client
import importlib.util
import os
import threading
import unittest
from http.server import ThreadingHTTPServer

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
spec = importlib.util.spec_from_file_location("nv_ota_gate", os.path.join(ROOT, "server", "ota_gate", "nv_ota_gate.py"))
og = importlib.util.module_from_spec(spec)
spec.loader.exec_module(og)

MIN, HOUR, DAY = 60, 3600, 86400
TARGET = "1.2.204"


class Board:
    """What nv_ota.cpp (boot_auto_task) and recovery.cpp do, for each generation, read from the release tags:
         old  1.2.1-1.2.33   ignores `rollout`; recovery 1.0.0 has no exFAT
         mid  1.2.42-1.2.202 follows `rollout`; recovery 2.0.2 has no exFAT
         new  1.2.203-       follows `rollout`; recovery 2.0.3 reads exFAT; gives up after two updates armed in vain
       The hands-free install happens once per start, never while running (watch_task only announces)."""
    PROBATION = 2 * MIN     # recovery's boot_system() leaves the old system on probation: it proves itself first
    DOWNLOAD = 2 * MIN

    def __init__(self, gen, card, bucket=50, address="198.51.100.7", armed=2, recovery_exfat=None):
        self.gen, self.card, self.bucket, self.address = gen, card, bucket, address
        self.can_install = card == "fat32" or (gen == "new" if recovery_exfat is None else recovery_exfat)
        self.max_armed = armed if gen == "new" else None
        self.updated_at = None
        self.wasted = []        # times of the restarts that installed nothing
        self.armed = 0

    def power_on(self, t, channel, until):
        """The user turns it on at t and leaves it on until `until`."""
        while self.updated_at is None and t < until:
            t += 10                                               # Wi-Fi up, manifest read
            url_ok, rollout = channel.manifest(t)
            if self.max_armed is not None and self.armed >= self.max_armed:
                return
            if self.gen != "old" and self.bucket >= rollout:
                return
            if self.wasted and t - self.wasted[-1] < self.PROBATION:
                t = self.wasted[-1] + self.PROBATION
            if not url_ok or not channel.image(self.address, t):  # any status but 200: "Download failed", no restart
                return
            t += self.DOWNLOAD
            if t >= until:
                return                                            # turned off during the download
            self.armed += 1
            if self.can_install:
                self.updated_at = t
            else:
                self.wasted.append(t)


class Channel:
    """A static channel: the same bytes for everyone who asks at the same time."""

    def __init__(self, rollout=0, url_ok=True):
        self._rollout, self._url_ok = rollout, url_ok

    def manifest(self, t):
        return self._url_ok, self._rollout

    def image(self, address, t):
        return self._url_ok


class Window(Channel):
    """rollout 100 for one hour a week, on the day the week starts."""

    def manifest(self, t):
        return True, 100 if t % (7 * DAY) < HOUR else 0


class Gated(Channel):
    def __init__(self, rollout=100):
        super().__init__(rollout)
        self.gate = og.Gate()

    def image(self, address, t):
        return self.gate.ask(address, TARGET, "", t)


class Down(Gated):
    def image(self, address, t):
        return False


def month(board, channel, first=20 * MIN, days=30, hours_on=8):
    for d in range(days):
        start = d * DAY + first
        board.power_on(start, channel, start + hours_on * HOUR)
    return board


KINDS = [(g, c) for g in ("old", "mid", "new") for c in ("fat32", "exfat")]


def table(make_channel, **kw):
    out = {}
    for kind in KINDS:
        b = month(Board(*kind), make_channel(), **kw)
        out[kind] = (b.updated_at is not None, len(b.wasted))
    return out


class Fleet(unittest.TestCase):
    def test_a_rollout_0_strands_fat32_and_does_not_stop_the_oldest(self):
        r = table(lambda: Channel(0))
        for kind in (("mid", "fat32"), ("mid", "exfat"), ("new", "fat32"), ("new", "exfat")):
            self.assertEqual(r[kind], (False, 0), kind)
        self.assertEqual(r["old", "fat32"], (True, 0))
        self.assertGreater(r["old", "exfat"][1], 1000)      # they never read `rollout`: looping today

    def test_b_rollout_100_loops_every_exfat_board(self):
        r = table(lambda: Channel(100))
        for kind in (("old", "fat32"), ("mid", "fat32"), ("new", "fat32"), ("new", "exfat")):
            self.assertEqual(r[kind], (True, 0), kind)
        for gen in ("old", "mid"):
            self.assertFalse(r[gen, "exfat"][0])
            self.assertGreater(r[gen, "exfat"][1], 1000)

    def test_c_weekly_window_is_a_poor_trade(self):
        r = table(Window)                                   # turned on inside the hour: the best case for coverage
        self.assertEqual(r["mid", "fat32"], (True, 0))
        self.assertGreater(r["mid", "exfat"][1], 25)
        self.assertGreater(r["old", "exfat"][1], 1000)
        self.assertEqual(table(Window, first=9 * HOUR)["mid", "fat32"], (False, 0))   # any other hour: never

    def test_d_unreachable_image_stops_everybody(self):
        self.assertEqual(set(table(lambda: Channel(100, url_ok=False)).values()), {(False, 0)})

    def test_e_gate_updates_everyone_who_can_and_loops_nobody(self):
        r = table(Gated)
        for kind in (("old", "fat32"), ("mid", "fat32"), ("new", "fat32"), ("new", "exfat")):
            self.assertEqual(r[kind], (True, 0), kind)
        for gen in ("old", "mid"):
            updated, wasted = r[gen, "exfat"]
            self.assertFalse(updated)
            self.assertLessEqual(wasted, 4)                 # in a month, each right after the user turned it on

    def test_e_gate_never_two_wasted_restarts_in_a_row(self):
        b = month(Board("mid", "exfat"), Gated())
        gaps = [y - x for x, y in zip(b.wasted, b.wasted[1:])]
        self.assertGreaterEqual(min(gaps), og.GAPS[0])

    def test_e_gate_with_rollout_0_still_stops_the_oldest(self):
        r = table(lambda: Gated(0))
        self.assertLessEqual(r["old", "exfat"][1], 4)
        self.assertEqual(r["mid", "exfat"], (False, 0))
        self.assertEqual(r["old", "fat32"], (True, 0))

    def test_e_gate_down_nobody_updates_nobody_loops(self):
        self.assertEqual(set(table(Down).values()), {(False, 0)})

    def test_static_channel_cannot_tell_them_apart(self):
        """Up to its first restart a board asks the same things whatever its card, so a channel that answers from
        the time and the request alone restarts both or neither. Every hour-by-hour schedule of a day is tried on
        a coarse grid: no schedule updates the FAT32 board without a wasted restart of the exFAT one."""
        class Schedule(Channel):
            def __init__(self, bits):
                super().__init__()
                self.bits = bits

            def manifest(self, t):
                return True, 100 if self.bits >> int(t // HOUR) % 8 & 1 else 0

        for bits in range(256):
            f, x = Board("mid", "fat32"), Board("mid", "exfat")
            for b in (f, x):
                for h in range(8):
                    b.power_on(h * HOUR + 60, Schedule(bits), (h + 1) * HOUR)
            self.assertEqual(f.updated_at is not None, bool(x.wasted), bits)

    def test_two_boards_in_one_home(self):
        ch = Gated()
        a, b = Board("mid", "fat32"), Board("mid", "fat32")
        a.power_on(0, ch, 8 * HOUR)
        b.power_on(30, ch, 8 * HOUR)
        self.assertIsNotNone(a.updated_at)
        self.assertIsNone(b.updated_at)                     # refused, at its next start it gets it
        b.power_on(DAY, ch, DAY + HOUR)
        self.assertIsNotNone(b.updated_at)

    def test_exfat_board_does_not_starve_a_healthy_one_at_home(self):
        ch = Gated()
        x, f = Board("mid", "exfat"), Board("mid", "fat32")
        for d in range(30):
            x.power_on(d * DAY, ch, d * DAY + 8 * HOUR)
            f.power_on(d * DAY + HOUR, ch, d * DAY + 8 * HOUR)
        self.assertIsNotNone(f.updated_at)


class Rules(unittest.TestCase):
    A = "198.51.100.7"

    def test_gaps(self):
        g, t, granted = og.Gate(), 0, []
        while t < 45 * DAY:
            if g.ask(self.A, TARGET, "", t):
                granted.append(t)
            t += 5 * MIN
        self.assertEqual([y - x for x, y in zip(granted, granted[1:])], list(og.GAPS))

    def test_next_version_after_an_install_is_immediate(self):
        g = og.Gate()
        self.assertTrue(g.ask(self.A, "1.2.204", "", 0))
        self.assertTrue(g.ask(self.A, "1.2.205", "", HOUR))

    def test_next_version_keeps_the_count_of_a_board_that_cannot_install(self):
        g = og.Gate()
        for t in (0, 5 * MIN, 20 * MIN, 25 * MIN):
            g.ask(self.A, "1.2.204", "", t)
        self.assertFalse(g.ask(self.A, "1.2.205", "", HOUR))
        self.assertTrue(g.ask(self.A, "1.2.205", "", 20 * MIN + DAY))

    def test_addresses(self):
        g = og.Gate()
        self.assertTrue(g.ask("2001:db8:1:2::5", TARGET, "", 0))
        self.assertFalse(g.ask("2001:db8:1:2:aaaa::9", TARGET, "", 60))    # same home, another host part
        self.assertTrue(g.ask("2001:db8:1:3::5", TARGET, "", 60))
        self.assertTrue(g.ask(self.A, TARGET, "", 60))
        self.assertFalse(g.ask("::ffff:" + self.A, TARGET, "", 61))
        self.assertTrue(g.ask(self.A, TARGET, "-rev3", 61))                # the other silicon is another board
        with self.assertRaises(ValueError):
            g.ask("", TARGET, "", 0)

    def test_forgets_and_stays_small(self):
        g = og.Gate(max_entries=100)
        for i in range(500):
            g.ask("10.0.%d.%d" % (i // 250, i % 250), TARGET, "", i)
        self.assertEqual(len(g), 100)
        g = og.Gate()
        for t in (0, HOUR, 2 * DAY):
            g.ask(self.A, TARGET, "", t)
        self.assertFalse(g.ask(self.A, TARGET, "", 2 * DAY + HOUR))
        self.assertTrue(g.ask(self.A, TARGET, "", 2 * DAY + HOUR + og.FORGET_S + 1))

    def test_no_address_kept(self):
        g = og.Gate()
        g.ask(self.A, TARGET, "", 0)
        self.assertNotIn(self.A, repr(g.__dict__))


class Service(unittest.TestCase):
    def setUp(self):
        self.now = 1000.0
        self.srv = ThreadingHTTPServer(("127.0.0.1", 0), og.make_handler(og.Gate(), lambda: self.now))
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def tearDown(self):
        self.srv.shutdown()
        self.srv.server_close()

    def req(self, path, method="GET", ip="198.51.100.7"):
        c = http.client.HTTPConnection("127.0.0.1", self.srv.server_address[1], timeout=5)
        c.request(method, path, headers={"X-Real-IP": ip} if ip else {})
        r = c.getresponse()
        body = r.read()
        c.close()
        return r.status, r.getheader("Location"), body

    def test_image(self):
        p = "/ota/i/nucleos-anima-1.2.204.bin"
        where = og.PAGES + "nucleos-anima-1.2.204.bin"
        self.assertEqual(self.req(p, "HEAD"), (302, where, b""))           # dist.py looks, nobody is counted
        self.assertEqual(self.req(p)[:2], (302, where))
        self.assertEqual(self.req(p)[:2], (410, None))
        self.assertEqual(self.req("/ota/i/nucleos-anima-1.2.204-rev3.bin")[0], 302)
        self.now += og.GAPS[0]
        self.assertEqual(self.req(p)[0], 302)

    def test_health(self):
        self.assertEqual(self.req("/ota/gate"), (200, None, og.HEALTH))
        self.assertEqual(self.req("/ota/gate?nocache=1")[0], 200)          # as tools/dist.py asks

    def test_never_an_open_redirect(self):
        for p in ("/ota/i/evil.bin", "/ota/i/../x", "/ota/i/nucleos-anima-1.2.204.bin?x=1", "/ota/i//evil.example/a",
                  "/ota/i/nucleos-anima-1.2.204.bin%0d%0aX:y", "/"):
            self.assertEqual(self.req(p)[:2], (404, None), p)

    def test_without_an_address_refuses(self):
        self.assertEqual(self.req("/ota/i/nucleos-anima-1.2.204.bin", ip=None)[0], 503)


if __name__ == "__main__":
    unittest.main()
