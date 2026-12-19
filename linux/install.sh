#!/bin/sh
# Installs for the current user only. Nothing starts automatically.
set -e
cd "$(dirname "$0")"
make steamless-xpad
mkdir -p "$HOME/.local/bin" "$HOME/.local/share/applications" "$HOME/.config/systemd/user"
install -m755 steamless-xpad steamless-toggle "$HOME/.local/bin/"
install -m644 steamless-xpad.service "$HOME/.config/systemd/user/"
cat > "$HOME/.local/share/applications/steamless-xpad.desktop" <<END
[Desktop Entry]
Type=Application
Name=Steam Controller Xbox Mode
Comment=Switch the Steam Controller between normal and Xbox 360 mode
Exec="$HOME/.local/bin/steamless-toggle"
Icon=input-gaming
Categories=Game;
END
systemctl --user daemon-reload
echo "Installed. Use 'Steam Controller Xbox Mode' in the menu."
