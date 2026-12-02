-- 귀환: B키를 누르면 RECALL_TIME초 동안 순간이동 이펙트와 채널링 애니메이션을 보여 준 뒤 다른 맵으로 넘어간다.
-- 귀환 중 좌클릭으로 이동하거나 B를 다시 누르면 취소된다.
-- 이 스크립트는 RecallEffect 파티클 컴포넌트가 있는 캐릭터(Blitzcrank)에 붙인다.
-- 애니메이션 블루프린트에 IsChanneling(bool) 변수와 Channel 상태가 있어야 한다.

local RECALL_KEY = "B"
local RECALL_TIME = 3.0
local EFFECT_NAME = "RecallEffect"
local CHANNEL_VARIABLE = "IsChanneling"
local SPIN_SPEED = 360.0 -- 이펙트 회전 속도 (도/초). 회전 궤적 이미터가 나선을 그린다

-- 씬에 있는 카메라 액터로 현재 맵을 알아내고, 넘어갈 씬을 고른다
local DESTINATIONS = {
    LOLCamera = "HowlingAbyss",
    AbyssCamera = "LOL",
}

local effect = nil
local destination = nil
local remaining = nil -- 귀환 중이면 남은 시간, 아니면 nil
local spin = 0.0

local function setChanneling(value)
    local anim = obj:GetAnimGraph()
    if anim then
        anim:SetBool(CHANNEL_VARIABLE, value)
    end
end

local function stopRecall()
    remaining = nil
    if effect then effect:Deactivate() end
    setChanneling(false)
end

function BeginPlay()
    effect = GetComponentByName(EFFECT_NAME)
    if not effect then
        print("[Recall] component not found: " .. EFFECT_NAME)
    end

    for cameraName, level in pairs(DESTINATIONS) do
        if GetActorByName(cameraName) then
            destination = level
            break
        end
    end
    if not destination then
        print("[Recall] no destination for this level")
    end
end

function Tick(dt)
    if remaining then
        if IsKeyPressed(RECALL_KEY) or IsLeftMouseButtonPressed() then
            stopRecall()
            return
        end

        if effect then
            spin = (spin + SPIN_SPEED * dt) % 360.0
            effect.Rotation = FRotator(0.0, spin, 0.0)
        end

        remaining = remaining - dt
        if remaining <= 0 then
            remaining = nil
            OpenLevel(destination)
        end
        return
    end

    if destination and IsKeyPressed(RECALL_KEY) then
        obj:CancelNavigationMove()
        if effect then effect:Activate(true) end
        setChanneling(true)
        remaining = RECALL_TIME
    end
end
