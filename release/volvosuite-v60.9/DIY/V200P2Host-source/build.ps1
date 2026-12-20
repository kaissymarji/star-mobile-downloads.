param([switch]$Test)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$zig = Join-Path $PSScriptRoot '..\..\..\test_tools\ziglang\zig.exe'
if (-not (Test-Path -LiteralPath $zig)) {
    $command = Get-Command zig -ErrorAction SilentlyContinue
    if (-not $command) { throw 'Zig C++ compiler was not found.' }
    $zig = $command.Source
}
New-Item -ItemType Directory -Force -Path (Join-Path $root 'bin') | Out-Null
Push-Location $root
try {
    & $zig c++ -target x86-windows-gnu -std=c++17 -O2 -Wall -Wextra -Werror -I src `
      src\main.cpp src\host.cpp src\journal.cpp src\win_hardware.cpp src\p2_search.cpp `
      -lshell32 -o bin\V200P2Host.exe
    if ($LASTEXITCODE -ne 0) { throw 'P2 host compilation failed.' }
    if ($Test) {
        & $zig c++ -target x86-windows-gnu -std=c++17 -O2 -Wall -Wextra -Werror -I src `
          tests\test_direct.cpp src\host.cpp src\p2_search.cpp `
          -o tests\test_direct.exe
        if ($LASTEXITCODE -ne 0) { throw 'Direct P2 helper test compilation failed.' }
        & .\tests\test_direct.exe
        if ($LASTEXITCODE -ne 0) { throw 'Direct P2 helper tests failed.' }
    }
    if ($Test -and (Test-Path -LiteralPath (Join-Path $root 'tests\test_host.cpp'))) {
        & $zig c++ -target x86-windows-gnu -std=c++17 -O2 -Wall -Wextra -Werror -I src `
          tests\test_host.cpp src\host.cpp src\journal.cpp src\p2_search.cpp `
          -o tests\test_host.exe
        if ($LASTEXITCODE -ne 0) { throw 'P2 host test compilation failed.' }
        & .\tests\test_host.exe
        if ($LASTEXITCODE -ne 0) { throw 'P2 host offline tests failed.' }
    }
    Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $root 'bin\V200P2Host.exe')
} finally { Pop-Location }
