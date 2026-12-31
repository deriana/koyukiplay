# Builds build\package\KoyukiPlay-<version>-setup.exe and -windows-x64.zip from an existing Release build.
# Needs Inno Setup 6 (https://jrsoftware.org/isinfo.php).
param(
    [string]$BuildDir,
    [string]$FfmpegDir = "$env:LOCALAPPDATA\Programs\ffmpeg"
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
if (-not $BuildDir) { $BuildDir = "$root\build\windows-msvc-release" }
$cache = "$root\build\_cache"
$output = "$root\build\package"
$stage = "$output\stage"

$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6", "${env:ProgramFiles(x86)}\Inno Setup 6", "$env:ProgramFiles\Inno Setup 6") |
    ForEach-Object { "$_\ISCC.exe" } | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 was not found' }
$version = [regex]::Match((Get-Content "$root\CMakeLists.txt" -Raw), 'VERSION\s+(\d+\.\d+\.\d+)').Groups[1].Value
if (-not $version) { throw 'No project version in CMakeLists.txt' }

if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force "$stage\licenses" | Out-Null

# Only the libraries the player loads
$libraries = 'ass', 'avcodec-*', 'avformat-*', 'avutil-*', 'swresample-*', 'swscale-*'
Copy-Item "$BuildDir\koyukiplay.exe" $stage
foreach ($name in $libraries) {
    $found = @(Get-ChildItem "$BuildDir\$name.dll")
    if ($found.Count -ne 1) { throw "Expected one $name.dll in $BuildDir, found $($found.Count)" }
    Copy-Item $found[0].FullName $stage
}

# The Visual C++ runtime sits beside the program, so nothing else has to be installed.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$studio = & $vswhere -latest -products * -property installationPath
$runtime = Get-ChildItem "$studio\VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT" -Directory |
    Sort-Object FullName | Select-Object -Last 1
foreach ($name in 'msvcp140', 'vcruntime140', 'vcruntime140_1') {
    Copy-Item "$($runtime.FullName)\$name.dll" $stage
}

$licenses = @{
    'KoyukiPlay' = "$root\LICENSE"
    'FFmpeg'     = "$FfmpegDir\LICENSE.txt"
    'SDL3'       = "$cache\sdl3\LICENSE.txt"
    'Dear ImGui' = "$cache\imgui\LICENSE.txt"
    'volk'       = "$cache\volk\LICENSE.md"
    'miniaudio'  = "$cache\miniaudio\LICENSE"
}
foreach ($name in $licenses.Keys) {
    Copy-Item $licenses[$name] "$stage\licenses\$name.txt"
}
Copy-Item "$cache\libass\licenses" "$stage\licenses\libass" -Recurse
Copy-Item "$root\packaging\THIRD_PARTY.txt" "$stage\licenses"

& $iscc /Qp "/DAppVersion=$version" "/DStageDir=$stage" "/DOutputDir=$output" "$PSScriptRoot\koyukiplay.iss"
if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed with $LASTEXITCODE" }

# The same files without an installer
$portable = "$output\KoyukiPlay-$version-windows-x64.zip"
$folder = "$output\KoyukiPlay-$version"
if (Test-Path $folder) { Remove-Item $folder -Recurse -Force }
Rename-Item $stage $folder
Compress-Archive $folder $portable -Force
Remove-Item $folder -Recurse -Force
Get-Item "$output\KoyukiPlay-$version-setup.exe", $portable
