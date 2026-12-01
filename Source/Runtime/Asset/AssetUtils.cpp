#include "EnginePCH.h"
#include "Asset/AssetUtils.h"
#include "Core/Misc/Paths.h"
#include "Core/Misc/Guid.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <string_view>
#include <system_error>

namespace
{
    bool IsBuiltinKey(const fs::path& Path) { return !Path.has_parent_path() && !Path.has_extension(); }
    bool RelativeInside(const fs::path& File, const fs::path& Root, fs::path& Relative)
    {
        const fs::path NormalFile = File.lexically_normal().make_preferred();
        const fs::path NormalRoot = Root.lexically_normal().make_preferred();
        auto Part = NormalFile.begin();
        for (const auto& RootPart : NormalRoot)
        {
            if (Part == NormalFile.end() || _wcsicmp(Part->c_str(), RootPart.c_str()) != 0) return false;
            ++Part;
        }
        Relative.clear();
        for (; Part != NormalFile.end(); ++Part) Relative /= *Part;
        return true;
    }

    // 다른 PC에서 베이크된 절대 경로(/Content/, /EngineResources/)를 현재 작업 디렉터리 기준으로 복구한다.
    bool TryRemapStaleContentPath(fs::path& InOutFile)
    {
        FString Normal = FPaths::ToUtf8(InOutFile);
        std::replace(Normal.begin(), Normal.end(), '\\', '/');
        FString Lower = Normal;
        std::transform(Lower.begin(), Lower.end(), Lower.begin(),
            [](unsigned char Ch) { return static_cast<char>(std::tolower(Ch)); });

        auto TryRemapMarker = [&](std::string_view Marker, const fs::path& BaseDir) -> bool
        {
            const size_t Pos = Lower.rfind(Marker);
            if (Pos == FString::npos) return false;
            const fs::path Candidate = (BaseDir / FPaths::FromUtf8(Normal.substr(Pos + Marker.size()))).lexically_normal();
            std::error_code ExistEc;
            if (!fs::exists(Candidate, ExistEc)) return false;
            InOutFile = Candidate;
            return true;
        };

        return TryRemapMarker("/content/", FPaths::ProjectContentDir())
            || TryRemapMarker("/engineresources/", FPaths::EngineResourcesDir());
    }
}
FString FAssetUtils::NormalizeAssetPath(const FString& Path)
{
    if (Path.empty()) return {};
    FString Normal = Path;
    std::replace(Normal.begin(), Normal.end(), '\\', '/');
    const fs::path Result = FPaths::FromUtf8(Normal).lexically_normal();
    return Result == "." ? FString{} : FPaths::ToUtf8(Result);
}
FString FAssetUtils::ResolveAssetFilePath(const FString& Path)
{
    const FString Normal = NormalizeAssetPath(Path);
    if (Normal.empty() || IsBuiltinKey(FPaths::FromUtf8(Normal))) return {};
    fs::path File = FPaths::FromUtf8(FPaths::ResolveContentPath(Normal));
    if (File.is_relative() && *File.begin() != "..") File = FPaths::ProjectContentDir() / File;
    std::error_code Ec;
    File = fs::absolute(File, Ec).lexically_normal();
    if (!Ec && File.is_absolute() && !fs::exists(File, Ec) && TryRemapStaleContentPath(File)) Ec.clear();
    return Ec ? FString{} : FPaths::ToUtf8(File);
}
FString FAssetUtils::GetAssetKey(const FString& Path)
{
    const FString Normal = NormalizeAssetPath(Path);
    if (Normal.empty() || IsBuiltinKey(FPaths::FromUtf8(Normal))) return Normal;
    const FString Resolved = ResolveAssetFilePath(Normal);
    if (Resolved.empty()) return {};
    const fs::path File = FPaths::FromUtf8(Resolved);
    fs::path Relative;
    if (RelativeInside(File, FPaths::EngineResourcesDir(), Relative)) return FString(FPaths::EngineContentPrefix) + FPaths::ToUtf8(Relative);
    if (RelativeInside(File, FPaths::ProjectContentDir(), Relative)) return FPaths::ToUtf8(Relative);
    return Resolved;
}

bool FAssetUtils::WriteFileAtomically(const fs::path& Path, std::string_view Bytes,
    bool bReplaceExisting, FString& OutError)
{
    OutError.clear();
    fs::path Temporary = Path;
    Temporary += FPaths::FromUtf8("." + FGuid::NewGuid().ToString() + ".tmp");
    std::ofstream File(Temporary, std::ios::binary | std::ios::trunc);
    if (File)
        File.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
    File.close();

    DWORD Flags = MOVEFILE_WRITE_THROUGH;
    if (bReplaceExisting)
        Flags |= MOVEFILE_REPLACE_EXISTING;
    if (File && MoveFileExW(Temporary.c_str(), Path.c_str(), Flags))
        return true;

    const DWORD Error = File ? GetLastError() : ERROR_WRITE_FAULT;
    std::error_code Ignore;
    fs::remove(Temporary, Ignore);
    OutError = FPaths::ToUtf8(Path) + " - " + std::system_category().message(Error);
    return false;
}
