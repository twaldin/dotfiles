--!strict
-- 100% Linux niri parity on 3-key Hyper (Caps Lock = ⌃⌥⌘, +Shift = ⌃⌥⌘⇧)
local cmd = omniwm.cmd

-- Launcher & clipboard palette (matches Linux Super+Space -> fuzzel)
omniwm.keymap.set("Command+Space", cmd.openCommandPalette("applications"))
omniwm.keymap.set("Hyper+Shift+V", cmd.openCommandPalette("clipboard"))

-- Directional focus & move (H/J/K/L: Left/Right scrolls columns; Up/Down tiles within column)
omniwm.keymap.set("Hyper+H", cmd.focus("left"))
omniwm.keymap.set("Hyper+L", cmd.focus("right"))
omniwm.keymap.set("Hyper+K", cmd.focus("up"))
omniwm.keymap.set("Hyper+J", cmd.focus("down"))

omniwm.keymap.set("Hyper+Shift+H", cmd.moveColumn("left"))
omniwm.keymap.set("Hyper+Shift+L", cmd.moveColumn("right"))
omniwm.keymap.set("Hyper+Shift+K", cmd.moveWindowUp())
omniwm.keymap.set("Hyper+Shift+J", cmd.moveWindowDown())

-- Column widths
omniwm.keymap.set("Hyper+Return", cmd.toggleContainerFullPrimarySpan())
omniwm.keymap.set("Hyper+0", cmd.setContainerPrimarySpan("55%"))
omniwm.keymap.set("Hyper+Minus", cmd.setContainerPrimarySpan("-5%"))
omniwm.keymap.set("Hyper+Equal", cmd.setContainerPrimarySpan("+5%"))

-- Per-app scratchpad slots matching settings.luau appRules
local scratchpadApps: { [string]: number } = {
    ["org.keepassxc.keepassxc"] = 1,
    ["com.apple.systempreferences"] = 2,
    ["com.superduper.superwhisper"] = 3,
}
local scratchpadBundleIds = {
    "org.keepassxc.keepassxc",
    "com.apple.systempreferences",
    "com.superduper.superwhisper",
}

-- Native focus-or-launch (matches linux/niri/focus-or-launch + scratchpad reveal/toggle)
local function bindApp(key: string, bundleId: string)
    omniwm.keymap.set("Hyper+" .. key, function(ctx: ConfigContext)
        local slot = scratchpadApps[bundleId]
        local matches: { ConfigWindowRow } = {}
        if ctx.windows then
            for _, win in ctx.windows do
                if win.bundleId == bundleId and not win.minimized then
                    table.insert(matches, win)
                end
            end
        end

        if #matches == 0 then
            if bundleId == "com.apple.finder" then
                omniwm.launch({ "/usr/bin/open", "-a", "Finder" })
            else
                omniwm.openApp(bundleId)
            end
            return
        end

        if slot then
            for _, win in matches do
                if win.appHidden then
                    omniwm.openApp(bundleId)
                    return
                end
                if win.scratchpadSlot == slot and win.hiddenReason == "scratchpad" then
                    omniwm.dispatch(cmd.scratchpad("toggle", slot))
                    return
                end
            end
            for _, win in matches do
                if win.id == ctx.windowId then
                    omniwm.dispatch(cmd.scratchpad("toggle", slot))
                    return
                end
            end
            omniwm.dispatch("window", "focus", matches[1].id)
            return
        end

        table.sort(matches, function(a, b)
            return a.id < b.id
        end)
        for i, win in matches do
            if win.id == ctx.windowId then
                local nextWin = matches[(i % #matches) + 1]
                if nextWin.appHidden then
                    omniwm.openApp(bundleId)
                else
                    omniwm.dispatch("window", "focus", nextWin.id)
                end
                return
            end
        end

        local best = matches[1]
        for _, win in matches do
            if win.focusRank ~= nil and (best.focusRank == nil or win.focusRank < best.focusRank) then
                best = win
            end
        end
        if best.appHidden then
            omniwm.openApp(bundleId)
        else
            omniwm.dispatch("window", "focus", best.id)
        end
    end, { reads = { "windows", "details" } })
end

-- Hyper+<letter> app bindings (Note: Hyper+W stays free for Superwhisper voice trigger)
local apps: { [string]: string } = {
    B = "com.officecommun.search",       -- Search.app browser
    D = "com.hnc.Discord",
    T = "com.mitchellh.ghostty",
    S = "com.tinyspeck.slackmacgap",
    E = "net.waldin.easl",
    F = "com.apple.finder",              -- Finder
    P = "org.keepassxc.keepassxc",       -- Scratchpad 1
    M = "com.apple.MobileSMS",           -- Messages (tiled)
    I = "com.apple.systempreferences",   -- Scratchpad 2
    U = "com.superduper.superwhisper", -- Scratchpad 3 (Hyper+W stays voice)
}
for key, bundleId in apps do
    bindApp(key, bundleId)
end

local function revealIfParked(e: ConfigAppEvent)
    local bid = e.bundleId
    if not bid then
        return
    end
    local slot = scratchpadApps[bid]
    if not slot or not e.windows then
        return
    end
    for _, win in e.windows do
        if win.bundleId == bid and win.scratchpadSlot == slot and win.hiddenReason == "scratchpad" and not win.appHidden then
            omniwm.dispatch(cmd.scratchpad("toggle", slot))
            return
        end
    end
end

omniwm.on("app.activated", revealIfParked, {
    reads = { "windows", "details" },
    filter = { bundleId = scratchpadBundleIds },
})
omniwm.on("app.shown", revealIfParked, {
    reads = { "windows", "details" },
    filter = { bundleId = scratchpadBundleIds },
})

-- Hyper+Shift+Grave parks whichever scratchpad slot is currently revealed
omniwm.keymap.set("Hyper+Shift+Grave", function(ctx: ConfigContext)
    if not ctx.windows then
        return
    end
    for _, win in ctx.windows do
        if win.scratchpad and win.scratchpadSlot and not win.minimized and not win.appHidden and win.hiddenReason ~= "scratchpad" then
            omniwm.dispatch(cmd.scratchpad("toggle", win.scratchpadSlot))
            return
        end
    end
end, { reads = { "windows", "details" } })
