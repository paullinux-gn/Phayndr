# SPDX-License-Identifier: GPL-3.0-or-later
# Run in the host session for both native and Flatpak launches.

supported_terminals='alacritty gnome-terminal kgx kitty konsole ptyxis xfce4-terminal xterm'

# Ignore relative PATH entries because the working directory is user-selected.
absolute_path() (
    separator=
    IFS=:
    set -f
    for directory in $PATH; do
        case "$directory" in
            /*) printf '%s%s' "$separator" "$directory"; separator=: ;;
        esac
    done
)
PATH=$(absolute_path)
export PATH

if [ "$1" = list ]; then
    for terminal in $supported_terminals; do
        if command -v "$terminal" >/dev/null 2>&1; then
            printf '%s\n' "$terminal"
        fi
    done
    exit 0
fi

folder=$2
terminal=$3
cd -- "$folder" || exit 123

if [ -z "$terminal" ]; then
    if command -v xdg-terminal-exec >/dev/null 2>&1 &&
        xdg-terminal-exec --print-id >/dev/null 2>&1; then
        exec xdg-terminal-exec "--dir=$folder"
    fi

    case ":${XDG_CURRENT_DESKTOP:-}:" in
        *:GNOME:*)
            # GSettings prints the executable name as a quoted GVariant string.
            candidate=$(gsettings get org.gnome.desktop.default-applications.terminal exec 2>/dev/null)
            candidate=${candidate#\'}
            candidate=${candidate%\'}
            case "$candidate" in
                ''|*[!a-zA-Z0-9._-]*|-*) ;;
                *) if command -v "$candidate" >/dev/null 2>&1; then terminal=$candidate; fi ;;
            esac ;;
    esac

    if [ -z "$terminal" ]; then
        terminal=x-terminal-emulator
        command -v "$terminal" >/dev/null 2>&1 || exit 121
    fi
else
    case " $supported_terminals " in
        *" $terminal "*) command -v "$terminal" >/dev/null 2>&1 || exit 122 ;;
        *) exit 122 ;;
    esac
fi

# Debian's alternative can be a symlink to a terminal with its own directory flag.
implementation=$terminal
if [ "$terminal" = x-terminal-emulator ]; then
    target=$(readlink -f "$(command -v "$terminal")" 2>/dev/null)
    implementation=${target##*/}
fi

case "$implementation" in
    ptyxis) exec "$terminal" --new-window "--working-directory=$folder" ;;
    alacritty|gnome-terminal|gnome-terminal.wrapper|kgx|xfce4-terminal)
        exec "$terminal" "--working-directory=$folder" ;;
    kitty) exec "$terminal" --directory "$folder" ;;
    konsole) exec "$terminal" --workdir "$folder" ;;
    *) exec "$terminal" ;;
esac
