-- 롤 스타일 카메라: 캐릭터를 따라가지 않는 고정 각도 카메라.
-- 마우스 커서를 화면 가장자리로 옮기면 그 방향으로 카메라가 이동한다.
-- 소환사의 협곡(LOL.scene)용: AbyssCamera.lua와 같고 거리/속도/범위만 맵 스케일(약 11.5배)에 맞췄다.
-- 이 스크립트는 카메라 컴포넌트가 있는 액터(LOLCamera)에 붙인다.

local TARGET_NAME = "Blitzcrank" -- 시작할 때 카메라를 맞출 액터
local PITCH = 56.0               -- 카메라 컴포넌트의 Pitch와 같아야 한다 (+가 아래를 본다)
local YAW = -90.0                -- 카메라 컴포넌트의 Yaw와 같아야 한다. 화면 위 = -Y, 오른쪽 = +X (블루 왼쪽 아래, 레드 오른쪽 위)
local DISTANCE = 276.0           -- 초점에서 카메라까지 거리
local EDGE_PIXELS = 16           -- 이 픽셀 안으로 들어오면 가장자리로 본다
local PAN_SPEED = 370.0          -- 가장자리 이동 속도 (초당)
local MAP_HALF_SIZE = 900.0      -- 초점이 나갈 수 없는 범위 (맵 중심 기준)

local focus = nil

local function clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

local function applyCamera()
    local p = math.rad(PITCH)
    local y = math.rad(YAW)
    -- 카메라 전방 = (cosP cosY, cosP sinY, -sinP). 카메라는 초점에서 전방 반대쪽으로 DISTANCE만큼 떨어진다
    local back = FVector(-math.cos(p) * math.cos(y), -math.cos(p) * math.sin(y), math.sin(p))
    obj.Location = focus + back * DISTANCE
end

local target
function BeginPlay()
    SetCursorMode(CursorMode.Free)

    target = GetActorByName(TARGET_NAME)
    if target then
        local t = target.Location
        focus = FVector(t.x, t.y, t.z)
    else
        print("[LOLCamera] actor not found: " .. TARGET_NAME)
        focus = FVector(0, 0, 0)
    end

    SetViewTargetWithBlend(obj, 0.0)
    applyCamera()
end

function OnReload()
    SetCursorMode(CursorMode.Free)
    SetViewTargetWithBlend(obj, 0.0)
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
    local yaw = math.rad(YAW)
    local fx, fy = math.cos(yaw), math.sin(yaw)
    local rx, ry = -math.sin(yaw), math.cos(yaw)

    local len = math.sqrt(right * right + up * up)
    local step = PAN_SPEED * dt / len
    focus = FVector(
        clamp(focus.x + (fx * up + rx * right) * step, -MAP_HALF_SIZE, MAP_HALF_SIZE),
        clamp(focus.y + (fy * up + ry * right) * step, -MAP_HALF_SIZE, MAP_HALF_SIZE),
        focus.z)
    applyCamera()
end
