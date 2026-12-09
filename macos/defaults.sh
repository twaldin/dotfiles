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

# Disable Spotlight Cmd+Space shortcut (id 64) via the preferences system so OmniWM Command Palette owns Cmd+Space.
defaults write com.apple.symbolichotkeys AppleSymbolicHotKeys -dict-add 64 \
  '<dict><key>enabled</key><false/><key>value</key><dict><key>parameters</key><array><integer>65535</integer><integer>49</integer><integer>1048576</integer></array><key>type</key><string>standard</string></dict></dict>'

# Apply symbolic hotkey changes to the active session when supported
if [ -x /System/Library/PrivateFrameworks/SystemAdministration.framework/Resources/activateSettings ]; then
  /System/Library/PrivateFrameworks/SystemAdministration.framework/Resources/activateSettings -u || true
fi

# Verify exact AppleSymbolicHotKeys.64.enabled value from the exported active preferences domain
ENABLED=$(defaults export com.apple.symbolichotkeys - | plutil -extract AppleSymbolicHotKeys.64.enabled raw -)
if [ "$ENABLED" != "false" ]; then
  echo "ERROR: active com.apple.symbolichotkeys domain reported AppleSymbolicHotKeys.64.enabled=$ENABLED (expected false)" >&2
  exit 1
fi

# Restart Finder cleanly by exact PID (macOS relaunches it automatically)
FPID=$(ps -eo pid,comm | awk '/\/Finder$/{id=$1} END{print id}')
if [ -n "${FPID:-}" ]; then
  kill "$FPID"
fi

echo "Applied macOS defaults (CreateDesktop=false, StandardHideDesktopIcons=true, AppleSymbolicHotKeys.64.enabled=false). Note: if the current login session still intercepts Cmd+Space, log out and back in once for WindowServer to release it."
