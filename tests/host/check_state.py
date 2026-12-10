#!/usr/bin/env python3
"""Validates the JSON printed by test_state with a real JSON parser."""
import json
import sys

raw = None
for line in sys.stdin:
    if line.startswith("STATE_JSON:"):
        raw = line[len("STATE_JSON:"):].strip()
        break
if raw is None:
    sys.exit("test_state did not print STATE_JSON")

d = json.loads(raw)

assert d["id"] == "climate-test"
assert d["no"] == "1"
assert d["name"] == "Test Server"
assert d["rev"] == 5
assert d["fw"] == "0.4.0"

t = d["target"]
assert t["power"] == 0
assert t["loop_mask"] == 31
assert t["manual"] is True
assert t["temp_c_x100"] == 2300
assert t["rh_x100"] == 7000
assert t["co2"] == 900
assert t["lux"] == 500
assert t["soil_pct"] == 60
assert t["pwm"] == [1000, 200, 300, 400, 500, 600, 700]
assert t["relays"] == 5

m = d["telem"]
assert m["valid"] is True
assert m["temp_c_x100"] == 2437
assert m["rh_x100"] == 5812
assert m["co2"] == 712
assert m["tvoc"] == 88
assert m["lux"] == 421
assert m["soil_raw"] == 1800
assert m["soil_pct"] == 48
assert m["water_g"] == 3200
assert m["pwm"] == [300, 250, 0, 1000, 0, 0, 0]
assert m["relays"] == 3
assert m["status"] == 31
assert m["faults"] == 2
assert m["applied_rev"] == 5

assert d["ctrl"]["online"] is True
assert d["ctrl"]["name"] == "Test CTRL"
assert d["ctrl"]["rssi"] == -55
assert d["ctrl"]["mac"] == "24:6f:28:aa:bb:cc"
assert d["net"]["sta"] is True
assert d["net"]["ip"] == "192.168.1.42"
assert d["net"]["ap_ssid"] == "Climate-TEST"
assert d["net"]["ap_clients"] == 1
assert d["net"]["channel"] == 6
assert d["history"] == {"temp": [2437], "rh": [5812]}

print("state JSON tests: OK")
