#!/usr/bin/env python3
"""Checks when the workflow builds, and what it calls the release."""

import importlib.util
import os

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location("plan", os.path.join(HERE, ".github", "plan.py"))
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def check(event, upstream, releases, issues, *expected):
    said = module.plan(event, upstream, releases, issues)
    assert (said["upstream"], said["version"], said["publish"]) == expected, said


made = ["2.0.2-potoo.10", "2.0.2-potoo.9", "2.0-potoo.12"]
check("schedule", "v2.0.2", made, [], "v2.0.2", "2.0.2-potoo.11", False)
check("schedule", "v2.0.3", made, [], "v2.0.3", "2.0.3-potoo.1", True)
check("schedule", "v2.0.3", made, [module.broken("v2.0.3")], "v2.0.3", "2.0.3-potoo.1", False)
check("push", "v2.0.3", made, [module.broken("v2.0.3")], "v2.0.3", "2.0.3-potoo.1", True)
check("push", "v2.0.2", made, [], "v2.0.2", "2.0.2-potoo.11", True)
check("pull_request", "v2.0.2", made, [], "v2.0.2", "2.0.2-potoo.11", False)
try:
    module.plan("push", "v2.0\nversion=9", [], [])
except SystemExit:
    pass
else:
    raise AssertionError("a tag that isn't one was taken")
print("ok")
