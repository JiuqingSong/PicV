# Generates src\picv.ico (16..256 px, PNG-compressed entries): blue rounded square, white mountains, yellow sun.
# Usage: powershell -ExecutionPolicy Bypass -File tools\make_icon.ps1
# (Keep this file ASCII-only: Windows PowerShell 5.1 reads BOM-less files as ANSI.)
Add-Type -AssemblyName System.Drawing
$root = Split-Path $PSScriptRoot -Parent
$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256

function New-IconPng([int]$s) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'; $g.PixelOffsetMode = 'HighQuality'; $g.Clear([System.Drawing.Color]::Transparent)
    $m = [Math]::Max(1.0, $s * 0.06); $w = $s - 2 * $m; $r = $w * 0.22
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $path.AddArc($m, $m, 2*$r, 2*$r, 180, 90); $path.AddArc($m + $w - 2*$r, $m, 2*$r, 2*$r, 270, 90)
    $path.AddArc($m + $w - 2*$r, $m + $w - 2*$r, 2*$r, 2*$r, 0, 90); $path.AddArc($m, $m + $w - 2*$r, 2*$r, 2*$r, 90, 90); $path.CloseFigure()
    $bg = New-Object System.Drawing.Drawing2D.LinearGradientBrush ([System.Drawing.PointF]::new(0, $m)), ([System.Drawing.PointF]::new(0, $m + $w)), ([System.Drawing.Color]::FromArgb(255, 64, 156, 255)), ([System.Drawing.Color]::FromArgb(255, 20, 92, 210))
    $g.FillPath($bg, $path)
    $g.SetClip($path)
    # sun
    $sun = $w * 0.20
    $g.FillEllipse((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 255, 214, 64))), $m + $w * 0.62, $m + $w * 0.16, $sun, $sun)
    # mountains
    $white = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 255, 255, 255))
    $soft = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(200, 225, 238, 255))
    $p = { param($x, $y) [System.Drawing.PointF]::new($m + $w * $x, $m + $w * $y) }
    $g.FillPolygon($soft, [System.Drawing.PointF[]]@((& $p 0.38 1.0), (& $p 0.70 0.48), (& $p 1.05 1.0)))
    $g.FillPolygon($white, [System.Drawing.PointF[]]@((& $p -0.05 1.0), (& $p 0.33 0.40), (& $p 0.72 1.0)))
    $g.ResetClip(); $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    if ($s -ge 256) {
        $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)   # large size: PNG-compressed entry
    } else {
        # small sizes: classic 32-bit DIB entry (BITMAPINFOHEADER, bottom-up BGRA, then 1-bit AND mask)
        $bw = New-Object System.IO.BinaryWriter $ms
        $bw.Write([UInt32]40); $bw.Write([Int32]$s); $bw.Write([Int32]($s * 2)); $bw.Write([UInt16]1); $bw.Write([UInt16]32)
        $bw.Write([UInt32]0); $bw.Write([UInt32]($s * $s * 4)); $bw.Write([Int32]0); $bw.Write([Int32]0); $bw.Write([UInt32]0); $bw.Write([UInt32]0)
        $data = $bmp.LockBits((New-Object System.Drawing.Rectangle 0, 0, $s, $s), 'ReadOnly', ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb))
        $row = New-Object byte[] ($s * 4)
        for ($y = $s - 1; $y -ge 0; $y--) { [System.Runtime.InteropServices.Marshal]::Copy([IntPtr]($data.Scan0.ToInt64() + $y * $data.Stride), $row, 0, $s * 4); $bw.Write($row) }
        $bmp.UnlockBits($data)
        $maskRow = [int]([Math]::Ceiling($s / 32.0) * 4); $bw.Write((New-Object byte[] ($maskRow * $s)))
        $bw.Flush()
    }
    $bmp.Dispose()
    return ,$ms.ToArray()
}

$images = foreach ($s in $sizes) { ,(New-IconPng $s) }
$out = New-Object System.IO.MemoryStream; $bw = New-Object System.IO.BinaryWriter $out
$bw.Write([UInt16]0); $bw.Write([UInt16]1); $bw.Write([UInt16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $s = $sizes[$i]; $d = $images[$i]
    $bw.Write([byte]($(if ($s -ge 256) { 0 } else { $s }))); $bw.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))
    $bw.Write([byte]0); $bw.Write([byte]0); $bw.Write([UInt16]1); $bw.Write([UInt16]32)
    $bw.Write([UInt32]$d.Length); $bw.Write([UInt32]$offset); $offset += $d.Length
}
foreach ($d in $images) { $bw.Write($d) }
$bw.Flush(); [IO.File]::WriteAllBytes((Join-Path $root 'src\picv.ico'), $out.ToArray())
"wrote src\picv.ico ($($out.Length) bytes)"
