#!/usr/bin/env python3
"""Says which PPSSPP to build and what the engine's release is called, as outputs of a workflow's step.

EVENT is the workflow's event, UPSTREAM the newest PPSSPP release's tag, RELEASES
the engine's releases and ISSUES the titles of open issues, one on a line.
"""

import os
import re


def plan(event, upstream, releases, issues):
    if not re.fullmatch(r"v\d+(\.\d+){1,3}", upstream):
        raise SystemExit(f"{upstream!r} isn't a release's tag")
    number = upstream.removeprefix("v")
    made = [int(found[1]) for tag in releases if (found := re.fullmatch(re.escape(number) + r"-potoo\.(\d+)", tag))]
    version = f"{number}-potoo.{max(made, default=0) + 1}"
    waits = event == "schedule" and (bool(made) or broken(upstream) in issues)
    return {"upstream": upstream, "version": version, "build": not waits, "publish": not waits and event != "pull_request"}


def broken(upstream):
    return f"PPSSPP {upstream} doesn't build or fails a test"


if __name__ == "__main__":
    lines = {name: os.environ.get(name, "").splitlines() for name in ("RELEASES", "ISSUES")}
    said = plan(os.environ["EVENT"], os.environ["UPSTREAM"], lines["RELEASES"], lines["ISSUES"])
    said["broken"] = broken(said["upstream"])
    with open(os.environ["GITHUB_OUTPUT"], "a") as out:
        for name, value in said.items():
            print(f"{name}={str(value).lower() if isinstance(value, bool) else value}", file=out)
