#pragma once

#include "GameFramework/Actor.h"
#include "Input/InputSystem.h"
#include "Input/MouseCapture.h"
#include "PlayerController.generated.h"

class APawn;
class APlayerCameraManager;
class AGameHUD;
class UCurveFloat;

enum class EPlayerMouseMode : uint8
{
	Default,
	RightDragLook,
};

UCLASS()
class APlayerController : public AActor
{
	GENERATED_BODY()
public:
	APlayerController();
	void Tick(float DeltaTime) override;
	void ProcessPlayerInput(float DeltaTime);
	void Possess(APawn* InPawn);
	void UnPossess();
	APawn* GetPawn() const { return PossessedPawn; }
	virtual void InputKey(int32 Key, bool bDown);
	bool IsKeyDown(int32 Key) const { return Key >= 0 && Key < 256 && bKeyDown[Key]; }
	void InputAxis(EGameInputAxis Axis, float Delta);
	void ClearInputState();
	AGameHUD* GetHUD() const { return HUD; }
	void SetHUD(AGameHUD* InHUD) { HUD = InHUD; }
	void SetCursorMode(ECursorMode Mode);
	ECursorMode GetCursorMode() const { return CursorMode; }
	virtual void EndPlay() override;

	FRotator ControlRotation;
	//PCM을 만들고 주인을 알려준다.
	void SpawnPlayerCameraManager();
	//Wolrd Tick으로부터 전달
	void UpdateCameraManager(float DeltaTime);
	APlayerCameraManager* GetCameraManager() const { return PlayerCameraManager; }

	void SetPlayerMouseMode(EPlayerMouseMode Mode);
	bool UsesFreeCursorInput() const
	{
		return PlayerMouseMode == EPlayerMouseMode::RightDragLook;
	}

	bool BeginRightDragLook();
	void EndRightDragLook();
	bool IsRightDragLookActive() const { return bRightDragLookActive; }
private:

	APlayerCameraManager* PlayerCameraManager = nullptr;
	APawn* PossessedPawn = nullptr;
	AGameHUD* HUD = nullptr;
	bool bKeyDown[256]{};
	float MouseAxisX = 0.0f;
	float MouseAxisY = 0.0f;
	float LookSensitivity = 0.1f;
	ECursorMode CursorMode = ECursorMode::Free;
	EPlayerMouseMode PlayerMouseMode = EPlayerMouseMode::Default;
	bool bRightDragLookActive = false;
};
