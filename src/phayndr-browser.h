/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "nautilus-list-base.h"

GtkWidget *phayndr_browser_new (NautilusListBase *base,
                                GtkSelectionModel *model,
                                gboolean gallery);
void phayndr_quick_look (GtkWidget *parent, GtkSelectionModel *model);
GtkSelectionModel *phayndr_focused_column (GtkWidget *parent);
GFile *phayndr_column_selection (GtkSelectionModel *model);

GList *phayndr_column_selected_files (GtkSelectionModel *model);

void phayndr_column_change_context_selection (GtkSelectionModel *model, NautilusFile *target, GList *previous, gboolean add);
