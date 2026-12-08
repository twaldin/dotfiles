--!strict
local workspaces = {}
local hotkeys = {}
local function bind(id: string, key: string)
    table.insert(hotkeys, { id = id, binding = "Hyper+" .. key })
end

for i = 1, 9 do
    local key = tostring(i)
    table.insert(workspaces, {
        id = string.format("BEE2D52E-21ED-4560-808A-19D7E1FCE9%02d", i),
        name = key,
        layoutType = "niri" :: "niri",
        monitorAssignment = { type = "main" :: "main" },
    })
    bind("switchWorkspace." .. tostring(i - 1), key)
    bind("moveToWorkspace." .. tostring(i - 1), "Shift+" .. key)
end

bind("focus.left", "Left Arrow")
bind("focus.right", "Right Arrow")
bind("focus.up", "Up Arrow")
bind("focus.down", "Down Arrow")
bind("moveColumn.left", "Shift+Left Arrow")
bind("moveColumn.right", "Shift+Right Arrow")
bind("moveWindowUp", "Shift+Up Arrow")
bind("moveWindowDown", "Shift+Down Arrow")
bind("toggleFullscreen", "Return")
bind("toggleContainerFullPrimarySpan", "Space")
bind("toggleColumnTabbed", "Shift+Space")
bind("toggleFocusedWindowFloating", "Grave")
bind("consumeWindowIntoColumn", "Comma")
bind("expelWindowFromColumn", "Period")
bind("focusPrevious", "Tab")
bind("toggleNativeFullscreen", "F")

local settings: OmniWMSettings = {
    general = {
        defaultLayoutType = "niri",
        hyperKeyModifiers = "Control+Option+Command",
        ipcEnabled = true,
        animationsEnabled = false,
    },
    focus = { followsWindowToMonitor = true },
    gaps = { size = 8, fullscreenUsesOuterGaps = false },
    niri = {
        defaultContainerPrimarySpan = 0.55,
        singleWindowFit = "container_primary_span",
        resizeStepPercent = 5,
    },
    borders = { enabled = false },
    workspaceBar = { enabled = false },
    island = { enabled = false },
    hotkeys = hotkeys,
    workspaces = workspaces,
    appRules = {
        { bundleId = "net.waldin.easl", layout = "float" },
        { bundleId = "com.raycast.macos", layout = "float" },
        { bundleId = "com.superduper.superwhisper", layout = "float" },
        { bundleId = "com.apple.systempreferences", layout = "float" },
        { bundleId = "com.apple.notificationcenterui", layout = "float" },
        { bundleId = "com.apple.UserNotificationCenter", layout = "float" },
        { bundleId = "com.apple.ScreenSharing", layout = "float" },
    },
}
return settings
