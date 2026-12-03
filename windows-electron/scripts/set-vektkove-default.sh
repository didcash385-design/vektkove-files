#!/bin/sh
# Registers this Vektkove app as the current user's handler for .vk files.
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
APPS="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
MIME="${XDG_DATA_HOME:-$HOME/.local/share}/mime/packages"
mkdir -p "$APPS" "$MIME"
cat > "$MIME/vektkove.xml" <<XML
<?xml version="1.0" encoding="UTF-8"?>
<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">
  <mime-type type="text/x-vektkove-source">
    <comment>Vektkove source</comment>
    <glob pattern="*.vk"/>
  </mime-type>
</mime-info>
XML
cat > "$APPS/vektkove.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Vektkove
Exec="$DIR/vektkove" %f
Categories=Development;
MimeType=text/x-vektkove-source;
DESKTOP
command -v update-mime-database >/dev/null 2>&1 && update-mime-database "$(dirname "$MIME")" || true
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$APPS" || true
xdg-mime default vektkove.desktop text/x-vektkove-source
echo "Vektkove is now the default for .vk files."
