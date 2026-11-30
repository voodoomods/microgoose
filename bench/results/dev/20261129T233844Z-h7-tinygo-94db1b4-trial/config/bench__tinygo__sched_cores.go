// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods

//go:build scheduler.cores

package main

// scheduler names the TinyGo scheduler the build uses: goroutines run on
// every core.
const scheduler = "cores"
