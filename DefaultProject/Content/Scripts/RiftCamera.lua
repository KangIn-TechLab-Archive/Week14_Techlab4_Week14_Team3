-- 롤 스타일 카메라: 캐릭터를 따라가지 않는 고정 각도 카메라.
-- 마우스 커서를 화면 가장자리로 옮기면 그 방향으로 카메라가 이동한다.
-- 이 스크립트는 카메라 컴포넌트가 있는 액터(RiftCamera)에 붙인다.

local TARGET_NAME = "Blitzcrank" -- 시작할 때 카메라를 맞출 액터
local DEFAULT_PITCH = 56.0       -- 양수일 때 카메라가 아래를 본다
local DEFAULT_YAW = -45.0
local DEFAULT_DISTANCE = 24.0    -- 카메라 컴포넌트가 원점에 있을 때의 거리 (m)
local EDGE_PIXELS = 16           -- 이 픽셀 안으로 들어오면 가장자리로 본다
local PAN_SPEED = 32.0           -- 가장자리 이동 속도 (m/s)
local MAP_HALF_SIZE = 72.0       -- 씬에 이동 경계가 없을 때 사용하는 기본 범위 (m)

local focus = nil
local boundsMin, boundsMax
local cameraYaw, cameraRootOffset

local function clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

local function loadPanBounds()
    -- 두 컴포넌트의 상대 위치에 카메라 초점의 월드 좌표 범위를 저장한다.
    local minComponent = GetComponentByName("RiftPanBoundsMin")
    local maxComponent = GetComponentByName("RiftPanBoundsMax")
    if minComponent and maxComponent then
        local minLocation, maxLocation = minComponent.Location, maxComponent.Location
        if minLocation.x < maxLocation.x and minLocation.y < maxLocation.y
            and minLocation.z < maxLocation.z then
            return minLocation, maxLocation
        end
    end
end

local function panFocus(x, y, z)
    if boundsMin then
        x = clamp(x, boundsMin.x, boundsMax.x)
        y = clamp(y, boundsMin.y, boundsMax.y)
        -- 지형 높이가 달라져도 지면과의 거리를 유지해 기존 좌클릭 레이가 닿게 한다.
        local ground = RaycastGround(FVector(x, y, boundsMax.z), FVector(0, 0, -1), boundsMax.z - boundsMin.z)
        if ground then z = ground.Position.z end
    else
        x = clamp(x, -MAP_HALF_SIZE, MAP_HALF_SIZE)
        y = clamp(y, -MAP_HALF_SIZE, MAP_HALF_SIZE)
    end
    return FVector(x, y, z)
end

local function loadCameraPlacement()
    local camera = GetComponentByName("RiftCameraComponent")
    local rotation = camera and camera.Rotation
    local pitch = math.rad(rotation and rotation.pitch or DEFAULT_PITCH)
    local yaw = math.rad(rotation and rotation.yaw or DEFAULT_YAW)

    -- 씬에서 카메라 컴포넌트를 옮겨 둔 경우 루트가 초점이 된다.
    if camera and camera.Location:Length() > 0 then
        return yaw, FVector(0, 0, 0)
    end

    local back = FVector(-math.cos(pitch) * math.cos(yaw), -math.cos(pitch) * math.sin(yaw), math.sin(pitch))
    return yaw, back * DEFAULT_DISTANCE
end

local function applyCamera()
    obj.Location = focus + cameraRootOffset
end

function BeginPlay()
    SetCursorMode(CursorMode.Free)

    cameraYaw, cameraRootOffset = loadCameraPlacement()
    boundsMin, boundsMax = loadPanBounds()
    local target = GetActorByName(TARGET_NAME)
    if target then
        local t = target.Location
        focus = FVector(t.x, t.y, t.z)
    else
        print("[RiftCamera] actor not found: " .. TARGET_NAME)
        focus = FVector(0, 0, 0)
    end

    if boundsMin then focus = panFocus(focus.x, focus.y, focus.z) end
    SetViewTargetWithBlend(obj, 0.0)
    applyCamera()
end

function OnReload()
    BeginPlay()
end

function Tick(dt)
    if not focus then return end

    local x, y = GetMousePosition()
    local w, h = GetViewportSize()

    -- 화면 기준 이동 방향 (오른쪽 +, 위쪽 +). 커서가 창 밖에 있으면 움직이지 않는다
    local right, up = 0, 0
    if x >= 0 and y >= 0 and x < w and y < h then
        if x < EDGE_PIXELS then right = -1 elseif x >= w - EDGE_PIXELS then right = 1 end
        if y < EDGE_PIXELS then up = 1 elseif y >= h - EDGE_PIXELS then up = -1 end
    end
    if right == 0 and up == 0 then return end

    -- 화면 위쪽 = 카메라 Yaw 방향의 수평 전방, 화면 오른쪽 = Yaw + 90도
    local fx, fy = math.cos(cameraYaw), math.sin(cameraYaw)
    local rx, ry = -fy, fx

    local len = math.sqrt(right * right + up * up)
    local step = PAN_SPEED * dt / len
    focus = panFocus(
        focus.x + (fx * up + rx * right) * step,
        focus.y + (fy * up + ry * right) * step,
        focus.z)
    applyCamera()
end
