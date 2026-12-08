
param(
    [string]$Optional = (Join-Path $PSScriptRoot '..\modules\optional'),
    [string]$SevenZip = 'D:\hosttools\RosBE\bin\7z.exe'
)
$ErrorActionPreference = 'Stop'
$Optional = (Resolve-Path $Optional).Path

function Expand-Msi([string]$Msi, [string]$Out) {
    $tmp = Join-Path $env:TEMP ('msix-' + [IO.Path]::GetFileNameWithoutExtension($Msi))
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    & $SevenZip x -y "-o$tmp" $Msi | Out-Null
    if ($LASTEXITCODE) { throw "7z failed on $Msi" }

    $inst = New-Object -ComObject WindowsInstaller.Installer
    $db = $inst.GetType().InvokeMember('OpenDatabase', 'InvokeMethod', $null, $inst, @($Msi, 0))
    function Get-Rows([string]$Sql, [int]$N) {
        $v = $db.GetType().InvokeMember('OpenView', 'InvokeMethod', $null, $db, @($Sql))
        $v.GetType().InvokeMember('Execute', 'InvokeMethod', $null, $v, $null) | Out-Null
        $rows = New-Object System.Collections.ArrayList
        while ($r = $v.GetType().InvokeMember('Fetch', 'InvokeMethod', $null, $v, $null)) {
            $row = for ($i = 1; $i -le $N; $i++) { [string]$r.GetType().InvokeMember('StringData', 'GetProperty', $null, $r, [object[]]@([int]$i)) }
            [void]$rows.Add(@($row))
        }
        , $rows
    }
    function Get-LongName([string]$s) { (($s -split ':')[0] -split '\|')[-1] }

    $dirs = @{}
    foreach ($d in (Get-Rows 'SELECT `Directory`, `Directory_Parent`, `DefaultDir` FROM `Directory`' 3)) {
        $dirs[$d[0]] = @{ Parent = $d[1]; Name = (Get-LongName $d[2]) }
    }
    $cache = @{}
    function Resolve-Dir([string]$id) {
        if ($cache.ContainsKey($id)) { return $cache[$id] }
        $d = $dirs[$id]
        $p = ''
        if ($d -and $d.Parent -and $d.Parent -ne $id) {
            $parent = Resolve-Dir $d.Parent
            if ($d.Name -eq '.' -or $d.Name -eq 'SourceDir') { $p = $parent }
            elseif ($parent) { $p = "$parent\$($d.Name)" }
            else { $p = $d.Name }
        }
        $cache[$id] = $p
        $p
    }
    $comp = @{}
    foreach ($c in (Get-Rows 'SELECT `Component`, `Directory_` FROM `Component`' 2)) { $comp[$c[0]] = $c[1] }

    if (Test-Path $Out) { Remove-Item -Recurse -Force $Out }
    foreach ($f in (Get-Rows 'SELECT `File`, `FileName`, `Component_` FROM `File`' 3)) {
        $rel = Resolve-Dir $comp[$f[2]]
        $dst = if ($rel) { Join-Path $Out $rel } else { $Out }
        New-Item -ItemType Directory -Force $dst | Out-Null
        Copy-Item -LiteralPath (Join-Path $tmp $f[0]) (Join-Path $dst (Get-LongName $f[1])) -Force
    }
    Remove-Item -Recurse -Force $tmp
}

# Files under $Root go into the cab with paths relative to $Root
function New-Cab([string]$Root, [string]$Cab) {
    $ddf = Join-Path $env:TEMP ([IO.Path]::GetFileNameWithoutExtension($Cab) + '.ddf')
    $lines = @(
        '.OPTION EXPLICIT', ('.Set CabinetNameTemplate=' + [IO.Path]::GetFileName($Cab)),
        ('.Set DiskDirectoryTemplate=' + [IO.Path]::GetDirectoryName($Cab)),
        '.Set MaxDiskSize=0', '.Set CabinetFileCountThreshold=0', '.Set FolderSizeThreshold=0',
        '.Set Cabinet=on', '.Set Compress=on', '.Set CompressionType=MSZIP',
        '.Set InfFileName=nul', '.Set RptFileName=nul', '.Set UniqueFiles=off'
    )
    foreach ($f in Get-ChildItem $Root -Recurse -File) {
        $rel = $f.FullName.Substring($Root.Length + 1)
        $lines += '"' + $f.FullName + '" "' + $rel + '"'
    }
    $lines | Set-Content $ddf -Encoding ascii
    & makecab.exe /F $ddf | Out-Null
    if ($LASTEXITCODE) { throw "makecab failed for $Cab" }
    Remove-Item $ddf
}

$work = Join-Path $env:TEMP 'wine-addons'
New-Item -ItemType Directory -Force $work | Out-Null

# gecko: system32\gecko\2.40\wine_gecko, cab root = wine_gecko
Expand-Msi (Join-Path $Optional 'wine_gecko-2.40-x86_64.msi') "$work\gecko"
Get-ChildItem "$work\gecko\gecko\2.40\wine_gecko" -Directory | Where-Object Name -like 'gmp-fake*' | Remove-Item -Recurse -Force
New-Cab "$work\gecko\gecko\2.40\wine_gecko" (Join-Path $Optional 'wine_gecko-2.40-x86_64.cab')

# mono: %windir%\mono\mono-2.0, cab root = mono-2.0
Expand-Msi (Join-Path $Optional 'wine-mono-9.4.0-x86.msi') "$work\mono"
New-Cab "$work\mono\mono\mono-2.0" (Join-Path $Optional 'wine-mono-9.4.0.cab')

Remove-Item -Recurse -Force $work
Get-ChildItem $Optional -Filter *.cab | Select-Object Name, Length
