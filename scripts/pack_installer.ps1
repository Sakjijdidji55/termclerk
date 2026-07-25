# Build Release binary and produce a single distributable Setup.exe (Inno Setup).
# Also keeps a portable zip as fallback.
$ErrorActionPreference = "Stop"
$Root = Resolve-Path (Join-Path $PSScriptRoot "..")
Set-Location $Root

$env:PATH = "C:\msys64\ucrt64\bin;" + $env:PATH
$Ver = "1.0.4"
$Payload = Join-Path $Root "dist\payload"
$ZipDir = Join-Path $Root "dist\TermClerk-$Ver-win64"
$Zip = Join-Path $Root "dist\TermClerk-$Ver-win64.zip"
$SetupExe = Join-Path $Root "dist\TermClerk-$Ver-Setup.exe"
$Iss = Join-Path $Root "scripts\TermClerk.iss"

function Find-ISCC {
  $candidates = @(
    "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
    "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
    "${env:ProgramFiles(x86)}\Inno Setup 7\ISCC.exe",
    "$env:ProgramFiles\Inno Setup 7\ISCC.exe"
  )
  foreach ($c in $candidates) {
    if (Test-Path -LiteralPath $c) { return $c }
  }
  # winget / custom install path (registry Uninstall)
  $uninstallRoots = @(
    "HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*",
    "HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*",
    "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*"
  )
  foreach ($root in $uninstallRoots) {
    foreach ($item in @(Get-ItemProperty $root -ErrorAction SilentlyContinue)) {
      if ($item.DisplayName -notmatch 'Inno Setup') { continue }
      if (-not $item.InstallLocation) { continue }
      $p = Join-Path $item.InstallLocation "ISCC.exe"
      if (Test-Path -LiteralPath $p) { return $p }
    }
  }
  $cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
  if ($cmd) { return $cmd.Source }
  return $null
}

Write-Host "[0/5] Refreshing logo.ico from logo.png..."
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "make_logo_ico.ps1")
if ($LASTEXITCODE -ne 0) { throw "make_logo_ico failed" }
# Force windres to re-embed icon
Remove-Item -Force (Join-Path $Root "build\CMakeFiles\termclerk.dir\src\app\termclerk.rc.obj") -ErrorAction SilentlyContinue

Write-Host "[1/5] Building Release..."
if (-not (Test-Path "build")) { New-Item -ItemType Directory -Path "build" | Out-Null }
& cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe `
  -DCMAKE_RC_COMPILER=C:/msys64/ucrt64/bin/windres.exe
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }
& cmake --build build -j $env:NUMBER_OF_PROCESSORS
if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

New-Item -ItemType Directory -Force -Path "bin" | Out-Null
Copy-Item -Force "build\termclerk.exe" "bin\termclerk.exe"
$localBin = Join-Path $env:USERPROFILE ".local\bin"
try {
  New-Item -ItemType Directory -Force -Path $localBin | Out-Null
  Copy-Item -Force "bin\termclerk.exe" (Join-Path $localBin "termclerk.exe")
} catch {
  Write-Host "Note: could not update $localBin\termclerk.exe (in use) — continuing pack."
}
Write-Host "[2/5] Staging payload..."
if (Test-Path $Payload) { Remove-Item -Recurse -Force $Payload }
New-Item -ItemType Directory -Force -Path $Payload | Out-Null
Copy-Item -Force "bin\termclerk.exe" (Join-Path $Payload "termclerk.exe")
Copy-Item -Force "README.md" (Join-Path $Payload "README.md")
Copy-Item -Recurse -Force "docs" (Join-Path $Payload "docs")
Copy-Item -Force "scripts\TermClerk.cmd" (Join-Path $Payload "TermClerk.cmd")
Copy-Item -Force "src\img\logo.ico" (Join-Path $Payload "logo.ico")
Copy-Item -Force "src\img\logo.png" (Join-Path $Payload "logo.png")

# Portable folder (optional)
if (Test-Path $ZipDir) { Remove-Item -Recurse -Force $ZipDir }
New-Item -ItemType Directory -Force -Path $ZipDir | Out-Null
Copy-Item -Force (Join-Path $Payload "*") $ZipDir -Recurse
Copy-Item -Force "scripts\TermClerkSetup.ps1" (Join-Path $ZipDir "TermClerkSetup.ps1")
Copy-Item -Force "scripts\TermClerkSetup.bat" (Join-Path $ZipDir "TermClerkSetup.bat")
$readmeTxt = @(
  "TermClerk $Ver",
  "",
  "Recommended: run TermClerk-$Ver-Setup.exe (one-click installer).",
  "Portable: extract zip, double-click TermClerkSetup.bat, or run termclerk.exe."
) -join "`r`n"
Set-Content -LiteralPath (Join-Path $ZipDir "INSTALL.txt") -Value $readmeTxt -Encoding UTF8

Write-Host "[3/5] Zipping portable package..."
New-Item -ItemType Directory -Force -Path (Split-Path $Zip) | Out-Null
if (Test-Path $Zip) { Remove-Item -Force $Zip }
Compress-Archive -Path (Join-Path $ZipDir "*") -DestinationPath $Zip -Force

Write-Host "[4/5] Compiling Setup.exe (Inno Setup)..."
$iscc = Find-ISCC
if (-not $iscc) {
  Write-Host "Inno Setup not found. Installing via winget..."
  & winget install --id JRSoftware.InnoSetup -e --accept-package-agreements --accept-source-agreements
  $iscc = Find-ISCC
}
if (-not $iscc) {
  throw "ISCC.exe not found. Install Inno Setup 6: winget install JRSoftware.InnoSetup"
}

if (Test-Path $SetupExe) { Remove-Item -Force $SetupExe }
$isccOut = & $iscc $Iss 2>&1
$isccOut | ForEach-Object { Write-Host $_ }
if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit $LASTEXITCODE" }
if (-not (Test-Path -LiteralPath $SetupExe)) {
  $found = Get-ChildItem (Join-Path $Root "dist") -Filter "TermClerk-*-Setup.exe" -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
  if ($found) {
    $SetupExe = $found.FullName
  } else {
    throw "Setup.exe was not produced under dist\"
  }
}

Write-Host "[5/5] Done."
Write-Host ""
Write-Host "Distribute this single file to users:"
Write-Host "  $SetupExe"
Write-Host ""
Write-Host "Also available:"
Write-Host "  $Zip  (portable / no-admin wizard)"
Write-Host "Local: $(Join-Path $Root 'bin\termclerk.exe')"
