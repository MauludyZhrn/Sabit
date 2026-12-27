# Sabit Portable Deployment Script (v1.2.9+)
# Creates a clean, reproducible portable distribution in dist/package/Sabit/
# Matches installer/Sabit.iss without developer Captures/ or machine-specific settings.json

$ErrorActionPreference = "Stop"

$ProjectRoot = Resolve-Path "$PSScriptRoot\.."
$DistDir = Join-Path $ProjectRoot "dist\package\Sabit"
$BuildDir = Join-Path $ProjectRoot "build"
$MinGWBin = "D:\mingw64\bin"
$QtBin = "D:\Qt\6.8.0\mingw_64\bin"
$QtPlugins = "D:\Qt\6.8.0\mingw_64\plugins"

Write-Host ">>> Assembling Sabit Portable Distribution in $DistDir <<<" -ForegroundColor Cyan

# 1. Clean & create directory tree
if (Test-Path $DistDir) {
    Remove-Item -Recurse -Force $DistDir
}
New-Item -ItemType Directory -Path "$DistDir\platforms" -Force | Out-Null
New-Item -ItemType Directory -Path "$DistDir\styles" -Force | Out-Null
New-Item -ItemType Directory -Path "$DistDir\imageformats" -Force | Out-Null
New-Item -ItemType Directory -Path "$DistDir\models\hilal\yolov8s" -Force | Out-Null
New-Item -ItemType Directory -Path "$DistDir\models\hilal\yolov8n" -Force | Out-Null
New-Item -ItemType Directory -Path "$DistDir\assets\icons" -Force | Out-Null
New-Item -ItemType Directory -Path "$DistDir\docs" -Force | Out-Null
New-Item -ItemType Directory -Path "$DistDir\src\ui\theme" -Force | Out-Null

# 2. Main Executable
Write-Host "  Copying Sabit.exe..."
Copy-Item "$BuildDir\Sabit.exe" "$DistDir\Sabit.exe"

# 3. MinGW C++ Runtime Libraries
Write-Host "  Copying MinGW runtime DLLs..."
Copy-Item "$MinGWBin\libwinpthread-1.dll" "$DistDir\"
Copy-Item "$MinGWBin\libgcc_s_seh-1.dll" "$DistDir\"
Copy-Item "$MinGWBin\libstdc++-6.dll" "$DistDir\"

# 4. Qt6 Core/Gui/Widgets/Svg Libraries
Write-Host "  Copying Qt6 core libraries..."
Copy-Item "$QtBin\Qt6Core.dll" "$DistDir\"
Copy-Item "$QtBin\Qt6Gui.dll" "$DistDir\"
Copy-Item "$QtBin\Qt6Widgets.dll" "$DistDir\"
if (Test-Path "$QtBin\Qt6Svg.dll") {
    Copy-Item "$QtBin\Qt6Svg.dll" "$DistDir\"
}

# 5. Qt Plugins
Write-Host "  Copying Qt plugins..."
Copy-Item "$QtPlugins\platforms\qwindows.dll" "$DistDir\platforms\"
Copy-Item "$QtPlugins\platforms\qoffscreen.dll" "$DistDir\platforms\"
if (Test-Path "$QtPlugins\styles\qmodernwindowsstyle.dll") {
    Copy-Item "$QtPlugins\styles\qmodernwindowsstyle.dll" "$DistDir\styles\"
}
Copy-Item "$QtPlugins\imageformats\qjpeg.dll" "$DistDir\imageformats\"
Copy-Item "$QtPlugins\imageformats\qico.dll" "$DistDir\imageformats\"
if (Test-Path "$QtPlugins\imageformats\qgif.dll") {
    Copy-Item "$QtPlugins\imageformats\qgif.dll" "$DistDir\imageformats\"
}
if (Test-Path "$QtPlugins\imageformats\qsvg.dll") {
    Copy-Item "$QtPlugins\imageformats\qsvg.dll" "$DistDir\imageformats\"
}

# 6. Hardware Camera SDKs & AI Runtime (strictly from repo/vendor, never System32)
Write-Host "  Copying Camera & AI Runtime DLLs..."
if (Test-Path "$ProjectRoot\vendor\zwo\ASICamera2.dll") {
    Copy-Item "$ProjectRoot\vendor\zwo\ASICamera2.dll" "$DistDir\"
}
if (Test-Path "$ProjectRoot\vendor\qhy\qhyccd.dll") {
    Copy-Item "$ProjectRoot\vendor\qhy\qhyccd.dll" "$DistDir\"
}
if (Test-Path "$ProjectRoot\vendor\qhy\ftd2xx.dll") {
    Copy-Item "$ProjectRoot\vendor\qhy\ftd2xx.dll" "$DistDir\"
}
$OrtCandidates = @(
    "$ProjectRoot\vendor\onnxruntime\onnxruntime.dll",
    "$BuildDir\onnxruntime.dll",
    "$ProjectRoot\dist\Sabit\onnxruntime.dll"
)
foreach ($ort in $OrtCandidates) {
    if (Test-Path $ort) {
        Copy-Item $ort "$DistDir\onnxruntime.dll"
        break
    }
}

# 7. AI Models, Profiles & Manifest (v2 Dual-Model YOLOv8s + YOLOv8n)
Write-Host "  Copying Hilal AI v2 models, profiles & manifest..."
if (Test-Path "$ProjectRoot\models\hilal\yolov8s\hilal_yolov8s_640.onnx") {
    Copy-Item "$ProjectRoot\models\hilal\yolov8s\hilal_yolov8s_640.onnx" "$DistDir\models\hilal\yolov8s\"
}
if (Test-Path "$ProjectRoot\models\hilal\yolov8n\best.onnx") {
    Copy-Item "$ProjectRoot\models\hilal\yolov8n\best.onnx" "$DistDir\models\hilal\yolov8n\"
}
if (Test-Path "$ProjectRoot\models\model_profiles.json") {
    Copy-Item "$ProjectRoot\models\model_profiles.json" "$DistDir\models\"
}
if (Test-Path "$ProjectRoot\models\manifest.json") {
    Copy-Item "$ProjectRoot\models\manifest.json" "$DistDir\models\"
}

# 8. Icons, Fonts, Themes & User Manual
Write-Host "  Copying UI assets, themes & documentation..."
if (Test-Path "$ProjectRoot\assets\icons") {
    Copy-Item "$ProjectRoot\assets\icons\*" "$DistDir\assets\icons\" -Recurse
}
if (Test-Path "$ProjectRoot\assets\fonts") {
    Copy-Item "$ProjectRoot\assets\fonts" "$DistDir\assets\fonts" -Recurse
}
if (Test-Path "$ProjectRoot\assets\logo.ico") { Copy-Item "$ProjectRoot\assets\logo.ico" "$DistDir\assets\" }
if (Test-Path "$ProjectRoot\assets\logo.png") { Copy-Item "$ProjectRoot\assets\logo.png" "$DistDir\assets\" }
if (Test-Path "$ProjectRoot\assets\splash.png") { Copy-Item "$ProjectRoot\assets\splash.png" "$DistDir\assets\" }
if (Test-Path "$ProjectRoot\docs\User_Manual.pdf") {
    Copy-Item "$ProjectRoot\docs\User_Manual.pdf" "$DistDir\docs\User_Manual.pdf"
}
Copy-Item "$ProjectRoot\src\ui\theme\tokens.json" "$DistDir\src\ui\theme\tokens.json"
Copy-Item "$ProjectRoot\src\ui\theme\tokens.json" "$DistDir\tokens.json"

# 9. Portable qt.conf
Write-Host "  Generating qt.conf..."
$QtConf = @"
[Paths]
Prefix = .
"@
Set-Content -Path "$DistDir\qt.conf" -Value $QtConf -Encoding UTF8

# 10. Run script launcher
$Launcher = @"
@echo off
setlocal
set PATH=%~dp0;%PATH%
start "" "%~dp0Sabit.exe" %*
"@
Set-Content -Path "$DistDir\Run_Sabit.bat" -Value $Launcher -Encoding ASCII

Write-Host ">>> Sabit Portable Distribution Assembled Successfully! <<<" -ForegroundColor Green
Get-ChildItem -Path $DistDir | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
