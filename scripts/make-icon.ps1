#requires -Version 5.1
<#
.SYNOPSIS
    Generates assets/torlink.ico (multi-resolution PNG-in-ICO) and assets/torlink.png for Torlink Desktop.
#>
param(
    [string]$OutIco = "",
    [string]$OutPng = ""
)

Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent $PSScriptRoot
if (-not $OutIco) { $OutIco = Join-Path $root "assets\torlink.ico" }
if (-not $OutPng) { $OutPng = Join-Path $root "assets\torlink.png" }
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $OutIco) | Out-Null

function New-RoundedPath([single]$x, [single]$y, [single]$w, [single]$h, [single]$r) {
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $r * 2.0
    $path.AddArc($x, $y, $d, $d, 180, 90)
    $path.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $path.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $path.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    return $path
}

function New-IconBitmap([int]$S) {
    $bmp = New-Object System.Drawing.Bitmap($S, $S, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
    $g.Clear([System.Drawing.Color]::Transparent)

    $pad = [single]($S * 0.035)
    $size = [single]($S - 2.0 * $pad)
    $radius = [single]($size * 0.235)
    $path = New-RoundedPath $pad $pad $size $size $radius

    # Drop shadow under the tile.
    $shadowPath = New-RoundedPath $pad ($pad + $S * 0.035) $size $size $radius
    $shadowBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(70, 6, 4, 14))
    $g.FillPath($shadowBrush, $shadowPath)

    # Main diagonal gradient.
    $p0 = New-Object System.Drawing.PointF($pad, $pad)
    $p1 = New-Object System.Drawing.PointF(($pad + $size), ($pad + $size))
    $c1 = [System.Drawing.Color]::FromArgb(255, 198, 174, 255)
    $c2 = [System.Drawing.Color]::FromArgb(255, 134, 98, 247)
    $c3 = [System.Drawing.Color]::FromArgb(255, 104, 72, 222)
    $grad = New-Object System.Drawing.Drawing2D.LinearGradientBrush($p0, $p1, $c1, $c3)
    $blend = New-Object System.Drawing.Drawing2D.ColorBlend(3)
    $blend.Colors = @($c1, $c2, $c3)
    $blend.Positions = @([single]0.0, [single]0.48, [single]1.0)
    $grad.InterpolationColors = $blend
    $g.FillPath($grad, $path)

    # Soft top gloss.
    $gloss = New-RoundedPath ($pad + $size * 0.06) ($pad + $size * 0.055) ($size * 0.88) ($size * 0.42) ($radius * 0.8)
    $glossBrush = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        (New-Object System.Drawing.PointF($pad, $pad)),
        (New-Object System.Drawing.PointF($pad, ($pad + $size * 0.55))),
        [System.Drawing.Color]::FromArgb(70, 255, 255, 255),
        [System.Drawing.Color]::FromArgb(0, 255, 255, 255))
    $g.FillPath($glossBrush, $gloss)

    # Inner rim highlight.
    $rimPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(75, 255, 255, 255), [single][Math]::Max(1.0, $S * 0.012))
    $g.DrawPath($rimPen, $path)

    # Lowercase "t" wordmark, shifted slightly left/up for the download badge.
    $fontSize = [single]($S * 0.66)
    $font = New-Object System.Drawing.Font("Segoe UI", $fontSize, [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)
    $sf = New-Object System.Drawing.StringFormat
    $sf.Alignment = [System.Drawing.StringAlignment]::Center
    $sf.LineAlignment = [System.Drawing.StringAlignment]::Center
    $textRect = New-Object System.Drawing.RectangleF(($S * -0.035), ($S * -0.02), $S, $S)
    $textBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 255, 255, 255))
    $shadowText = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(55, 28, 16, 70))
    $g.DrawString("t", $font, $shadowText, (New-Object System.Drawing.RectangleF(($textRect.X), ($textRect.Y + $S * 0.035), $textRect.Width, $textRect.Height)), $sf)
    $g.DrawString("t", $font, $textBrush, $textRect, $sf)

    # Download badge: dark circle with a mint arrow at bottom-right.
    $br = [single]($S * 0.225)
    $bx = [single]($S * 0.745)
    $by = [single]($S * 0.75)
    $ringBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 246, 242, 255))
    $g.FillEllipse($ringBrush, ($bx - $br - $S * 0.028), ($by - $br - $S * 0.028), 2 * ($br + $S * 0.028), 2 * ($br + $S * 0.028))
    $badgeBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 28, 19, 52))
    $g.FillEllipse($badgeBrush, ($bx - $br), ($by - $br), 2 * $br, 2 * $br)

    $mint = [System.Drawing.Color]::FromArgb(255, 134, 214, 162)
    $penW = [single][Math]::Max(1.6, $S * 0.048)
    $arrowPen = New-Object System.Drawing.Pen($mint, $penW)
    $arrowPen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
    $arrowPen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
    $arrowPen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round
    $cx = [single]$bx
    $top = [single]($by - $br * 0.52)
    $bottom = [single]($by + $br * 0.48)
    $g.DrawLine($arrowPen, $cx, $top, $cx, $bottom)
    $wing = [single]($br * 0.46)
    $g.DrawLine($arrowPen, $cx, $bottom, ($cx - $wing), ($bottom - $wing))
    $g.DrawLine($arrowPen, $cx, $bottom, ($cx + $wing), ($bottom - $wing))

    $g.Dispose()
    return $bmp
}

$sizes = @(16, 20, 24, 32, 40, 48, 64, 128, 256)
$frames = @()
foreach ($s in $sizes) {
    $bmp = New-IconBitmap $s
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $frames += ,@($s, $ms.ToArray())
    if ($s -eq 256) {
        $bmp.Save($OutPng, [System.Drawing.Imaging.ImageFormat]::Png)
    }
    $ms.Dispose()
    $bmp.Dispose()
}

# Write PNG-in-ICO.
$fs = [System.IO.File]::Open($OutIco, [System.IO.FileMode]::Create)
$bw = New-Object System.IO.BinaryWriter($fs)
$bw.Write([uint16]0)
$bw.Write([uint16]1)
$bw.Write([uint16]$frames.Count)
$offset = 6 + 16 * $frames.Count
foreach ($fr in $frames) {
    $s = [int]$fr[0]
    $data = [byte[]]$fr[1]
    $bw.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))
    $bw.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))
    $bw.Write([byte]0)
    $bw.Write([byte]0)
    $bw.Write([uint16]1)
    $bw.Write([uint16]32)
    $bw.Write([uint32]$data.Length)
    $bw.Write([uint32]$offset)
    $offset += $data.Length
}
foreach ($fr in $frames) {
    $bw.Write([byte[]]$fr[1])
}
$bw.Flush()
$bw.Dispose()
$fs.Dispose()
Write-Host "Wrote $OutIco ($((Get-Item $OutIco).Length) bytes) and $OutPng"
