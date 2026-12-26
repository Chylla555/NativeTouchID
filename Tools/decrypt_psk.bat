@echo off
setlocal
set "NTID_SELF=%~f0"
set "NTID_DIR=%~dp0"
net session >nul 2>&1
if errorlevel 1 (
    powershell.exe -NoProfile -Command "Start-Process -FilePath $env:NTID_SELF -Verb RunAs"
    exit /b %errorlevel%
)
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command "$s=[IO.File]::ReadAllText($env:NTID_SELF); Invoke-Expression $s.Substring($s.LastIndexOf('#NTID_PS_START#'))"
set "RC=%errorlevel%"
echo.
pause
exit /b %RC%
#NTID_PS_START#
$ErrorActionPreference = 'Stop'
try {
    $dir = $env:NTID_DIR
    $blobs = @(Get-ChildItem -LiteralPath $dir -Filter '*.dpapi' -File)
    if ($blobs.Count -eq 0) {
        throw "No .dpapi file found in $dir"
    }

    foreach ($blob in $blobs) {
        $out = [IO.Path]::ChangeExtension($blob.FullName, '.psk')
        $name = 'NativeTouchIDPsk-' + [guid]::NewGuid().ToString('N')
        $work = Join-Path $env:ProgramData $name
        $acl = New-Object Security.AccessControl.DirectorySecurity
        $acl.SetSecurityDescriptorSddlForm('D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)')
        [IO.Directory]::CreateDirectory($work, $acl) | Out-Null
        try {
            Copy-Item -LiteralPath $blob.FullName -Destination (Join-Path $work 'blob.bin')
            $worker = Join-Path $work 'unprotect.ps1'
            Set-Content -LiteralPath $worker -Encoding ASCII -Value @'
$ErrorActionPreference = 'Stop'
try {
    Add-Type -AssemblyName System.Security
    $blob = [IO.File]::ReadAllBytes((Join-Path $PSScriptRoot 'blob.bin'))
    $key = [Security.Cryptography.ProtectedData]::Unprotect(
        $blob, $null, [Security.Cryptography.DataProtectionScope]::CurrentUser)
    if ($key.Length -ne 32) { exit 1 }
    $hex = [BitConverter]::ToString($key).Replace('-', '').ToLowerInvariant()
    [IO.File]::WriteAllText((Join-Path $PSScriptRoot 'key.hex'), "$hex`n")
    exit 0
} catch { exit 1 }
'@

            $action = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" `
                -Argument "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$worker`""
            $principal = New-ScheduledTaskPrincipal -UserId 'S-1-5-18' -LogonType ServiceAccount
            $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
            Register-ScheduledTask -TaskName $name -Action $action -Principal $principal -Settings $settings | Out-Null
            $notRun = (Get-ScheduledTaskInfo -TaskName $name).LastRunTime
            Start-ScheduledTask -TaskName $name
            $deadline = (Get-Date).AddMinutes(1)
            do {
                if ((Get-Date) -gt $deadline) { throw 'Timed out waiting for SYSTEM task.' }
                Start-Sleep -Milliseconds 200
                $info = Get-ScheduledTaskInfo -TaskName $name
                $state = (Get-ScheduledTask -TaskName $name).State
            } while ($info.LastRunTime -eq $notRun -or $state -eq 'Running' -or $state -eq 'Queued')

            if ($info.LastTaskResult -ne 0) {
                throw "Could not decrypt $($blob.Name). Run this in the Windows installation that configured Windows Hello."
            }

            $hex = ([IO.File]::ReadAllText((Join-Path $work 'key.hex'))).Trim()
            if ($hex.Length -ne 64) { throw 'Unexpected decrypted key length.' }
            [IO.File]::WriteAllText($out, "$hex`n", [Text.Encoding]::ASCII)
            Write-Host "Saved PSK to $out" -ForegroundColor Green
        } finally {
            Stop-ScheduledTask -TaskName $name -ErrorAction SilentlyContinue
            Unregister-ScheduledTask -TaskName $name -Confirm:$false -ErrorAction SilentlyContinue
            Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
    Write-Host 'Copy the generated .psk file back into your NativeTouchID folder on macOS and re-run ./install_daemon.sh.'
} catch {
    Write-Host "ERROR: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
