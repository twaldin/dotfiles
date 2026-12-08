--!strict
local cmd = omniwm.cmd
local function bind(key: string, action: ConfigAction)
    omniwm.keymap.set("Hyper+" .. key, action)
end

bind("H", cmd.focus("left"))
bind("L", cmd.focus("right"))
bind("K", cmd.focus("up"))
bind("J", cmd.focus("down"))
bind("Shift+H", cmd.moveColumn("left"))
bind("Shift+L", cmd.moveColumn("right"))
bind("Shift+K", cmd.moveWindowUp())
bind("Shift+J", cmd.moveWindowDown())
bind("0", cmd.setContainerPrimarySpan("55%"))
bind("Minus", cmd.setContainerPrimarySpan("-5%"))
bind("Equal", cmd.setContainerPrimarySpan("+5%"))

local apps: { [string]: string } = {
    B = "com.google.Chrome",
    D = "com.hnc.Discord",
    T = "com.mitchellh.ghostty",
    E = "net.waldin.easl",
    P = "org.keepassxc.keepassxc",
    O = "md.obsidian",
    C = "com.todesktop.230313mzl4w4u92",
    S = "com.tinyspeck.slackmacgap",
    M = "com.apple.MobileSMS",
}
for key, bundleId in apps do
    bind(key, omniwm.act.openApp(bundleId))
end
