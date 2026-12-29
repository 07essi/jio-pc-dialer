#!/usr/bin/env python3
"""Launcher for JioFiber PC landline dialer."""

import argparse
import os
import subprocess
import sys
from pathlib import Path

from provision import CONFIG_DIR, provision

BASE_DIR = Path(__file__).resolve().parent
BIN_PATH = BASE_DIR / "jio_sip"
DIALER_CONF_PATH = CONFIG_DIR / "dialer.conf"


def load_dialer_conf() -> dict:
    conf = {"display_name": "", "hide_caller_id": False}
    if not DIALER_CONF_PATH.exists():
        return conf
    for line in DIALER_CONF_PATH.read_text(errors="replace").splitlines():
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        k = k.strip()
        v = v.strip()
        if k == "display_name":
            conf["display_name"] = v
        elif k == "hide_caller_id":
            conf["hide_caller_id"] = v in ("1", "true", "yes", "on")
    return conf


def save_dialer_conf(conf: dict) -> None:
    CONFIG_DIR.mkdir(parents=True, exist_ok=True)
    DIALER_CONF_PATH.write_text(
        f"display_name={conf['display_name']}\n"
        f"hide_caller_id={'1' if conf['hide_caller_id'] else '0'}\n"
    )


def main() -> int:
    parser = argparse.ArgumentParser(description="JioFiber PC Landline Dialer")
    parser.add_argument("--host", default="192.168.29.1", help="JioFiber router IP (default: 192.168.29.1)")
    parser.add_argument("--name", default=None, help="SIP Display Name (saved for future calls; pass \"\" to clear)")
    parser.add_argument("--hide-id", action="store_true", help="Hide outgoing Caller ID (Anonymous + Privacy: id)")
    parser.add_argument("--show-id", action="store_true", help="Show outgoing Caller ID (disables saved --hide-id)")
    parser.add_argument("--reprovision", action="store_true", help="Force fresh provisioning from router")
    parser.add_argument("--debug", action="store_true", help="Print full PJSIP SIP/SDP logs")
    parser.add_argument("--events", action="store_true", help="Emit machine-readable [EVT] lines for GUI")
    args = parser.parse_args()

    if not BIN_PATH.exists():
        print(f"Missing binary {BIN_PATH}. Compile it first.", file=sys.stderr)
        return 1

    conf = load_dialer_conf()
    changed = False
    if args.name is not None:
        conf["display_name"] = args.name.strip()
        changed = True
    if args.hide_id:
        conf["hide_caller_id"] = True
        changed = True
    elif args.show_id:
        conf["hide_caller_id"] = False
        changed = True
    if changed or not DIALER_CONF_PATH.exists():
        save_dialer_conf(conf)

    acct = provision(args.host, force=args.reprovision)
    print(f"Provisioned Jio number: {acct['msisdn']} via {acct['proxy_host']}:{acct['proxy_port']}", flush=True)

    cmd = [
        str(BIN_PATH),
        "--username", acct["username"],
        "--auth-user", acct["auth_user"],
        "--password", acct["password"],
        "--domain", acct["sip_domain"],
        "--proxy-host", acct["proxy_host"],
        "--proxy-port", str(acct["proxy_port"]),
        "--id-uri", acct["id_uri"],
        "--msisdn", acct["msisdn"],
        "--instance-uuid", acct["instance_uuid"],
        "--config-file", str(DIALER_CONF_PATH),
    ]
    if conf["display_name"]:
        cmd.extend(["--display-name", conf["display_name"]])
    if conf["hide_caller_id"]:
        cmd.append("--hide-id")
    if args.debug:
        cmd.append("--debug")
    if args.events:
        cmd.append("--events")

    os.execv(str(BIN_PATH), cmd)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
