-- 칼바람 나락 미니언: 시작하면 진영마다 근거리 3 → 원거리 3 순서로 넥서스 앞에 나와
-- NavMesh 경로(MoveToLocation)로 상대 넥서스를 향해 걷는다.
--
-- 스크립트는 SpawnActor가 없어서, 미니언 12개를 씬에 미리 두고
-- 차례가 오기 전에는 대기 위치(우물 뒤)에서 메시를 숨겨 둔다.
-- 액터 이름: Minion_Blue_1 ~ Minion_Blue_6, Minion_Red_1 ~ Minion_Red_6 (1~3 근거리, 4~6 원거리)

local FIRST_SPAWN = 1.5        -- 시작 후 첫 미니언이 나오는 시간 (초)
local SPAWN_INTERVAL = 0.9     -- 미니언 사이 간격 (초)
local CHECK_INTERVAL = 0.5     -- 경로 상태를 확인하는 간격 (초)
local ARRIVAL_DISTANCE = 1.5   -- 목표까지 이 거리 안이면 도착
local STALL_DISTANCE = 0.2     -- CHECK_INTERVAL 동안 이보다 덜 움직이면 막힌 것
local RETRY_AFTER = 2.0        -- 막힌 상태가 이만큼 이어지면 경로를 다시 요청
local MESH_NAME = "SkeletalMeshComponent"
local CAPSULE_HALF_HEIGHT = 0.8 -- add_minions.py의 캡슐 반높이와 같아야 한다

-- 레인 좌표 (generate_howling_abyss.py와 같다): s = 블루 → 레드 축, p = 수직
local SQ2 = math.sqrt(2.0)
local function LanePoint(s, p, z)
    return FVector((s + p) / SQ2, (p - s) / SQ2, z)
end

local TEAMS = {
    -- 등장: 넥서스 포탑(s=62)과 억제기(s=52) 사이 레인 중앙. 억제기 바로 뒤는 NavMesh가 잘려 있다
    Blue = { spawnS = -59.0, goalS = 60.0 },
    Red  = { spawnS =  59.0, goalS = -60.0 },
}

local team, order
local meshScale
local spawnTime, elapsed
local spawned, goal
local nextCheck, lastPosition, stalledTime, arrived

local function HorizontalDistance(a, b)
    local x, y = a.x - b.x, a.y - b.y
    return math.sqrt(x * x + y * y)
end

local function SetHidden(hidden)
    if hidden then
        obj:SetComponentRelativeScale(MESH_NAME, FVector(0.0001, 0.0001, 0.0001))
    else
        obj:SetComponentRelativeScale(MESH_NAME, meshScale)
    end
end

local function RequestMove()
    local status = obj:MoveToLocation(goal)
    if status ~= NavPathStatus.Success and status ~= NavPathStatus.PartialPath then
        print("[LaneMinion] " .. obj.Name .. " move failed, status " .. tostring(status))
    end
    lastPosition = obj.Location
    stalledTime = 0.0
end

local function Spawn()
    local info = TEAMS[team]
    -- 등장 위치 바닥을 위에서 찾아 캡슐을 그 위에 세운다 (대기 위치 높이와 무관하게)
    local spot = LanePoint(info.spawnS, 0.0, 20.0)
    local hit = RaycastGround(spot, FVector(0, 0, -1), 40.0)
    local groundZ = hit and hit.Position.z or 0.0
    obj.Location = FVector(spot.x, spot.y, groundZ + CAPSULE_HALF_HEIGHT + 0.05)
    obj.Velocity = FVector(0, 0, 0)
    SetHidden(false)

    goal = LanePoint(info.goalS, 0.0, 0.0)
    spawned = true
    arrived = false
    nextCheck = CHECK_INTERVAL
    RequestMove()
end

local function Reset()
    team, order = obj.Name:match("^Minion_(%a+)_(%d+)$")
    order = tonumber(order)
    if not team or not TEAMS[team] or not order then
        print("[LaneMinion] unexpected actor name: " .. obj.Name)
        team = nil
        return
    end

    meshScale = meshScale or obj:GetComponentRelativeScale(MESH_NAME)
    spawnTime = FIRST_SPAWN + (order - 1) * SPAWN_INTERVAL
    elapsed = 0.0
    spawned = false
    SetHidden(true)
end

function BeginPlay()
    Reset()
end

function OnReload()
    Reset()
end

function Tick(dt)
    if not team then
        return
    end

    if not spawned then
        elapsed = elapsed + dt
        if elapsed >= spawnTime then
            Spawn()
        end
        return
    end

    if arrived then
        return
    end

    nextCheck = nextCheck - dt
    if nextCheck > 0.0 then
        return
    end
    nextCheck = CHECK_INTERVAL

    local position = obj.Location
    if HorizontalDistance(position, goal) <= ARRIVAL_DISTANCE then
        arrived = true
        obj:CancelNavigationMove()
        return
    end

    -- 앞 미니언이나 상대 미니언에 막혀 멈추면 잠시 뒤 경로를 다시 요청한다
    if HorizontalDistance(position, lastPosition) < STALL_DISTANCE then
        stalledTime = stalledTime + CHECK_INTERVAL
        if stalledTime >= RETRY_AFTER then
            RequestMove()
        end
    else
        stalledTime = 0.0
        lastPosition = position
    end
end
