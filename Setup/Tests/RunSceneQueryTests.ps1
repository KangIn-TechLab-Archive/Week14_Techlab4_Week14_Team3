$ErrorActionPreference = 'Stop'
$engineRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$projectDir = Join-Path $engineRoot 'Build/Projects'
$testBin = Join-Path $engineRoot 'Build/Bin/SceneQueryTests'
[xml]$project = Get-Content (Join-Path $projectDir 'KurisuGame.vcxproj')
$ns = New-Object Xml.XmlNamespaceManager($project.NameTable)
$ns.AddNamespace('m', $project.DocumentElement.NamespaceURI)
foreach ($node in @($project.SelectNodes('//m:ItemGroup/m:ClCompile | //m:ResourceCompile | //m:PrecompiledHeader | //m:PrecompiledHeaderFile | //m:ForcedIncludeFiles | //m:PostBuildEvent', $ns))) {
    $null = $node.ParentNode.RemoveChild($node)
}
foreach ($node in $project.SelectNodes('//m:TargetName', $ns)) { $node.InnerText = 'SceneQueryTests' }
foreach ($node in $project.SelectNodes('//m:IntDir', $ns)) { $node.InnerText = $node.InnerText.Replace('KurisuGame', 'SceneQueryTests') }
foreach ($node in $project.SelectNodes('//m:SubSystem', $ns)) { $node.InnerText = 'Console' }
$project.SelectSingleNode('//m:ProjectGuid', $ns).InnerText = '{B16B2811-54B3-4EA7-8FA6-C36FF086F211}'
$group = $project.CreateElement('ItemGroup', $project.DocumentElement.NamespaceURI)
$compile = $project.CreateElement('ClCompile', $project.DocumentElement.NamespaceURI)
$compile.SetAttribute('Include', '../../Setup/Tests/SceneQueryTests.cpp')
$null = $group.AppendChild($compile)
$entry = $project.CreateElement('ClCompile', $project.DocumentElement.NamespaceURI)
$entry.SetAttribute('Include', '../../Source/Game/GameEntryPoint.cpp')
$null = $group.AppendChild($entry)
$null = $project.DocumentElement.AppendChild($group)
$testProject = Join-Path $projectDir 'SceneQueryTests.vcxproj'
$project.Save($testProject)
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$msbuild = & $vswhere -latest -prerelease -requires Microsoft.Component.MSBuild -find 'MSBuild/**/Bin/amd64/MSBuild.exe' | Select-Object -First 1
if (!$msbuild) { throw 'MSBuild not found' }
# 실행 중인 에디터의 DLL을 덮어쓰지 않도록 모든 참조 프로젝트의 출력을 분리한다.
& $msbuild $testProject /m:4 /p:Configuration=Debug /p:Platform=x64 "/p:OutDir=$testBin/" /p:PostBuildEventUseInBuild=false /nologo /v:minimal /nr:false
if ($LASTEXITCODE -ne 0) { throw 'Scene query test build failed' }
foreach ($dll in Get-ChildItem (Join-Path $engineRoot 'Source/ThirdParty/PhysX/lib/x64/debug') -Filter '*.dll') {
    $destination = Join-Path $testBin $dll.Name
    if (!(Test-Path $destination) -or (Get-FileHash $dll.FullName).Hash -ne (Get-FileHash $destination).Hash) {
        Copy-Item -LiteralPath $dll.FullName -Destination $destination
    }
}
Push-Location $engineRoot
try {
    & (Join-Path $testBin 'SceneQueryTests.exe')
    if ($LASTEXITCODE -ne 0) { throw "Scene query tests failed: $LASTEXITCODE" }
} finally { Pop-Location }
