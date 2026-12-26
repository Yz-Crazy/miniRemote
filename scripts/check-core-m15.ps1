# From the repository root in an x64 MSVC shell with Qt and OpenSSL on PATH.
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string[]]$CMakeOptions = @()
)

$ErrorActionPreference = 'Stop'
$source = Join-Path $OutputDirectory 'source'
$build = Join-Path $OutputDirectory 'build'
New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
New-Item -ItemType Directory -Path $source | Out-Null
Copy-Item CMakeLists.txt,CMakePresets.json,src,third_party,tests,platform,scripts -Destination $source -Recurse
if (Test-Path "$source/apps/qt") { throw 'Expected a source copy without apps/qt' }

cmake --preset windows-release -S $source -B $build @CMakeOptions `
    -DMINIREMOTE_API_ONLY=OFF -DMINIREMOTE_BUILD_QT_APPS=OFF -DBUILD_TESTING=ON
if ($LASTEXITCODE) { throw 'Standalone configuration failed' }
cmake --build $build --parallel 4
if ($LASTEXITCODE) { throw 'Standalone build failed' }

$tests = 'm15-api-types','m1-core','m1-video','pairing'
foreach ($name in $tests) {
    $imports = dumpbin /nologo /dependents "$build/$name-tests.exe"
    if ($LASTEXITCODE) { throw "Cannot inspect $name" }
    $imports | Tee-Object -FilePath "$OutputDirectory/$name-dependencies.txt"
    $forbidden = if ($name -eq 'm15-api-types') { 'Qt6' } else { 'Qt6(Quick|Qml)' }
    if ($imports -match "^\s*$forbidden.*\.dll\s*$") { throw "Unexpected Qt dependency in $name" }
}

$filter = '^(' + ($tests -join '|') + ')$'
$junit = Join-Path (Resolve-Path $OutputDirectory) 'core.xml'
ctest --test-dir $build --output-on-failure --no-tests=error --output-junit $junit -R $filter
if ($LASTEXITCODE) { throw 'Standalone tests failed' }
[xml]$results = Get-Content -Raw $junit
$ran = $results.SelectNodes('/testsuite/testcase[@status="run"]') | ForEach-Object { $_.GetAttribute('name') }
foreach ($name in $tests) {
    if ($name -notin $ran) { throw "Missing or skipped test $name" }
}
