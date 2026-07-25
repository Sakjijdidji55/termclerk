# Convert src/img/logo.png -> src/img/logo.ico
# Outer black canvas becomes transparent (edge flood-fill); inner dark panel kept.
$ErrorActionPreference = "Stop"
$Root = Resolve-Path (Join-Path $PSScriptRoot "..")
$Png = Join-Path $Root "src\img\logo.png"
$Ico = Join-Path $Root "src\img\logo.ico"
if (-not (Test-Path -LiteralPath $Png)) { throw "missing $Png" }

Add-Type -AssemblyName System.Drawing

$src = New-Object System.Drawing.Bitmap $Png
$w = $src.Width
$h = $src.Height
$full = New-Object System.Drawing.Bitmap $w, $h, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$g0 = [System.Drawing.Graphics]::FromImage($full)
$g0.DrawImage($src, 0, 0, $w, $h)
$g0.Dispose()
$src.Dispose()

function Test-OuterBg([System.Drawing.Color]$c) {
  return ($c.A -lt 16) -or ($c.R -le 18 -and $c.G -le 18 -and $c.B -le 18)
}

$mark = New-Object 'bool[,]' $w, $h
$q = New-Object System.Collections.Generic.Queue[object]
for ($x = 0; $x -lt $w; $x++) {
  foreach ($y in @(0, ($h - 1))) {
    if ((Test-OuterBg $full.GetPixel($x, $y)) -and -not $mark[$x, $y]) {
      $mark[$x, $y] = $true
      $q.Enqueue(@($x, $y))
    }
  }
}
for ($y = 0; $y -lt $h; $y++) {
  foreach ($x in @(0, ($w - 1))) {
    if ((Test-OuterBg $full.GetPixel($x, $y)) -and -not $mark[$x, $y]) {
      $mark[$x, $y] = $true
      $q.Enqueue(@($x, $y))
    }
  }
}
while ($q.Count -gt 0) {
  $p = $q.Dequeue()
  $x = [int]$p[0]; $y = [int]$p[1]
  foreach ($d in @(@(1, 0), @(-1, 0), @(0, 1), @(0, -1))) {
    $nx = $x + $d[0]; $ny = $y + $d[1]
    if ($nx -lt 0 -or $ny -lt 0 -or $nx -ge $w -or $ny -ge $h) { continue }
    if ($mark[$nx, $ny]) { continue }
    if (-not (Test-OuterBg $full.GetPixel($nx, $ny))) { continue }
    $mark[$nx, $ny] = $true
    $q.Enqueue(@($nx, $ny))
  }
}

$minX = $w; $minY = $h; $maxX = -1; $maxY = -1
for ($y = 0; $y -lt $h; $y++) {
  for ($x = 0; $x -lt $w; $x++) {
    if ($mark[$x, $y]) {
      $full.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(0, 0, 0, 0))
    } else {
      if ($x -lt $minX) { $minX = $x }
      if ($y -lt $minY) { $minY = $y }
      if ($x -gt $maxX) { $maxX = $x }
      if ($y -gt $maxY) { $maxY = $y }
    }
  }
}
if ($maxX -lt 0) { throw "logo.png has no visible content" }

$pad = 4
$minX = [Math]::Max(0, $minX - $pad)
$minY = [Math]::Max(0, $minY - $pad)
$maxX = [Math]::Min($w - 1, $maxX + $pad)
$maxY = [Math]::Min($h - 1, $maxY + $pad)
$cw = $maxX - $minX + 1
$ch = $maxY - $minY + 1
$side = [Math]::Max($cw, $ch)
$base = New-Object System.Drawing.Bitmap $side, $side, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$g = [System.Drawing.Graphics]::FromImage($base)
$g.Clear([System.Drawing.Color]::Transparent)
$destRect = New-Object System.Drawing.Rectangle ([int](($side - $cw) / 2)), ([int](($side - $ch) / 2)), $cw, $ch
$srcRect = New-Object System.Drawing.Rectangle $minX, $minY, $cw, $ch
$g.DrawImage($full, $destRect, $srcRect, [System.Drawing.GraphicsUnit]::Pixel)
$g.Dispose()
$full.Dispose()

$sizes = @(16, 24, 32, 48, 64, 128, 256)
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter $ms
$bw.Write([uint16]0)
$bw.Write([uint16]1)
$bw.Write([uint16]$sizes.Count)
$blobs = New-Object System.Collections.Generic.List[byte[]]
foreach ($s in $sizes) {
  $bmp = New-Object System.Drawing.Bitmap $s, $s, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
  $gg = [System.Drawing.Graphics]::FromImage($bmp)
  $gg.Clear([System.Drawing.Color]::Transparent)
  $gg.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
  $gg.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
  $gg.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
  $gg.DrawImage($base, 0, 0, $s, $s)
  $gg.Dispose()
  $pngMs = New-Object System.IO.MemoryStream
  $bmp.Save($pngMs, [System.Drawing.Imaging.ImageFormat]::Png)
  [void]$blobs.Add($pngMs.ToArray())
  $pngMs.Dispose()
  $bmp.Dispose()
}
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
  $s = $sizes[$i]
  $data = $blobs[$i]
  $bw.Write([byte]$(if ($s -ge 256) { 0 } else { $s }))
  $bw.Write([byte]$(if ($s -ge 256) { 0 } else { $s }))
  $bw.Write([byte]0)
  $bw.Write([byte]0)
  $bw.Write([uint16]1)
  $bw.Write([uint16]32)
  $bw.Write([uint32]$data.Length)
  $bw.Write([uint32]$offset)
  $offset += $data.Length
}
foreach ($b in $blobs) { $bw.Write($b) }
$bw.Flush()
[IO.File]::WriteAllBytes($Ico, $ms.ToArray())
$bw.Dispose()
$ms.Dispose()
$base.Dispose()
Write-Host "Wrote $Ico ($((Get-Item -LiteralPath $Ico).Length) bytes)"
