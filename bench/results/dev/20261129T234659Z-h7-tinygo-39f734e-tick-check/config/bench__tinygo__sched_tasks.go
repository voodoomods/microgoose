// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods

//go:build scheduler.tasks

package main

// scheduler names the TinyGo scheduler the build uses: goroutines take
// turns on one core.
const scheduler = "tasks"
