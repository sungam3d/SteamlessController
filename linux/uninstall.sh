#!/bin/sh
systemctl --user stop steamless-xpad.service 2>/dev/null
rm -f "$HOME/.local/bin/steamless-xpad" "$HOME/.local/bin/steamless-toggle" \
    "$HOME/.config/systemd/user/steamless-xpad.service" \
    "$HOME/.local/share/applications/steamless-xpad.desktop"
systemctl --user daemon-reload
echo "Removed."
