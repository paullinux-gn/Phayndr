/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gio/gio.h>

#define PHAYNDR_TERMINAL_ENABLED "show-open-terminal"
#define PHAYNDR_TERMINAL_PREFERENCE "terminal-emulator"
#define PHAYNDR_TERMINAL_NO_DEFAULT 121
#define PHAYNDR_TERMINAL_UNAVAILABLE 122
#define PHAYNDR_TERMINAL_DIRECTORY_UNAVAILABLE 123

/* Pass NULL for the folder to list supported terminals installed on the host. */
GSubprocess *phayndr_terminal_spawn (const char *folder,
                                    const char *terminal);
