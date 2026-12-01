-- 레벨 전환 테스트용 디버그 키.
-- 1: TravelTest_Terrain (지형 + 하이트필드), 2: TravelTest_Dungeon (지형 없음)
-- 같은 맵 키를 눌러도 다시 로드하므로 같은 맵 재로드도 시험할 수 있다.

local Destinations = {
    { Key = "1", Map = "TravelTest_Terrain" },
    { Key = "2", Map = "TravelTest_Dungeon" },
}

-- OpenLevel은 다음 프레임에 처리되므로, 그 사이 중복 요청을 막는다.
local bTravelRequested = false

function BeginPlay()
    bTravelRequested = false
    print("[TravelDebug] BeginPlay. 1: TravelTest_Terrain, 2: TravelTest_Dungeon")
end

function EndPlay()
    print("[TravelDebug] EndPlay")
end

function Tick(dt)
    if bTravelRequested then return end
    for _, Dest in ipairs(Destinations) do
        if IsKeyPressed(Dest.Key) then
            bTravelRequested = true
            print("[TravelDebug] OpenLevel " .. Dest.Map)
            OpenLevel(Dest.Map)
            return
        end
    end
end
