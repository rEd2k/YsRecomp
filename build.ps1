# Builds the project (Release) in build\.
# Usage: .\build.ps1            -> build
#        .\build.ps1 -Test      -> build and run the quick tests ("quick" group, ~20 s)
#        .\build.ps1 -TestAll   -> build and run every test except the "history" group, several at a time
#                                  (before committing milestones that touch the console or the recompiler)
#        .\build.ps1 -TestHist  -> build and run the "history" group (old bugs in long sessions): when touching
#                                  smooth motion, crop, garbage frame or sound, and before large milestones
#        .\build.ps1 -Package   -> build, test the package ("package" group) and assemble the player package in
#                                  dist\ (YsRecomp\ and YsRecomp.zip)
#        -Verbose               -> show everything (full build and test output)
# Without -Verbose, only build warnings and errors and the test summary (how many passed and which
# failed) are shown. To see the output of a failed test:
#   ctest --test-dir build -C Release -R <name> --output-on-failure
param([switch]$Test, [switch]$TestAll, [switch]$TestHist, [switch]$Package, [switch]$Verbose)
$ErrorActionPreference = 'Stop'

# Visual Studio Build Tools: use whichever version is installed (2022, 2026, ...) and its bundled CMake.
$vs = $null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path $vswhere) {
    $vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath -latest 2>$null | Select-Object -First 1
}
if (-not $vs -or -not (Test-Path $vs)) {
    foreach ($c in @('C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools',
                     'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools')) {
        if (Test-Path $c) { $vs = $c; break }
    }
}
if (-not $vs) { throw 'Visual Studio Build Tools (VC++ x64) not found' }
$cmakeDir = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$cmake = Join-Path $cmakeDir 'cmake.exe'
$ctest = Join-Path $cmakeDir 'ctest.exe'
if (-not (Test-Path $cmake)) { throw "CMake not found at $cmake" }

# CMake generator for that Visual Studio (the folder name is the release: 17 = 2022, 18 = 2026).
$vsRelease = Split-Path (Split-Path $vs -Parent) -Leaf
switch ($vsRelease) {
    '18' { $generator = 'Visual Studio 18 2026' }
    '16' { $generator = 'Visual Studio 16 2019' }
    default { $generator = 'Visual Studio 17 2022' }
}

# Runs a program; without -Verbose, shows only the lines matching $filter.
function Run-Filtered([string]$exe, [string[]]$arguments, [string]$filter) {
    if ($Verbose) {
        & $exe @arguments | ForEach-Object { Write-Host $_ }
    } else {
        $out = & $exe @arguments 2>&1 | ForEach-Object { "$_" }
        $out | Select-String -Pattern $filter | ForEach-Object { Write-Host $_.Line }
    }
    return $LASTEXITCODE
}

Set-Location $PSScriptRoot
if (-not (Test-Path 'build\CMakeCache.txt')) {
    $rc = Run-Filtered $cmake @('-S', '.', '-B', 'build', '-G', $generator, '-A', 'x64') '(?i)error|warning'
    if ($rc -ne 0) { throw 'CMake configuration failed' }
}
$rc = Run-Filtered $cmake @('--build', 'build', '--config', 'Release', '--parallel') '(?i)warning C\d|error|: fatal'
if ($rc -ne 0) { throw 'Build failed' }
Write-Host 'Built.'

# Tests in parallel: half the cores (each test runs up to two programs at the same time).
$jobs = [Math]::Max(1, [int]([Environment]::ProcessorCount / 2))
if ($TestAll -or $Test -or $TestHist) {
    # Whatever fails runs once more (real-time tests can lose pacing when the computer is busy,
    # e.g. the user playing; a real defect fails both times)
    $targs = @('--test-dir', 'build', '-C', 'Release', '-j', $jobs, '--repeat', 'until-pass:2')
    if ($Verbose) { $targs += '--output-on-failure' }
    if ($TestHist) { $targs += @('-L', 'history') }
    elseif ($TestAll) { $targs += @('-LE', 'history') }
    else { $targs += @('-L', 'quick') }
    $rc = Run-Filtered $ctest $targs '(?i)tests passed|\*\*\*Failed|\*\*\*Exception|\*\*\*Timeout|Not Run|^\s+\d+ - '
    if ($rc -ne 0) { throw 'Tests failed' }
}
if ($Package) {
    if (-not $TestAll) {
        $targs = @('--test-dir', 'build', '-C', 'Release', '-L', 'package', '--repeat', 'until-pass:2')
        if ($Verbose) { $targs += '--output-on-failure' }
        $rc = Run-Filtered $ctest $targs '(?i)tests passed|\*\*\*Failed|\*\*\*Exception|\*\*\*Timeout|Not Run|^\s+\d+ - '
        if ($rc -ne 0) { throw 'Package test failed' }
    }
    & python tools\package\make_package.py build\Release\YsRecomp.exe dist
    if ($LASTEXITCODE -ne 0) { throw 'Package assembly failed' }
}
