// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* Probe only: enough to link, so the size report is real. */
#undef main
int goose_main(int, char **);
int main(void) { return goose_main(0, 0); }
