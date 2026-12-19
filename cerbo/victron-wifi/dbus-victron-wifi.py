#!/usr/bin/env python3
"""dbus-victron-wifi: shows the devices of a Victron WiFi-brygga (ESP32) on a GX device.

The bridge reads Victron BLE Instant Readout and sends the decoded values as JSON over
UDP. Every device becomes its own D-Bus service, com.victronenergy.<role>.wifi_<mac>, so
that it appears in the device list, on VRM, over MQTT and in Node-RED. Read only.
"""

import argparse
import json
import logging
import os
import re
import signal
import socket
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "ext", "velib_python"))

import dbus  # noqa: E402
import dbus.bus  # noqa: E402
from dbus.mainloop.glib import DBusGMainLoop  # noqa: E402
from gi.repository import GLib  # noqa: E402
from vedbus import VeDbusService  # noqa: E402

import products  # noqa: E402

VERSION = "1.1.0"
PORT = 18550
PROCESS_NAME = "dbus-victron-wifi"
CONNECTION = "Bluetooth via WiFi"
STATE_FILE = os.path.join(HERE, "state.json")
# With this file present (a GX that runs an ESS) only DC/DC converters are let through, always
# as com.victronenergy.dcdc. systemcalc, which runs ESS and DVCC, does not use that class. It
# does use alternator (an Orion XS charger), solarcharger, battery, charger and the DC meters.
DCDC_ONLY_FILE = os.path.join(HERE, "dcdc-only")

STALE_AFTER = 60  # no data this long: values become unknown, device not connected
CHARGER_OFF_AFTER = 30  # an AC charger is silent when it has no mains: show it as off
REMOVE_AFTER = 600  # ... and after this long the device leaves the list
SAVE_INTERVAL = 600  # spare the flash memory
RETRY_AFTER = 10
DEFAULT_INSTANCE = 40
MAX_DEVICES = 64
RECORD_DCDC = 0x04
RECORD_ORION_XS = 0x0F
RECORD_BMS = 0x0A  # Lynx Smart BMS (NG), VE.Bus BMS NG, smallBMS NG

SETTINGS = "com.victronenergy.settings"
BLE_SENSORS = "com.victronenergy.ble"
BUSITEM = "com.victronenergy.BusItem"

# gui-v2 decides what kind of DC meter it is as soon as the device has a name, so the
# name of these has to come last (found by the venus-os-victron-ble project)
NAME_DELAY = {"dcsource": 10, "dcload": 10, "dcsystem": 10}

FORMATS = (
    (re.compile(r"/(Voltage|V|MidVoltage|MinCellVoltage|MaxCellVoltage)$"), "%.2fV"),
    (re.compile(r"/(Current|I)$"), "%.1fA"),
    (re.compile(r"/(Power|P)$"), "%.0fW"),
    (re.compile(r"/S$"), "%.0fVA"),
    (re.compile(r"/(Soc|MidVoltageDeviation)$"), "%.1f%%"),
    (re.compile(r"/Temperature$"), "%.1fC"),
    (re.compile(r"/ConsumedAmphours$"), "%.1fAh"),
    (re.compile(r"/TimeToGo$"), "%.0fs"),
    (re.compile(r"/(Yield|User)$"), "%.2fkWh"),
)

# What a bridge may publish. Everything else in a packet is ignored.
ALARMS = (
    "LowVoltage HighVoltage LowSoc LowStarterVoltage HighStarterVoltage LowTemperature HighTemperature "
    "MidVoltage Overload Ripple LowVoltageAcOut HighVoltageAcOut LowCellVoltage HighCurrent "
    "HighInternalTemperature Contactor BmsCable LoadDisconnect"
).split()
PATHS = set(
    "/State /ErrorCode /DeviceOffReason /NrOfOutputs /Soc /ConsumedAmphours /TimeToGo "
    "/Dc/0/Voltage /Dc/0/Current /Dc/0/Power /Dc/0/Temperature /Dc/0/MidVoltage /Dc/0/MidVoltageDeviation "
    "/Dc/1/Voltage /Dc/1/Current /Dc/2/Voltage /Dc/2/Current /Dc/In/V /Dc/In/I /Dc/In/P "
    "/Ac/Out/L1/V /Ac/Out/L1/I /Ac/Out/L1/S /Ac/In/L1/I /Yield/Power /History/Daily/0/Yield /Load/I "
    "/System/MinCellVoltage /System/MaxCellVoltage /Io/AllowToCharge /Io/AllowToDischarge "
    "/Io/ExternalRelay /Settings/MonitorMode".split()
) | set("/Alarms/" + a for a in ALARMS)
ROLES = {
    "battery": "Battery monitor",
    "solarcharger": "Solar charger",
    "charger": "AC charger",
    "inverter": "Inverter",
    "dcdc": "DC/DC converter",
    "alternator": "DC/DC charger",
    "fuelcell": "Fuel cell",
    "dcsource": "DC energy meter",
    "dcload": "DC energy meter",
    "dcsystem": "DC energy meter",
}

log = logging.getLogger(PROCESS_NAME)


def bus_type():
    return dbus.bus.BUS_SESSION if "DBUS_SESSION_BUS_ADDRESS" in os.environ else dbus.bus.BUS_SYSTEM


def venus_version():
    try:
        with open("/opt/victronenergy/version") as f:
            return f.readline().strip()
    except OSError:
        return ""


def gettext(path, value):
    if value is None:
        return "---"
    for pattern, fmt in FORMATS:
        if pattern.search(path):
            return fmt % value
    return str(value)


def parse_packet(data):
    """One UDP packet -> dict with checked content, or None."""
    try:
        msg = json.loads(data.decode("utf-8"))
    except (ValueError, UnicodeDecodeError):
        return None
    if not isinstance(msg, dict) or msg.get("v") != 1 or not re.match(r"^[0-9a-f]{12}$", str(msg.get("gw"))):
        return None
    if msg.get("t") == "hello":
        return {"t": "hello", "gw": msg["gw"]}
    if msg.get("t") != "dev" or not re.match(r"^[0-9a-f]{12}$", str(msg.get("mac"))):
        return None
    if msg.get("role") not in ROLES or not isinstance(msg.get("d"), dict):
        return None
    pid = msg.get("pid")
    values = {}
    for path, value in msg["d"].items():
        if path not in PATHS:
            continue
        if value is None or (type(value) in (int, float) and abs(value) < 1e10):
            values[path] = value
    return {
        "t": "dev",
        "gw": msg["gw"],
        "mac": msg["mac"],
        "role": msg["role"],
        "pid": pid if type(pid) is int and 0 <= pid <= 0xFFFF else 0,
        "rt": msg.get("rt"),
        "name": str(msg.get("name") or "")[:32],
        "d": values,
    }


class State:
    """Names and solar yield counters, kept over restarts."""

    def __init__(self, path):
        self.path = path
        self.dirty = False
        self.saved = time.monotonic()
        try:
            with open(path) as f:
                self.data = json.load(f)
            if not isinstance(self.data, dict):
                raise ValueError
        except (OSError, ValueError):
            self.data = {}

    def device(self, mac):
        return self.data.setdefault(mac, {})

    def save(self, force=False):
        if not self.dirty or not (force or time.monotonic() - self.saved > SAVE_INTERVAL):
            return
        self.saved = time.monotonic()
        try:
            tmp = self.path + ".tmp"
            with open(tmp, "w") as f:
                json.dump(self.data, f)
                f.flush()
                os.fsync(f.fileno())
            os.replace(tmp, self.path)
            self.dirty = False
        except OSError as e:
            log.warning("cannot save %s: %s", self.path, e)


class Device:
    def __init__(self, mac, driver):
        self.mac = mac
        self.driver = driver
        self.role = None
        self.pid = 0
        self.record_type = None
        self.conn = None
        self.service = None
        self.values = {}
        self.last = 0.0
        self.retry_at = 0.0
        self.names_at = None
        self.connected = False
        self.silent = False
        self.status = ""

    @property
    def product(self):
        if self.pid not in products.NAMES and self.record_type == RECORD_BMS:
            return "Victron BMS"
        return products.NAMES.get(self.pid) or ROLES.get(self.role, "Victron")

    @property
    def custom_name(self):
        return self.driver.state.device(self.mac).get("name", "")

    # -- names: whoever changed it last wins, the bridge's page or the GX

    def bridge_name(self, name):
        st = self.driver.state.device(self.mac)
        if st.get("bridge_name") != name:
            st["bridge_name"] = st["name"] = name
            self.driver.state.dirty = True
            if self.service and self.names_at is None:
                self.service["/CustomName"] = name

    def _renamed(self, _path, value):
        self.driver.state.device(self.mac)["name"] = str(value)[:64]
        self.driver.state.dirty = True
        self.driver.state.save(force=True)
        return True

    # -- D-Bus service

    def create(self):
        instance = self.driver.instance(self.mac, self.role)
        delay = NAME_DELAY.get(self.role, 0)
        # Every service exports "/" and so needs a connection of its own
        conn = dbus.bus.BusConnection(bus_type())
        conn.set_exit_on_disconnect(False)
        try:
            s = VeDbusService("com.victronenergy.%s.wifi_%s" % (self.role, self.mac), bus=conn, register=False)
            s.add_path("/Mgmt/ProcessName", PROCESS_NAME)
            s.add_path("/Mgmt/ProcessVersion", VERSION)
            s.add_path("/Mgmt/Connection", CONNECTION)
            # As for Victron's own Bluetooth devices: not used for shared voltage sense
            s.add_path("/Mgmt/InsecureConnection", 1)
            s.add_path("/DeviceInstance", instance)
            s.add_path("/ProductId", self.pid, gettextcallback=lambda p, v: "0x%X" % v)
            s.add_path("/ProductName", None if delay else self.product)
            s.add_path(
                "/CustomName", "" if delay else self.custom_name, writeable=True, onchangecallback=self._renamed
            )
            s.add_path("/FirmwareVersion", None)
            s.add_path("/HardwareVersion", None)
            s.add_path("/Serial", None)
            s.add_path("/Connected", 1)
            if self.role == "inverter":
                s.add_path("/IsInverterCharger", 0)
            for path in sorted(self.values):
                s.add_path(path, self.values[path], gettextcallback=gettext)
            s.register()
        except Exception:
            conn.close()
            raise
        self.conn, self.service = conn, s
        self.connected = True
        self.names_at = time.monotonic() + delay if delay else None
        log.info("%s: %s added as %s, instance %d", self.mac, self.product, self.role, instance)

    def remove(self, why):
        if self.service:
            self.service.__del__()
            self.conn.close()
            log.info("%s: %s removed (%s)", self.mac, self.product, why)
        self.service = self.conn = self.names_at = None
        self.connected = False

    def _write(self, values, connected=True):
        with self.service as s:
            for path, value in values.items():
                if path in s:
                    s[path] = value
            if connected != self.connected:
                s["/Connected"] = int(connected)
        self.connected = connected

    def update(self, msg, now):
        self.last = now
        self.silent = False
        self.bridge_name(msg["name"])
        if msg["role"] != self.role or msg["pid"] != self.pid:
            self.remove("other device type")
            self.role, self.pid, self.record_type = msg["role"], msg["pid"], msg["rt"]
        values = dict(msg["d"])
        if self.role == "solarcharger":
            values["/Yield/User"] = self.driver.total_yield(self.mac, values.get("/History/Daily/0/Yield"))
        if self.service and not set(values) <= set(self.values):
            self.remove("more values")  # a new bridge version
        self.values = values

        if self.mac in self.driver.native:
            self.status = "native"
            self.remove("read by the GX itself")
            return
        if self.service:
            self._write(values)
            self.status = "ok"
            return
        if now < self.retry_at:
            return
        try:
            self.create()
            self.status = "ok"
        except Exception as e:
            self.status = "error"
            self.retry_at = now + RETRY_AFTER
            log.warning("%s: cannot add the device: %s", self.mac, e)

    def tick(self, now):
        if not self.service:
            return
        if self.names_at is not None and now >= self.names_at:
            self.names_at = None
            with self.service as s:
                s["/ProductName"] = self.product
                s["/CustomName"] = self.custom_name
        silent = now - self.last
        if self.role == "charger" and silent > CHARGER_OFF_AFTER and silent <= REMOVE_AFTER:
            if not self.silent:
                self.silent = True
                off = {p: 0 if p == "/State" or p.endswith("Current") and self.values[p] is not None else None
                       for p in self.values}
                off["/NrOfOutputs"] = self.values.get("/NrOfOutputs")
                off["/ErrorCode"] = 0
                self._write(off)
        elif silent > REMOVE_AFTER:
            self.remove("no data")
        elif silent > STALE_AFTER and self.connected:
            log.info("%s: no data for %d s", self.mac, STALE_AFTER)
            self._write({p: None for p in self.values if p != "/Settings/MonitorMode"}, connected=False)


class Driver:
    def __init__(self, port, state_file, dcdc_only=False):
        self.dcdc_only = dcdc_only
        self.blocked = {}  # mac -> time, devices kept out by dcdc_only
        self.bus = dbus.bus.BusConnection(bus_type())
        self.state = State(state_file)
        self.venus = venus_version()
        self.devices = {}
        self.native = set()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("0.0.0.0", port))
        self.sock.setblocking(False)
        GLib.io_add_watch(self.sock.fileno(), GLib.IO_IN, self.receive)
        GLib.timeout_add_seconds(1, self.tick)
        GLib.timeout_add_seconds(30, self.check_native)
        self.check_native()

    def instance(self, mac, role):
        """The VRM instance: localsettings hands out a free one and remembers it."""
        path = "/Settings/Devices/victronwifi_%s/ClassAndVrmInstance" % mac
        wanted = "%s:%d" % (role, DEFAULT_INSTANCE)
        result = self.bus.call_blocking(
            SETTINGS, "/", "com.victronenergy.Settings", "AddSettings", "aa{sv}",
            [[{"path": dbus.String(path), "default": dbus.String(wanted)}]], timeout=5,
        )[0]
        if int(result.get("error", -1)) != 0:
            raise RuntimeError("localsettings error %s" % result.get("error"))
        cls, _, number = str(result["value"]).partition(":")
        if cls != role:  # the device changed type
            item = self.bus.get_object(SETTINGS, path, introspect=False)
            item.SetValue(dbus.String(wanted), dbus_interface=BUSITEM, timeout=5)
            number = str(item.GetValue(dbus_interface=BUSITEM, timeout=5)).partition(":")[2]
        return int(number)

    def total_yield(self, mac, today):
        """VRM wants a counter that only grows; the readout has only today's yield."""
        st = self.state.device(mac)
        if today is not None:
            last = st.get("today")
            if last is not None and today != last:
                st["total"] = round(st.get("total", 0) + (today - last if today > last else today), 2)
            if today != last:
                st["today"] = today
                self.state.dirty = True
        return st.get("total") or None

    def check_native(self):
        """Devices that Venus OS itself reads over Bluetooth (BMS NG) are left to it."""
        native = set()
        try:
            if self.bus.name_has_owner(BLE_SENSORS):
                tree = self.bus.get_object(BLE_SENSORS, "/Devices", introspect=False).GetValue(
                    dbus_interface=BUSITEM, timeout=5
                )
                for path, value in tree.items():
                    m = re.match(r"^victron_([0-9a-f]{12})/Enabled$", str(path))
                    if m and value == 1:
                        native.add(m.group(1))
        except (dbus.exceptions.DBusException, AttributeError) as e:
            log.debug("ble check: %s", e)
        self.native = native
        return True

    def receive(self, *_):
        for _n in range(50):
            try:
                data, addr = self.sock.recvfrom(4096)
            except (BlockingIOError, InterruptedError):
                break
            except OSError as e:
                log.warning("receive: %s", e)
                break
            msg = parse_packet(data)
            if msg is None:
                continue
            if msg["t"] == "hello":
                self.ack(addr)
                continue
            if self.dcdc_only:
                if msg["role"] not in ("dcdc", "alternator") or msg["rt"] not in (RECORD_DCDC, RECORD_ORION_XS):
                    if msg["mac"] not in self.blocked and len(self.blocked) < MAX_DEVICES:
                        log.info("%s: %s not shown, only DC/DC converters are let through", msg["mac"], msg["role"])
                    if msg["mac"] in self.blocked or len(self.blocked) < MAX_DEVICES:
                        self.blocked[msg["mac"]] = time.monotonic()
                    continue
                msg["role"] = "dcdc"
            dev = self.devices.get(msg["mac"])
            if dev is None:
                if len(self.devices) >= MAX_DEVICES:
                    continue
                dev = self.devices[msg["mac"]] = Device(msg["mac"], self)
            try:
                dev.update(msg, time.monotonic())
            except Exception:
                log.exception("%s: update failed", msg["mac"])
        return True

    def ack(self, addr):
        now = time.monotonic()
        devs = {
            d.mac: {"s": d.status, "p": d.product}
            for d in self.devices.values()
            if now - d.last < STALE_AFTER
        }
        devs.update((mac, {"s": "blocked"}) for mac, t in self.blocked.items() if now - t < STALE_AFTER)
        out = {"v": 1, "t": "ack", "drv": VERSION, "venus": self.venus, "dev": dict(list(devs.items())[:20])}
        try:
            self.sock.sendto(json.dumps(out, separators=(",", ":")).encode(), addr)
        except OSError as e:
            log.debug("ack: %s", e)

    def tick(self):
        now = time.monotonic()
        for mac, dev in list(self.devices.items()):
            try:
                dev.tick(now)
            except Exception:
                log.exception("%s: tick failed", mac)
            if dev.service is None and now - dev.last > REMOVE_AFTER:
                del self.devices[mac]
        self.state.save()
        return True


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", type=int, default=PORT)
    ap.add_argument("--state", default=STATE_FILE)
    ap.add_argument("--dcdc-only", action="store_true", default=os.path.exists(DCDC_ONLY_FILE))
    ap.add_argument("--debug", action="store_true")
    args = ap.parse_args()
    logging.basicConfig(level=logging.DEBUG if args.debug else logging.INFO, format="%(levelname)s %(message)s")
    log.info(
        "version %s, Venus OS %s, UDP port %d%s",
        VERSION, venus_version() or "?", args.port, ", DC/DC converters only" if args.dcdc_only else "",
    )

    DBusGMainLoop(set_as_default=True)
    driver = Driver(args.port, args.state, args.dcdc_only)
    loop = GLib.MainLoop()
    for sig in (signal.SIGTERM, signal.SIGINT):
        GLib.unix_signal_add(GLib.PRIORITY_HIGH, sig, loop.quit)
    loop.run()
    driver.state.save(force=True)


if __name__ == "__main__":
    main()
