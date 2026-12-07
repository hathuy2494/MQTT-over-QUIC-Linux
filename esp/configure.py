"""Write private, local firmware configuration for either ESP."""
import argparse
import getpass
import ipaddress
import json
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--ssid", required=True)
parser.add_argument("--broker", required=True, type=ipaddress.IPv4Address)
args = parser.parse_args()
password = getpass.getpass("Wi-Fi password: ")
if not 1 <= len(args.ssid.encode()) <= 32 or len(password.encode()) > 63:
    parser.error("Invalid SSID or passphrase length")
cfg = {"LAB_SSID": args.ssid, "LAB_WIFI_PASS": password, "LAB_BROKER": str(args.broker)}
Path(__file__).with_name("lab_config.h").write_text(
    "#pragma once\n" + "".join(f"#define {k} {json.dumps(v,ensure_ascii=False)}\n" for k,v in cfg.items()), encoding="utf-8")
