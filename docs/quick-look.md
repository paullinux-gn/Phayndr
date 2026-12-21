# Quick Look

Select a file and press **Space**. Use **Left** and **Right** to select another
file. Press **Escape** or **Space** to close the preview. With a paginated
document, use the arrows next to the page number to change pages. **Fit Page**
shows the whole page and **Fit Width** lets you scroll through a larger page.

## Native build

The normal Meson build uses WebKitGTK 6, libarchive and libxml2 for HTML and
the Office fallback. Install the Poppler GLib development package before
configuring to build the PDF worker. The OpenDoc worker is optional because
its first build downloads and compiles a Rust workspace.

To enable the native Office renderer in an existing build directory, run

```sh
meson configure build-host-phayndr -Dopendoc=true
meson compile -C build-host-phayndr phayndr
```

The build needs Git, Cargo and Rust with the upstream toolchain. The script
in `build-aux/build-opendoc.sh` pins the OpenDoc commit and uses its locked
dependencies. For offline packaging, set `PHAYNDR_OPENDOC_SOURCE` to an
absolute path to a checkout at that revision, prefetch the Rust toolchain
and crates and set `CARGO_NET_OFFLINE=true`. The binaries, licence and
notices are installed by Meson. Keep the workers beside the application.
No office suite or document service is needed at runtime.

## Rendering

- Phayndr passes a read-only descriptor to a separate worker. The worker
  opens the document once and returns pixels for the requested pages.
  Only Quick Look preloads adjacent pages. The process-wide memory cache
  holds up to 32 page images or 64 MiB, keyed by file path, entity tag,
  size, renderer and page. Closing a preview cancels its pending work.
- DOCX and ODT previews use OpenDoc for local files up to 96 MiB. If the
  worker is unavailable or cannot render page one, Phayndr tries its
  HTML layout and then its text reader. These fallbacks approximate the
  layout and do not have page controls.
- PDFs use Poppler. Without the worker, the first-page fallback uses
  `pdftoppm` when available. HTML stays in WebKit with scripting disabled.
- A preview cannot guarantee the original application's line breaks or
  font metrics. Check the original before printing.

## Local renderer comparison

On 21 December 2026 the native release build used OpenDoc at
[106345bc](https://github.com/CasualOffice/opendoc/tree/106345bc5d5f2ac370d2ad4eafa360400911b759).
Eight files came from its `fixtures/corpus` directory. Two local samples
contained an embedded PNG, styled heading, two-column table and page break.

These are median milliseconds across five runs per file, measured in an
already running GTK process after compilation ended. WebKit time starts at
Phayndr’s XML conversion and ends at WebKit’s load-finished event in a fresh
ephemeral view. Native time includes launching a new worker, opening the
document, laying out all pages and receiving the first 144 dpi page as a GTK
texture. Each run used a new cache key. Neither timing measures presentation
on the monitor. The files were small, between 5 and 13 KB.

| Sample | WebKit (ms) | OpenDoc (ms) |
| --- | ---: | ---: |
| Illustrated.docx | 425.0 | 55.3 |
| Illustrated.odt | 401.1 | Rejected |
| real-producer-footnotes.docx | 376.1 | 44.0 |
| real-producer-footnotes.odt | 377.4 | 46.5 |
| real-producer-header-footer.docx | 357.8 | 44.4 |
| real-producer-header-footer.odt | 376.0 | 50.9 |
| real-producer-rich.docx | 411.3 | 45.3 |
| real-producer-rich.odt | 380.4 | 44.5 |
| real-producer-table-merges.docx | 403.7 | 45.3 |
| real-producer-table-merges.odt | 371.9 | 47.2 |

Across the 45 paired trials the medians were 386.6 ms and 46.5 ms.
The native layouts showed headers, footers and merged cells that the HTML
renderer missed. The illustrated ODT lacked a manifest version and fell back
to HTML. A separate copy declaring its ODF version rendered natively with
the embedded image, but some heading styling differed. That copy is excluded
from the table. A separate synthetic 50-page DOCX produced all 50 pages in
its page count and took about 76 ms to return the first page in one run.
