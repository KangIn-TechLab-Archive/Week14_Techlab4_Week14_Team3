local UPDATE_INTERVAL = 1.0
local GOAL_CHANGE_DISTANCE = 0.45
local ARRIVAL_DISTANCE = 0.30
local PROGRESS_DISTANCE = 0.15
local RETRY_AFTER = 2.0

local slots = {
    { x = -1.8, y = -2.1, delay = 0.20 },
    { x = -2.1, y =  0.0, delay = 0.50 },
    { x = -1.8, y =  2.1, delay = 0.80 },
}

local slot
local quinn
local nextUpdate
local lastGoal
local progressPosition
local stalledTime

local function HorizontalDistanceSquared(a, b)
    local x = a.x - b.x
    local y = a.y - b.y
    return x * x + y * y
end

local function ResetChase()
    -- FName drops leading zeros from numeric suffixes when the scene is saved.
    local number = tonumber(obj.Name:match("^Zombie_(%d+)$"))
    slot = number and slots[number] or nil
    quinn = nil
    nextUpdate = slot and slot.delay or UPDATE_INTERVAL
    lastGoal = nil
    progressPosition = nil
    stalledTime = 0.0
end

function BeginPlay()
    ResetChase()
end

function OnReload()
    ResetChase()
end

function Tick(dt)
    if not slot then
        return
    end

    nextUpdate = nextUpdate - dt
    if nextUpdate > 0.0 then
        return
    end
    local elapsed = UPDATE_INTERVAL - nextUpdate
    nextUpdate = UPDATE_INTERVAL

    if not quinn or not quinn:IsValid() then
        quinn = GetActorByName("Quinn")
        if not quinn then
            if lastGoal then
                obj:CancelNavigationMove()
                lastGoal = nil
            end
            return
        end
    end

    local target = quinn.Location
    local origin = FVector(target.x + slot.x, target.y + slot.y, target.z + 0.25)
    local hit = RaycastGround(origin, FVector(0, 0, -1), 4.0)
    if not hit then
        return
    end

    local zombiePosition = obj.Location
    local goal = hit.Position
    local sameGoal = lastGoal
        and HorizontalDistanceSquared(goal, lastGoal) < GOAL_CHANGE_DISTANCE ^ 2
        and math.abs(goal.z - lastGoal.z) < 0.10

    if sameGoal then
        if HorizontalDistanceSquared(zombiePosition, lastGoal) <= ARRIVAL_DISTANCE ^ 2 then
            stalledTime = 0.0
            progressPosition = zombiePosition
            return
        end
        if HorizontalDistanceSquared(zombiePosition, progressPosition) >= PROGRESS_DISTANCE ^ 2 then
            stalledTime = 0.0
            progressPosition = zombiePosition
            return
        end
        stalledTime = stalledTime + elapsed
        if stalledTime < RETRY_AFTER then
            return
        end
    end

    local status = obj:MoveToLocation(goal)
    lastGoal = status == NavPathStatus.Success and goal or nil
    progressPosition = zombiePosition
    stalledTime = 0.0
end
