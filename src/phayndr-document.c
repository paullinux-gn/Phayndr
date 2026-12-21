/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "phayndr-document.h"
#include <archive.h>
#include <archive_entry.h>
#include <libxml/HTMLparser.h>
#include <libxml/parser.h>

#define INPUT_LIMIT (8 * 1024 * 1024)
#define OUTPUT_LIMIT (128 * 1024)

typedef enum { HTML, ODT, DOCX } Format;

/* Read only the document part. Never extract archive paths to disk. */
static gssize
read_part (const char *path, const char *part, char *buffer, GCancellable *cancel)
{
    struct archive *zip = archive_read_new ();
    struct archive_entry *entry;
    gssize length = -1;
    archive_read_support_format_zip (zip);
    if (archive_read_open_filename (zip, path, 65536) == ARCHIVE_OK)
    {
        for (int i = 0; i < 8192 && !g_cancellable_is_cancelled (cancel); i++)
        {
            if (archive_read_next_header (zip, &entry) != ARCHIVE_OK)
                break;
            if (g_strcmp0 (archive_entry_pathname (entry), part) == 0)
            {
                length = archive_read_data (zip, buffer, INPUT_LIMIT + 1);
                break;
            }
        }
    }
    archive_read_free (zip);
    return length;
}

static gboolean
named (xmlNode *node, const char *name)
{
    return node && xmlStrEqual (node->name, BAD_CAST name);
}

static xmlNode *
child (xmlNode *parent, const char *name)
{
    for (xmlNode *n = parent ? parent->children : NULL; n; n = n->next)
        if (named (n, name))
            return n;
    return NULL;
}

static gboolean
heading (xmlNode *node, Format format)
{
    if (format == HTML)
        return xmlStrlen (node->name) == 2 && node->name[0] == 'h' &&
               node->name[1] >= '1' && node->name[1] <= '6';
    if (format == ODT)
        return named (node, "h");
    if (!named (node, "p"))
        return FALSE;
    xmlNode *style = child (child (node, "pPr"), "pStyle");
    for (xmlAttr *a = style ? style->properties : NULL; a; a = a->next)
    {
        if (xmlStrEqual (a->name, BAD_CAST "val") && a->children && a->children->content)
        {
            const char *value = (const char *) a->children->content;
            return g_ascii_strncasecmp (value, "heading", 7) == 0 || g_str_equal (value, "Title");
        }
    }
    return FALSE;
}

/* Produce only our own Pango tags. Links, scripts and embedded resources
 * stay inert, and text from the document is always escaped. */
static void
append_nodes (GString *out, xmlNode *node, Format format, guint depth)
{
    if (depth > 96)
        return;
    for (; node && out->len < OUTPUT_LIMIT; node = node->next)
    {
        if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE)
        {
            if (format == DOCX && !named (node->parent, "t"))
                continue;
            const char *text = (const char *) node->content;
            if (!text || (xmlIsBlankNode (node) && !named (node->parent, "t") &&
                          !named (node->parent, "p") && !named (node->parent, "span")))
                continue;
            const char *end = text + MIN (strlen (text), OUTPUT_LIMIT - out->len);
            while (end > text && (*end & 0xc0) == 0x80)
                end--;
            g_autofree char *escaped = g_markup_escape_text (text, end - text);
            g_string_append (out, escaped);
            continue;
        }
        if (node->type != XML_ELEMENT_NODE || named (node, "head") || named (node, "style") ||
            named (node, "script") || named (node, "template") || named (node, "del") ||
            named (node, "automatic-styles") || named (node, "binary-data") || named (node, "svg"))
            continue;

        gboolean title = heading (node, format);
        gboolean bold = (format == HTML && (named (node, "strong") || named (node, "b"))) ||
                        (format == DOCX && named (node, "r") && child (child (node, "rPr"), "b"));
        if (named (node, "li") || named (node, "list-item"))
            g_string_append (out, "• ");
        if (named (node, "tab"))
            g_string_append_c (out, '\t');
        if (format == ODT && named (node, "s"))
            g_string_append_c (out, ' ');
        if (title)
            g_string_append (out, "<big><b>");
        if (bold)
            g_string_append (out, "<b>");
        append_nodes (out, node->children, format, depth + 1);
        if (bold)
            g_string_append (out, "</b>");
        if (title)
            g_string_append (out, "</b></big>");
        if (title || named (node, "p") || named (node, "br") || named (node, "line-break") ||
            named (node, "li") || named (node, "div") || named (node, "tr"))
            g_string_append_c (out, '\n');
        if (named (node, "td") || named (node, "th"))
            g_string_append_c (out, '\t');
    }
}

char *
phayndr_document_markup (GFile *file, const char *type, GCancellable *cancel)
{
    g_autofree char *path = g_file_get_path (file);
    if (!path)
        return NULL;
    const char *ext = strrchr (path, '.');
    Format format;
    if (g_str_equal (type, "text/html") || g_str_equal (type, "application/xhtml+xml") ||
        (ext && (!g_ascii_strcasecmp (ext, ".html") || !g_ascii_strcasecmp (ext, ".htm"))))
        format = HTML;
    else if (g_str_equal (type, "application/vnd.oasis.opendocument.text") ||
             (ext && !g_ascii_strcasecmp (ext, ".odt")))
        format = ODT;
    else if (g_str_equal (type, "application/vnd.openxmlformats-officedocument.wordprocessingml.document") ||
             (ext && !g_ascii_strcasecmp (ext, ".docx")))
        format = DOCX;
    else
        return NULL;

    g_autofree char *buffer = g_malloc (INPUT_LIMIT + 1);
    xmlDoc *doc = NULL;
    if (format == HTML)
    {
        g_autoptr (GFileInputStream) stream = g_file_read (file, cancel, NULL);
        gsize length;
        if (stream && g_input_stream_read_all (G_INPUT_STREAM (stream), buffer, INPUT_LIMIT, &length, cancel, NULL))
            doc = htmlReadMemory (buffer, length, NULL, g_utf8_validate (buffer, length, NULL) ? "UTF-8" : NULL,
                                  HTML_PARSE_NONET | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING);
    }
    else
    {
        gssize length = read_part (path, format == ODT ? "content.xml" : "word/document.xml", buffer, cancel);
        if (length > 0 && length <= INPUT_LIMIT && !g_cancellable_is_cancelled (cancel))
            doc = xmlReadMemory (buffer, length, NULL, NULL,
                                 XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
    }
    if (!doc)
        return NULL;
    xmlNode *root = xmlDocGetRootElement (doc);
    xmlNode *body = child (root, "body");
    GString *out = g_string_new (NULL);
    append_nodes (out, body ? body->children : root, format, 0);
    xmlFreeDoc (doc);
    if (out->len >= OUTPUT_LIMIT)
        g_string_append (out, "\n…");
    return g_string_free (out, out->len == 0);
}


/* Office packages contain XML style sheets and a separate set of image
 * parts. All references are resolved inside the package, never on disk. */
typedef struct
{
    Format format;
    GHashTable *parts;
    GHashTable *styles;
    GHashTable *links;
    GString *html;
    GCancellable *cancel;
} Layout;

#define PACKAGE_LIMIT (48 * 1024 * 1024)
#define HTML_LIMIT (64 * 1024 * 1024)

static const char *
attribute (xmlNode *node, const char *key)
{
    for (xmlAttr *a = node ? node->properties : NULL; a; a = a->next)
        if (xmlStrEqual (a->name, BAD_CAST key) && a->children && a->children->type == XML_TEXT_NODE)
            return (const char *) a->children->content;
    return "";
}

static void
load_package (Layout *layout, const char *path)
{
    struct archive *zip = archive_read_new ();
    struct archive_entry *entry;
    gsize remaining = PACKAGE_LIMIT;
    archive_read_support_format_zip (zip);
    if (archive_read_open_filename (zip, path, 65536) == ARCHIVE_OK)
    {
        for (int i = 0; i < 8192 && !g_cancellable_is_cancelled (layout->cancel); i++)
        {
            if (archive_read_next_header (zip, &entry) != ARCHIVE_OK)
                break;
            const char *name = archive_entry_pathname (entry);
            gint64 size = archive_entry_size (entry);
            if (!name || size <= 0 || size > (gint64) remaining ||
                !(g_str_equal (name, "word/document.xml") || g_str_equal (name, "content.xml") ||
                  g_str_equal (name, "word/styles.xml") || g_str_equal (name, "styles.xml") ||
                  g_str_equal (name, "word/_rels/document.xml.rels") ||
                  g_str_has_prefix (name, "word/media/") || g_str_has_prefix (name, "Pictures/")))
                continue;
            remaining -= size;
            g_autofree char *data = g_malloc (size);
            if (archive_read_data (zip, data, size) == size)
                g_hash_table_replace (layout->parts, g_strdup (name),
                                      g_bytes_new_take (g_steal_pointer (&data), size));
        }
    }
    archive_read_free (zip);
}

static xmlDoc *
package_xml (Layout *layout, const char *part)
{
    GBytes *bytes = g_hash_table_lookup (layout->parts, part);
    if (!bytes || g_bytes_get_size (bytes) > INPUT_LIMIT)
        return NULL;
    return xmlReadMemory (g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes), NULL, NULL,
                          XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
}

static void
index_styles (Layout *layout, xmlNode *parent)
{
    for (xmlNode *n = parent ? parent->children : NULL; n; n = n->next)
    {
        if (named (n, "style"))
        {
            const char *id = attribute (n, layout->format == DOCX ? "styleId" : "name");
            if (*id)
                g_hash_table_insert (layout->styles, (gpointer) id, n);
        }
    }
}

/* Only accept simple CSS values, never declarations, URLs or markup. */
static void
css (GString *out, const char *key, const char *value)
{
    if (*value && strlen (value) < 100 &&
        strspn (value, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789- .#%_") == strlen (value))
        g_string_append_printf (out, "%s:%s;", key, value);
}

static void
word_measure (GString *out, const char *key, const char *value, double units)
{
    if (*value)
    {
        double points = g_ascii_strtod (value, NULL) / units;
        if (points >= -1000 && points <= 2000)
        {
            char number[G_ASCII_DTOSTR_BUF_SIZE];
            g_ascii_formatd (number, sizeof number, "%.2f", points);
            g_string_append_printf (out, "%s:%spt;", key, number);
        }
    }
}

static void
word_properties (GString *out, xmlNode *props)
{
    for (xmlNode *n = props ? props->children : NULL; n; n = n->next)
    {
        const char *val = attribute (n, "val");
        gboolean on = !g_str_equal (val, "0") && !g_str_equal (val, "false");
        if (named (n, "b"))
            css (out, "font-weight", on ? "bold" : "normal");
        else if (named (n, "i"))
            css (out, "font-style", on ? "italic" : "normal");
        else if (named (n, "u") && !g_str_equal (val, "none"))
            css (out, "text-decoration", "underline");
        else if (named (n, "sz"))
            word_measure (out, "font-size", val, 2);
        else if (named (n, "rFonts"))
            css (out, "font-family", attribute (n, "ascii"));
        else if (named (n, "jc"))
            css (out, "text-align", g_str_equal (val, "both") ? "justify" : val);
        else if (named (n, "color") || named (n, "shd"))
        {
            gboolean fill = named (n, "shd");
            const char *color = fill ? attribute (n, "fill") : val;
            if (strlen (color) == 6 && strspn (color, "0123456789abcdefABCDEF") == 6)
                g_string_append_printf (out, "%s:#%s;", fill ? "background-color" : "color", color);
        }
        else if (named (n, "spacing"))
        {
            word_measure (out, "margin-top", attribute (n, "before"), 20);
            word_measure (out, "margin-bottom", attribute (n, "after"), 20);
        }
        else if (named (n, "ind"))
        {
            word_measure (out, "margin-left", attribute (n, "left"), 20);
            word_measure (out, "margin-left", attribute (n, "start"), 20);
            word_measure (out, "text-indent", attribute (n, "firstLine"), 20);
        }
        else if (named (n, "tcW") && g_str_equal (attribute (n, "type"), "dxa"))
            word_measure (out, "width", attribute (n, "w"), 20);
    }
}

static void
apply_style (Layout *layout, const char *id, guint depth)
{
    if (!*id || depth > 8 || layout->html->len >= HTML_LIMIT)
        return;
    xmlNode *style = g_hash_table_lookup (layout->styles, id);
    if (!style)
        return;
    if (layout->format == DOCX)
    {
        apply_style (layout, attribute (child (style, "basedOn"), "val"), depth + 1);
        word_properties (layout->html, child (style, "pPr"));
        word_properties (layout->html, child (style, "rPr"));
        return;
    }
    apply_style (layout, attribute (style, "parent-style-name"), depth + 1);
    static const char *keys[] = {
        "font-size", "font-weight", "font-style", "color", "background-color", "text-align",
        "margin-left", "margin-right", "margin-top", "margin-bottom", "text-indent", "line-height",
        "padding", "border", "width", "vertical-align", "font-family"
    };
    for (xmlNode *p = style->children; p; p = p->next)
    {
        css (layout->html, "font-family", attribute (p, "font-name"));
        for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
            css (layout->html, keys[i], attribute (p, keys[i]));
        if (*attribute (p, "text-underline-style") && !g_str_equal (attribute (p, "text-underline-style"), "none"))
            css (layout->html, "text-decoration", "underline");
        if (g_str_equal (attribute (p, "break-before"), "page"))
            g_string_append (layout->html, "border-top:6px solid #ddd;padding-top:2em;");
    }
}

static void
place_image (Layout *layout, xmlNode *node)
{
    const char *part = attribute (node, "href");
    if (layout->format == DOCX)
    {
        const char *id = named (node, "blip") ? attribute (node, "embed") : attribute (node, "id");
        part = g_hash_table_lookup (layout->links, id);
    }
    if (!part)
        return;
    GBytes *bytes = g_hash_table_lookup (layout->parts, part);
    if (!bytes || g_bytes_get_size (bytes) * 2 + layout->html->len > HTML_LIMIT)
        return;
    gsize length;
    const guchar *data = g_bytes_get_data (bytes, &length);
    g_autofree char *mime = g_content_type_guess (part, data, MIN (length, 1024), NULL);
    if (!g_str_has_prefix (mime, "image/"))
        return;
    g_autofree char *encoded = g_base64_encode (data, length);
    g_string_append (layout->html, "<img style='");
    if (layout->format == ODT)
        css (layout->html, "width", attribute (node->parent, "width"));
    else
    {
        for (xmlNode *p = node->parent; p; p = p->parent)
        {
            if (named (p, "inline") || named (p, "anchor"))
            {
                word_measure (layout->html, "width", attribute (child (p, "extent"), "cx"), 12700);
                break;
            }
        }
    }
    g_string_append_printf (layout->html, "' src='data:%s;base64,%s'>", mime, encoded);
}

static void
layout_nodes (Layout *layout, xmlNode *node, guint depth)
{
    GString *out = layout->html;
    if (depth > 96)
        return;
    for (; node && out->len < HTML_LIMIT && !g_cancellable_is_cancelled (layout->cancel); node = node->next)
    {
        if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE)
        {
            if (layout->format == DOCX && !named (node->parent, "t"))
                continue;
            g_autofree char *escaped = g_markup_escape_text ((const char *) node->content, -1);
            g_string_append (out, escaped);
            continue;
        }
        if (node->type != XML_ELEMENT_NODE || named (node, "pPr") || named (node, "rPr") ||
            named (node, "del") || named (node, "binary-data") || named (node, "Fallback") ||
            named (node, "annotation") || named (node, "tracked-changes"))
            continue;
        if (named (node, "image") || named (node, "blip") || named (node, "imagedata"))
        {
            place_image (layout, node);
            continue;
        }
        if (named (node, "br") || named (node, "line-break"))
        {
            g_string_append (out, g_str_equal (attribute (node, "type"), "page") ? "<hr>" : "<br>");
            continue;
        }
        if (named (node, "tab"))
            g_string_append_c (out, '\t');
        if (named (node, "s") && layout->format == ODT)
            g_string_append_c (out, ' ');

        const char *tag = NULL;
        xmlNode *props = NULL;
        const char *id = attribute (node, "style-name");
        if (named (node, "p") || named (node, "h"))
        {
            props = child (node, "pPr");
            if (layout->format == DOCX)
                id = attribute (child (props, "pStyle"), "val");
            tag = heading (node, layout->format) ? "h2" : "p";
        }
        else if (named (node, "span") || named (node, "r"))
        {
            props = child (node, "rPr");
            if (layout->format == DOCX)
                id = attribute (child (props, "rStyle"), "val");
            tag = "span";
        }
        else if (named (node, "tbl") || named (node, "table"))
            tag = "table";
        else if (named (node, "tr") || named (node, "table-row"))
            tag = "tr";
        else if (named (node, "tc") || named (node, "table-cell"))
        {
            tag = "td";
            props = child (node, "tcPr");
        }
        else if (named (node, "list"))
            tag = "ul";
        else if (named (node, "list-item"))
            tag = "li";

        if (tag)
        {
            g_string_append_printf (out, "<%s style='", tag);
            apply_style (layout, id, 0);
            word_properties (out, props);
            g_string_append (out, "'>");
            if (child (props, "numPr"))
                g_string_append (out, "• ");
        }
        layout_nodes (layout, node->children, depth + 1);
        if (tag)
            g_string_append_printf (out, "</%s>", tag);
    }
}

char *
phayndr_office_html (GFile *file, const char *type, GCancellable *cancel)
{
    g_autofree char *path = g_file_get_path (file);
    if (!path)
        return NULL;
    const char *ext = strrchr (path, '.');
    gboolean odt = g_str_equal (type, "application/vnd.oasis.opendocument.text") ||
                   (ext && !g_ascii_strcasecmp (ext, ".odt"));
    if (!odt && !g_str_equal (type, "application/vnd.openxmlformats-officedocument.wordprocessingml.document") &&
        (!ext || g_ascii_strcasecmp (ext, ".docx")))
        return NULL;

    g_autoptr (GHashTable) parts = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) g_bytes_unref);
    g_autoptr (GHashTable) links = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    g_autoptr (GHashTable) styles = g_hash_table_new (g_str_hash, g_str_equal);
    g_autoptr (GString) html = g_string_new (
        "<!doctype html><meta charset=utf-8><style>body{margin:0;background:#dedede;color:#111}"
        "main{box-sizing:border-box;max-width:210mm;margin:auto;padding:6% 7%;background:white;"
        "min-height:100vh;overflow-wrap:anywhere}p,h2{white-space:pre-wrap;margin:0 0 .65em}"
        "img{max-width:100%;height:auto}table{border-collapse:collapse;max-width:100%}"
        "td{padding:4px;border:1px solid #bbb}td p{margin:0!important;overflow-wrap:normal}hr{border:3px solid #dedede;margin:2em 0}"
        "</style><main>");
    Layout layout = { odt ? ODT : DOCX, parts, styles, links, html, cancel };
    load_package (&layout, path);
    xmlDoc *doc = package_xml (&layout, odt ? "content.xml" : "word/document.xml");
    if (!doc)
        return NULL;
    xmlDoc *sheet = package_xml (&layout, odt ? "styles.xml" : "word/styles.xml");
    xmlNode *root = xmlDocGetRootElement (doc);
    xmlNode *style_root = sheet ? xmlDocGetRootElement (sheet) : NULL;
    index_styles (&layout, odt ? child (style_root, "styles") : style_root);
    index_styles (&layout, child (root, "automatic-styles"));
    xmlDoc *rels = package_xml (&layout, "word/_rels/document.xml.rels");
    if (rels)
    {
        xmlNode *relationships = xmlDocGetRootElement (rels);
        for (xmlNode *n = relationships ? relationships->children : NULL; n; n = n->next)
        {
            const char *target = attribute (n, "Target");
            if (g_str_has_prefix (target, "media/") || g_str_has_prefix (target, "/word/media/"))
                g_hash_table_insert (links, g_strdup (attribute (n, "Id")),
                                     *target == '/' ? g_strdup (target + 1) : g_strconcat ("word/", target, NULL));
        }
        xmlFreeDoc (rels);
    }
    xmlNode *body = child (root, "body");
    gsize initial = html->len;
    if (body)
        layout_nodes (&layout, body->children, 0);
    xmlFreeDoc (sheet);
    xmlFreeDoc (doc);
    if (html->len == initial || g_cancellable_is_cancelled (cancel))
        return NULL;
    g_string_append (html, "</main>");
    return g_string_free (g_steal_pointer (&html), FALSE);
}
