local MAX_GROUND_TRACE_DISTANCE = 2000.0

local function ConfigureMouse()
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

function OnViewportLeftClick(x, y)
    print("Viewport Clicked")
    local origin, direction = ScreenToWorldRay(x, y)
    local hit = origin and direction
        and RaycastGround(origin, direction, MAX_GROUND_TRACE_DISTANCE)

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
