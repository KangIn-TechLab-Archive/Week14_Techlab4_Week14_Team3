local DEFAULT_GROUND_TRACE_DISTANCE = 100.0
local groundMinZ

local function ConfigureMouse()
    -- 넓게 보는 씬에서만 레이를 지형의 최저 높이까지 연장한다.
    local groundBounds = GetComponentByName("NavigationGroundBoundsMin")
    groundMinZ = groundBounds and groundBounds.Location.z
    if not SetPlayerMouseMode(PlayerMouseMode.RightDragLook) then
        print("Navigation: mouse mode setup failed. Check which Pawn is possessed.")
    end
end

function BeginPlay()
    ConfigureMouse()
end

function OnReload()
    ConfigureMouse()
end

function EndPlay()
    SetPlayerMouseMode(PlayerMouseMode.Default)
end

local function groundTraceDistance(origin, direction)
    if groundMinZ and direction.z < -0.0001 then
        return math.max(DEFAULT_GROUND_TRACE_DISTANCE, (origin.z - groundMinZ) / -direction.z)
    end
    return DEFAULT_GROUND_TRACE_DISTANCE
end

function OnViewportLeftClick(x, y)
    print("Viewport Clicked")
    local origin, direction = ScreenToWorldRay(x, y)
    local hit = origin and direction
        and RaycastGround(origin, direction, groundTraceDistance(origin, direction))

    if not hit then
        obj:CancelNavigationMove()
        print("Navigation: GroundMiss")
        return
    end

    local status = obj:MoveToLocation(hit.Position)
    if status ~= NavPathStatus.Success then
        print("Navigation: move request failed, status " .. tostring(status))
    end
end
