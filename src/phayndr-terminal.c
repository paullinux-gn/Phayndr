/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "phayndr-terminal.h"

#include "nautilus-application.h"

GSubprocess *
phayndr_terminal_spawn (const char *folder,
                       const char *terminal)
{
    g_autoptr (GBytes) script = g_resources_lookup_data ("/org/gnome/nautilus/phayndr-terminal.sh",
                                                        G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
    GSubprocessFlags flags = folder == NULL ? G_SUBPROCESS_FLAGS_STDOUT_PIPE : G_SUBPROCESS_FLAGS_NONE;
    gsize length;
    const char *contents = g_bytes_get_data (script, &length);
    g_autofree char *command = g_strndup (contents, length);

    if (nautilus_application_is_sandboxed ())
    {
        const char *host_root = "/run/host/root";

        if (g_strcmp0 (folder, host_root) == 0)
        {
            folder = "/";
        }
        else if (folder != NULL && g_str_has_prefix (folder, "/run/host/root/"))
        {
            folder += strlen (host_root);
        }

        return g_subprocess_new (flags, NULL, "flatpak-spawn", "--host",
                                 "/bin/sh", "-c", command, "phayndr-terminal",
                                 folder != NULL ? "launch" : "list", folder, terminal, NULL);
    }

    return g_subprocess_new (flags, NULL, "/bin/sh", "-c", command, "phayndr-terminal",
                             folder != NULL ? "launch" : "list", folder, terminal, NULL);
}
