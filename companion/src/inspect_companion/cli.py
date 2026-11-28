"""Command line: serve the API, manage device tokens, check Agora credentials."""
from __future__ import annotations

import argparse
import asyncio
import json
import logging
import sys

from .auth import DeviceRegistry
from .config import get_settings


def _devices(args) -> int:
    reg = DeviceRegistry(get_settings().data_dir / "devices.json")
    if args.action == "add":
        token = reg.add(args.name)
        print(f"Device {args.name!r} added. Token (shown once; set it as insp_token on the board):")
        print(token)
    elif args.action == "revoke":
        print("revoked" if reg.revoke(args.name) else "not found")
    else:
        for d in reg.list():
            print(f"{d.name:20} {'revoked' if d.revoked else 'active':8} {d.created}")
    return 0


def _serve(args) -> int:
    import uvicorn

    from .api import create_app
    uvicorn.run(create_app(), host=args.host, port=args.port, log_level="info")
    return 0


async def _agent_check() -> int:
    """Start and stop a short-lived agent to validate Agora credentials (no board needed)."""
    from .agora.convo import ConvoAI, ConvoAIError
    from .agora.tokens import agent_rtc_token
    st = get_settings()
    missing = st.missing_agora()
    if missing:
        print("Missing:", ", ".join(missing))
        return 2
    convo = ConvoAI(st.agora_app_id, st.agora_customer_id, st.agora_customer_secret.get_secret_value(),
                    st.agora_rest_base_url)
    channel, agent_uid = "insp-check", "agent-check"
    token = agent_rtc_token(st.agora_app_id, st.agora_app_cert.get_secret_value(), channel, agent_uid, 600)
    try:
        resp = await convo.join(name="insp-check", channel=channel, token=token, agent_uid=agent_uid,
                                remote_uid="dev-check", system_prompt="Say hello.", greeting="Hello.",
                                idle_timeout=30)
        print("join ok:", json.dumps({k: resp.get(k) for k in ("agent_id", "status")}))
        await convo.leave(resp["agent_id"])
        print("leave ok")
        return 0
    except ConvoAIError as exc:
        print(exc)
        return 1
    finally:
        await convo.aclose()


def _report(args) -> int:
    from .report.generate import ReportError, generate_report
    try:
        path = asyncio.run(generate_report(get_settings(), args.session_id, effort=args.effort))
    except ReportError as exc:
        print(f"report failed: {exc}")
        return 1
    print(f"report written: {path}")
    return 0


def main(argv: list[str] | None = None) -> int:
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    parser = argparse.ArgumentParser(prog="inspect-companion")
    sub = parser.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("serve", help="run the HTTP API")
    p.add_argument("--host", default="0.0.0.0")
    p.add_argument("--port", type=int, default=8787)
    p.set_defaults(func=_serve)
    p = sub.add_parser("devices", help="manage device tokens")
    p.add_argument("action", choices=["add", "list", "revoke"])
    p.add_argument("name", nargs="?")
    p.set_defaults(func=_devices)
    p = sub.add_parser("agent-check", help="start/stop a test agent to validate Agora settings")
    p.set_defaults(func=lambda a: asyncio.run(_agent_check()))
    p = sub.add_parser("report", help="generate the HTML report for a recorded session (Claude)")
    p.add_argument("session_id")
    p.add_argument("--effort", choices=["low", "medium", "high", "xhigh", "max"],
                   help="override REPORT_EFFORT for this run")
    p.set_defaults(func=_report)
    args = parser.parse_args(argv)
    if args.cmd == "devices" and args.action in ("add", "revoke") and not args.name:
        parser.error("devices add/revoke needs a NAME")
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
