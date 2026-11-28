param(
    [string]$Zig = "zig",
    [string]$Out = "",
    [string]$Tremor = "",
    [string]$Ogg = ""
)
$ErrorActionPreference = "Stop"
$root = Resolve-Path (Join-Path $PSScriptRoot "../..")
if (!$Out) { $Out = Join-Path $root "build/windows-lab" }
$outDir = (New-Item -ItemType Directory -Force $Out).FullName

function Get-LabDependency($Existing, $Name, $Url, $Commit) {
    if ($Existing) { return (Resolve-Path -LiteralPath $Existing).Path }
    $path = Join-Path $outDir $Name
    if (!(Test-Path -LiteralPath (Join-Path $path ".git"))) {
        git clone --quiet $Url $path
        if ($LASTEXITCODE -ne 0) { throw "Could not clone $Name" }
    }
    git -C $path checkout --quiet --detach $Commit
    if ($LASTEXITCODE -ne 0) { throw "Could not select pinned $Name" }
    return $path
}

$Tremor = Get-LabDependency $Tremor "tremor" "https://gitlab.xiph.org/xiph/tremor.git" "820fb3237ea81af44c9cc468c8b4e20128e3e5ad"
$Ogg = Get-LabDependency $Ogg "ogg" "https://github.com/xiph/ogg.git" "06a5e0262cdc28aa4ae6797627a783b5010440f0"
$source = Join-Path $root "source"
$tremorSources = @("mdct", "block", "window", "synthesis", "info", "floor1", "floor0", "vorbisfile", "res012", "mapping0", "registry", "codebook", "sharedbook") | ForEach-Object { Join-Path $Tremor "$_.c" }
$oggSources = @("framing.c", "bitwise.c") | ForEach-Object { Join-Path $Ogg "src/$_" }
$shared = @("audio_convert", "bcstm_validate", "image_crop", "image_decode", "splash_export", "stb_image_write", "theme_body", "zip_store") | ForEach-Object { Join-Path $source "$_.c" }
$env:ZIG_GLOBAL_CACHE_DIR = Join-Path $outDir "zig-cache"
$env:ZIG_LOCAL_CACHE_DIR = Join-Path $outDir "zig-local"
$runner = Join-Path $PSScriptRoot "lab.c"
$exe = Join-Path $outDir "shield-theme-lab.exe"
& $Zig cc -target x86_64-windows-gnu -O2 -std=gnu11 -DSHIELD_HOST_LAB "-I$source" "-I$Tremor" "-I$Ogg/include" $runner @shared @tremorSources @oggSources -lpsapi -o $exe
if ($LASTEXITCODE -ne 0) { throw "Windows lab compilation failed" }
Write-Output $exe
