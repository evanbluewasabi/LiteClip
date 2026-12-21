# Makes the installer wizard images from res\LiteClip.ico: the welcome/finish side panel (dark,
# like the app, with the icon and name) and the small top-right image, at every size Inno Setup
# picks from for 100%-250% display scaling. Usage: make-images.ps1 <outDir>
param([Parameter(Mandatory = $true)][string]$OutDir)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$root = Split-Path -Parent $PSScriptRoot
$icon = New-Object System.Drawing.Icon((Join-Path $root 'res\LiteClip.ico'), 256, 256)
$art = $icon.ToBitmap()

function Save-Bmp($bmp, $path) {
    # 24-bit BMP: the format every Inno Setup version reads.
    $flat = New-Object System.Drawing.Bitmap($bmp.Width, $bmp.Height, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
    $g = [System.Drawing.Graphics]::FromImage($flat)
    $g.DrawImage($bmp, 0, 0, $bmp.Width, $bmp.Height)
    $g.Dispose()
    $flat.Save($path, [System.Drawing.Imaging.ImageFormat]::Bmp)
    $flat.Dispose()
}

function New-Canvas($w, $h) {
    $b = New-Object System.Drawing.Bitmap($w, $h)
    $g = [System.Drawing.Graphics]::FromImage($b)
    $g.SmoothingMode = 'AntiAlias'
    $g.InterpolationMode = 'HighQualityBicubic'
    $g.TextRenderingHint = 'AntiAliasGridFit'
    return @($b, $g)
}

# Side panel (welcome and finish pages): sizes for 100%, 125%, 150%, 175%, 200%, 225%, 250%.
$large = @()
foreach ($s in @(@(164, 314), @(192, 386), @(246, 459), @(273, 556), @(328, 604), @(355, 700), @(410, 797))) {
    $w = $s[0]; $h = $s[1]
    $b, $g = New-Canvas $w $h
    $rect = New-Object System.Drawing.Rectangle(0, 0, $w, $h)
    $bg = New-Object System.Drawing.Drawing2D.LinearGradientBrush($rect, [System.Drawing.Color]::FromArgb(38, 40, 48),
        [System.Drawing.Color]::FromArgb(16, 17, 21), [System.Drawing.Drawing2D.LinearGradientMode]::Vertical)
    $g.FillRectangle($bg, $rect)
    # Accent line on the right edge, like the app's pop-up.
    $accent = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(61, 214, 140))
    $g.FillRectangle($accent, $w - [int]($w * 0.025), 0, [int]($w * 0.025), $h)
    $iconSize = [int]($w * 0.56)
    $x = [int](($w - $iconSize) / 2); $y = [int]($h * 0.30)
    $g.DrawImage($art, $x, $y, $iconSize, $iconSize)
    $font = New-Object System.Drawing.Font('Segoe UI Semibold', [single]($w * 0.115), [System.Drawing.FontStyle]::Regular, [System.Drawing.GraphicsUnit]::Pixel)
    $sf = New-Object System.Drawing.StringFormat
    $sf.Alignment = 'Center'
    $text = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(240, 240, 245))
    $g.DrawString('LiteClip', $font, $text, (New-Object System.Drawing.RectangleF(0, ($y + $iconSize + $h * 0.04), $w, ($w * 0.2))), $sf)
    $font2 = New-Object System.Drawing.Font('Segoe UI', [single]($w * 0.062), [System.Drawing.FontStyle]::Regular, [System.Drawing.GraphicsUnit]::Pixel)
    $dim = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(160, 164, 176))
    $g.DrawString('Save the moments you play', $font2, $dim, (New-Object System.Drawing.RectangleF(0, ($y + $iconSize + $h * 0.04 + $w * 0.16), $w, ($w * 0.12))), $sf)
    $g.Dispose()
    $path = Join-Path $OutDir "wizard-$w.bmp"
    Save-Bmp $b $path
    $b.Dispose()
    $large += $path
}

# Top-right image on the other pages: the icon on the page's white background.
$small = @()
foreach ($s in @(55, 64, 69, 83, 92, 110, 119, 138)) {
    $b, $g = New-Canvas $s $s
    $g.Clear([System.Drawing.Color]::White)
    $pad = [int]($s * 0.06)
    $g.DrawImage($art, $pad, $pad, $s - 2 * $pad, $s - 2 * $pad)
    $g.Dispose()
    $path = Join-Path $OutDir "small-$s.bmp"
    Save-Bmp $b $path
    $b.Dispose()
    $small += $path
}
Write-Output ("LARGE=" + ($large -join ','))
Write-Output ("SMALL=" + ($small -join ','))
