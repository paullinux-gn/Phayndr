# Phayndr 1.1

**Open Terminal Here** now opens your configured terminal in the current folder or a selected folder. Phayndr uses the host’s `xdg-terminal-exec` when available and falls back to the system’s `x-terminal-emulator` alternative where provided. The same selection works in the native build and the Flatpak.

If your distribution provides neither launcher, install [xdg-terminal-exec](https://github.com/Vladimir-csp/xdg-terminal-exec) on the host and set your preferred terminal. The Flatpak uses the host command service to open the terminal outside the sandbox.

The release includes an x86-64 Flatpak bundle and its SHA-256 checksum.
