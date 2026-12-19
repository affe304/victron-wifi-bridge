#!/usr/bin/env python3
"""Runs the firmware's decoder on real advertisements.

Real advertisements, keys and expected values: the test suite of
https://github.com/keshavdv/victron-ble (public domain). No public Orion XS
vector exists; that one is packed here from Victron's published layout.
"""
import json, os, subprocess, unittest
D = os.path.dirname(os.path.abspath(__file__))
CLI = "/tmp/decode_cli"
subprocess.check_call(["g++", "-std=c++17", "-Wall", "-Wextra", "-fsanitize=address,undefined", "-o", CLI,
                       D + "/decode_cli.cpp", D + "/../firmware/src/victron_ble.cpp", "-lcrypto"])
def run(*a): return json.loads(subprocess.check_output([CLI, *a]))
def pack(fields, n):
    v = 0
    for start, bits, val in fields: v |= (val & ((1 << bits) - 1)) << start
    return v.to_bytes(n, "little").hex()

class T(unittest.TestCase):
    def chk(self, r, role, **_):
        self.assertEqual(r["role"], role); return r["d"]
    def test_battery_monitor(self):
        r = run("adv", "100289a302b040af925d09a4d89aa0128bdef48c6298a9", "aff4d0995b7d1e176c0c33ecb9e70dcd")
        d = self.chk(r, "battery"); self.assertEqual(r["pid"], 0xA389)
        self.assertEqual((d["/Dc/0/Voltage"], d["/Dc/0/Current"], d["/Soc"], d["/ConsumedAmphours"]), (12.53, 0, 50, -50))
        self.assertIsNone(d["/TimeToGo"]); self.assertIsNone(d["/Dc/1/Voltage"]); self.assertIsNone(d["/Alarms/LowStarterVoltage"])
        self.assertEqual(d["/Alarms/LowVoltage"], 0)
        self.assertEqual(run("raw", "02", "ffffe6040000feff000000000080feac")["d"]["/Dc/1/Voltage"], -0.02)
        self.assertEqual(run("raw", "02", "ffffe6040000feff010000000080fe0c")["d"]["/Dc/0/MidVoltage"], 655.34)
        self.assertIsNone(run("raw", "02", "ffffe6040000ffff020000000080fede")["d"]["/Dc/0/Temperature"])
    def test_battery_monitor_values(self):
        p = pack([(0,16,754),(16,16,1327),(32,16,0x44),(48,16,29465),(64,2,2),(66,22,-12345),(88,20,234),(108,10,876)], 15)
        d = run("raw", "02", p)["d"]
        self.assertEqual(d["/Dc/0/Current"], -12.345); self.assertEqual(d["/Dc/0/Power"], -163.8)
        self.assertEqual(d["/TimeToGo"], 45240); self.assertEqual(d["/Soc"], 87.6); self.assertEqual(d["/ConsumedAmphours"], -23.4)
        self.assertEqual(d["/Dc/0/Temperature"], 21.5)
        self.assertEqual((d["/Alarms/LowSoc"], d["/Alarms/HighTemperature"], d["/Alarms/LowVoltage"]), (2, 2, 0))
    def test_wrong_key(self):
        self.assertEqual(run("adv", "100289a302bb01af129087600b9b97bc2c32867c8238da", "ff" * 16), "wrong key")
    def test_not_instant_readout(self):  # VE.Smart network packet and switched-off readout
        self.assertIsNone(run("adv", "02e7b5147898fe1894487858454c721fe0ccbe5e264e", "00" * 16))
        self.assertIsNone(run("adv", "100289a3", "00" * 16))
    def test_solar(self):
        r = run("adv", "100242a0016207adceb37b605d7e0ee21b24df5c", "adeccb947395801a4dd45a2eaa44bf17")
        d = self.chk(r, "solarcharger")
        self.assertEqual([d[k] for k in ("/State","/ErrorCode","/Dc/0/Voltage","/Dc/0/Current","/History/Daily/0/Yield","/Yield/Power","/Load/I")],
                         [4, 0, 13.88, 1.4, 0.03, 19, 0])
        self.assertIsNone(run("raw", "01", "0300fb09650032000901ffff31bc45ad")["d"]["/Load/I"])
    def test_ac_charger(self):
        d = self.chk(run("adv", "100030a308f926c1b5170a0d2280335bf12d5ed083", "c129cf8f75c3fe5a1655b481e205fb7d"), "charger")
        self.assertEqual((d["/State"], d["/Dc/0/Voltage"], d["/Dc/0/Current"], d["/Dc/0/Temperature"], d["/NrOfOutputs"]), (6, 13.49, .4, 21, 1))
        self.assertIsNone(d["/Dc/1/Current"]); self.assertIsNone(d["/Ac/In/L1/I"])
    def test_dcdc(self):
        d = self.chk(run("adv", "1000c0a304121d64ca8d442b90bbdf6a8cba", "64ba49f1a8562e45197a8e1fe50d7658"), "dcdc")
        self.assertEqual((d["/State"], d["/Dc/In/V"], d["/Dc/0/Voltage"], d["/DeviceOffReason"]), (0, 13.15, None, 0x80))
    def test_dc_meter(self):
        d = self.chk(run("adv", "100289a30d787fafde83ccec982199fd815286", "aff4d0995b7d1e176c0c33ecb9e70dcd"), "dcsource")
        self.assertEqual((d["/Settings/MonitorMode"], d["/Dc/0/Voltage"], d["/Dc/0/Current"], d["/Dc/1/Voltage"]), (-3, 12.52, 0, -.01))
        self.assertAlmostEqual(run("raw", "0D", "fdffe40400008888020000ae28af8a5c")["d"]["/Dc/0/Temperature"], 76.4)
        self.assertEqual(run("raw", "0D", pack([(0,16,3),(16,16,1300),(64,2,3),(66,22,-2000)], 11))["role"], "dcload")
    def test_bms(self):
        p = b"\x00@8\x8b\n\xfa\xff\x95\x15U\x14\x8c\xcf\x02\x00\xff".hex()
        d = self.chk(run("raw", "0A", p), "battery")
        self.assertEqual((d["/Dc/0/Voltage"], d["/Dc/0/Current"], d["/Soc"], d["/ConsumedAmphours"], d["/TimeToGo"], d["/ErrorCode"]),
                         (26.99, -.6, 99.5, -4.4, 14400 * 60, 0))
        self.assertIsNone(d["/Dc/0/Temperature"])
        self.assertEqual((d["/Io/AllowToCharge"], d["/Io/AllowToDischarge"], d["/Alarms/LowCellVoltage"]), (1, 1, 0))
    def test_smart_lithium(self):
        d = self.chk(run("raw", "05", b"\x00\x00\x00\x06\x00\x00G\xa3\xd1h,\x1a\x8dP\n\xcd".hex()), "battery")
        self.assertEqual((d["/Dc/0/Voltage"], d["/Dc/0/Temperature"], d["/System/MinCellVoltage"], d["/System/MaxCellVoltage"]), (26.4, 37, 3.29, 3.31))
    def test_orion_xs(self):
        f = [(8,8,0),(16,16,1420),(32,16,499),(48,16,1385),(64,16,520),(80,32,0)]
        d = self.chk(run("raw", "0F", pack([(0,8,3)] + f, 16)), "alternator")
        self.assertEqual([d[k] for k in ("/State","/Dc/0/Voltage","/Dc/0/Current","/Dc/0/Power","/Dc/In/V","/Dc/In/I","/Dc/In/P")],
                         [3, 14.2, 49.9, 709, 13.85, 52, 720])
        self.chk(run("raw", "0F", pack([(0,8,11)] + f, 16)), "dcdc")
        na = run("raw", "0F", pack([(0,8,0),(8,8,0),(16,16,0x7fff),(32,16,0x7fff),(48,16,0xffff),(64,16,0xffff),(80,32,1)], 16))["d"]
        self.assertEqual([na[k] for k in ("/Dc/0/Voltage","/Dc/0/Power","/Dc/In/V","/Dc/In/P")], [None]*4)
    def test_inverter(self):
        d = self.chk(run("raw", "03", pack([(0,8,9),(8,16,0x100),(24,16,1290),(40,16,350),(56,15,23012),(71,11,15)], 11)), "inverter")
        self.assertEqual((d["/State"], d["/Dc/0/Voltage"], d["/Ac/Out/L1/S"], d["/Ac/Out/L1/V"], d["/Ac/Out/L1/I"], d["/Alarms/Overload"]), (9, 12.9, 350, 230.1, 1.5, 2))
    def test_truncated_never_crashes(self):
        for rt in range(16):
            for n in range(1, 17): run("raw", "%02X" % rt, "5a" * n)
if __name__ == "__main__": unittest.main()
