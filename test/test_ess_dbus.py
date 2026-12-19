#!/usr/bin/python3.12
"""An ESS on a private D-Bus: Victron's real systemcalc and localsettings, a made-up MultiPlus
and Pylontech battery, and the bridge's driver. Compares everything systemcalc publishes and
writes before and after an Orion XS (12 V, 49.9 A) has been added.
usage: test_ess_dbus.py <localsettings> <dbus-systemcalc-py> [dcdc-only]"""
import json, os, re, socket, subprocess, sys, tempfile, time
D = os.path.dirname(os.path.abspath(__file__)); LS, SC = map(os.path.abspath, sys.argv[1:3]); only = "dcdc-only" in sys.argv
tmp = tempfile.mkdtemp(); PY = "/usr/bin/python3.12"; PORT = 28551
bus_p = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
os.environ["DBUS_SESSION_BUS_ADDRESS"] = bus_p.stdout.readline().strip()
FAKE = r'''
import sys; sys.path.insert(0, %r)
import dbus, dbus.bus; from dbus.mainloop.glib import DBusGMainLoop; from gi.repository import GLib; from vedbus import VeDbusService
DBusGMainLoop(set_as_default=True); keep = []
def svc(name, pid, prod, inst, d):
    s = VeDbusService("com.victronenergy." + name, bus=dbus.bus.BusConnection(dbus.bus.BUS_SESSION), register=False)
    s.add_mandatory_paths("fake", "1", "VE.Bus" if "vebus" in name else "CAN-bus", inst, pid, prod, 0x556, 0, 1)
    for p, v in d.items(): s.add_path(p, v, writeable=True)
    s.register(); keep.append(s)
svc("vebus.ttyS4", 0x2624, "MultiPlus-II 48/5000", 276, {"/Ac/ActiveIn/L1/P": 500, "/Ac/ActiveIn/ActiveInput": 0, "/Ac/ActiveIn/Connected": 1, "/Ac/NumberOfAcInputs": 1, "/Ac/NumberOfPhases": 1, "/Ac/Out/L1/P": 800, "/Dc/0/Voltage": 50.2, "/Dc/0/Current": 20, "/Dc/0/MaxChargeCurrent": 70, "/Dc/0/Temperature": None, "/Soc": 60, "/State": 3, "/Mode": 3, "/VebusMainState": 9, "/ExtraBatteryCurrent": 0,
  "/BatteryOperationalLimits/BatteryLowVoltage": None, "/BatteryOperationalLimits/MaxChargeCurrent": None, "/BatteryOperationalLimits/MaxChargeVoltage": None, "/BatteryOperationalLimits/MaxDischargeCurrent": None, "/FirmwareFeatures/BolFrame": 1, "/FirmwareFeatures/BolUBatAndTBatSense": 1, "/BatterySense/Voltage": None, "/BatterySense/Temperature": None, "/Hub4/AssistantId": 5, "/Hub4/Sustain": 0, "/Hub4/L1/AcPowerSetpoint": 0, "/Hub4/DisableCharge": 0, "/Hub4/DisableFeedIn": 0})
svc("battery.socketcan_can1", 0xB009, "Pylontech battery", 512, {"/Dc/0/Voltage": 50.1, "/Dc/0/Current": 18, "/Dc/0/Power": 901, "/Dc/0/Temperature": 21, "/Soc": 63, "/TimeToGo": None, "/ConsumedAmphours": -50, "/InstalledCapacity": 148, "/CustomName": "", "/Info/BatteryLowVoltage": 44.5, "/Info/MaxChargeCurrent": 40, "/Info/MaxChargeVoltage": 53.2, "/Info/MaxDischargeCurrent": 100})
GLib.MainLoop().run()
''' % (D + "/../cerbo/victron-wifi/ext/velib_python")
open(tmp + "/fake.py", "w").write(FAKE)
env = dict(os.environ, PYTHONPATH="/tmp/lx"); P = []
def start(*a, wait=2): P.append(subprocess.Popen([PY, "-u", *a], env=env, cwd=tmp, stdout=open(tmp + "/log%d" % len(P), "w"), stderr=subprocess.STDOUT)); time.sleep(wait)
start(LS + "/localsettings.py", "--path=" + tmp, "--no-delay"); start(tmp + "/fake.py"); start(SC + "/dbus_systemcalc.py", wait=12)
start(D + "/../cerbo/victron-wifi/dbus-victron-wifi.py", "--port", str(PORT), "--state", tmp + "/state.json", *(["--dcdc-only"] if only else []))
import dbus
bus = dbus.SessionBus()
def tree(svc): return {str(k): (None if isinstance(v, dbus.Array) and not len(v) else str(v)) for k, v in bus.get_object(svc, "/", introspect=False).GetValue(dbus_interface="com.victronenergy.BusItem").items()}
bus.get_object("com.victronenergy.settings", "/Settings/Services/Bol", introspect=False).SetValue(1, dbus_interface="com.victronenergy.BusItem"); time.sleep(20)
def snap():
    o = {"system/" + k: v for k, v in tree("com.victronenergy.system").items() if not re.search(r"Timers|Time$|Uptime|Serial", k)}
    o.update({"MultiPlus/" + k: v for k, v in tree("com.victronenergy.vebus.ttyS4").items()}); return o
a = snap(); time.sleep(8); b = snap(); noise = {k for k in a if a[k] != b.get(k)}
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.settimeout(3)
def dev(mac, rt, raw):
    r = json.loads(subprocess.check_output(["/tmp/decode_cli", "raw", rt, raw])); s.sendto(json.dumps(dict({"v": 1, "t": "dev", "gw": "a0b1c2d3e4f5", "mac": mac, "pid": 0xA3F0 if rt == "0F" else 0xA389, "name": "Test"}, **r)).encode(), ("127.0.0.1", PORT))
for i in range(25):
    dev("c0ffee000006", "0F", (3 | 1420 << 16 | 499 << 32 | 1385 << 48 | 520 << 64).to_bytes(14, "little").hex())
    dev("c0ffee000001", "02", "ffffe50400000000030000f40140df03"); dev("c0ffee000002", "01", "0300fb09650032000901ffff31bc45ad"); time.sleep(1)
new = sorted(str(n) for n in bus.list_names() if ".wifi_" in n); c = snap()
diff = {k: (a.get(k), c.get(k)) for k in set(a) | set(c) if a.get(k) != c.get(k) and k not in noise}
s.sendto(b'{"v":1,"t":"hello","gw":"a0b1c2d3e4f5"}', ("127.0.0.1", PORT)); ack = json.loads(s.recv(4096))["dev"]
print("i enhetslistan:", new); print("svar till bryggan:", ack)
if new: print("värden:", {k: v for k, v in tree(new[0]).items() if "Dc" in k or k in ("State", "ProductName")})
print("laddgräns till MultiPlus:", a["MultiPlus/BatteryOperationalLimits/MaxChargeCurrent"], "->", c["MultiPlus/BatteryOperationalLimits/MaxChargeCurrent"], "| batterimonitor:", c.get("system/ActiveBatteryService"), "| BMS:", c.get("system/ActiveBmsService"))
print("jämförda värden:", len(a), " ändrade:", len(diff)); [print("   ", k, *v) for k, v in sorted(diff.items())[:14]]
for x in reversed(P): x.terminate()
bus_p.terminate()
if any("Traceback" in open(tmp + "/log%d" % i).read() for i in (1, 3)): print(open(tmp + "/log3").read()[-1500:])
os._exit(1 if only and (diff or len(new) != 1) else 0)
