#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 voodoomods
"""Run MicroGoose from a git checkout: `python mg.py run examples/hello.goose`.

Same as the installed `microgoose` command; builds happen in this checkout.
"""
from microgoose.cli import main

if __name__ == "__main__":
    main()
