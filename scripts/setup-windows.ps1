# Shrek SuperSlam's Windows setup (run by Setup.cmd): from your own disc image to the game, with questions only where
# there is a choice to make.
#
#   1. Checks the tools the build needs: Git for Windows (its bash runs the scripts), Python 3.8+, and a C++ compiler
#      (Visual Studio 2022 or its Build Tools with "C++ Clang tools for Windows", or MSYS2 GCC). Offers to install what
#      is missing with winget, or opens its download page.
#   2. Asks for your disc image (.iso, .cue, .bin or .chd) in a file window; the one used last time is offered first.
#   3. Finds FFmpeg's development files (the movies), or offers to download the LGPL shared build into ffmpeg\ here.
#   4. Builds the game with scripts/setup.sh (the first build takes a while; later ones only rebuild what changed).
#   5. Offers Start menu and desktop shortcuts to the game.
#
# Options (all optional; given, that question is not asked):
#   -Disc <file>          the disc image
#   -FFmpeg <folder>      FFmpeg's development folder (include\, lib\, bin\)
#   -Shortcuts yes|no     make the shortcuts or not
#   -ShortcutDir <folder> put the shortcuts in that folder instead of the Start menu and the desktop (tests)
#   -Jobs <n>             parallel compile jobs (default: one per 4 GB of RAM)
# Nothing is written outside this folder except what you agree to: installed tools and the shortcuts.
param(
    [string]$Disc = "",
    [string]$FFmpeg = "",
    [ValidateSet("", "yes", "no")][string]$Shortcuts = "",
    [string]$ShortcutDir = "",
    [int]$Jobs = 0
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue" # Invoke-WebRequest and Expand-Archive crawl with the progress bar
$root = Split-Path -Parent $PSScriptRoot
# CMake writes long build commands to UTF-8 .bat files and cmd reads them in the console's code page: without this the
# build fails in folders with accented letters (C:\Users\José). Learnt from the PS1 ports' build kits.
try { [Console]::OutputEncoding = New-Object Text.UTF8Encoding $false } catch { }
$game = "Shrek SuperSlam"
$ffmpegUrl = "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-win64-lgpl-shared.zip"

function Say([string]$text, [string]$color = "Gray") { Write-Host $text -ForegroundColor $color }
function Step([string]$text) { Write-Host ""; Write-Host "== $text" -ForegroundColor Cyan }
function Ask([string]$question, [bool]$yesFirst = $true) {
    $hint = if ($yesFirst) { "[Y/n]" } else { "[y/N]" }
    $answer = Read-Host "$question $hint"
    if ([string]::IsNullOrWhiteSpace($answer)) { return $yesFirst }
    return $answer.Trim().ToLower().StartsWith("y")
}
function Have([string]$command) { return [bool](Get-Command $command -ErrorAction SilentlyContinue) }

# A missing tool: install it with winget if the player agrees, else open its page. Either way setup stops, because a
# fresh install is only on PATH in a new window.
function Get-Tool([string]$name, [string]$page, [string[]]$wingetArgs) {
    Say "Missing: $name." Yellow
    if ($wingetArgs -and (Have "winget")) {
        if (Ask "Install $name now with winget (Windows' own installer)?") {
            & winget install --accept-package-agreements --accept-source-agreements @wingetArgs
            Say "When the install has finished, run Setup again (a new window sees the new tool)." Green
            exit 1
        }
    }
    Say "Get it from $page, install it, then run Setup again."
    if (Ask "Open that page now?") { Start-Process $page }
    exit 1
}

Say "$game - setup" White
Say "This builds the game from your own disc image, on this PC. No game files are downloaded."

# Folders that trip builds up: OneDrive (files held in the cloud, locked while syncing) and Program Files (needs admin).
if ($root -match '\\OneDrive' -or $root -like "$env:ProgramFiles*" -or ($env:OneDrive -and $root -like "$env:OneDrive*")) {
    Say "Note: this folder ($root) is in OneDrive or Program Files, where builds often fail. A plain folder such as" Yellow
    Say "C:\Games\ShrekSuperSlam is safer: move this folder there if the build stops." Yellow
}

# A release zip unpacked in another time zone can give files dates in the future; CMake and Ninja then re-run the
# configure step for ever. Such files are given today's date (not the build output, the disc files or Git's own).
$now = Get-Date
$future = @(Get-ChildItem -LiteralPath $root -Recurse -File -Force -ErrorAction SilentlyContinue |
    Where-Object { $_.LastWriteTime -gt $now -and $_.FullName -notmatch '\\(build[^\\]*|disc|ffmpeg|work|\.git)\\' })
foreach ($f in $future) { try { $f.LastWriteTime = $now } catch { } }
if ($future.Count -gt 0) { Say "($($future.Count) file(s) had dates in the future: set to now.)" }

# ---- 1. Tools ----------------------------------------------------------------------------------------------------------
Step "Checking the tools"
$bash = $null
foreach ($b in @("$env:ProgramW6432\Git\bin\bash.exe", "$env:ProgramFiles\Git\bin\bash.exe",
                 "${env:ProgramFiles(x86)}\Git\bin\bash.exe", "$env:LOCALAPPDATA\Programs\Git\bin\bash.exe")) {
    if ($b -and -not $bash -and (Test-Path $b)) { $bash = $b }
}
if (-not $bash) { Get-Tool "Git for Windows" "https://git-scm.com/download/win" @("--id", "Git.Git", "-e") }
Say "  Git for Windows: $bash"

$python = $null
foreach ($p in @("python3", "python", "py")) {
    if (-not $python -and (Have $p)) {
        # (Windows' "python" may be the Microsoft Store's stub, which only prints a hint: hidden here.)
        $ErrorActionPreference = "Continue"
        & $p -c "import sys; sys.exit(sys.version_info < (3, 8))" 2>$null | Out-Null
        if ($LASTEXITCODE -eq 0) { $python = $p }
        $ErrorActionPreference = "Stop"
    }
}
if (-not $python) { Get-Tool "Python 3.8 or newer" "https://www.python.org/downloads/windows/" @("--id", "Python.Python.3.12", "-e") }
Say "  Python: $(& $python --version)"

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$compiler = $null
if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($vs -and (Test-Path "$vs\VC\Tools\Llvm\x64\bin\clang++.exe")) {
        $compiler = "Visual Studio's clang++ ($vs)"
    } elseif ($vs) {
        Say "Visual Studio is installed but without its ""C++ Clang tools for Windows"" component." Yellow
        if (Ask "Add it now with the Visual Studio Installer?") {
            & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\setup.exe" modify --installPath "$vs" `
                --add Microsoft.VisualStudio.Component.VC.Llvm.Clang --add Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset --passive --norestart
            Say "When the Visual Studio Installer has finished, run Setup again." Green
            exit 1
        }
        Say "Open the Visual Studio Installer, Modify, Individual components: tick ""C++ Clang tools for Windows"", then run Setup again."
        exit 1
    }
}
if (-not $compiler -and (Have "g++") -and (Have "cmake") -and (Have "ninja")) { $compiler = "GCC (g++ on PATH)" }
if (-not $compiler) {
    Get-Tool "Visual Studio 2022 Build Tools with C++ Clang tools (about 6 GB)" "https://visualstudio.microsoft.com/visual-cpp-build-tools/" `
        @("--id", "Microsoft.VisualStudio.2022.BuildTools", "-e", "--override",
          "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --add Microsoft.VisualStudio.Component.VC.Llvm.Clang --add Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset")
}
Say "  C++ compiler: $compiler"

# ---- 2. The disc image -------------------------------------------------------------------------------------------------
Step "Your disc image"
if (-not $Disc) {
    $last = $null
    $record = Join-Path $root "disc\disc.txt"
    if (Test-Path $record) {
        $line = Get-Content $record | Where-Object { $_ -like "source=*" } | Select-Object -First 1
        if ($line) { $last = $line.Substring(7) }
    }
    if ($last -and (Test-Path $last) -and (Ask "Use the disc image from last time, $last ?")) { $Disc = $last }
}
if (-not $Disc) {
    Say "Choose your $game (USA) disc image in the window that opens."
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.OpenFileDialog
    $dialog.Title = "Your $game (USA, SLUS-21197) disc image"
    $dialog.Filter = "Disc images (*.iso;*.cue;*.bin;*.chd)|*.iso;*.cue;*.bin;*.chd|All files (*.*)|*.*"
    if ($last -and (Test-Path -LiteralPath $last)) {
        $dialog.InitialDirectory = Split-Path -Parent $last
        $dialog.FileName = Split-Path -Leaf $last
    }
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { Say "No disc image chosen: setup stopped." Yellow; exit 1 }
    $Disc = $dialog.FileName
}
if (-not (Test-Path -LiteralPath $Disc -PathType Leaf)) { Say "Can't read the disc image: $Disc" Red; exit 1 }
Say "  $Disc"

# ---- 3. FFmpeg ---------------------------------------------------------------------------------------------------------
Step "FFmpeg (for the game's movies)"
function Test-FFmpeg([string]$dir) { return $dir -and (Test-Path (Join-Path $dir "include\libavcodec\avcodec.h")) -and (Test-Path (Join-Path $dir "bin")) }
function Find-FFmpegIn([string]$dir) {
    if (Test-FFmpeg $dir) { return $dir }
    if ($dir -and (Test-Path $dir)) {
        foreach ($sub in Get-ChildItem $dir -Directory) { if (Test-FFmpeg $sub.FullName) { return $sub.FullName } }
    }
    return $null
}
$found = $null
$cache = Join-Path $root "build\CMakeCache.txt"
$cached = $null
if (Test-Path $cache) {
    $line = Get-Content $cache | Where-Object { $_ -like "SHREK_FFMPEG_ROOT:*" } | Select-Object -First 1
    if ($line) { $cached = $line.Substring($line.IndexOf("=") + 1) }
}
foreach ($candidate in @($FFmpeg, $env:SHREK_FFMPEG_ROOT, (Join-Path $root "ffmpeg"), $cached,
                         (Join-Path $root "..\..\tools\ffmpeg"))) {
    if (-not $found -and $candidate) { $found = Find-FFmpegIn $candidate }
}
if ($FFmpeg -and -not $found) { Say "That isn't an FFmpeg development folder (it needs include\, lib\ and bin\): $FFmpeg" Red; exit 1 }
if (-not $found) {
    Say "The build needs FFmpeg's development files (an LGPL shared build): about 90 MB, from"
    Say "  $ffmpegUrl"
    if (Ask "Download it into this folder's ffmpeg\ now?") {
        $target = Join-Path $root "ffmpeg"
        $zip = Join-Path $root "ffmpeg-download.zip"
        $unpack = Join-Path $root "ffmpeg-download"
        Say "Downloading..."
        try {
            # curl.exe comes with Windows 10 1803+: it shows progress and retries; else Invoke-WebRequest.
            if (Have "curl.exe") {
                & curl.exe -L --fail --retry 3 -o $zip $ffmpegUrl
                if ($LASTEXITCODE -ne 0) { throw "curl exited $LASTEXITCODE" }
            } else {
                [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
                Invoke-WebRequest -Uri $ffmpegUrl -OutFile $zip -UseBasicParsing
            }
        } catch {
            if (Test-Path $zip) { Remove-Item $zip -Force }
            Say "The download failed ($_). Check the internet connection and run Setup again." Red
            exit 1
        }
        if (Test-Path $unpack) { Remove-Item $unpack -Recurse -Force }
        Expand-Archive -Path $zip -DestinationPath $unpack
        $inner = Find-FFmpegIn $unpack
        if (-not $inner) { Say "The download doesn't hold an FFmpeg build; setup stopped." Red; exit 1 }
        if (Test-Path $target) { Remove-Item $target -Recurse -Force }
        Move-Item $inner $target
        Remove-Item $zip, $unpack -Recurse -Force
        $found = $target
    } else {
        Say "Choose the folder of an FFmpeg shared build (with include, lib and bin) in the window that opens."
        Add-Type -AssemblyName System.Windows.Forms
        $folder = New-Object System.Windows.Forms.FolderBrowserDialog
        $folder.Description = "FFmpeg development folder (include, lib, bin)"
        if ($folder.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { Say "No FFmpeg folder chosen: setup stopped." Yellow; exit 1 }
        $found = Find-FFmpegIn $folder.SelectedPath
        if (-not $found) { Say "That isn't an FFmpeg development folder (it needs include\, lib\ and bin\)." Red; exit 1 }
    }
}
$found = (Resolve-Path $found).Path
Say "  $found"

# ---- 4. Build ----------------------------------------------------------------------------------------------------------
Step "Building the game (the first time takes a while; later builds only redo what changed)"
$env:SHREK_FFMPEG_ROOT = $found
if ($Jobs -gt 0) { $env:JOBS = "$Jobs" }
Push-Location $root
try {
    & $bash "scripts/setup.sh" $Disc
    $status = $LASTEXITCODE
} finally { Pop-Location }
$exe = Join-Path $root "build\shrek-recomp.exe"
$left = Get-Process -Name clang, "clang++", clang-cl, cc1plus, ninja, cmake -ErrorAction SilentlyContinue
if ($left) { Say "Note: build programs still running: $(($left | ForEach-Object { "$($_.Name)#$($_.Id)" }) -join ', ')" Yellow }
if ($status -ne 0 -or -not (Test-Path $exe)) {
    Say ""
    Say "The build stopped (code $status). The lines above say why; fix that and run Setup again." Red
    exit 1
}
Say "Built: $exe" Green

# ---- 5. Shortcuts ------------------------------------------------------------------------------------------------------
Step "Shortcuts"
$make = if ($Shortcuts) { $Shortcuts -eq "yes" } else { Ask "Add $game to the Start menu and the desktop?" }
if ($make) {
    $places = if ($ShortcutDir) { @($ShortcutDir) } else { @([Environment]::GetFolderPath("Programs"), [Environment]::GetFolderPath("Desktop")) }
    foreach ($place in $places) {
        New-Item -ItemType Directory -Force -Path $place | Out-Null
        # Shell.Application, not WScript.Shell: that one fails on letters outside the PC's own code page. It fills in
        # an existing (here empty) .lnk file. (As the PS1 ports' build kits do.)
        $lnk = Join-Path $place "$game.lnk"
        [IO.File]::WriteAllBytes($lnk, [byte[]]@())
        $folder = (New-Object -ComObject Shell.Application).NameSpace([string]$place)
        $link = $folder.ParseName("$game.lnk").GetLink
        $link.Path = $exe
        $link.WorkingDirectory = $root
        $link.SetIconLocation($exe, 0)
        $link.Description = "$game (native PC port)"
        $link.Save($lnk)
        Say "  $lnk"
    }
}

Say ""
Say "Done. Start the game from the shortcut, or with build\shrek-recomp.exe here." Green
Say "Settings and saves are kept in %APPDATA%\ShrekSuperSlam_Recomp."
exit 0
