-- These points are inside individual LOD 0 triangles in Main.scene.
local stations = {
    { "Flat", -449.3, -491.8 },
    { "Walkable", -443.3, -496.8 },
    { "Steep", -442.3, -496.8 }
}

-- Fixed world Z for the Main.scene demo. Keep the ray origin above the stations.
local probeStartZ = 90
local function probe(x, y)
    return Raycast(FVector(x, y, probeStartZ), FVector(0, 0, -1))
end

local function reportStations()
    for _, station in ipairs(stations) do
        local name, x, y = station[1], station[2], station[3]
        local point, n = probe(x, y)
        if point then
            local degrees = math.deg(math.acos(math.max(-1, math.min(1, n.z))))
            print(string.format("[Terrain] %s XY=(%.1f, %.1f) hit Z=%.3f ImpactNormal=(%.3f, %.3f, %.3f) slope=%.1f deg",
                name, x, y, point.z, n.x, n.y, n.z, degrees))
        else
            print(string.format("[Terrain] %s: missing sample at XY=(%.1f, %.1f). Check for a Visibility blocker below Z=%g; terrain may be higher or outside this XY.", name, x, y, probeStartZ))
        end
    end
end

function BeginPlay()
    print("[Terrain] Click or P: log the hit position and normal. H: sample three fixed test coordinates.")
    reportStations()
end

function Tick(dt)
    if IsKeyPressed("H") then reportStations() end
    if not (IsLeftMouseButtonPressed() or IsKeyPressed("P")) then return end
    local x, y = GetMousePosition()
    local w, h = GetViewportSize()
    if x < 0 or y < 0 or x >= w or y >= h then return end
    local origin, direction = ScreenToWorldRay(x, y)
    if not origin or not direction then return end
    local hit, normal = Raycast(origin, direction)
    if hit then
        print(string.format("[Terrain] picked world position=(%.3f, %.3f, %.3f) ImpactNormal=(%.3f, %.3f, %.3f)",
            hit.x, hit.y, hit.z, normal.x, normal.y, normal.z))
    else
        print("[Terrain] no visibility hit")
    end
end
