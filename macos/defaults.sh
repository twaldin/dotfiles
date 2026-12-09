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

# Disable Spotlight Cmd+Space shortcut (id 64) so OmniWM Command Palette owns Cmd+Space
/usr/libexec/PlistBuddy -c "Set :AppleSymbolicHotKeys:64:enabled false" \
  ~/Library/Preferences/com.apple.symbolichotkeys.plist 2>/dev/null || true

# Restart Finder cleanly by exact PID (macOS relaunches it automatically)
FPID=$(ps -eo pid,comm | awk '/\/Finder$/{id=$1} END{print id}')
if [ -n "${FPID:-}" ]; then
  kill "$FPID"
fi

echo "Applied macOS defaults (CreateDesktop=false, StandardHideDesktopIcons=true, Spotlight Cmd+Space disabled)."
