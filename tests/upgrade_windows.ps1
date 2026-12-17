# Signed upgrade rehearsal. Both releases and all credentials are disposable.
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$tempRoot = Join-Path $repo build
$work = Join-Path $tempRoot ("AutoSZUWeb-upgrade-" + [guid]::NewGuid())
$null = New-Item -ItemType Directory -Path $work
$source = Join-Path $work src
$data = Join-Path $work profile
$app = Join-Path $data AutoSZUWeb
$updates = Join-Path $app updates
$installed = Join-Path $app AutoSZUWeb.exe
$launcher = Join-Path $app 'bin\AutoSZUWeb.exe'
$env:AUTOSZUWEB_CLI_TEST_ENVIRONMENT = 'Software\AutoSZUWeb-UpgradeTests-' + [guid]::NewGuid()
$key = Join-Path $work fixture.pem
$env:AUTOSZUWEB_DATA_ROOT = $data
$env:AUTOSZUWEB_DESKTOP_ROOT = Join-Path $work desktop
$feed = Join-Path $work feed
$env:AUTOSZUWEB_FIXTURE_FEED = $feed
# This is a test fixture build, including when the caller is a tag workflow.
Remove-Item Env:GITHUB_REF_TYPE -ErrorAction SilentlyContinue

function Wait-Until([scriptblock] $condition) {
    $deadline = [DateTime]::UtcNow.AddSeconds(40)
    do {
        if (& $condition) { return }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "Condition timed out: $condition"
}
function Stop-Fixture {
    Get-Process -Name AutoSZUWeb -ErrorAction SilentlyContinue | Where-Object {
        $_.Path -and $_.Path.Equals($installed, [StringComparison]::OrdinalIgnoreCase)
    } | ForEach-Object { $_.Kill(); $_.WaitForExit(5000) | Out-Null }
}
function Write-Config([bool] $auto) {
    $setting = @{Account=$encrypted; Password=$encrypted; AutoAuth=$auto} | ConvertTo-Json
    [IO.File]::WriteAllText((Join-Path $app setting.json), $setting)
}
function Prepare-Package($exe) {
    Copy-Item -LiteralPath $exe -Destination (Join-Path $updates payload.part) -Force
    $entry = @{name="AutoSZUWeb-$next-Windows-x64.exe"; size=(Get-Item $exe).Length;
               sha256=(Get-FileHash $exe).Hash.ToLowerInvariant()}
    $manifest = @{version=$next; schema=1; assets=@{'Windows-x64'=$entry}} | ConvertTo-Json -Depth 5
    [IO.File]::WriteAllText((Join-Path $updates manifest), $manifest)
    openssl pkeyutl -sign -rawin -inkey $key -in (Join-Path $updates manifest) -out (Join-Path $updates signature)
    [IO.File]::WriteAllText((Join-Path $updates request), "v$next")
}
function Start-Helper {
    Start-Process -FilePath (Join-Path $updates helper.exe) -ArgumentList '--apply-update' -WindowStyle Hidden -PassThru
}
try {
    $null = New-Item -ItemType Directory -Path $source,$updates,$feed
    [IO.File]::WriteAllText((Join-Path $feed release.json), '{"tag_name":"v1.4","draft":false,"prerelease":false,"assets":[]}')
    foreach ($name in @('src','ico','include','res','lib','tests')) {
        Copy-Item -LiteralPath (Join-Path $repo $name) -Destination $source -Recurse
    }
    Copy-Item (Join-Path $repo CMakeLists.txt) $source
    Copy-Item (Join-Path $repo 'tests/fixtures/web.cpp') (Join-Path $source 'src/web.cpp') -Force
    Copy-Item (Join-Path $repo 'tests/fixtures/update_http.cpp') (Join-Path $source 'src/windows/update_http.cpp') -Force
    Copy-Item (Join-Path $repo 'tests/fixtures/network.cpp') (Join-Path $source 'src/windows/network.cpp') -Force
    $cmakeFile = Join-Path $source CMakeLists.txt
    $definition = [IO.File]::ReadAllText($cmakeFile)
    $current = [version]([regex]::Match($definition, 'project\(AutoSZUWeb VERSION ([\d.]+)').Groups[1].Value)
    $next = "$($current.Major).$($current.Minor).$($current.Build + 1)"
    openssl genpkey -algorithm Ed25519 -out $key
    $der = Join-Path $work public.der
    openssl pkey -in $key -pubout -outform DER -out $der
    $raw = [IO.File]::ReadAllBytes($der)
    $updateKey = [Convert]::ToHexString($raw[($raw.Length-32)..($raw.Length-1)])
    $build = Join-Path $work build
    cmake -S $source -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DAUTOSZUWEB_BUILD_TESTS=OFF "-DAUTOSZUWEB_UPDATE_KEY=$updateKey"
    cmake --build $build --parallel 6
    $first = Join-Path $work first.exe
    Copy-Item (Join-Path $build AutoSZUWeb.exe) $first
    [IO.File]::WriteAllText($cmakeFile, $definition.Replace("project(AutoSZUWeb VERSION $current ", "project(AutoSZUWeb VERSION $next "))
    cmake --build $build --parallel 6
    $candidate = Join-Path $build AutoSZUWeb.exe
    if ((Get-Item $candidate).VersionInfo.FileVersion -ne $next) { throw "Wrong candidate version" }
    $encrypted = [Convert]::ToBase64String([Security.Cryptography.ProtectedData]::Protect(
        [Text.Encoding]::UTF8.GetBytes('isolated-fixture'), $null, 'CurrentUser'))
    Write-Config $false
    $baseline = [IO.File]::ReadAllText((Join-Path $app setting.json))
    # Bootstrap a legacy installation without VERSIONINFO, using a harmless fixture.
    $stub = Join-Path $work failure.cpp
    [IO.File]::WriteAllText($stub, 'int main() { return 1; }')
    g++ $stub -static -o $installed
    $launch = Start-Process $first -PassThru -WindowStyle Hidden
    if (!$launch.WaitForExit(10000) -or $launch.ExitCode) { throw "Bootstrap failed" }
    Wait-Until { (Get-Item $installed).VersionInfo.FileVersion -eq "$current" -and
        (Get-Process -Name AutoSZUWeb -ErrorAction SilentlyContinue | Where-Object Path -eq $installed) }
    Wait-Until { Test-Path -LiteralPath $launcher }
    $launcherHash = (Get-FileHash $launcher).Hash
    Write-Host "PASS legacy installation upgraded to $current"
    Copy-Item $first (Join-Path $updates helper.exe)
    # Exercise the production helper with locally signed staged bytes. The old resident
    # holds the real instance lock. Stop only that process when the helper signals ready.
    function Handoff($payload) {
        Prepare-Package $payload
        Write-Config $true
        $helper = Start-Helper
        Wait-Until { Test-Path (Join-Path $updates ready) }
        Write-Config $false
        Stop-Fixture
        if (!$helper.WaitForExit(40000) -or $helper.ExitCode) { throw "Update helper failed" }
        Wait-Until { Get-Process -Name AutoSZUWeb -ErrorAction SilentlyContinue | Where-Object Path -eq $installed }
        if ([IO.File]::ReadAllText((Join-Path $app setting.json)) -ne $baseline) { throw "Configuration changed" }
    }
    $reject = Join-Path $work reject.exe
    g++ $stub (Join-Path $build ico.o) -static -o $reject
    Handoff $reject
    if ((Get-FileHash $installed).Hash -ne (Get-FileHash $first).Hash -or
        (Get-FileHash $launcher).Hash -ne $launcherHash -or
        [IO.File]::ReadAllText((Join-Path $updates failed)) -ne "v$next") { throw "Rollback failed" }
    Write-Host 'PASS failed trial restored and restarted the original executable'
    Remove-Item -LiteralPath (Join-Path $updates failed)
    Prepare-Package $candidate
    $sig = Join-Path $updates signature
    [IO.File]::WriteAllBytes($sig, (New-Object byte[] 64))
    $invalid = Start-Helper
    if (!$invalid.WaitForExit(10000) -or $invalid.ExitCode -eq 0) { throw 'Invalid signature accepted' }
    if ((Get-FileHash $installed).Hash -ne (Get-FileHash $first).Hash) { throw 'Invalid update changed installation' }
    Write-Host 'PASS bad manifest signature rejected'
    Prepare-Package $candidate
    $payload = Join-Path $updates payload.part
    $bytes = [IO.File]::Open($payload, 'Open', 'ReadWrite')
    try { $bytes.WriteByte(0) } finally { $bytes.Dispose() }
    Write-Config $true
    $invalid = Start-Helper
    if (!$invalid.WaitForExit(10000) -or $invalid.ExitCode -eq 0 -or
        (Get-FileHash $installed).Hash -ne (Get-FileHash $first).Hash) { throw 'Modified payload accepted' }
    Write-Host 'PASS modified download rejected before handoff'
    Prepare-Package $candidate
    Write-Config $true
    $interrupted = Start-Helper
    Wait-Until { Test-Path (Join-Path $updates ready) }
    $interrupted.Kill()
    $interrupted.WaitForExit()
    Write-Config $false
    Stop-Fixture
    $recovery = Start-Process (Join-Path $updates helper.exe) -ArgumentList '--recover-update' -WindowStyle Hidden -PassThru
    if (!$recovery.WaitForExit(10000) -or $recovery.ExitCode) { throw 'Recovery failed' }
    Wait-Until { Get-Process -Name AutoSZUWeb -ErrorAction SilentlyContinue | Where-Object Path -eq $installed }
    if ((Get-FileHash $installed).Hash -ne (Get-FileHash $first).Hash -or
        (Test-Path (Join-Path $updates pending))) { throw 'Interrupted install changed the executable' }
    Write-Host 'PASS interrupted transaction recovered on restart'
    Stop-Fixture
    Remove-Item -LiteralPath (Join-Path $updates failed)
    Prepare-Package $candidate
    $name = "AutoSZUWeb-$next-Windows-x64.exe"
    Copy-Item $candidate (Join-Path $feed $name)
    Copy-Item (Join-Path $updates manifest) (Join-Path $feed 'update-manifest.json')
    Copy-Item (Join-Path $updates signature) (Join-Path $feed 'update-manifest.sig')
    $assets = foreach ($asset in @($name,'update-manifest.json','update-manifest.sig')) {
        @{ name=$asset; browser_download_url="https://github.com/ATMLuck/AutoSZUWeb/releases/download/v$next/$asset" }
    }
    $metadata = @{ tag_name="v$next"; draft=$false; prerelease=$false; assets=$assets }
    [IO.File]::WriteAllText((Join-Path $feed release.json), ($metadata | ConvertTo-Json -Depth 5))
    foreach ($file in @('request','manifest','signature','payload.part')) { Remove-Item -LiteralPath (Join-Path $updates $file) }
    $requestLog = Join-Path $work requests.log
    $env:AUTOSZUWEB_FIXTURE_REQUEST_LOG = $requestLog
    Write-Config $false
    $expectedSetting = [IO.File]::ReadAllText((Join-Path $app setting.json))
    $resident = Start-Process $installed -PassThru -WindowStyle Hidden
    Wait-Until { $resident.HasExited -and (Get-Item $installed).VersionInfo.FileVersion -eq $next -and
        !(Test-Path (Join-Path $updates pending)) }
    if ([IO.File]::ReadAllText((Join-Path $app setting.json)) -ne $expectedSetting) { throw "Auto update changed credentials or settings" }
    if ((Get-FileHash $installed).Hash -ne (Get-FileHash $candidate).Hash -or
        (Test-Path (Join-Path $updates pending))) { throw "Successful trial did not commit" }
    $latestRequests = @(Get-Content $requestLog | Where-Object { $_ -like '*/releases/latest' })
    if ($latestRequests.Count -ne 1) { throw 'Expected one Release metadata request for the startup' }
    Write-Host "PASS automatic signed $current -> $next with original encrypted settings"
    $expectedLauncher = (Get-FileHash (Join-Path $build AutoSZUWebLauncher.exe)).Hash
    Wait-Until { (Get-FileHash $launcher).Hash -eq $expectedLauncher }
    # The offline fixture delays the legacy authentication response. PowerShell must wait.
    & $launcher '00000000' 'fixture only'
    if ($LASTEXITCODE -ne 0) { throw 'Launcher failed to return the authentication exit code' }
    Write-Host 'PASS launcher completed one-shot authentication'
    python (Join-Path $repo 'tests/cli_integration.py') $candidate
    if ($LASTEXITCODE) { throw 'CLI integration failed' }
} catch {
    $logPath = Join-Path $app 'logs/update.log'
    if (Test-Path $logPath) { Get-Content -LiteralPath $logPath }
    throw
} finally {
    Stop-Fixture
    [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKey($env:AUTOSZUWEB_CLI_TEST_ENVIRONMENT, $false)
    $resolved = [IO.Path]::GetFullPath($work)
    if ([IO.Path]::GetDirectoryName($resolved).TrimEnd('\') -eq $tempRoot.TrimEnd('\') -and
        [IO.Path]::GetFileName($resolved) -match '^AutoSZUWeb-upgrade-[a-f0-9-]{36}$') {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
