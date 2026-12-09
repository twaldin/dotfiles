#!/usr/bin/env bash
# Idempotent macOS desktop defaults for clean-slate restore.
# Run once on a fresh Mac (no desktop icons, keep ~/Desktop files intact in Finder, free Cmd+Space for OmniWM).
set -euo pipefail

# Hide all desktop icons (keep ~/Desktop folder intact in Finder)
defaults write com.apple.finder CreateDesktop -bool false
defaults write com.apple.finder ShowHardDrivesOnDesktop -bool false
defaults write com.apple.finder ShowExternalHardDrivesOnDesktop -bool false
defaults write com.apple.finder ShowRemovableMediaOnDesktop -bool false
defaults write com.apple.finder ShowMountedServersOnDesktop -bool false
defaults write com.apple.WindowManager StandardHideDesktopIcons -bool true

# Disable Spotlight Cmd+Space shortcut (id 64) so OmniWM Command Palette owns Cmd+Space.
# Create missing dict/key if this is a fresh Mac where entry 64 does not yet exist.
PLIST="$HOME/Library/Preferences/com.apple.symbolichotkeys.plist"
PB=/usr/libexec/PlistBuddy
if ! "$PB" -c "Print :AppleSymbolicHotKeys" "$PLIST" >/dev/null 2>&1; then
  "$PB" -c "Add :AppleSymbolicHotKeys dict" "$PLIST"
fi
if ! "$PB" -c "Print :AppleSymbolicHotKeys:64" "$PLIST" >/dev/null 2>&1; then
  "$PB" -c "Add :AppleSymbolicHotKeys:64 dict" "$PLIST"
fi
if "$PB" -c "Print :AppleSymbolicHotKeys:64:enabled" "$PLIST" >/dev/null 2>&1; then
  "$PB" -c "Set :AppleSymbolicHotKeys:64:enabled false" "$PLIST"
else
  "$PB" -c "Add :AppleSymbolicHotKeys:64:enabled bool false" "$PLIST"
fi
# Flush cfprefsd cache for symbolic hotkeys and verify
defaults read com.apple.symbolichotkeys >/dev/null 2>&1 || true
ENABLED=$("$PB" -c "Print :AppleSymbolicHotKeys:64:enabled" "$PLIST")
if [ "$ENABLED" != "false" ]; then
  echo "ERROR: failed to disable AppleSymbolicHotKeys:64 (got: $ENABLED)" >&2
  exit 1
fi

# Restart Finder cleanly by exact PID (macOS relaunches it automatically)
FPID=$(ps -eo pid,comm | awk '/\/Finder$/{id=$1} END{print id}')
if [ -n "${FPID:-}" ]; then
  kill "$FPID"
fi

echo "Applied and verified macOS defaults (CreateDesktop=false, StandardHideDesktopIcons=true, AppleSymbolicHotKeys:64:enabled=false)."
