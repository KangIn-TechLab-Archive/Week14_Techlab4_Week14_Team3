#include "EnginePCH.h"
#include "Editor/AssetEditor/EditorManager.h"
#include "Editor/NavigationEditor/NavQueryFilterEditor.h"
#include "Editor/StaticMeshEditor/StaticMeshEditor.h"
#include "Editor/SkeletalMeshEditor/SkeletalMeshEditor.h"
#include "Editor/PhysicsAssetEditor/PhysicsAssetEditor.h"
#include "Asset/AssetManager.h"
#include "Asset/AssetUtils.h"
#include "Asset/FbxImporter/FbxMeshBake.h"
#include "Render/Mesh.h"
#include "Render/SkeletalMesh.h"
#include "Editor/AnimSequenceEditor/AnimSequenceEditor.h"
#include "Editor/BlendSpaceEditor/BlendSpaceEditor.h"
#include "Editor/AnimMontageEditor/AnimMontageEditor.h"
#include "Editor/AimOffsetEditor/AimOffsetEditor.h"
#include "Editor/UIEditor/UIEditor.h"
#include "Animation/AnimSequenceFile.h"
#include "Animation/AnimMontageAsset.h"
#include "Animation/BlendSpace1D.h"
#include "Animation/BlendSpace2D.h"
#include "Animation/BlendSpaceFile.h"
#include "Animation/AnimBlueprintFile.h"
#include "Core/Misc/Paths.h"
#include "Editor/AnimBlueprintEditor/AnimBlueprintEditor.h"
#include "Editor/ParticleSystemEditor/ParticleSystemEditor.h"
#include "Particles/ParticleSystemFile.h"
#include "Physics/PhysicsAssetFile.h"
#include "Editor/ClothingEditor/ClothingEditor.h"
#include "Render/StockingRegion.h"
#include "UObject/UObjectGlobals.h"

#include <filesystem>
#include <cctype>
#include <commdlg.h>

namespace
{
	constexpr int32 PhysicsAssetEditorLauncherIndex = 7;
	constexpr int32 ClothingEditorLauncherIndex = 8;
	struct FEditorLauncher
	{
		const char* Label;
		const wchar_t* Title;
		const wchar_t* Filter;
	};

	const FEditorLauncher EditorLaunchers[] = {
		{ "Static Mesh Editor...", L"Open Static Mesh Editor", L"Static Mesh (*.obj;*.fbx.bin)\0*.obj;*.fbx.bin\0" },
		{ "Skeletal Mesh Editor...", L"Open Skeletal Mesh Editor", L"Skeletal Mesh (*.fbx.bin)\0*.fbx.bin\0" },
		{ "Animation Sequence Editor...", L"Open Animation Sequence Editor", L"Animation Sequence (*.anim.bin)\0*.anim.bin\0" },
		{ "Animation Blueprint Editor...", L"Open Animation Blueprint Editor", L"Animation Blueprint (*.animblueprint)\0*.animblueprint\0" },
		{ "Blend Space Editor...", L"Open Blend Space Editor", L"Blend Space (*.blendspace)\0*.blendspace\0" },
		{ "UI Editor...", L"Open UI Editor", L"Widget (*.widget)\0*.widget\0" },
		{ "Particle System Editor...", L"Open Particle System Editor", L"Particle System (*.particle)\0*.particle\0" },
		{ "Physics Asset Editor...", L"Open Physics Asset or Select Mesh to Create New", L"Physics Asset / Skeletal Mesh\0*.physics.json;*.fbx.bin\0Physics Asset\0*.physics.json\0Skeletal Mesh\0*.fbx.bin\0" },
		{ "Clothing Editor...", L"Open Clothing Editor", L"Skeletal Mesh / Stocking Region (*.fbx.bin;*.stockingregion)\0*.fbx.bin;*.stockingregion\0" },
	};
}

FEditorManager::FEditorManager(UEditorEngine& InEditorEngine)
	: EditorEngine(InEditorEngine)
	, LevelEditorTab(MakeUnique<FLevelEditorTab>())
{
	TabContainer.AddTab(LevelEditorTab.get());
	TabContainer.DrawEditorLaunchers = [this]()
	{
		for (int32 Index = 0; Index < static_cast<int32>(std::size(EditorLaunchers)); ++Index)
		{
			if (ImGui::MenuItem(EditorLaunchers[Index].Label))
				PendingEditorPicker = Index;
		}
	};
}

void FEditorManager::ShowEditorAssetPicker(int32 EditorType)
{
	const FEditorLauncher& Launcher = EditorLaunchers[EditorType];
	wchar_t FilePath[32768] = {};
	const std::wstring InitialDir = FPaths::ProjectContentDir().wstring();
	OPENFILENAMEW Dialog = {};
	Dialog.lStructSize = sizeof(Dialog);
	Dialog.hwndOwner = GetActiveWindow();
	Dialog.lpstrFile = FilePath;
	Dialog.nMaxFile = static_cast<DWORD>(std::size(FilePath));
	Dialog.lpstrFilter = Launcher.Filter;
	Dialog.lpstrTitle = Launcher.Title;
	Dialog.lpstrInitialDir = InitialDir.c_str();
	Dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	if (!GetOpenFileNameW(&Dialog))
	{
		const DWORD Error = CommDlgExtendedError();
		if (Error != 0) KRS_LOG(Error, "Editor asset dialog failed: {}", Error);
		return;
	}

	const FString Path = FPaths::ToUtf8(std::filesystem::path(FilePath));
	const bool bIsStockingRegion = Path.ends_with(".stockingregion");
	const bool bMatchesType =
		(EditorType == 0 && (std::filesystem::path(FilePath).extension() == L".obj" || FFbxMeshBake::IsBakedPath(Path))) ||
		(EditorType == 1 && FFbxMeshBake::IsBakedPath(Path)) ||
		(EditorType == 2 && AnimSequenceFile::IsAnimSequencePath(Path)) ||
		(EditorType == 3 && AnimBlueprintFile::IsAnimBlueprintPath(Path)) ||
		(EditorType == 4 && BlendSpaceFile::IsBlendSpacePath(Path)) ||
		(EditorType == 5 && FUIEditor::IsWidgetPath(Path)) ||
		(EditorType == 6 && ParticleSystemFile::IsParticleSystemPath(Path)) ||
		(EditorType == PhysicsAssetEditorLauncherIndex && (FFbxMeshBake::IsBakedPath(Path) || PhysicsAssetFile::IsPhysicsAssetPath(Path))) ||
		(EditorType == ClothingEditorLauncherIndex && (FFbxMeshBake::IsBakedPath(Path) || bIsStockingRegion));
	if (!bMatchesType)
	{
		MessageBoxW(Dialog.hwndOwner, L"Select an asset matching the editor type.", Launcher.Title, MB_OK | MB_ICONWARNING);
		return;
	}
	if ((EditorType <= 1 || EditorType == PhysicsAssetEditorLauncherIndex || EditorType == ClothingEditorLauncherIndex) && FFbxMeshBake::IsBakedPath(Path))
	{
		FFbxBakedMesh Mesh;
		FString Error;
		if (!FFbxMeshBake::Read(Path, Mesh, Error))
		{
			KRS_LOG(Warning, "Cannot open mesh: {} ({})", Path, Error);
			MessageBoxW(Dialog.hwndOwner, L"Cannot read the mesh. See Output Log.", Launcher.Title, MB_OK | MB_ICONERROR);
			return;
		}
		const EFbxMeshKind Expected = EditorType == 0 ? EFbxMeshKind::Static : EFbxMeshKind::Skeletal;
		if (Mesh.Kind != Expected)
		{
			MessageBoxW(Dialog.hwndOwner, L"Select a mesh matching the editor type.", Launcher.Title, MB_OK | MB_ICONWARNING);
			return;
		}
	}
	if (EditorType == PhysicsAssetEditorLauncherIndex)
		OpenPhysicsAssetEditor(Path);
	else if (EditorType == ClothingEditorLauncherIndex && !bIsStockingRegion)
		OpenClothingEditor(Path);
	else
		OpenEditor(Path);
}

void FEditorManager::OpenEditor(const FString& AssetPath)
{
	if (bShuttingDown)
	{
		return;
	}

	const FString Path = FAssetUtils::GetAssetKey(AssetPath);
	if (Path.empty())
	{
		KRS_LOG(Warning, "Cannot open an editor for an empty or invalid asset path.");
		return;
	}

	if (PhysicsAssetFile::IsPhysicsAssetPath(Path))
	{
		OpenPhysicsAssetEditor(Path);
		return;
	}
	PendingOpens.Add(Path);
}

FAssetEditor* FEditorManager::FindEditor(const FString& Path) const
{
	for (const auto& Editor : Editors)
	{
		if (Editor->GetDocumentKey() == Path)
		{
			return Editor.get();
		}
	}

	return nullptr;
}

void FEditorManager::CreateEditor(const FString& AssetPath)
{
	if (NavQueryFilterFile::IsFilterPath(AssetPath))
	{
		const auto& Catalog = UAssetManager::GetNavigationQueryCatalog();
		const auto* Asset = Catalog.FindByPath(AssetPath);
		if (!Asset)
		{
			FString Error;
			if (!UAssetManager::ReloadNavigationQueryAssets(Error))
				KRS_LOG(Warning, "Navigation query assets: {}", Error);
			Asset = Catalog.FindByPath(AssetPath);
		}
		if (!Asset || Catalog.FindUniqueById(Asset->Reference.AssetId) != Asset)
		{
			KRS_LOG(Warning, "Cannot open navigation query filter '{}': missing file or invalid/duplicate AssetId", AssetPath);
			return;
		}
		if (auto* Existing = FindEditor(FNavQueryFilterEditor::MakeDocumentKey(Asset->Reference.AssetId)))
		{
			Existing->Activate();
			return;
		}
		auto Editor = MakeUnique<FNavQueryFilterEditor>(EditorEngine, *this, *Asset);
		if (Editor->Initialize())
			Editors.Add(std::move(Editor));
		return;
	}

	// 이미 열려 있는 에디터가 있으면 활성화
	if (FAssetEditor* Existing = FindEditor(AssetPath))
	{
		Existing->Activate();
		return;
	}

    if (AnimBlueprintFile::IsAnimBlueprintPath(AssetPath))
    {
        const FString FilePath = FAssetUtils::ResolveAssetFilePath(AssetPath);
        FAnimBlueprintData Data;
        FString Error;

        if (!AnimBlueprintFile::Read(FPaths::FromUtf8(FilePath.empty() ? AssetPath : FilePath), Data, Error))
        {
            KRS_LOG(Warning, "Failed to open AnimBlueprint: {} ({})", AssetPath, Error);
            const std::wstring Message = FPaths::FromUtf8(Error).wstring();
            MessageBoxW(GetActiveWindow(), Message.c_str(), L"Open Animation Blueprint", MB_OK | MB_ICONERROR);
            return;
        }

        TUniquePtr<FAssetEditor> Editor = MakeUnique<FAnimBlueprintEditor>(EditorEngine, *this, AssetPath, std::move(Data));

        if (!Editor->Initialize())
        {
            Editor->Shutdown();
            MessageBoxW(GetActiveWindow(), L"Cannot initialize the preview mesh. See Output Log.", L"Open Animation Blueprint", MB_OK | MB_ICONERROR);
            return;
        }

        Editors.Add(std::move(Editor));
        return;
    }

	if (ParticleSystemFile::IsParticleSystemPath(AssetPath))
	{
		UParticleSystem* System = UAssetManager::LoadParticleSystem(AssetPath);
		if (!System)
		{
			return;
		}

		TUniquePtr<FAssetEditor> Editor = MakeUnique<FParticleSystemEditor>(EditorEngine, *this, AssetPath, *System);
		if (!Editor->Initialize())
		{
			Editor->Shutdown();
			KRS_LOG(Warning, "Particle system editor initialization failed: {}", AssetPath.c_str());
			return;
		}

		Editors.Add(std::move(Editor));
		return;
	}

	// 애니메이션 시퀀스는 렌더 에셋이 아니므로 먼저 분기한다
	if (AnimSequenceFile::IsAnimSequencePath(AssetPath))
	{
		UAnimSequence* Sequence = UAssetManager::LoadAnimSequence(AssetPath);
		if (!Sequence)
		{
			return;     // 경고는 LoadAnimSequence가 남긴다
		}

		TUniquePtr<FAssetEditor> Editor = MakeUnique<FAnimSequenceEditor>(EditorEngine, *this, AssetPath, Sequence);
		if (!Editor->Initialize())
		{
			Editor->Shutdown();
			KRS_LOG(Warning, "Asset editor initialization failed: {}", AssetPath.c_str());
			return;
		}
		Editors.Add(std::move(Editor));
		KRS_LOG(Info, "Opened asset editor: {}", AssetPath.c_str());
		return;
	}

	if (BlendSpaceFile::IsBlendSpacePath(AssetPath))
	{
		const FString FilePath = FAssetUtils::ResolveAssetFilePath(AssetPath);
		const std::filesystem::path ResolvedPath = FilePath.empty() ? AssetPath : FilePath;
		TUniquePtr<FAssetEditor> Editor;
		if (BlendSpaceFile::IsBlendSpace2DFile(ResolvedPath))
		{
			UBlendSpace2D* BlendSpace2D = UAssetManager::LoadBlendSpace2D(AssetPath);
			if (!BlendSpace2D)
			{
				return;
			}
			Editor = MakeUnique<FBlendSpaceEditor>(EditorEngine, *this, AssetPath, nullptr, BlendSpace2D);
		}
		else
		{
			UBlendSpace1D* BlendSpace = UAssetManager::LoadBlendSpace(AssetPath);
			if (!BlendSpace)
			{
				return;
			}
			Editor = MakeUnique<FBlendSpaceEditor>(EditorEngine, *this, AssetPath, BlendSpace, nullptr);
		}
		if (!Editor->Initialize())
		{
			Editor->Shutdown();
			KRS_LOG(Warning, "BlendSpace editor initialization failed: {}", AssetPath);
			return;
		}
		Editors.Add(std::move(Editor));
		return;
	}

	if (AssetPath.ends_with(".animmontage"))
	{
		FAnimMontageAsset MontageAsset;
		FString Error;
		if (!FAnimMontageAsset::Load(AssetPath, MontageAsset, Error))
		{
			KRS_LOG(Warning, "Failed to open AnimMontage: {} ({})", AssetPath, Error);
			return;
		}
		TUniquePtr<FAssetEditor> Editor = MakeUnique<FAnimMontageEditor>(EditorEngine, *this, AssetPath, std::move(MontageAsset));
		if (!Editor->Initialize())
		{
			Editor->Shutdown();
			KRS_LOG(Warning, "AnimMontage editor initialization failed: {}", AssetPath);
			return;
		}
		Editors.Add(std::move(Editor));
		return;
	}

	if (AssetPath.ends_with(".aimoffset"))
	{
		FAimOffsetAsset AimAsset;
		FString Error;
		if (!FAimOffsetAsset::Load(AssetPath, AimAsset, Error))
		{
			KRS_LOG(Warning, "Failed to open AimOffset: {} ({})", AssetPath, Error);
			return;
		}
		TUniquePtr<FAssetEditor> Editor = MakeUnique<FAimOffsetEditor>(EditorEngine, *this, AssetPath, std::move(AimAsset));
		if (!Editor->Initialize())
		{
			Editor->Shutdown();
			KRS_LOG(Warning, "AimOffset editor initialization failed: {}", AssetPath);
			return;
		}
		Editors.Add(std::move(Editor));
		return;
	}

	// 위젯 에셋은 에디터가 파일을 직접 읽는다
	if (FUIEditor::IsWidgetPath(AssetPath))
	{
		TUniquePtr<FAssetEditor> Editor = MakeUnique<FUIEditor>(EditorEngine, *this, AssetPath);
		if (!Editor->Initialize())
		{
			Editor->Shutdown();
			KRS_LOG(Warning, "Widget editor initialization failed: {}", AssetPath);
			return;
		}
		Editors.Add(std::move(Editor));
		KRS_LOG(Info, "Opened asset editor: {}", AssetPath.c_str());
		return;
	}

	// 스타킹 영역 파일은 원본 스켈레탈 메시와 함께 클로딩 에디터로 열기
	if (AssetPath.ends_with(".stockingregion"))
	{
		const FString RegionFile = FAssetUtils::ResolveAssetFilePath(AssetPath);
		const FString ResolvedRegionFile = RegionFile.empty() ? AssetPath : RegionFile;
		UStockingRegion* TempRegion = NewObject<UStockingRegion>();
		FString RegionError;
		if (!TempRegion || !TempRegion->LoadFromFile(ResolvedRegionFile, RegionError))
		{
			KRS_LOG(Warning, "Failed to read stocking region: {} ({})", AssetPath, RegionError);
			return;
		}
		const FString MeshPath = TempRegion->SourceMeshPath;
		const FString MeshFile = FAssetUtils::ResolveAssetFilePath(MeshPath);
		URenderAsset* MeshAsset = UAssetManager::GetAssetByPath<USkeletalMesh>(MeshPath);
		if (!MeshAsset && !MeshFile.empty() && FFbxMeshBake::IsBakedPath(MeshFile))
		{
			FString LoadError;
			MeshAsset = UAssetManager::LoadFbxMesh(MeshFile, LoadError);
		}
		USkeletalMesh* SkelMesh = Cast<USkeletalMesh>(MeshAsset);
		if (!SkelMesh)
		{
			KRS_LOG(Warning, "Stocking region source skeletal mesh not found: {}", MeshPath);
			return;
		}

		TUniquePtr<FAssetEditor> Editor = MakeUnique<FClothingEditor>(
			EditorEngine, *this, AssetPath, MeshPath, *SkelMesh, ResolvedRegionFile);
		if (!Editor->Initialize())
		{
			Editor->Shutdown();
			KRS_LOG(Warning, "Clothing editor initialization failed: {}", AssetPath);
			return;
		}
		Editors.Add(std::move(Editor));
		KRS_LOG(Info, "Opened clothing editor for region: {}", AssetPath.c_str());
		return;
	}

	// 애셋을 불러온다
	URenderAsset* Asset = UAssetManager::GetAssetByPath<URenderAsset>(AssetPath);
	
	// AssetPath가 제각각인 경우가 있으므로, 실패해도 여러가지 Key로 재시도한다.
	const FString FilePath = FAssetUtils::ResolveAssetFilePath(AssetPath);
	if (!Asset && !FilePath.empty())
	{
		// 프로젝트 상대 경로로 시도
		const FString ProjectPath = std::filesystem::path(FilePath)
			.lexically_relative(std::filesystem::current_path()).generic_string();
		Asset = UAssetManager::GetAssetByPath<URenderAsset>(ProjectPath);
		
		if (!Asset)
		{
			// 절대 경로로 시도
			Asset = UAssetManager::GetAssetByPath<URenderAsset>(FilePath);
		}
	}
	
	// obj 파일은 AssetManager에 등록되지 않으므로 직접 로드
	if (!Asset && std::filesystem::path(AssetPath).extension() == ".obj")
	{
		Asset = UAssetManager::LoadObjStaticMesh(FilePath);
	}

	// 베이크된 FBX는 파일에 기록된 실제 메시 타입으로 로드합니다.
	if (!Asset && FFbxMeshBake::IsBakedPath(FilePath))
	{
		FString Error;
		Asset = UAssetManager::LoadFbxMesh(FilePath, Error);
		if (!Asset)
		{
			KRS_LOG(Warning, "Failed to load mesh preview: {} ({})", AssetPath, Error);
			return;
		}
	}

	if (!Asset)
	{
		KRS_LOG(Warning, "Asset is not loaded or could not be loaded: {}", AssetPath.c_str());
		return;
	}


	// Editor 불러오기
	TUniquePtr<FAssetEditor> Editor = nullptr;
	if (Asset->IsA<UStaticMesh>())
	{
		UStaticMesh* MeshAsset = Cast<UStaticMesh>(Asset);
		Editor = MakeUnique<FStaticMeshEditor>(EditorEngine, *this, AssetPath, *MeshAsset);
	}

	if (Asset->IsA<USkeletalMesh>())
	{
		USkeletalMesh* MeshAsset = Cast<USkeletalMesh>(Asset);
		Editor = MakeUnique<FSkeletalMeshEditor>(EditorEngine, *this, AssetPath, *MeshAsset);
	}

	// 지원하지 않는 타입
	if (!Editor)
	{
		KRS_LOG(Warning, "Unsupported asset editor type: {}", AssetPath.c_str());
		return;
	}

	// 초기화 실패시 로깅 후 return
	if (!Editor->Initialize())
	{
		Editor->Shutdown();
		KRS_LOG(Warning, "Asset editor initialization failed: {}", AssetPath.c_str());
		return;
	}

	Editors.Add(std::move(Editor));
	KRS_LOG(Info, "Opened asset editor: {}", AssetPath.c_str());
}

void FEditorManager::Tick(float DeltaTime)
{
	if (bShuttingDown)
	{
		return;
	}

	LevelEditorTab->Tick(DeltaTime);

	for (auto& Editor : Editors)
	{
		if (!Editor->IsCloseRequested())
		{
			Editor->Tick(DeltaTime);
		}
	}
}

void FEditorManager::RenderPreview()
{
	for (auto& Editor : Editors)
	{
		if (!Editor->IsCloseRequested())
		{
			Editor->OnRenderPreview();
		}
	}
}

void FEditorManager::LateTick()
{
	// 파일 선택과 에디터 생성은 UI 및 분리 창 렌더링이 끝난 뒤 처리한다.
	if (PendingEditorPicker >= 0 && !bShuttingDown)
	{
		const int32 EditorType = PendingEditorPicker;
		PendingEditorPicker = -1;
		ShowEditorAssetPicker(EditorType);
	}

	// ImGui의 분리 창까지 렌더링한 뒤 호출한다. 이번 프레임 텍스처 참조도 끝난 시점이다.
	for (int32 Index = Editors.Num() - 1; Index >= 0; --Index)
	{
		if (Editors[Index]->IsCloseRequested())
		{
			KRS_LOG(Info, "Closed asset editor: {}", Editors[Index]->GetAssetPath().c_str());
			Editors[Index]->Shutdown();
			Editors.RemoveAt(Index);
		}
	}

	TArray<FString> Requests = std::move(PendingOpens);
	PendingOpens = {};

	for (const FString& Path : Requests)
	{
		CreateEditor(Path);
	}

	TArray<FString> PreviewRequests = std::move(PendingAnimBlueprintPreviews);
	PendingAnimBlueprintPreviews = {};

	for (const FString& Path : PreviewRequests)
	{
		CreateAnimBlueprintPreview(Path);
	}

	TArray<FString> PhysicsRequests = std::move(PendingPhysicsAssetOpens);
	PendingPhysicsAssetOpens = {};
	for (const FString& Path : PhysicsRequests)
	{
		CreatePhysicsAssetEditor(Path);
	}

	TArray<FString> ClothingRequests = std::move(PendingClothingEditors);
	PendingClothingEditors = {};
	for (const FString& Path : ClothingRequests)
	{
		CreateClothingEditor(Path);
	}
}

void FEditorManager::Shutdown()
{
	if (bShuttingDown)
	{
		return;
	}

	bShuttingDown = true;
	
	PendingOpens.Empty();
	PendingAnimBlueprintPreviews.Empty();
	PendingPhysicsAssetOpens.Empty();
	PendingClothingEditors.Empty();

	for (auto& Editor : Editors)
	{
		Editor->Shutdown();
	}
	Editors.Empty();

	TabContainer.RemoveTab(LevelEditorTab.get());
	LevelEditorTab.reset();
}

//void FEditorManager::DrawEditorUI()
//{
//	TabContainer.OnRender();
//}

void FEditorManager::DrawEditorUI()
{
    TabContainer.OnRender();
}

void FEditorManager::OpenAnimBlueprintPreview(const FString& PreviewMeshPath)
{
	if (bShuttingDown)
	{
		return;
	}

	const FString Path = FAssetUtils::GetAssetKey(PreviewMeshPath);

	if (Path.empty())
	{
		return;
	}

	PendingAnimBlueprintPreviews.Add(Path);
}

void FEditorManager::CreateAnimBlueprintPreview(const FString& PreviewMeshPath)
{
	const FString DocumentKey = PreviewMeshPath + ".animblueprint-preview";

	if (FAssetEditor* Existing = FindEditor(DocumentKey))
	{
		Existing->Activate();
		return;
	}

	TUniquePtr<FAssetEditor> Editor = MakeUnique<FAnimBlueprintEditor>(EditorEngine, *this, PreviewMeshPath);

	if (!Editor->Initialize())
	{
		Editor->Shutdown();
		KRS_LOG(Warning, "AnimBlueprint preview initialization failed: {}", PreviewMeshPath);
		return;
	}

	Editors.Add(std::move(Editor));
}

void FEditorManager::OpenPhysicsAssetEditor(const FString& AssetPath)
{
	if (bShuttingDown) return;
	const FString Path = FAssetUtils::GetAssetKey(AssetPath);
	if (Path.empty())
	{
		KRS_LOG(Warning, "Cannot open Physics Asset Editor for an empty or invalid mesh path.");
		return;
	}
	// ImGui 렌더링이 끝난 LateTick에서 월드와 탭을 생성합니다.
	PendingPhysicsAssetOpens.Add(Path);
}

void FEditorManager::CreatePhysicsAssetEditor(const FString& AssetPath)
{
	FString DocumentPath = AssetPath;
	FString PreviewMeshPath;
	FString Error;
	if (PhysicsAssetFile::IsPhysicsAssetPath(AssetPath))
	{
		if (FAssetEditor* Existing = FindEditor(DocumentPath))
		{
			Existing->Activate();
			return;
		}
		PreviewMeshPath = PhysicsAssetFile::ResolvePreviewMeshPath(AssetPath, Error);
		if (PreviewMeshPath.empty())
		{
			KRS_LOG(Warning, "[PhysicsAssetEditor] {}", Error);
			MessageBoxW(GetActiveWindow(), L"Cannot read the Physics Asset's skeletal mesh reference. See Output Log.", L"Open Physics Asset", MB_OK | MB_ICONERROR);
			return;
		}
	}
	else PreviewMeshPath = AssetPath;

	USkeletalMesh* Mesh = UAssetManager::GetAssetByPath<USkeletalMesh>(PreviewMeshPath);
	const FString FilePath = FAssetUtils::ResolveAssetFilePath(PreviewMeshPath);
	if (!Mesh && !FilePath.empty())
	{
		Mesh = UAssetManager::GetAssetByPath<USkeletalMesh>(FilePath);
	}
	if (!Mesh && FFbxMeshBake::IsBakedPath(FilePath))
	{
		Mesh = Cast<USkeletalMesh>(UAssetManager::LoadFbxMesh(FilePath, Error));
	}
	if (!Mesh)
	{
		KRS_LOG(Warning, "Cannot load skeletal mesh for Physics Asset Editor: {} ({})", PreviewMeshPath, Error);
		MessageBoxW(GetActiveWindow(), L"Cannot load the skeletal mesh. See Output Log.", L"Open Physics Asset Editor", MB_OK | MB_ICONERROR);
		return;
	}

	if (!PhysicsAssetFile::IsPhysicsAssetPath(AssetPath))
	{
		// 메시로 진입할 때는 기존 sidecar를 열지 않고 독립된 새 문서를 만든다.
		const std::filesystem::path MeshFile = FPaths::FromUtf8(FilePath);
		const std::wstring BaseName = MeshFile.stem().stem().wstring() + L"_Physics";
		for (uint32 Index = 0; ; ++Index)
		{
			const std::wstring Suffix = Index == 0 ? L"" : L"_" + std::to_wstring(Index);
			const std::filesystem::path Target = MeshFile.parent_path() / (BaseName + Suffix + L".physics.json");
			DocumentPath = FAssetUtils::GetAssetKey(FPaths::ToUtf8(Target));
			std::error_code FileError;
			const bool bExists = std::filesystem::exists(Target, FileError);
			if (FileError || DocumentPath.empty())
			{
				KRS_LOG(Warning, "Cannot choose a new Physics Asset path: {}", FPaths::ToUtf8(Target));
				return;
			}
			if (!bExists && !FindEditor(DocumentPath)) break;
		}
	}

	TUniquePtr<FAssetEditor> Editor = MakeUnique<FPhysicsAssetEditor>(EditorEngine, *this, DocumentPath, *Mesh);
	if (!Editor->Initialize())
	{
		Editor->Shutdown();
		KRS_LOG(Warning, "Physics Asset Editor initialization failed: {}", PreviewMeshPath);
		MessageBoxW(GetActiveWindow(), L"Cannot initialize the mesh preview. See Output Log.", L"Open Physics Asset Editor", MB_OK | MB_ICONERROR);
		return;
	}
	Editors.Add(std::move(Editor));
	KRS_LOG(Info, "Opened Physics Asset Editor: {} (mesh: {})", DocumentPath, PreviewMeshPath);
}

void FEditorManager::OpenClothingEditor(const FString& MeshAssetPath)
{
	if (bShuttingDown)
	{
		return;
	}

	const FString Path = FAssetUtils::GetAssetKey(MeshAssetPath);
	if (Path.empty())
	{
		return;
	}

	PendingClothingEditors.Add(Path);
}

void FEditorManager::CreateClothingEditor(const FString& MeshAssetPath)
{
	const FString DocumentKey = MeshAssetPath + ".clothing";
	if (FAssetEditor* Existing = FindEditor(DocumentKey))
	{
		Existing->Activate();
		return;
	}

	URenderAsset* Asset = UAssetManager::GetAssetByPath<URenderAsset>(MeshAssetPath);
	const FString FilePath = FAssetUtils::ResolveAssetFilePath(MeshAssetPath);
	if (!Asset && !FilePath.empty())
	{
		const FString ProjectPath = std::filesystem::path(FilePath)
			.lexically_relative(std::filesystem::current_path()).generic_string();
		Asset = UAssetManager::GetAssetByPath<URenderAsset>(ProjectPath);
		if (!Asset)
		{
			Asset = UAssetManager::GetAssetByPath<URenderAsset>(FilePath);
		}
	}
	if (!Asset && !FilePath.empty() && FFbxMeshBake::IsBakedPath(FilePath))
	{
		FString Error;
		Asset = UAssetManager::LoadFbxMesh(FilePath, Error);
	}

	USkeletalMesh* SkelMesh = Cast<USkeletalMesh>(Asset);
	if (!SkelMesh)
	{
		KRS_LOG(Warning, "Clothing editor requires a skeletal mesh: {}", MeshAssetPath);
		return;
	}

	TUniquePtr<FAssetEditor> Editor = MakeUnique<FClothingEditor>(
		EditorEngine, *this, DocumentKey, MeshAssetPath, *SkelMesh);
	if (!Editor->Initialize())
	{
		Editor->Shutdown();
		KRS_LOG(Warning, "Clothing editor initialization failed: {}", MeshAssetPath);
		return;
	}

	Editors.Add(std::move(Editor));
	KRS_LOG(Info, "Opened clothing editor: {}", MeshAssetPath.c_str());
}
