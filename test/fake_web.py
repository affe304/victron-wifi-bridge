"""Serves the bridge's web page with made-up data, to look at it on a PC."""
import json, re, sys
from http.server import *
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../firmware/web"))
from build_web import page
H = page()
MODE = sys.argv[1] if len(sys.argv) > 1 else "run"
import re as _re
_src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../firmware/src/n2k_map.cpp"), encoding="utf8").read()
PG = [{"p":int(p),"name":a,"en":b,"f":c,"from":d,"sent":271,"age":1} for p,a,b,c,d in _re.findall(r'\{(\d{6}), "([^"]*)", "([^"]*)", "([^"]*)",\s*"([^"]*)"\}', _src)]
run = {"n2k":{"on":True,"tx":4,"rx":3,"sent":812,"heard":True,"next":13,"pgn":PG},"fw":"1.3.4","up":812,"net":{"inet":True,"latest":"1.3.5","newer":True,"checked":600,"st":"idle","repo":"affe304/victron-wifi-bridge","board":"esp32c3"},"wifi":{"ok":True,"ssid":"VAGA","ip":"192.168.1.60","rssi":-58,"ap":False},"cerbo":{"ok":True,"manual":"","ip":"192.168.1.50","drv":"1.0.0","venus":"v3.85"},
"dev":[{"mac":"C0:FF:EE:00:00:01","name":"Förbrukning","product":"SmartShunt 500A/50mV","role":"battery","inst":10,"wrongKey":False,"cerbo":"ok","age":1,"heard":0,"rssi":-61,"readout":True,"supported":True,"d":{"/Dc/0/Voltage":13.27,"/Dc/0/Current":-12.345,"/Soc":87.6},"pgn":[127508,127506]},
{"mac":"C0:FF:EE:00:00:02","name":"Solpanel","product":"SmartSolar Charger MPPT 100/30","role":"solarcharger","inst":11,"wrongKey":False,"cerbo":"ok","age":0,"heard":0,"rssi":-70,"readout":True,"supported":True,"d":{"/State":3,"/Dc/0/Voltage":13.3,"/Dc/0/Current":8.4,"/Yield/Power":112},"pgn":[127508,127506,127507]},
{"mac":"C0:FF:EE:00:00:03","name":"Orion","product":"Orion XS 12V/12V-50A","role":"alternator","inst":12,"wrongKey":True,"cerbo":"","heard":1,"rssi":-80,"readout":True,"supported":True}],
"near":[{"mac":"C0:FF:EE:00:00:04","name":"smallBMS HQ2430ABCDE","rssi":-66,"readout":True,"type":"BMS","supported":True},{"mac":"C0:FF:EE:00:00:05","name":"Blue Smart IP22 Charger","rssi":-79,"readout":False},{"mac":"C0:FF:EE:00:00:06","name":"","rssi":-88,"readout":True,"type":"BatteryProtect","supported":False}]}
new = {"net":{"inet":False,"st":"idle"},"n2k":{"on":False,"tx":4,"rx":3,"sent":0,"heard":False,"next":10,"pgn":[{**p,"sent":0,"age":None} for p in PG]},"fw":"1.3.4","up":12,"wifi":{"ok":False,"ssid":"","ap":True},"cerbo":{"ok":False,"manual":"","drv":"","venus":""},"dev":[],"near":[]}
class S(BaseHTTPRequestHandler):
    def out(s, t, b, c=200): s.send_response(c); s.send_header("Content-Type", t); s.end_headers(); s.wfile.write(b.encode())
    def do_GET(s):
        if s.path == "/": s.out("text/html; charset=utf-8", H)
        elif s.path == "/api/status": s.out("application/json", json.dumps(run if MODE == "run" else new))
        else: s.out("application/json", json.dumps({"busy":False,"nets":[{"ssid":"VAGA","rssi":-50},{"ssid":"Gästhamn","rssi":-70}]}))
    def do_POST(s):
        from urllib.parse import parse_qsl
        a = dict(parse_qsl(s.rfile.read(int(s.headers["Content-Length"])).decode())); print(s.path, a, flush=True)
        if s.path == "/api/match":
            known = {"aff4d0995b7d1e176c0c33ecb9e70dcd": ("C0:FF:EE:00:00:01", "Förbrukning", "Battery monitor", True), "64ba49f1a8562e45197a8e1fe50d7658": ("C0:FF:EE:00:00:04", "smallBMS HQ2430ABCDE", "BMS", False)}
            k = known.get(a["key"])
            return s.out("application/json", json.dumps({"state":"ok","key":a["key"],"mac":k[0],"name":k[1],"type":k[2],"known":k[3],"supported":True} if k else {"state":"silent","key":a["key"],"mac":a.get("mac","")}))
        if s.path == "/api/device" and len(a.get("key","")) == 32: return s.out("application/json", '{"ok":true}')
        s.out("application/json", json.dumps({"error":"The key must have 32 characters, 0-9 and A-F."}), 400)
    def log_message(s, *a): pass
HTTPServer(("127.0.0.1", 8099 if MODE == "run" else 8098), S).serve_forever()
