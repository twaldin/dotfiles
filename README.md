# dotfiles

<img src=".github/social-card.png" alt="dotfiles" width="100%" />

my dotfiles: raw nvim on native vim.pack, zsh, tmux, Ghostty, native macOS window management, and SketchyBar.

## what's inside

| dir | what |
|-----|------|
| `nvim/` | raw neovim config in lua — plugins via native `vim.pack`, native `vim.lsp` |
| `zsh/` | zshrc + oh-my-posh prompt (`pure-modified.omp.json`) |
| `tmux/` | tmux.conf — `C-space` prefix, vi mode, tpm + resurrect + continuum |
| `terminal/ghostty/` | Ghostty config — Hardcore theme, JetBrains Nerd Font |
| `yabai/` + `skhd/` | recursive native-Space BSP, guarded activation, signed Accessibility wrappers |
| `aerospace/` | inactive, reversible window-manager fallback |
| `sketchybar/` | pinned SbarLua bar, static calendar status, supported status and control surfaces |
| `omniwm/` | Niri-style scrolling macOS window manager (`init.luau` + `settings.luau`) |
| `stablebar/` | Void Ink (`#000000` OLED) Waybar-matched macOS top bar (`config.json` + `widgets/sys-gpu-fan.py` for live read-only CPU/RAM/GPU/temps + fan RPM (button opens `Stats.app` for fan control) + all-display Now Playing) |
| `macos/` | clean-slate macOS defaults (`defaults.sh`: no desktop icons, Spotlight Cmd+Space off for OmniWM) |
| `karabiner/` | Caps Lock → Hyper (`⌃⌥⌘`) / tap Esc + external keyboard Cmd/Opt swap |
| `scripts/` | tmux-sessionizer, Ghostty base16 theme switcher, Claude statusline |
| `zen/` | zen browser userChrome.css + mods export |
| `agents/` | the old agent setup; each machine drops it when it moves to T-Stack (below) |
| `linux/` | CachyOS desktop: niri, Waybar with native GTK4 popups, Fuzzel, keyd, Ghostty, and zsh |

## nvim

no distro, no lazyvim — plain lua loaded from `init.lua`.

- plugins managed by neovim's built-in `vim.pack` (nightly), pinned in `nvim-pack-lock.json`: base16-nvim, oil, fzf-lua, blink.cmp, mason, treesitter (main), gitsigns, mini.icons, nabla, typst-preview
- native `vim.lsp` — one config file per server under `nvim/lsp/`, servers installed via mason
- colorscheme is base16-nvim, auto-synced from ghostty — `theme.lua` reads `~/.config/ghostty/config`, maps the ghostty theme to its base16 scheme, then strips backgrounds for transparency
- completion: blink.cmp (super-tab); pickers: fzf-lua for files/grep/lsp/git; files: oil.nvim
- vendored lasso.nvim for harpoon-style file marks — `<leader>H` to mark, `<leader>1..9` to jump
- leader is space; keymaps in `nvim/lua/keybinds.lua`

## usage

no install script — symlink what you want into place:

```sh
ln -s "$PWD/nvim"                        ~/.config/nvim
ln -s "$PWD/zsh/zshrc"                   ~/.zshrc
ln -s "$PWD/zsh/zshenv"                  ~/.zshenv
ln -s "$PWD/zsh/pure-modified.omp.json"  ~/pure-modified.omp.json
ln -s "$PWD/tmux/.tmux.conf"             ~/.tmux.conf
ln -s "$PWD/terminal/ghostty/config"     ~/.config/ghostty/config
ln -s "$PWD/yabai"                       ~/.config/yabai
ln -s "$PWD/skhd"                        ~/.config/skhd
ln -s "$PWD/aerospace"                   ~/.config/aerospace
ln -s "$PWD/sketchybar"                  ~/.config/sketchybar
ln -s "$PWD/omniwm"                      ~/.config/omniwm
ln -s "$PWD/stablebar"                   ~/.config/stablebar
ln -s "$PWD/karabiner"                   ~/.config/karabiner
./macos/defaults.sh  # hides desktop icons + frees Cmd+Space for OmniWM launcher
ln -s "$PWD/scripts"                     ~/scripts
mkdir -p "$HOME/Library/LaunchAgents"
ln -sfn "$PWD/yabai/launch-agents/com.asmvik.yabai.plist" "$HOME/Library/LaunchAgents/com.asmvik.yabai.plist"
ln -sfn "$PWD/yabai/launch-agents/com.koekeishiya.skhd.plist" "$HOME/Library/LaunchAgents/com.koekeishiya.skhd.plist"
```

tmux plugins need [tpm](https://github.com/tmux-plugins/tpm); nvim pulls its own plugins on first launch.

passwordless sudo for every command (same drop-in on every machine; `$USER` is `twaldin` on the Macs, `tim` on deckbox):

```sh
printf '%s ALL=(ALL:ALL) NOPASSWD: ALL\n' "$USER" > /tmp/sudoers.new && visudo -cf /tmp/sudoers.new &&
  sudo install -m 0440 -o root -g "$(id -gn root)" /tmp/sudoers.new "/etc/sudoers.d/90-$USER" && rm /tmp/sudoers.new && sudo -n true
```

The window-manager slice targets Apple-silicon macOS Tahoe. The checked-in launch agents use the macOS short name `twaldin`. For a different account, first replace every wrapper and log path in both plists with that account's absolute paths, then run `plutil -lint` on both files. The activation script rejects paths that do not match the current account or fixed platform prerequisites.

The window-manager lifecycle fails closed. On first Home adoption, stop the old yabai/skhd jobs, back up and remove prior launch-agent symlinks, and back up and remove the prior real `~/.config/{yabai,skhd,aerospace}` directories. Create native Spaces 1 through 9 on primary display 1 (external displays may have additional Spaces), publish only reviewed app bundles, run `/usr/bin/python3 -I yabai/deploy-lifecycle.py prepare --adopt-existing`, attest the exact Accessibility approvals, and then run its `activate` action. Use the same module's `rollback` action for guarded fallback. Never run both window managers together.

Install SketchyBar dependencies with `sketchybar/install-deps.sh`, run `sketchybar/scripts/smoke-config.sh`, and reload only after both pass. See `sketchybar/OPERATIONS.md` for permissions, runtime checks, and rollback.

terminal theme is Ghostty's `Hardcore` — nvim follows it automatically.

## rebuild T-Stack on a wiped Linux box

agents run on [T-Stack V2](https://github.com/twaldin/tstack/tree/v2). every hour it pushes its state to the `backup/tstack-v2-state` branch of the private `twaldin/agents` and copies it to `twaldin-home:~/backups/tstack-v2/`. to bring a box back, clone this repo to `~/dotfiles` and hand an agent this section.

use the user `tim` and the hostname `deckbox`; units and configs name them. set up passwordless sudo first (above). never do this while the old box is up: both would answer Tim's texts and push to the same backup.

**1. tools**

```sh
sudo apt-get update && sudo apt-get install -y git gh jq curl unzip python3 netcat-openbsd
curl -fsSL https://bun.sh/install | bash
curl -fsSL https://tailscale.com/install.sh | sh
curl -fsSL https://antigravity.google/cli/install.sh | bash
export PATH="$HOME/.local/bin:$HOME/.bun/bin:$PATH"
```

**2. only Tim can do these**

- `gh auth login` (HTTPS), `sudo tailscale up`, and `agy` once, to sign in to Google for the front door's model
- copy `~/.omp/auth-broker.token` from `twaldin-home`, whose broker holds the model logins, and refill `~/.secrets/sendblue.env` and `~/.secrets/bitquery.env` (all mode 600)
- allow ssh both ways between this box and `twaldin-home`: easl is installed from there and the backup is copied there

**3. code.** `~/tstack` is the old T-Stack. V2 still uses its skills, agent types and `lane`. on a Mac, run only the `tstack` and `agents` clones, then `tstack setup` without `--machine`.

```sh
gh auth setup-git
git clone https://github.com/twaldin/tstack.git ~/tstack
git clone -b v2 https://github.com/twaldin/tstack.git ~/tstack-v2
git clone https://github.com/twaldin/agents.git ~/agents
bun add -g @oh-my-pi/pi-coding-agent    # once; the daily update in step 6 takes over
omp plugin install github:trozzelle/omp-antigravity-bridge#v1.17.2-omp.4
(cd ~/tstack-v2 && bun install --frozen-lockfile)
~/tstack/bin/tstack setup --machine deckbox
mkdir -p ~/agents/assistant/.omp/extensions
ln -sfn ~/tstack-v2/src/frontdoor-ext.ts ~/agents/assistant/.omp/extensions/seat-waits.js
ln -sfn ~/tstack-v2/src/cli.ts ~/.local/bin/tstack-v2
```

**4. state.** the tip of the backup branch is the newest snapshot.

```sh
git clone --depth 1 -b backup/tstack-v2-state https://github.com/twaldin/agents.git ~/tstack-restore
cd ~/tstack-restore/tstack-v2-state
mkdir -p ~/.tstack-v2
jq -r '"\(.sql_sha256)  home.db.sql"' manifest.json | sha256sum -c &&
  python3 -c 'import sqlite3, sys; sqlite3.connect(sys.argv[1]).executescript(sys.stdin.read())' ~/.tstack-v2/home.db < home.db.sql
ln -sfn ~/.tstack-v2/home.db ~/.tstack-v2/active.db
cp rules.md handoff.md ~/.tstack-v2/
cp omp-config.yml ~/.omp/agent/config.yml
cp -r omp-agent/. ~/.omp/agent/
python3 -c 'import sqlite3, sys; d = sqlite3.connect(sys.argv[1]); print(d.execute("PRAGMA integrity_check").fetchone()[0], *d.execute("SELECT count(*), max(created_at) FROM frontdoor_messages").fetchone())' ~/.tstack-v2/home.db
tstack-v2 obligation list
```

the last `python3` line must print `ok`, the number of messages, and a newest message from shortly before the wipe; the last command proves V2 can read it. if not, delete `~/.tstack-v2/home.db*`, run `git fetch --unshallow`, check out an older commit from `git log`, and load that. if GitHub has nothing usable, `twaldin-home:~/backups/tstack-v2/latest/` has a ready `home.db`, and `hourly/` the last 48.

**5. board and front door.** on `twaldin-home`, in a `twaldin/easl` checkout with Go installed, run `scripts/offload-setup.sh tim@deckbox`. then here (`agents.slice` holds deckbox's CPU and memory limits; change them for other hardware):

```sh
sudo install -m 0644 ~/dotfiles/agents/shepherd/deckbox/agents.slice ~/.local/share/easl/easld@.service /etc/systemd/system/
sudo systemctl daemon-reload && sudo systemctl enable --now easld@tim.service
export EASL_SOCKET=~/.local/state/easl/easl.sock
board=$(easl board.open --root ~/agents | jq -r .board)
tile=$(easl agent spawn --board "$board" --name assistant --cwd ~/agents/assistant --command 'omp --no-prewalk --model=antigravity/gemini-4-neon --thinking=high' | jq -r .tile)
# the board keeps its id, the front door's tile does not
jq -n --arg b "$board" --arg t "$tile" '{host: "deckbox", board: $b, tile: $t}' > ~/agents/assistant/state/board.json
python3 -c 'import sqlite3, sys; d = sqlite3.connect(sys.argv[1]); d.execute("UPDATE meta SET value = ? WHERE key = ?", (sys.argv[2], "easl_seat_tile_id")); d.commit()' ~/.tstack-v2/home.db "$tile"
mkdir -p ~/.config/systemd/user/tstack-v2-update.service.d
printf '[Service]\nEnvironment=TSTACK_V2_FRONTDOOR_TILE=%s\n' "$tile" > ~/.config/systemd/user/tstack-v2-update.service.d/tile.conf
```

**6. services**

```sh
sudo install -d -o tim -g tim /data/tmp    # the units' TMPDIR
sudo loginctl enable-linger tim
ln -sfn ~/tstack-v2/systemd/* ~/.config/systemd/user/
systemctl --user daemon-reload
systemctl --user enable --now tstackd-v2-text.service tstackd-v2.timer tstack-v2-update.timer tstack-v2-backup.timer \
  tstack-omp-update.timer tstack-rotate-frontdoor.timer tstack-update.timer
# these timers count from the last run, so each needs a first one
systemctl --user start tstackd-v2.service tstack-v2-backup.service tstack-update.service
bun ~/tstack-v2/scripts/omp-rolling-update.ts    # moves omp to ~/.local/share/omp-versions
```

**7. project owners.** only the `twaldin-home` copy has them.

```sh
scp twaldin@twaldin-home:backups/tstack-v2/latest/owners.tar.gz /tmp/ && tar -xzf /tmp/owners.tar.gz -C ~/.tstack-v2
tstack-v2 owner list
```

for each one that is not done, clone its repo back to the `cwd` in `~/.tstack-v2/owners/<project>/config.json`, then run `tstack-v2 owner start <project>`. it starts over from its brief and Tim's messages.

**8. check.** `systemctl --user --failed` is empty, `systemctl --user list-timers 'tstack*'` shows a next run for every timer, and Tim gets an answer when he texts the box.

not backed up, so gone: session transcripts, what was on the easl boards, `~/.secrets`, `/data`, and work nobody pushed.

## zero-to-restored macOS checklist

Apps needed: `OmniWM`, `StableBar`, `Karabiner-Elements`, `Stats` (bundles `/Applications/Stats.app/Contents/Resources/smc` used by `stablebar/widgets/sys-gpu-fan.py`), `Ghostty`, `Search.app`, `Superwhisper`, `KeePassXC`, `Slack`, `Discord`, `easl`, and font `JetBrainsMono Nerd Font`.

1. Symlink `omniwm/`, `stablebar/`, `karabiner/`, `terminal/ghostty/`, `nvim/`, `zsh/`, `tmux/`, `scripts/` above (preserve host-specific `devices` in `~/.config/karabiner/karabiner.json` if external keyboards differ).
2. Run `./macos/defaults.sh` (hides desktop icons + frees `Cmd+Space`).
3. Grant Accessibility to `OmniWM` (System Settings → Privacy & Security → Accessibility). StableBar reads CPU/RAM/GPU/temps and fan RPM read-only without root, and its System popup button opens `Stats.app` for fan control via Stats' signed helper.

## CachyOS desktop

Install `niri`, `xwayland-satellite`, `waybar`, `mako`, `fuzzel`, `keyd`, `swaybg`, `ghostty`, `zsh`, `neovim`, `wireplumber`, `pipewire-pulse`, `libpulse`, `playerctl`, `jq`, `networkmanager`, `bluez-utils`, `gtk4-layer-shell`, `gcc`, `pkgconf`, `ttf-jetbrains-mono-nerd`, `wl-clipboard`, `grim`, `slurp`, `fzf`, `fd`, `ripgrep`, and `coolercontrold` (with `options nct6683 force=1` in `/etc/modprobe.d/nct6683.conf` + `nct6683` in `/etc/modules-load.d/nct6683.conf` for MSI B850 motherboard fan sensors). `pipewire-pulse` is the PulseAudio-compatible server and `libpulse` supplies `pactl`; the audio popup and the Vol · Mic button need both, with WirePlumber (`wpctl`) managing the devices. Install `oh-my-posh-bin` from the AUR for the shared prompt. The app hotkeys use `chromium`, `discord`, `steam`, `keepassxc`, and `slack-desktop` (AUR).

Back up your existing configs before copying these files from the repo root. If Fedora shares your home, do not replace a destination that Fedora uses. On this PC, the new desktop configs use paths the Fedora GNOME session did not use.

```sh
(
	set -e
	config="$HOME/.config"
	niri validate -c linux/niri/config.kdl
	install -Dm644 linux/waybar/config.jsonc "$config/waybar/config.jsonc"
	install -Dm644 linux/waybar/style.css "$config/waybar/style.css"
	install -Dm755 linux/waybar/scripts/system-status.py "$config/waybar/scripts/system-status.py"
	install -Dm755 linux/waybar/scripts/audio-status.py "$config/waybar/scripts/audio-status.py"
	linux/waybar/build-popup.sh
	install -Dm644 linux/fuzzel/fuzzel.ini "$config/fuzzel/fuzzel.ini"
	install -Dm644 linux/ghostty/config "$config/ghostty/config"
	install -Dm644 linux/zsh/.zshrc "$config/zsh/.zshrc"
	install -Dm644 zsh/pure-modified.omp.json "$config/zsh/pure-modified.omp.json"
	mkdir -p "$config/nvim-cachyos"
	cp -a nvim/. "$config/nvim-cachyos/"
	install -Dm755 linux/niri/send-floating "$config/niri/send-floating"
	install -Dm755 linux/niri/focus-or-launch "$config/niri/focus-or-launch"
	install -Dm755 linux/niri/screenshot-region "$config/niri/screenshot-region"
	install -Dm644 linux/niri/config.kdl "$config/niri/config.kdl"
)
```

Ghostty uses 50% live opacity without blur. It starts zsh with the Linux prompt and the `nvim-cachyos` profile. The existing `~/.zshrc` and default Neovim profile are unchanged.

The bar's System, Vol · Mic, network, BT, Now Playing and clock buttons open native GTK4 layer-shell popups from `~/.local/bin/waybar-popup`, which `linux/waybar/build-popup.sh` builds from `linux/waybar/waybar-popup.c`. Click the same button again, press Esc, or click anywhere below the bar to close a popup; clicking another button switches to its popup. The running popup listens on a per-user Unix socket in `$XDG_RUNTIME_DIR` (`waybar-popup.sock`, same-user peers only), so no PID file is written and popups never signal each other. Wi-Fi passwords are sent to NetworkManager over D-Bus, never as command-line arguments, and a new network is created volatile and kept only once it connects, so closing the popup mid-join cannot leave a broken saved profile. Open, Enhanced Open (OWE), WPA2/WPA3 and WEP networks can be joined from the popup; enterprise (802.1X) networks must be set up in your system network settings. The System popup's Fan Control button opens CoolerControl at `http://127.0.0.1:11987` in a Chromium app window. Scroll on Vol · Mic to change the output volume, and right-click it to mute. After deploying, reload Waybar in place with `kill -USR2 <waybar pid>`.

Re-run the copy block to deploy updates from the checkout. If either keyd file changes, repeat its install and reload below. Regular files let you validate and replace the active niri config in its own directory without following another OS's symlinks.

If you don't already have `~/Pictures/wallpapers/bg1-centered-1920x1080.png`, install `python-pillow` and run this from the repo root before you log in to Niri. The PNG is generated from `bg1.jpg`, so the repo does not store a second copy.

```sh
mkdir -p "$HOME/Pictures/wallpapers" &&
python3 - "$HOME/Pictures/wallpapers/bg1-centered-1920x1080.png" <<'PY'
import sys
from PIL import Image

canvas = Image.new("RGB", (1920, 1080), "black")
with Image.open("bg1.jpg") as source:
	canvas.paste(source, (592, 302))
canvas.save(sys.argv[1])
PY
```

`swaybg` centers the PNG without zoom or stretch. Niri starts Waybar and `swaybg` at login. A live reload does not start them, so start missing processes once in the current niri session and reload an existing Waybar with `SIGUSR2`. The 179.998 Hz rule matches the Acer by make, model, and serial number instead of by connector.

Back up your keyd configs before installing these files. Tap Caps Lock for Esc or hold it for Hyper (Ctrl+Alt+Super, without Shift). On the three keyboards listed in `mac-layout.conf`, left Ctrl stays Ctrl and left Win acts as Alt. Left Alt is the Command layer and acts as Ctrl except for the shortcuts below. Check that no existing keyd config already lists those IDs or provides a wildcard default.

```sh
sudo install -Dm644 linux/keyd/niri.conf /etc/keyd/niri.conf
sudo install -Dm644 linux/keyd/mac-layout.conf /etc/keyd/mac-layout.conf
sudo keyd check && sudo systemctl enable --now keyd.service && sudo keyd reload
```

On those keyboards, left Alt+Space opens Fuzzel, left Alt+Q closes the focused window, and left Ctrl+left Alt+F toggles fullscreen. On other keyboards, use Super+Space for Fuzzel and Alt+F4 to close a window. Hyper+F toggles fullscreen on any keyboard.

Hyper+1–9 select named workspaces. Niri leaves an extra blank workspace below them. Hyper+Shift+1–9 move the focused window and follow it. Sending to 6–8 also floats the window. New windows still tile there, and floated windows stay floating when sent back.

Niri scrolls columns instead of splitting a binary tree. Hyper with H, J, K, L, or the arrow keys moves focus across columns or within a column. Add Shift to move a column or swap windows within a column. Hyper+Return fills the window to the edges, Hyper+Space maximizes the column, and Hyper+grave toggles floating. Hyper+0 resets the column width to 55%. Hyper+Minus and Hyper+Equal shrink or grow it by five percentage points. Hyper+Comma groups windows vertically, and Hyper+Period separates them.

Hyper+Shift+Slash shows the shortcut overlay. Hyper+Tab and Hyper+Shift+Tab cycle forward and backward through recent windows. The app shortcuts are Hyper+B for Chromium, D for Discord, G for Steam, P for KeePassXC, S for Slack, and T for Ghostty. Each shortcut focuses an open window or launches the app if none is open. Press the same shortcut again to cycle through that app's windows.

To roll back, restore the saved configs and remove files this setup created without a prior version. If setup enabled keyd, run `sudo systemctl disable --now keyd.service`. Otherwise, run `sudo keyd reload` after restoring its config.

### Instant replay (Super+C)

Press Super+C in Niri to save the last minute of the first monitor to `~/Videos/Clips/` and copy the MP4 as a file on the Wayland clipboard. The H.264 recording uses NVIDIA NVENC at native resolution, 60 fps, and 25 Mb/s. Its AAC tracks are **1: desktop + mic** (default), **2: desktop only**, and **3: mic only**. Use tracks 2 and 3 instead of track 1 when editing the mix.

On the keyd keyboards described above, left Win sends Alt, not Super. Use an unmapped Super key for this binding.

The recorder keeps the last minute in RAM and only writes a clip on request. Budget roughly 190 MB for encoded data per minute, plus recorder overhead. The same full-quality file goes to the clipboard; a chat app may reject it if its upload limit is smaller than the file.

Install `gpu-screen-recorder` from the distro repository (the package sets up its KMS helper, so no screen-picker prompt is needed), `python`, and `wl-clipboard`. `libnotify` is optional. Back up the live Niri config. If it has local changes, add only the `Super+C` bind from `linux/niri/config.kdl`; otherwise copy the validated config as above.

```sh
install -Dm755 linux/niri/save-replay ~/.config/niri/save-replay
install -Dm644 linux/systemd/niri-replay.service ~/.config/systemd/user/niri-replay.service
systemctl --user daemon-reload
systemctl --user enable --now niri-replay.service
```

The service follows Niri logins. Give it a minute to fill before saving a full-length clip. Check `journalctl --user -u niri-replay.service` if saving fails. To turn off capture, run `systemctl --user disable --now niri-replay.service`; saved clips stay in place.
