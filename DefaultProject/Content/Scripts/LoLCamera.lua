local TARGET_NAME = "Blitzcrank"
local PAN_SPEED = 310.0
local PAN_RESPONSE = 20.0
local HEIGHT_RESPONSE = 8.0
local STOP_SPEED = 1.0

local target, boundsMin, boundsMax
local forwardX, forwardY
local focusX, focusY, focusZ, groundZ
local velocityX, velocityY
local cameraLocked
local ready = false

local function clamp(value, minimum, maximum)
    return math.max(minimum, math.min(value, maximum))
end

local function sampleGround()
    local ground = RaycastGround(
        FVector(focusX, focusY, boundsMax.z), FVector(0, 0, -1), boundsMax.z - boundsMin.z)
    if ground then groundZ = ground.Position.z end
end

local function setFocus(x, y)
    focusX = clamp(x, boundsMin.x, boundsMax.x)
    focusY = clamp(y, boundsMin.y, boundsMax.y)
end

local function getPanInput()
    local right = (IsKeyDown("right") and 1 or 0) - (IsKeyDown("left") and 1 or 0)
    local up = (IsKeyDown("up") and 1 or 0) - (IsKeyDown("down") and 1 or 0)
    local x, y = GetMousePosition()
    local width, height = GetViewportSize()

    if x >= 0 and y >= 0 and x < width and y < height then
        local edge = clamp(math.min(width, height) * 0.018, 8, 24)
        local mouseRight = clamp((x - (width - 1 - edge)) / edge, 0, 1)
            - clamp((edge - x) / edge, 0, 1)
        local mouseUp = clamp((edge - y) / edge, 0, 1)
            - clamp((y - (height - 1 - edge)) / edge, 0, 1)
        right = clamp(right + mouseRight, -1, 1)
        up = clamp(up + mouseUp, -1, 1)
    end

    local scale = PAN_SPEED / math.max(1, math.sqrt(right * right + up * up))
    -- 카메라의 수평 전방과 오른쪽을 기준으로 화면 방향을 월드 XY로 바꾼다.
    return (forwardX * up - forwardY * right) * scale,
        (forwardY * up + forwardX * right) * scale
end

function BeginPlay()
    local camera = GetComponentByName("RiftCameraComponent")
    local minimum = GetComponentByName("RiftPanBoundsMin")
    local maximum = GetComponentByName("RiftPanBoundsMax")
    if not (camera and minimum and maximum) then
        print("[LoLCamera] Missing camera component or pan bounds.")
        return
    end

    SetCursorMode(CursorMode.Free)
    boundsMin, boundsMax = minimum.Location, maximum.Location
    local yaw = math.rad(camera.Rotation.yaw)
    forwardX, forwardY = math.cos(yaw), math.sin(yaw)
    target = GetActorByName(TARGET_NAME)
    cameraLocked = false
    velocityX, velocityY = 0, 0

    local start = obj.Location
    local center = target and target.Location or start
    setFocus(center.x, center.y)
    groundZ = start.z
    sampleGround()
    focusZ = groundZ
    obj.Location = FVector(focusX, focusY, focusZ)
    SetViewTargetWithBlend(obj, 0.0)
    ready = true
end

function OnReload()
    BeginPlay()
end

function Tick(dt)
    if not ready or dt <= 0 then return end

    if IsKeyPressed("Y") then cameraLocked = not cameraLocked end

    local oldX, oldY = focusX, focusY
    if target and target:IsValid() and (cameraLocked or IsKeyDown("space")) then
        local center = target.Location
        setFocus(center.x, center.y)
        velocityX, velocityY = 0, 0
    else
        local inputX, inputY = getPanInput()
        local alpha = 1 - math.exp(-PAN_RESPONSE * dt)
        velocityX = velocityX + (inputX - velocityX) * alpha
        velocityY = velocityY + (inputY - velocityY) * alpha
        if inputX == 0 and math.abs(velocityX) < STOP_SPEED then velocityX = 0 end
        if inputY == 0 and math.abs(velocityY) < STOP_SPEED then velocityY = 0 end
        setFocus(focusX + velocityX * dt, focusY + velocityY * dt)
    end

    -- 지형의 높이 변화는 완만하게 따라가고, 지면을 못 찾으면 마지막 높이를 유지한다.
    if oldX ~= focusX or oldY ~= focusY then sampleGround() end
    local oldZ = focusZ
    focusZ = focusZ + (groundZ - focusZ) * (1 - math.exp(-HEIGHT_RESPONSE * dt))
    if math.abs(groundZ - focusZ) < 0.01 then focusZ = groundZ end
    if oldX ~= focusX or oldY ~= focusY or oldZ ~= focusZ then
        obj.Location = FVector(focusX, focusY, focusZ)
    end
end
