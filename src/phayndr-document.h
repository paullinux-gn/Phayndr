/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>

char *phayndr_document_markup (GFile *file, const char *type, GCancellable *cancel);
char *phayndr_office_html (GFile *file, const char *type, GCancellable *cancel);
