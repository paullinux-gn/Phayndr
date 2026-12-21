/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>

typedef struct _PhayndrPages PhayndrPages;

PhayndrPages *phayndr_pages_new (GFile *file, GFileInfo *info, gboolean pdf, GCancellable *cancel);
void phayndr_pages_unref (PhayndrPages *pages);
GdkTexture *phayndr_pages_first (PhayndrPages *pages);
GtkWidget *phayndr_pages_controls (PhayndrPages *pages, GtkPicture *picture,
                                   GtkScrolledWindow *scroll, GtkWidget *fit);
