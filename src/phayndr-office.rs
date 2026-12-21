// SPDX-License-Identifier: GPL-3.0-or-later
// Same protocol as phayndr-pdf, with premultiplied RGBA pixels.
use opendoc_viewer::ViewerDocument;
use std::io::{self, Read, Write};
use std::os::fd::FromRawFd;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    // SAFETY: the launcher transfers the read-only document as fd 3.
    let file = unsafe { std::fs::File::from_raw_fd(3) };
    const LIMIT: u64 = 96 * 1024 * 1024;
    let mut bytes = Vec::new();
    file.take(LIMIT + 1).read_to_end(&mut bytes)?;
    if bytes.len() as u64 > LIMIT {
        return Err("document exceeds preview limit".into());
    }
    let doc = ViewerDocument::open(&bytes)?;
    drop(bytes);
    let mut input = io::stdin().lock();
    let mut out = io::stdout().lock();
    let mut request = [0; 4];
    while input.read_exact(&mut request).is_ok() {
        let index = u32::from_le_bytes(request) as usize;
        let (w, h) = doc.page_size_twips(index).ok_or("no such page")?;
        if w <= 0 || h <= 0 {
            return Err("invalid page dimensions".into());
        }
        let dpi = (2400.0 * 1440.0 / w.max(h) as f32).min(144.0);
        let page = doc.render_page(index, dpi)?;
        for value in [page.width_px, page.height_px, doc.page_count() as u32] {
            out.write_all(&value.to_le_bytes())?;
        }
        out.write_all(&page.rgba)?;
        out.flush()?;
    }
    Ok(())
}
