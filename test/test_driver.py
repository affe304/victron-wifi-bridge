#!/usr/bin/python3.12
"""Runs the real driver on a private D-Bus with Victron's own localsettings and feeds it
with real advertisements, decoded by the firmware's decoder, over UDP."""
import json, os, re, signal, socket, subprocess, sys, tempfile, time
D = os.path.dirname(os.path.abspath(__file__)); LS = sys.argv[1]
tmp = tempfile.mkdtemp(); PORT = 28550
p = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address"], stdout=subprocess.PIPE, text=True)
os.environ["DBUS_SESSION_BUS_ADDRESS"] = p.stdout.readline().strip()
import dbus
bus = dbus.SessionBus()
ls = subprocess.Popen(["/usr/bin/python3.12", LS + "/localsettings.py", "--path=" + tmp, "--no-delay"], stdout=open(tmp + "/ls.log", "w"), stderr=subprocess.STDOUT)
time.sleep(2)
def driver(*a):
    d = subprocess.Popen(["/usr/bin/python3.12", "-u", D + "/../cerbo/victron-wifi/dbus-victron-wifi.py", "--port", str(PORT), "--state", tmp + "/state.json"], stdout=open(tmp + "/drv.log", "a"), stderr=subprocess.STDOUT)
    time.sleep(1.5); return d
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.settimeout(2)
GW = "a0b1c2d3e4f5"
def send(m): s.sendto(json.dumps(dict({"v": 1, "gw": GW}, **m)).encode() if isinstance(m, dict) else m, ("127.0.0.1", PORT))
def adv(mac, name, hexa, key, **o):
    r = json.loads(subprocess.check_output(["/tmp/decode_cli", "adv", hexa, key]))
    m = dict({"t": "dev", "mac": mac, "name": name, "rssi": -60}, **r); m.update(o); send(m)
def raw(mac, name, pid, rt, pl, **o):
    r = json.loads(subprocess.check_output(["/tmp/decode_cli", "raw", rt, pl])); send(dict({"t": "dev", "mac": mac, "name": name, "pid": pid}, **r, **o))
def services(): return sorted(str(n) for n in bus.list_names() if ".wifi_" in n)
def get(svc, path):
    v = bus.get_object(svc, path, introspect=False)
    val = v.GetValue(dbus_interface="com.victronenergy.BusItem"); return None if isinstance(val, dbus.Array) else val
def ack():
    send({"t": "hello"}); return json.loads(s.recv(4096))
n = 0
def ok(what, cond, info=""):
    global n; n += 1; print(("ok   " if cond else "FAIL ") + what, info if not cond else "")
    if not cond: print(open(tmp + "/drv.log").read()); cleanup(1)
def cleanup(rc):
    for x in (d, ls, p): x.terminate()
    os._exit(rc)
d = driver()
AFF = "aff4d0995b7d1e176c0c33ecb9e70dcd"
adv("c0ffee000001", "Förbrukning", "100289a302b040af925d09a4d89aa0128bdef48c6298a9", AFF)
adv("c0ffee000002", "", "100242a0016207adceb37b605d7e0ee21b24df5c", "adeccb947395801a4dd45a2eaa44bf17")
adv("c0ffee000003", "Landström", "100030a308f926c1b5170a0d2280335bf12d5ed083", "c129cf8f75c3fe5a1655b481e205fb7d")
adv("c0ffee000004", "Orion", "1000c0a304121d64ca8d442b90bbdf6a8cba", "64ba49f1a8562e45197a8e1fe50d7658")
raw("c0ffee000005", "smallBMS", 0xA3E5, "0A", b"\x00@8\x8b\n\xfa\xff\x95\x15U\x14\x8c\xcf\x02\x00\xff".hex())
raw("c0ffee000006", "Orion XS", 0xA3F0, "0F", (3 | 1420 << 16 | 499 << 32 | 1385 << 48 | 520 << 64).to_bytes(14, "little").hex())
adv("c0ffee000007", "Vindkraft", "100289a30d787fafde83ccec982199fd815286", AFF)
time.sleep(1)
B, SC, CH = ("com.victronenergy.%s.wifi_c0ffee00000%d" % x for x in (("battery", 1), ("solarcharger", 2), ("charger", 3)))
ok("7 devices on D-Bus", len(services()) == 7, services())
ok("battery values", (get(B, "/Dc/0/Voltage"), get(B, "/Soc"), get(B, "/TimeToGo")) == (12.53, 50, None))
ok("names", get(B, "/CustomName") == "Förbrukning" and get(B, "/ProductName") == "SmartShunt 500A/50mV" and get(SC, "/ProductName") == "BlueSolar Charger MPPT 75/15")
ok("not for shared voltage sense", get(B, "/Mgmt/InsecureConnection") == 1 and get(B, "/Connected") == 1)
inst = [int(get(x, "/DeviceInstance")) for x in services()]
ok("two batteries have different instances", get(B, "/DeviceInstance") != get(B[:-1] + "5", "/DeviceInstance"), inst)
ok("Orion XS as alternator", get("com.victronenergy.alternator.wifi_c0ffee000006", "/Dc/0/Power") == 709)
M = "com.victronenergy.dcsource.wifi_c0ffee000007"
ok("DC meter: type first, name later", get(M, "/Settings/MonitorMode") == -3 and get(M, "/ProductName") is None)
a = ack(); ok("ack reports devices", a["dev"]["c0ffee000001"] == {"s": "ok", "p": "SmartShunt 500A/50mV"} and len(a["dev"]) == 7, a)
raw("c0ffee000006", "Orion XS", 0xA3F0, "0F", (11 | 1420 << 16).to_bytes(14, "little").hex()); time.sleep(.5)
ok("Orion XS in PSU mode moves to dcdc", [x for x in services() if x.endswith("6")] == ["com.victronenergy.dcdc.wifi_c0ffee000006"], services())
for j in (b"", b"{", b"[]", b"\xff\xfe", json.dumps({"v": 1, "gw": GW, "t": "dev", "mac": "c0ffee000009", "role": "vebus", "d": {}}).encode(), json.dumps({"v": 1, "gw": GW, "t": "dev", "mac": "c0ffee000009", "role": "battery/../x", "d": {}}).encode()): send(j)
send({"t": "dev", "mac": "c0ffee000001", "role": "battery", "pid": 0xA389, "name": "Förbrukning", "d": {"/Dc/0/Voltage": 12.6, "/Mode": 4, "/Soc": "full", "/Dc/0/Current": -3.2}}); time.sleep(.5)
ok("garbage ignored, update works", len(services()) == 7 and get(B, "/Dc/0/Voltage") == 12.6 and get(B, "/Soc") == 50, services())
bus.get_object(B, "/CustomName", introspect=False).SetValue("Servicebatteri", dbus_interface="com.victronenergy.BusItem")
for y in (.50, .53, .02):
    raw("c0ffee000002", "", 0xA042, "01", (3 | 1388 << 16 | 14 << 32 | round(y * 100) << 48 | 19 << 64).to_bytes(12, "little").hex()); time.sleep(.2)
ok("total yield grows over midnight", abs(get(SC, "/Yield/User") - .52) < 1e-9, get(SC, "/Yield/User"))
d.terminate(); d.wait(); time.sleep(.5); ok("clean stop", d.returncode == 0 and not services(), d.returncode)
d = driver()
adv("c0ffee000001", "Förbrukning", "100289a302b040af925d09a4d89aa0128bdef48c6298a9", AFF)
raw("c0ffee000002", "", 0xA042, "01", (3 | 1388 << 16 | 14 << 32 | 5 << 48 | 19 << 64).to_bytes(12, "little").hex()); time.sleep(.7)
ok("name from the GX and yield survive a restart", get(B, "/CustomName") == "Servicebatteri" and abs(get(SC, "/Yield/User") - .55) < 1e-9, (get(B, "/CustomName"), get(SC, "/Yield/User")))
adv("c0ffee000003", "Landström", "100030a308f926c1b5170a0d2280335bf12d5ed083", "c129cf8f75c3fe5a1655b481e205fb7d")
print("waiting 65 s for the silence rules"); time.sleep(33)
ok("silent charger shown as off", (get(CH, "/State"), get(CH, "/Dc/0/Current"), get(CH, "/Dc/0/Voltage"), get(CH, "/Connected")) == (0, 0, None, 1))
time.sleep(32)
ok("silent battery: no old values left", (get(B, "/Dc/0/Voltage"), get(B, "/Soc"), get(B, "/Connected")) == (None, None, 0))
adv("c0ffee000001", "Förbrukning", "100289a302b040af925d09a4d89aa0128bdef48c6298a9", AFF); time.sleep(.5)
ok("battery back", (get(B, "/Dc/0/Voltage"), get(B, "/Connected")) == (12.53, 1))
log = open(tmp + "/drv.log").read(); ok("no errors in the log", "Traceback" not in log and "Exception" not in log, log)
print(n, "checks"); print(log); cleanup(0)
