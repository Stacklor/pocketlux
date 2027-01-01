# Downloads the graphics library into vendor\ and checks it is the expected file.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Set-Location (Join-Path $PSScriptRoot '..')
$url = 'https://github.com/gfx-rs/wgpu-native/releases/download/v29.0.1.1/wgpu-windows-x86_64-msvc-release.zip'
$sum = '7e67d7445c42aeb85e30f88930fd8d7d83ee769e3390aeb1ada75ebf3cf78132'
$temp = Join-Path ([IO.Path]::GetTempPath()) "pocketlux-$([guid]::NewGuid())"
New-Item -ItemType Directory $temp | Out-Null
try {
    Invoke-WebRequest $url -OutFile "$temp\wgpu.zip"
    if ((Get-FileHash "$temp\wgpu.zip" -Algorithm SHA256).Hash -ne $sum) { throw 'The download does not match its checksum.' }
    Expand-Archive "$temp\wgpu.zip" "$temp\wgpu"
    if (Test-Path vendor) { Remove-Item vendor -Recurse -Force }
    New-Item -ItemType Directory vendor\lib, vendor\bin | Out-Null
    Copy-Item "$temp\wgpu\include" vendor -Recurse
    Copy-Item "$temp\wgpu\lib\wgpu_native.dll.lib" vendor\lib\wgpu_native.lib
    Copy-Item "$temp\wgpu\lib\wgpu_native.dll" vendor\bin
} finally { Remove-Item $temp -Recurse -Force }
Write-Host 'Ready. Now run: blood build pocketlux.main -o pocketlux.exe, and keep vendor\bin\wgpu_native.dll beside it.'
