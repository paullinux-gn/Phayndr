/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <phayndr-document.h>
#include <archive.h>
#include <archive_entry.h>
#include <glib/gstdio.h>
#include <pango/pango.h>

static void
add_part (struct archive *zip, const char *path, const char *data)
{
    struct archive_entry *entry = archive_entry_new ();
    archive_entry_set_pathname (entry, path);
    archive_entry_set_filetype (entry, AE_IFREG);
    archive_entry_set_size (entry, strlen (data));
    g_assert_cmpint (archive_write_header (zip, entry), ==, ARCHIVE_OK);
    g_assert_cmpint (archive_write_data (zip, data, strlen (data)), ==, strlen (data));
    archive_entry_free (entry);
}

static void
test_document (gconstpointer data)
{
    const char *name = data;
    gboolean html = g_str_has_suffix (name, ".html");
    gboolean odt = g_str_has_suffix (name, ".odt");
    g_autofree char *dir = g_dir_make_tmp ("phayndr-preview-XXXXXX", NULL);
    g_autofree char *path = g_build_filename (dir, name, NULL);
    g_autoptr (GFile) file = g_file_new_for_path (path);
    g_autoptr (GCancellable) cancel = g_cancellable_new ();

    if (html)
    {
        g_assert_true (g_file_set_contents (path, "<head><title>Hidden</title></head>"
                                            "<body><script>hidden()</script><h1>One</h1>"
                                            "<p>Two &amp; &lt;b&gt;</p></body>", -1, NULL));
    }
    else
    {
        const char *xml = odt
            ? "<doc xmlns:text='urn:text'><body><text:h>One</text:h>"
              "<text:p>Two &amp; &lt;b&gt;</text:p><image href='Pictures/img.png'/><table/></body></doc>"
            : "<w:document xmlns:w='urn:word'><w:body><w:p><w:r><w:t>One</w:t></w:r></w:p>"
              "<w:p><w:r><w:t>Two &amp; &lt;b&gt;</w:t></w:r></w:p><blip embed='r1'/><w:tbl/></w:body></w:document>";
        struct archive *zip = archive_write_new ();
        archive_write_set_format_zip (zip);
        g_assert_cmpint (archive_write_open_filename (zip, path), ==, ARCHIVE_OK);
        add_part (zip, odt ? "content.xml" : "word/document.xml", xml);
        if (!odt)
            add_part (zip, "word/_rels/document.xml.rels",
                      "<Relationships><Relationship Id='r1' Target='media/img.png'/></Relationships>");
        add_part (zip, odt ? "Pictures/img.png" : "word/media/img.png", "\x89PNG\r\n\x1a\n");
        archive_write_free (zip);
    }

    g_autofree char *markup = phayndr_document_markup (file, "application/octet-stream", cancel);
    g_autofree char *text = NULL;
    g_assert_nonnull (markup);
    g_assert_true (pango_parse_markup (markup, -1, 0, NULL, &text, NULL, NULL));
    g_assert_cmpstr (text, ==, "One\nTwo & <b>\n");
    if (!html)
    {
        g_autofree char *layout = phayndr_office_html (file, "application/octet-stream", cancel);
        g_assert_nonnull (layout);
        g_assert_nonnull (strstr (layout, "data:image/png;base64,iVBORw0KGgo="));
        g_assert_nonnull (strstr (layout, "<table "));
        g_assert_nonnull (strstr (layout, "Two &amp; &lt;b&gt;"));
    }
    g_remove (path);
    g_rmdir (dir);
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);
    g_test_add_data_func ("/document/html", "demo.html", test_document);
    g_test_add_data_func ("/document/odt", "demo.odt", test_document);
    g_test_add_data_func ("/document/docx", "demo.docx", test_document);
    return g_test_run ();
}
