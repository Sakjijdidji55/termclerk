# TermClerk graphical installer (WinForms). No external tools required.
# Run: TermClerkSetup.bat   or   powershell -ExecutionPolicy Bypass -File TermClerkSetup.ps1
param(
  [string]$PayloadDir = ""
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$AppName = "TermClerk"
$AppVersion = "1.0.4"
$ExeName = "termclerk.exe"

if ([string]::IsNullOrWhiteSpace($PayloadDir)) {
  $PayloadDir = Split-Path -Parent $MyInvocation.MyCommand.Path
}
$PayloadDir = (Resolve-Path -LiteralPath $PayloadDir).Path
$SourceExe = Join-Path $PayloadDir $ExeName
if (-not (Test-Path -LiteralPath $SourceExe)) {
  # Prefer sibling payload\ when launched from scripts\ during packaging
  $alt = Join-Path (Split-Path $PayloadDir -Parent) "payload\$ExeName"
  if (Test-Path -LiteralPath $alt) { $SourceExe = $alt; $PayloadDir = Split-Path $alt -Parent }
}

function Get-DefaultInstallDir {
  Join-Path $env:LOCALAPPDATA $AppName
}

function Test-UserPathHas([string]$dir) {
  $cur = [Environment]::GetEnvironmentVariable("Path", "User")
  if ([string]::IsNullOrEmpty($cur)) { return $false }
  $parts = $cur -split ";" | ForEach-Object { $_.TrimEnd("\") } | Where-Object { $_ }
  $target = $dir.TrimEnd("\")
  return ($parts | Where-Object { $_.ToLowerInvariant() -eq $target.ToLowerInvariant() }).Count -gt 0
}

function Add-UserPath([string]$dir) {
  $dir = $dir.TrimEnd("\")
  if (Test-UserPathHas $dir) { return $false }
  $cur = [Environment]::GetEnvironmentVariable("Path", "User")
  if ([string]::IsNullOrEmpty($cur)) { $new = $dir }
  else { $new = $cur.TrimEnd(";") + ";" + $dir }
  [Environment]::SetEnvironmentVariable("Path", $new, "User")
  # Refresh current process PATH so Finish page tip is accurate
  $env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" +
              [Environment]::GetEnvironmentVariable("Path", "User")
  return $true
}

function Remove-UserPath([string]$dir) {
  $dir = $dir.TrimEnd("\").ToLowerInvariant()
  $cur = [Environment]::GetEnvironmentVariable("Path", "User")
  if ([string]::IsNullOrEmpty($cur)) { return }
  $parts = $cur -split ";" | Where-Object {
    $_.Trim() -ne "" -and $_.TrimEnd("\").ToLowerInvariant() -ne $dir
  }
  [Environment]::SetEnvironmentVariable("Path", ($parts -join ";"), "User")
}

function Install-TermClerk([string]$destDir, [bool]$addPath, [System.Windows.Forms.Label]$status) {
  if (-not (Test-Path -LiteralPath $SourceExe)) {
    throw "找不到 $ExeName。请从官方安装包运行本向导（payload 目录需包含 $ExeName）。`n当前查找: $SourceExe"
  }
  $status.Text = "正在创建目录…"
  [System.Windows.Forms.Application]::DoEvents()
  New-Item -ItemType Directory -Force -Path $destDir | Out-Null

  $destExe = Join-Path $destDir $ExeName
  $status.Text = "正在复制 $ExeName…"
  [System.Windows.Forms.Application]::DoEvents()
  Copy-Item -LiteralPath $SourceExe -Destination $destExe -Force

  foreach ($extra in @("TermClerk.cmd", "logo.ico", "logo.png")) {
    $src = Join-Path $PayloadDir $extra
    if (Test-Path -LiteralPath $src) {
      Copy-Item -LiteralPath $src -Destination (Join-Path $destDir $extra) -Force
    }
  }

  # Optional docs / README from payload
  foreach ($name in @("README.md", "LICENSE", "LICENSE.txt")) {
    $src = Join-Path $PayloadDir $name
    if (Test-Path -LiteralPath $src) {
      Copy-Item -LiteralPath $src -Destination (Join-Path $destDir $name) -Force
    }
  }
  $docsSrc = Join-Path $PayloadDir "docs"
  if (Test-Path -LiteralPath $docsSrc) {
    $docsDst = Join-Path $destDir "docs"
    if (Test-Path $docsDst) { Remove-Item -Recurse -Force $docsDst }
    Copy-Item -Recurse -Force $docsSrc $docsDst
  }

  # Uninstall helper
  $uninst = @"
@echo off
setlocal
set DEST=%~dp0
echo Removing TermClerk from: %DEST%
del /f /q "%DEST%$ExeName" 2>nul
del /f /q "%DEST%TermClerk.cmd" 2>nul
del /f /q "%DEST%logo.ico" 2>nul
del /f /q "%DEST%logo.png" 2>nul
if exist "%DEST%README.md" del /f /q "%DEST%README.md"
if exist "%DEST%docs" rd /s /q "%DEST%docs"
powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "`$d='%~dp0'.TrimEnd('\'); `$p=[Environment]::GetEnvironmentVariable('Path','User'); if (`$p) { `$n=(`$p -split ';' | ? { `$_ -and `$_.TrimEnd('\').ToLower() -ne `$d.ToLower() }) -join ';'; [Environment]::SetEnvironmentVariable('Path',`$n,'User') }; `$desk=[Environment]::GetFolderPath('Desktop'); `$lnk=Join-Path `$desk 'TermClerk.lnk'; if (Test-Path -LiteralPath `$lnk) { Remove-Item -LiteralPath `$lnk -Force }"
echo Done. You can delete this folder.
pause
"@
  Set-Content -LiteralPath (Join-Path $destDir "Uninstall.bat") -Value $uninst -Encoding ASCII

  if ($addPath) {
    $status.Text = "正在写入用户 PATH…"
    [System.Windows.Forms.Application]::DoEvents()
    [void](Add-UserPath $destDir)
  }

  # Desktop shortcut with logo (opens terminal via TermClerk.cmd)
  $status.Text = "正在创建桌面快捷方式…"
  [System.Windows.Forms.Application]::DoEvents()
  $launcher = Join-Path $destDir "TermClerk.cmd"
  if (-not (Test-Path -LiteralPath $launcher)) { $launcher = $destExe }
  $icon = Join-Path $destDir "logo.ico"
  if (-not (Test-Path -LiteralPath $icon)) { $icon = $destExe }
  $desktop = [Environment]::GetFolderPath("Desktop")
  $lnkPath = Join-Path $desktop "$AppName.lnk"
  $wsh = New-Object -ComObject WScript.Shell
  $sc = $wsh.CreateShortcut($lnkPath)
  $sc.TargetPath = $launcher
  $sc.WorkingDirectory = $env:USERPROFILE
  $sc.IconLocation = "$icon,0"
  $sc.Description = "TermClerk — open terminal and run"
  $sc.Save()

  $status.Text = "安装完成"
  return $destExe
}

# ---------- UI ----------
$form = New-Object System.Windows.Forms.Form
$form.Text = "$AppName 安装向导  v$AppVersion"
$form.Size = New-Object System.Drawing.Size(560, 420)
$form.StartPosition = "CenterScreen"
$form.FormBorderStyle = "FixedDialog"
$form.MaximizeBox = $false
$form.MinimizeBox = $false
$form.Font = New-Object System.Drawing.Font("Microsoft YaHei UI", 9)

$pages = @{}
$current = 0

function Show-Page([int]$i) {
  foreach ($k in $pages.Keys) { $pages[$k].Visible = ($k -eq $i) }
  $script:current = $i
  $btnBack.Enabled = ($i -gt 0 -and $i -lt 3)
  if ($i -eq 0) { $btnNext.Text = "下一步" }
  elseif ($i -eq 1) { $btnNext.Text = "安装" }
  elseif ($i -eq 2) { $btnNext.Text = "请稍候…"; $btnNext.Enabled = $false; $btnCancel.Enabled = $false }
  elseif ($i -eq 3) { $btnNext.Text = "完成"; $btnNext.Enabled = $true; $btnBack.Enabled = $false; $btnCancel.Visible = $false }
}

# Page 0: welcome
$p0 = New-Object System.Windows.Forms.Panel
$p0.Dock = "Fill"
$p0.Padding = New-Object System.Windows.Forms.Padding(24)
$t0 = New-Object System.Windows.Forms.Label
$t0.AutoSize = $false
$t0.Dock = "Fill"
$t0.Text = @"
欢迎安装 $AppName $AppVersion

TermClerk 是终端 Coding Agent，支持 DeepSeek / OpenAI 兼容 API。

本向导将：
  1. 把 termclerk.exe 复制到你选择的目录
  2. （可选）把该目录加入用户 PATH，之后可在任意终端输入 termclerk

点击「下一步」继续。
"@
$p0.Controls.Add($t0)
$pages[0] = $p0

# Page 1: options
$p1 = New-Object System.Windows.Forms.Panel
$p1.Dock = "Fill"
$p1.Padding = New-Object System.Windows.Forms.Padding(24)

$lDir = New-Object System.Windows.Forms.Label
$lDir.Text = "安装目录："
$lDir.Location = New-Object System.Drawing.Point(24, 24)
$lDir.AutoSize = $true

$txtDir = New-Object System.Windows.Forms.TextBox
$txtDir.Location = New-Object System.Drawing.Point(24, 52)
$txtDir.Size = New-Object System.Drawing.Size(380, 28)
$txtDir.Text = Get-DefaultInstallDir

$btnBrowse = New-Object System.Windows.Forms.Button
$btnBrowse.Text = "浏览…"
$btnBrowse.Location = New-Object System.Drawing.Point(414, 50)
$btnBrowse.Size = New-Object System.Drawing.Size(80, 28)
$btnBrowse.Add_Click({
  $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
  $dlg.Description = "选择 TermClerk 安装目录"
  $dlg.SelectedPath = $txtDir.Text
  if ($dlg.ShowDialog() -eq "OK") { $txtDir.Text = $dlg.SelectedPath }
})

$chkPath = New-Object System.Windows.Forms.CheckBox
$chkPath.Text = "加入用户环境变量 PATH（推荐：任意目录可直接运行 termclerk）"
$chkPath.Location = New-Object System.Drawing.Point(24, 100)
$chkPath.Size = New-Object System.Drawing.Size(480, 28)
$chkPath.Checked = $true

$hint = New-Object System.Windows.Forms.Label
$hint.Location = New-Object System.Drawing.Point(24, 150)
$hint.Size = New-Object System.Drawing.Size(480, 120)
$hint.ForeColor = [System.Drawing.Color]::DimGray
$hint.Text = @"
说明：
• 默认安装到 %LOCALAPPDATA%\TermClerk（无需管理员权限）
• 勾选 PATH 后，新开的终端即可使用 termclerk 命令
• 已打开的终端需重新打开后才会刷新 PATH
• 卸载可运行安装目录下的 Uninstall.bat
"@

$p1.Controls.AddRange(@($lDir, $txtDir, $btnBrowse, $chkPath, $hint))
$pages[1] = $p1

# Page 2: progress
$p2 = New-Object System.Windows.Forms.Panel
$p2.Dock = "Fill"
$p2.Padding = New-Object System.Windows.Forms.Padding(24)
$lblStatus = New-Object System.Windows.Forms.Label
$lblStatus.Location = New-Object System.Drawing.Point(24, 80)
$lblStatus.Size = New-Object System.Drawing.Size(480, 40)
$lblStatus.Text = "准备安装…"
$bar = New-Object System.Windows.Forms.ProgressBar
$bar.Location = New-Object System.Drawing.Point(24, 130)
$bar.Size = New-Object System.Drawing.Size(480, 24)
$bar.Style = "Marquee"
$bar.MarqueeAnimationSpeed = 30
$p2.Controls.AddRange(@($lblStatus, $bar))
$pages[2] = $p2

# Page 3: done
$p3 = New-Object System.Windows.Forms.Panel
$p3.Dock = "Fill"
$p3.Padding = New-Object System.Windows.Forms.Padding(24)
$lblDone = New-Object System.Windows.Forms.Label
$lblDone.Dock = "Fill"
$lblDone.Text = "安装完成。"
$p3.Controls.Add($lblDone)
$pages[3] = $p3

foreach ($p in $pages.Values) {
  $p.Visible = $false
  $form.Controls.Add($p)
}

# Buttons
$btnPanel = New-Object System.Windows.Forms.Panel
$btnPanel.Dock = "Bottom"
$btnPanel.Height = 56
$btnBack = New-Object System.Windows.Forms.Button
$btnBack.Text = "上一步"
$btnBack.Size = New-Object System.Drawing.Size(90, 30)
$btnBack.Location = New-Object System.Drawing.Point(240, 12)
$btnNext = New-Object System.Windows.Forms.Button
$btnNext.Text = "下一步"
$btnNext.Size = New-Object System.Drawing.Size(90, 30)
$btnNext.Location = New-Object System.Drawing.Point(340, 12)
$btnCancel = New-Object System.Windows.Forms.Button
$btnCancel.Text = "取消"
$btnCancel.Size = New-Object System.Drawing.Size(90, 30)
$btnCancel.Location = New-Object System.Drawing.Point(440, 12)
$btnCancel.Add_Click({ $form.Close() })
$btnPanel.Controls.AddRange(@($btnBack, $btnNext, $btnCancel))
$form.Controls.Add($btnPanel)

$script:installedExe = ""
$script:installDir = ""
$script:addedPath = $false

$btnBack.Add_Click({
  if ($script:current -eq 1) { Show-Page 0 }
})

$btnNext.Add_Click({
  if ($script:current -eq 0) {
    Show-Page 1
    return
  }
  if ($script:current -eq 1) {
    $dir = $txtDir.Text.Trim()
    if ([string]::IsNullOrWhiteSpace($dir)) {
      [System.Windows.Forms.MessageBox]::Show("请选择安装目录。", $AppName) | Out-Null
      return
    }
    $script:installDir = $dir
    Show-Page 2
    $form.Refresh()
    try {
      $bar.Style = "Marquee"
      $exe = Install-TermClerk -destDir $dir -addPath:$chkPath.Checked -status $lblStatus
      $script:installedExe = $exe
      $script:addedPath = [bool]$chkPath.Checked
      $pathNote = if ($script:addedPath) {
        "已加入用户 PATH。请新开一个终端，然后运行：`n  termclerk`n  或：`n  termclerk --help"
      } else {
        "未加入 PATH。可直接运行：`n  `"$exe`"`n`n也可手动把以下目录加入 PATH：`n  $dir"
      }
      $lblDone.Text = @"
安装成功！

位置：$exe

$pathNote

首次使用请设置 API Key：
  set DEEPSEEK_API_KEY=sk-...
或在 TermClerk 内执行 /settings

卸载：运行安装目录中的 Uninstall.bat
"@
      Show-Page 3
    } catch {
      $bar.Style = "Continuous"
      [System.Windows.Forms.MessageBox]::Show("安装失败：`n$($_.Exception.Message)", $AppName, "OK", "Error") | Out-Null
      $btnNext.Enabled = $true
      $btnCancel.Enabled = $true
      $btnNext.Text = "安装"
      Show-Page 1
    }
    return
  }
  if ($script:current -eq 3) {
    $form.Close()
  }
})

Show-Page 0
[void]$form.ShowDialog()
