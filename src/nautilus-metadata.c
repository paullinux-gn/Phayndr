/*
 * SPDX-FileCopyrightText: 2009 Red Hat, Inc.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "nautilus-metadata.h"
#include "nautilus-file.h"
#include "nautilus-view-info.h"
#include <glib.h>

static char *used_metadata_names[] =
{
    NAUTILUS_METADATA_KEY_ICON_VIEW_SORT_BY,
    NAUTILUS_METADATA_KEY_ICON_VIEW_SORT_REVERSED,
    NAUTILUS_METADATA_KEY_LIST_VIEW_SORT_COLUMN,
    NAUTILUS_METADATA_KEY_LIST_VIEW_SORT_REVERSED,
    NAUTILUS_METADATA_KEY_LIST_VIEW_VISIBLE_COLUMNS,
    NAUTILUS_METADATA_KEY_LIST_VIEW_COLUMN_ORDER,
    NAUTILUS_METADATA_KEY_CUSTOM_ICON,
    NAUTILUS_METADATA_KEY_CUSTOM_ICON_NAME,
    NAUTILUS_METADATA_KEY_EMBLEMS,
    NAUTILUS_METADATA_KEY_PHAYNDR_VIEW_MODE,
    NAUTILUS_METADATA_KEY_PHAYNDR_GRID_ZOOM,
    NAUTILUS_METADATA_KEY_PHAYNDR_LIST_ZOOM,
    NAUTILUS_METADATA_KEY_PHAYNDR_COLUMN_ZOOM,
    NULL
};

guint
nautilus_metadata_get_id (const char *metadata)
{
    static GHashTable *hash;
    int i;

    if (hash == NULL)
    {
        hash = g_hash_table_new (g_str_hash, g_str_equal);
        for (i = 0; used_metadata_names[i] != NULL; i++)
        {
            g_hash_table_insert (hash,
                                 used_metadata_names[i],
                                 GINT_TO_POINTER (i + 1));
        }
    }

    return GPOINTER_TO_INT (g_hash_table_lookup (hash, metadata));
}

/* Keep choices available while the asynchronous metadata write runs. */
static const char *
get_folder_metadata (NautilusFile *folder,
                     const char   *key)
{
    const char *value = g_object_get_data (G_OBJECT (folder), key);

    return value != NULL ? value : nautilus_file_get_metadata (folder, key);
}

static void
set_folder_metadata (NautilusFile *folder,
                     const char   *key,
                     const char   *value)
{
    g_object_set_data_full (G_OBJECT (folder), key, g_strdup (value), g_free);
    nautilus_file_set_metadata (folder, key, NAUTILUS_METADATA_STRING, (gpointer) value);
}

guint
phayndr_view_id_for_mode (const char *mode)
{
    if (g_strcmp0 (mode, "gallery") == 0)
        return NAUTILUS_VIEW_GALLERY_ID;
    if (g_strcmp0 (mode, "columns") == 0)
        return NAUTILUS_VIEW_COLUMNS_ID;
    if (g_strcmp0 (mode, "grid") == 0)
        return NAUTILUS_VIEW_GRID_ID;
    if (g_strcmp0 (mode, "list") == 0 || g_strcmp0 (mode, "tree") == 0)
        return NAUTILUS_VIEW_LIST_ID;
    return NAUTILUS_VIEW_INVALID_ID;
}

const char *
phayndr_folder_get_view_mode (NautilusFile *folder)
{
    const char *mode = get_folder_metadata (folder, NAUTILUS_METADATA_KEY_PHAYNDR_VIEW_MODE);
    return g_strcmp0 (mode, "list") == 0 ? "tree" : mode;
}

void
phayndr_folder_set_view_mode (NautilusFile *folder,
                             const char   *mode)
{
    set_folder_metadata (folder, NAUTILUS_METADATA_KEY_PHAYNDR_VIEW_MODE, g_strcmp0 (mode, "list") == 0 ? "tree" : mode);
}

int
phayndr_folder_get_zoom_level (NautilusFile *folder,
                               const char   *key,
                               int           minimum,
                               int           maximum,
                               int           default_level)
{
    const char *value = get_folder_metadata (folder, key);
    gint64 level;

    if (value != NULL && g_ascii_string_to_signed (value, 10, minimum, maximum, &level, NULL))
    {
        return (int) level;
    }

    return default_level;
}

void
phayndr_folder_set_zoom_level (NautilusFile *folder,
                               const char   *key,
                               int           level)
{
    g_autofree char *value = g_strdup_printf ("%d", level);

    set_folder_metadata (folder, key, value);
}
