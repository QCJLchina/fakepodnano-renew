param([switch]$NoBuild)
$ErrorActionPreference = 'Stop'
if (-not $NoBuild) { & "$PSScriptRoot/build.ps1" }
Add-Type -AssemblyName System.Drawing
$renderer = "$PSScriptRoot/build/sim_preview.exe"
$base = (New-Item -ItemType Directory -Force "$PSScriptRoot/out/cover_checks/$([guid]::NewGuid().ToString('N'))").FullName
$demo = [IO.File]::ReadAllBytes("$PSScriptRoot/../firmware/main/audio/NightLine.mp3")
$previousPath = $env:SIM_AUDIO_PATH
$previousState = $env:SIM_PLAYER_STATE

function New-TestArtwork([string]$name, [Drawing.Color]$color, [int]$size = 420) {
    $bitmap = [Drawing.Bitmap]::new($size, $size - 19)
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    try {
        $graphics.Clear($color)
        $format = if ($name.EndsWith('.png')) { [Drawing.Imaging.ImageFormat]::Png } else { [Drawing.Imaging.ImageFormat]::Jpeg }
        $bitmap.Save("$base/$name", $format)
    } finally {
        $graphics.Dispose()
        $bitmap.Dispose()
    }
}

function Test-AlbumCover([string]$dir, [string]$song, [string]$expected) {
    $env:SIM_AUDIO_PATH = "$base/$dir/$song".Replace('\','/')
    foreach ($view in 'home','player') {
        $output = "$base/$view.bmp"
        $log = & $renderer $view $output 2>&1
        if ($LASTEXITCODE) { throw "$view rendering failed $log" }
        $bmp = [Drawing.Bitmap]::new($output)
        try {
            $c = if ($view -eq 'home') { $bmp.GetPixel(120,160) } else { $bmp.GetPixel(230,145) }
        } finally {
            $bmp.Dispose()
        }
        $actual = if ($c.R -gt 2*$c.G) { 'red' } elseif ($c.B -gt 2*$c.R -and $c.B -gt $c.G) { 'blue' } elseif ($c.G -gt 2*$c.R) { 'green' } else { 'default' }
        if ($actual -ne $expected) { throw "$view $song expected $expected, got $actual $log" }
    }
    Write-Output "PASS $dir/$song -> $expected (home + player)"
}

try {
    $env:SIM_PLAYER_STATE = 'playing'
    New-TestArtwork red.jpg ([Drawing.Color]::Firebrick)
    New-TestArtwork blue.png ([Drawing.Color]::RoyalBlue) 600
    New-TestArtwork green.png ([Drawing.Color]::FromArgb(185, 30, 180, 80))
    New-TestArtwork oversized.png ([Drawing.Color]::RoyalBlue) 1200
    $music = (New-Item -ItemType Directory "$base/music").FullName
    foreach ($song in 'Night Line.mp3','Song.two.mp3','Third.mp3','Other.mp3') {
        [IO.File]::WriteAllBytes("$music/$song", $demo)
    }
    Copy-Item "$base/blue.png" "$music/Night Line.png"
    Copy-Item "$base/red.jpg" "$music/Song.two.JPG"
    Copy-Item "$base/green.png" "$music/Third.PNG"
    Test-AlbumCover music 'Other.mp3' default
    Copy-Item "$base/red.jpg" "$music/album.jpg"
    Test-AlbumCover music 'Other.mp3' red
    Copy-Item "$base/green.png" "$music/albumart.png"
    Test-AlbumCover music 'Other.mp3' green
    Copy-Item "$base/red.jpg" "$music/albumart.jpg"
    Test-AlbumCover music 'Other.mp3' red
    Copy-Item "$base/blue.png" "$music/folder.png"
    Test-AlbumCover music 'Other.mp3' blue
    Copy-Item "$base/green.png" "$music/cover.png"
    Test-AlbumCover music 'Other.mp3' green
    Test-AlbumCover music 'Night Line.mp3' blue
    Test-AlbumCover music 'Song.two.mp3' red
    Test-AlbumCover music 'Third.mp3' green
    Copy-Item "$base/oversized.png" "$music/Other.png"
    Test-AlbumCover music 'Other.mp3' green
    [IO.File]::WriteAllBytes("$music/cover.png", [byte[]](137,80,78,71,13,10,26,10,0))
    Test-AlbumCover music 'Other.mp3' blue
    Copy-Item "$base/red.jpg" "$music/cover.jpg"

    $png = [IO.File]::ReadAllBytes("$base/green.png")
    $payload = [byte[]](@(0) + [Text.Encoding]::ASCII.GetBytes('image/png') + @(0,3,0) + $png)
    $size = $payload.Length + 10
    $id3 = [byte[]](73,68,51,3,0,0,0,0,($size -shr 7),($size -band 127),65,80,73,67,0,0,($payload.Length -shr 8),($payload.Length -band 255),0,0)
    [IO.File]::WriteAllBytes("$music/Night Line.mp3", [byte[]]($id3 + $payload))
    Test-AlbumCover music 'Night Line.mp3' green
    $size = $png.Length + 32
    $flac = [byte[]](@(102,76,97,67,134,0,($size -shr 8),($size -band 255),0,0,0,3) + [byte[]]::new(24) + @(0,0,($png.Length -shr 8),($png.Length -band 255)) + $png)
    [IO.File]::WriteAllBytes("$music/Track.flac", $flac)
    Test-AlbumCover music 'Track.flac' green
} finally {
    $env:SIM_AUDIO_PATH = $previousPath
    $env:SIM_PLAYER_STATE = $previousState
}
