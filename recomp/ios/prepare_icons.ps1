# Build the iOS icon catalog from an image of your own.
param([Parameter(Mandatory=$true)][string]$Source)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$catalog = Join-Path $PSScriptRoot 'Assets.xcassets'
$target = Join-Path $catalog 'AppIcon.appiconset'
New-Item -ItemType Directory -Path $target -Force | Out-Null
$utf8 = New-Object System.Text.UTF8Encoding($false)
[IO.File]::WriteAllText((Join-Path $catalog 'Contents.json'), '{"info":{"author":"xcode","version":1}}', $utf8)
$sourceImage = [Drawing.Image]::FromFile((Resolve-Path -LiteralPath $Source))
try {
    # Top-aligned square crop preserves the complete title/logo on this portrait.
    $side = [Math]::Min($sourceImage.Width, $sourceImage.Height)
    $crop = New-Object Drawing.Rectangle(([int](($sourceImage.Width - $side) / 2)), 0, $side, $side)
    $images = @()
    $specs = @(
        @('iphone','20x20','2x',40), @('iphone','20x20','3x',60),
        @('iphone','29x29','2x',58), @('iphone','29x29','3x',87),
        @('iphone','40x40','2x',80), @('iphone','40x40','3x',120),
        @('iphone','60x60','2x',120), @('iphone','60x60','3x',180),
        @('ipad','20x20','1x',20), @('ipad','20x20','2x',40),
        @('ipad','29x29','1x',29), @('ipad','29x29','2x',58),
        @('ipad','40x40','1x',40), @('ipad','40x40','2x',80),
        @('ipad','76x76','1x',76), @('ipad','76x76','2x',152),
        @('ipad','83.5x83.5','2x',167), @('ios-marketing','1024x1024','1x',1024)
    )
    foreach ($spec in $specs) {
        $pixels = [int]$spec[3]
        $name = 'icon-{0}-{1}-{2}.png' -f $spec[0],$spec[1],$spec[2]
        $bitmap = New-Object Drawing.Bitmap($pixels,$pixels,([Drawing.Imaging.PixelFormat]::Format24bppRgb))
        $graphics = [Drawing.Graphics]::FromImage($bitmap)
        try {
            $graphics.InterpolationMode = [Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $graphics.Clear([Drawing.Color]::Black)
            $dest = New-Object Drawing.Rectangle(0,0,$pixels,$pixels)
            $graphics.DrawImage($sourceImage,$dest,$crop,[Drawing.GraphicsUnit]::Pixel)
            $bitmap.Save((Join-Path $target $name),[Drawing.Imaging.ImageFormat]::Png)
        } finally { $graphics.Dispose(); $bitmap.Dispose() }
        $images += @{idiom=$spec[0];size=$spec[1];scale=$spec[2];filename=$name}
    }
    $json = @{images=$images;info=@{author='xcode';version=1}} | ConvertTo-Json -Depth 5
    [IO.File]::WriteAllText((Join-Path $target 'Contents.json'),$json+"`n",$utf8)
} finally { $sourceImage.Dispose() }
Write-Output ('Prepared {0} opaque iOS icons.' -f $images.Count)
