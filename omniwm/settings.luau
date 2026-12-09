--!strict
local workspaces = {}
local hotkeys = {}
local function bind(id: string, binding: string)
    table.insert(hotkeys, { id = id, binding = binding })
end

for i = 1, 9 do
    local key = tostring(i)
    table.insert(workspaces, {
        id = string.format("BEE2D52E-21ED-4560-808A-19D7E1FCE9%02d", i),
        name = key,
        layoutType = "niri" :: "niri",
        monitorAssignment = { type = "main" :: "main" },
    })
    -- Matches Linux niri/config.kdl: Hyper (Caps Lock = ⌃⌥⌘) switches, Hyper+Shift moves
    bind("switchWorkspace." .. tostring(i - 1), "Hyper+" .. key)
    bind("moveToWorkspace." .. tostring(i - 1), "Hyper+Shift+" .. key)
end

-- Directional focus & move (Arrows; H/J/K/L bound identically in init.luau)
bind("focus.left", "Hyper+Left Arrow")
bind("focus.right", "Hyper+Right Arrow")
bind("focus.up", "Hyper+Up Arrow")
bind("focus.down", "Hyper+Down Arrow")
bind("moveColumn.left", "Hyper+Shift+Left Arrow")
bind("moveColumn.right", "Hyper+Shift+Right Arrow")
bind("moveWindowUp", "Hyper+Shift+Up Arrow")
bind("moveWindowDown", "Hyper+Shift+Down Arrow")

-- Layout & window controls (100% Linux niri/config.kdl parity)
bind("toggleContainerFullPrimarySpan", "Hyper+Space")
bind("toggleColumnTabbed", "Hyper+Shift+Space")
bind("toggleNativeFullscreen", "Hyper+Shift+F")
bind("toggleFocusedWindowFloating", "Hyper+Grave")
bind("consumeWindowIntoColumn", "Hyper+Comma")
bind("expelWindowFromColumn", "Hyper+Period")
bind("focusPrevious", "Hyper+Tab")

local settings: OmniWMSettings = {
    general = {
        defaultLayoutType = "niri",
        hyperKeyModifiers = "Control+Option+Command",
        ipcEnabled = true,
        animationsEnabled = false,
    },
    focus = { followsWindowToMonitor = true },
    gaps = {
        size = 8,
        fullscreenUsesOuterGaps = true,
        outer = {
            top = 32,
            bottom = 0,
            left = 0,
            right = 0,
        },
    },
    niri = {
        defaultContainerPrimarySpan = 0.55,
        singleWindowFit = "container_primary_span",
        resizeStepPercent = 5,
        centerFocusedColumn = "never",
    },
    borders = { enabled = false },
    workspaceBar = { enabled = false },
    island = { enabled = false },
    scratchpads = {
        labels = {
            ["1"] = "keepass",
            ["2"] = "settings",
            ["3"] = "superwhisper",
        },
    },
    hotkeys = hotkeys,
    workspaces = workspaces,
    appRules = {
        { bundleId = "org.keepassxc.keepassxc", scratchpad = 1 },
        { bundleId = "com.apple.systempreferences", scratchpad = 2 },
        { bundleId = "com.superduper.superwhisper", scratchpad = 3 },
        { bundleId = "com.apple.notificationcenterui", layout = "float" },
        { bundleId = "com.apple.UserNotificationCenter", layout = "float" },
        { bundleId = "com.apple.ScreenSharing", layout = "float" },
    },
}
return settings
