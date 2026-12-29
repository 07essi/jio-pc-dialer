#!/usr/bin/env python3
"""JioFiber router discovery & zero-OTP (nwk_intf=eth) provisioning for Linux PC."""

import ipaddress
import json
import os
import secrets
import socket
import ssl
import sys
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET
from pathlib import Path

CONFIG_DIR = Path.home() / ".config" / "jio-pc-dialer"
IDENTITY_PATH = CONFIG_DIR / "identity.json"
ACCOUNT_PATH = CONFIG_DIR / "account.json"


def is_private_lan_host(host: str) -> bool:
    try:
        ip = ipaddress.ip_address(host.strip())
        return ip.is_private or ip.is_loopback
    except ValueError:
        return host.startswith("192.168.") or host.startswith("10.")


def djb2_hash_32(text: str) -> int:
    h = 0
    for b in text.encode("utf-8"):
        h = ((h * 33) + b) & 0xFFFFFFFF
    return h


def compute_virtual_mac(app_id: str) -> str:
    h = djb2_hash_32(app_id)
    b0 = h & 0xFF
    b1 = (h >> 8) & 0xFF
    b2 = (h >> 16) & 0xFF
    b3 = (h >> 24) & 0xFF
    return f"00:00:{b0:02x}:{b1:02x}:{b2:02x}:{b3:02x}"


def compute_instance_uuid(app_id: str) -> str:
    h = djb2_hash_32(app_id)
    b0 = h & 0xFF
    b1 = (h >> 8) & 0xFF
    b2 = (h >> 16) & 0xFF
    b3 = (h >> 24) & 0xFF
    return f"00000000-0000-1000-8000-0000{b0:02X}{b1:02X}{b2:02X}{b3:02X}"


def get_or_create_identity() -> dict:
    CONFIG_DIR.mkdir(parents=True, exist_ok=True)
    if IDENTITY_PATH.exists():
        data = json.loads(IDENTITY_PATH.read_text())
        if data.get("app_id") and data.get("virtual_mac") and data.get("instance_uuid"):
            return data

    host = "".join(c for c in socket.gethostname() if c.isalnum() or c in "-_") or "LinuxPC"
    app_id = f"{host}-{secrets.token_hex(4)}"
    data = {
        "app_id": app_id,
        "virtual_mac": compute_virtual_mac(app_id),
        "instance_uuid": compute_instance_uuid(app_id),
    }
    IDENTITY_PATH.write_text(json.dumps(data, indent=2))
    return data


def check_request_account(host: str) -> dict:
    url = f"http://{host}:8080/request_account"
    with urllib.request.urlopen(url, timeout=5) as resp:
        return json.loads(resp.read().decode("utf-8"))


def build_provisioning_query(app_id: str, virtual_mac: str) -> str:
    params = [
        ("terminal_sw_version", "RCSAndrd"),
        ("terminal_vendor", app_id),
        ("terminal_model", app_id),
        ("SMS_port", "0"),
        ("act_type", "volatile"),
        ("IMSI", ""),
        ("msisdn", ""),
        ("IMEI", ""),
        ("vers", "0"),
        ("token", ""),
        ("rcs_state", "0"),
        ("rcs_version", "5.1B"),
        ("rcs_profile", "joyn_blackbird"),
        ("client_vendor", "JUIC"),
        ("default_sms_app", "2"),
        ("default_vvm_app", "0"),
        ("device_type", "vvm"),
        ("client_version", "JSEAndrd-1.0"),
        ("mac_address", virtual_mac),
        ("alias", app_id),
        ("nwk_intf", "eth"),
    ]
    return urllib.parse.urlencode(params)


def fetch_provisioning_xml(host: str, query: str) -> str:
    if not is_private_lan_host(host):
        raise ValueError(f"Refusing non-LAN host: {host}")
    url = f"https://{host}:8443/?{query}"
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    ctx.set_ciphers("DEFAULT:@SECLEVEL=0")

    req = urllib.request.Request(url, method="GET")
    with urllib.request.urlopen(req, timeout=10, context=ctx) as resp:
        if resp.status != 200:
            raise RuntimeError(f"Provisioning HTTP {resp.status}")
        return resp.read().decode("utf-8", errors="replace")


def parse_provisioning_xml(xml_text: str, router_host: str, identity: dict) -> dict:
    root = ET.fromstring(xml_text)
    acct = {
        "proxy_host": router_host,
        "proxy_port": 5068,
        "realm": "Jio IMS",
        "home_domain": "",
        "outbound_proxy": "",
        "username": "",
        "password": "",
        "msisdn": "",
        "imsi": "",
        "virtual_mac": identity["virtual_mac"],
        "instance_uuid": identity["instance_uuid"],
    }

    for parm in root.iter():
        if parm.tag.lower().endswith("parm"):
            name = (parm.attrib.get("name") or "").strip().lower()
            val = (parm.attrib.get("value") or "").strip()
            if not name or not val:
                continue
            if name == "username":
                acct["username"] = val
            elif name == "userpwd":
                acct["password"] = val
            elif name == "realm":
                acct["realm"] = val
            elif name == "home_network_domain_name":
                acct["home_domain"] = val
            elif name in ("outbound_proxy", "outboundproxy", "p-cscf", "pcscf", "p-cscf_address", "proxy", "sip_proxy", "addr"):
                if not acct["outbound_proxy"]:
                    acct["outbound_proxy"] = val
            elif name in ("port", "sip_port") and val.isdigit():
                acct["proxy_port"] = int(val)
            elif name == "msisdn" and not acct["msisdn"]:
                acct["msisdn"] = val
            elif name == "imsi":
                acct["imsi"] = val
            elif name == "uuid_value":
                clean = val.strip("<>")
                if clean.lower().startswith("urn:uuid:"):
                    clean = clean[len("urn:uuid:"):]
                acct["instance_uuid"] = clean

    if not acct["msisdn"] and "@" in acct["username"]:
        acct["msisdn"] = acct["username"].split("@", 1)[0]

    if not acct["username"] or not acct["password"]:
        raise RuntimeError("Provisioning XML missing username or password")

    # Derive SIP domain
    dom = acct["home_domain"]
    if not dom or " " in dom:
        if "@" in acct["username"]:
            dom = acct["username"].split("@", 1)[1]
        elif acct["realm"] and " " not in acct["realm"]:
            dom = acct["realm"]
        else:
            dom = "wb.wln.ims.jio.com"
    acct["sip_domain"] = dom

    user_part = acct["username"]
    if "@" not in user_part:
        user_part = f"{user_part}@{dom}"
    if not user_part.startswith("+"):
        user_part = f"+{user_part}"
    acct["id_uri"] = f"sip:{user_part}"
    acct["auth_user"] = acct["username"].lstrip("+")
    return acct


def provision(router_host: str = "192.168.29.1", force: bool = False) -> dict:
    if not force and ACCOUNT_PATH.exists():
        acct = json.loads(ACCOUNT_PATH.read_text())
        if acct.get("username") and acct.get("password") and acct.get("proxy_host") == router_host:
            return acct

    req_info = check_request_account(router_host)
    identity = get_or_create_identity()
    query = build_provisioning_query(identity["app_id"], identity["virtual_mac"])
    xml_text = fetch_provisioning_xml(router_host, query)
    acct = parse_provisioning_xml(xml_text, router_host, identity)
    if req_info.get("msisdn") and not acct.get("msisdn"):
        acct["msisdn"] = req_info["msisdn"]

    CONFIG_DIR.mkdir(parents=True, exist_ok=True)
    ACCOUNT_PATH.write_text(json.dumps(acct, indent=2))
    os.chmod(ACCOUNT_PATH, 0o600)
    return acct


if __name__ == "__main__":
    host = sys.argv[1] if len(sys.argv) > 1 else "192.168.29.1"
    force = "--force" in sys.argv
    acct = provision(host, force=force)
    print(json.dumps({
        "status": "ok",
        "msisdn": acct["msisdn"],
        "username": acct["username"],
        "sip_domain": acct["sip_domain"],
        "proxy": f"{acct['proxy_host']}:{acct['proxy_port']}",
        "id_uri": acct["id_uri"],
        "account_file": str(ACCOUNT_PATH),
    }, indent=2))
