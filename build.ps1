# Builds dist\monitor-sleep.exe with MinGW-w64 (gcc + windres on PATH).
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
New-Item -ItemType Directory -Force dist, build | Out-Null

windres src\app.rc -O coff -o build\app.res
if ($LASTEXITCODE) { throw "windres failed" }

gcc -O2 -Wall -Wextra -municode -mwindows -static -s `
    src\main.c build\app.res -o dist\monitor-sleep.exe `
    -luser32 -lshell32 -ladvapi32 -lgdi32 -lwtsapi32
if ($LASTEXITCODE) { throw "gcc failed" }

gcc -O2 -Wall -Wextra -static -s tools\probe.c    -o dist\probe.exe    -luser32
gcc -O2 -Wall -Wextra -static -s tools\hungscan.c -o dist\hungscan.exe -luser32 -lpsapi
gcc -O2 -Wall -Wextra -static -s tools\selftest.c -o dist\selftest.exe -luser32
if ($LASTEXITCODE) { throw "gcc (tools) failed" }

Get-ChildItem dist\*.exe | Select-Object Name, Length

