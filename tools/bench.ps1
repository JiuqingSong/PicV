# Startup speed: picv vs ACDSee Quick View.
# Timing: process start -> the window center on screen shows the magenta square of the test image.
# Usage: powershell -ExecutionPolicy Bypass -File tools\bench.ps1 [-Runs 6]
# (Keep this file ASCII-only: Windows PowerShell 5.1 reads BOM-less files as ANSI.)
param([int]$Runs = 6)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$work = Join-Path $env:TEMP 'picv-bench'
New-Item -ItemType Directory -Force $work | Out-Null

Add-Type -AssemblyName System.Drawing
# Test image: Windows wallpaper scaled to the given size, with a magenta square in the center
function New-TestImage([string]$name, [int]$w, [int]$h) {
    $path = Join-Path $work "$name.jpg"
    if (Test-Path $path) { return $path }
    $src = [System.Drawing.Image]::FromFile('C:\Windows\Web\Wallpaper\Windows\img0.jpg')
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.InterpolationMode = 'HighQualityBicubic'
    $g.DrawImage($src, 0, 0, $w, $h)
    $s = [int]($w / 6)
    $g.FillRectangle([System.Drawing.Brushes]::Magenta, [int](($w - $s) / 2), [int](($h - $s) / 2), $s, $s)
    $enc = [System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | Where-Object MimeType -eq 'image/jpeg'
    $p = New-Object System.Drawing.Imaging.EncoderParameters 1
    $p.Param[0] = New-Object System.Drawing.Imaging.EncoderParameter ([System.Drawing.Imaging.Encoder]::Quality), 92L
    $bmp.Save($path, $enc, $p)
    $g.Dispose(); $bmp.Dispose(); $src.Dispose()
    return $path
}

$images = @{ '4K (3840x2400)' = (New-TestImage 'bench_4k' 3840 2400); '24MP (6000x4000)' = (New-TestImage 'bench_24mp' 6000 4000) }
$apps = [ordered]@{ 'picv' = (Join-Path $root 'build\release\picv.exe') }
$acd = Get-ChildItem 'C:\Program Files\ACD Systems' -Recurse -Filter 'ACDSeeQV*.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
if ($acd) { $apps['ACDSee QV'] = $acd.FullName }

Add-Type -Path (Join-Path $PSScriptRoot 'Harness.cs')
[Harness]::SetProcessDPIAware() | Out-Null

$results = foreach ($img in $images.GetEnumerator()) {
    foreach ($app in $apps.GetEnumerator()) {
        $times = foreach ($i in 1..$Runs) {
            [Harness]::Measure($app.Value, "`"$($img.Value)`"", 255, 0, 255, 50)
            Start-Sleep -Milliseconds 400
        }
        $ok = @($times | Where-Object { $_ -gt 0 } | Sort-Object)
        [pscustomobject]@{
            Image    = $img.Key
            App      = $app.Key
            MedianMs = if ($ok.Count) { [math]::Round($ok[[int]($ok.Count / 2)], 1) } else { 'timeout' }
            All      = ($times | ForEach-Object { [math]::Round($_, 0) }) -join ', '
        }
    }
}
$results | Format-Table -AutoSize
