<#
.SYNOPSIS
    车身控制器台架 —— 双镜像烧录脚本（J-Link / STM32F407ZG）

.DESCRIPTION
    把两个镜像分别烧到各自分区，脚本不调用任何显式擦除命令：
      Bootloader  -> 0x08000000  (Sector 0-4)
      App         -> 0x08020000  (Sector 5-11)
    擦除完全交给 J-Link 的 loadfile：它只擦除 hex 覆盖到的扇区，另一分区不受影响。
    分区权威定义见根目录《Flash分区与链接脚本核对文档.md》§2。

    实测教训（2026-11-20，务必保留此结论）：
    J-Link V6.32i 的 `erase <start> <end>` 会退化为全片擦除（两次 erase 都耗时 16.3s
    = 1MB 全片），后烧的 App 会把先烧的 Bootloader 一起抹掉，读回 0x08000000 全 FF。
    所以本脚本严禁使用 erase 命令；只烧 App 时也不会动 Bootloader 分区。

    编译为什么走 Temp 镜像：本工程路径含中文/空格，Keil 命令行 UV4 -b 在中文路径
    下会直接失败（实测 exit=15），所以先 robocopy 到 %TEMP% 下的 ASCII 目录再编译，
    编译出的 hex 会同步回工程 MDK-ARM 下留档。

.PARAMETER Target
    all（默认，Bootloader + App）/ boot / app

.PARAMETER JLinkPath
    指定 JLink.exe 路径；默认自动查找 Keil 自带或 SEGGER 安装目录。

.PARAMETER SkipBuild
    跳过编译，直接烧工程内已留档的 hex（要求 hex 已存在且地址正确）。

.PARAMETER Fast
    增量编译（UV4 -b）。默认全量重建（UV4 -r），避免头文件改动漏编。

.PARAMETER NoRun
    烧完不复位运行（默认会 reset + go）。

.PARAMETER DryRun
    只做编译与地址校验，打印将要执行的 J-Link 命令，不连接板子。

.EXAMPLE
    .\flash.ps1                      # 编译并烧录 Bootloader + App
    .\flash.ps1 -Target app          # 只更新 App，Bootloader 保持不动
    .\flash.ps1 -SkipBuild -NoRun    # 烧已编译的 hex，烧完不复位

.NOTES
    需要：Keil MDK（UV4.exe）+ J-Link 驱动 + 板子上电、J-Link 已连 SWD。
#>
[CmdletBinding()]
param(
    [ValidateSet('all', 'boot', 'app')]
    [string]$Target = 'all',

    [string]$JLinkPath,

    [switch]$SkipBuild,

    [switch]$Fast,

    [switch]$NoRun,

    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

# 统一错误出口：只打印一行可读的中文原因，不刷 PowerShell 堆栈（面向非专业用户）
trap {
    Write-Host ''
    Write-Host ('[错误] ' + $_.Exception.Message) -ForegroundColor Red
    Write-Host ''
    exit 1
}

$Root = Split-Path -Parent $PSScriptRoot

# ============================ 工程定义（地址与分区文档一致） ============================
$Projects = [ordered]@{
    boot = [pscustomobject]@{
        Title      = 'Bootloader'
        SrcDir     = Join-Path $Root 'STM32\BodyLoader'
        MirrorDir  = Join-Path $env:TEMP 'BodyLoaderBuild'
        ProjName   = 'MDK-ARM\BodyLoader.uvprojx'
        HexRel     = 'MDK-ARM\BodyLoader\BodyLoader.hex'
        ExpectBase = 0x0800            # hex 扩展地址记录期望值
        EraseStart = 0x08000000
        EraseEnd   = 0x0801FFFF
        SectorDesc = 'Sector 0-4 (128KB)'
    }
    app = [pscustomobject]@{
        Title      = 'App'
        SrcDir     = Join-Path $Root 'STM32\BodyCtrl'
        MirrorDir  = Join-Path $env:TEMP 'BodyCtrlBuild'
        ProjName   = 'MDK-ARM\BodyCtrl.uvprojx'
        HexRel     = 'MDK-ARM\BodyCtrl\BodyCtrl.hex'
        ExpectBase = 0x0802
        EraseStart = 0x08020000
        EraseEnd   = 0x080FFFFF
        SectorDesc = 'Sector 5-11 (896KB)'
    }
}

$Order = @()
if ($Target -eq 'all' -or $Target -eq 'boot') { $Order += 'boot' }
if ($Target -eq 'all' -or $Target -eq 'app')  { $Order += 'app' }

# ============================ 工具定位 ============================

function Find-JLinkExe {
    if ($JLinkPath) {
        if (-not (Test-Path -LiteralPath $JLinkPath)) {
            throw "指定的 JLink.exe 不存在：$JLinkPath"
        }
        return (Resolve-Path -LiteralPath $JLinkPath).Path
    }
    $fixed = @(
        'D:\JLink驱动\JLink_V632i\JLink.exe',      # 本项目此前实测可用的版本，优先
        'E:\Keil_v5\ARM\Segger\JLink.exe',
        'C:\Keil_v5\ARM\Segger\JLink.exe',
        'D:\Keil_v5\ARM\Segger\JLink.exe',
        'C:\Program Files\SEGGER\JLink\JLink.exe',
        'C:\Program Files (x86)\SEGGER\JLink\JLink.exe'
    )
    foreach ($p in $fixed) {
        if (Test-Path -LiteralPath $p) { return $p }
    }
    # SEGGER 安装目录可能带版本号后缀
    foreach ($base in @('C:\Program Files\SEGGER', 'C:\Program Files (x86)\SEGGER')) {
        if (Test-Path -LiteralPath $base) {
            $hit = Get-ChildItem -LiteralPath $base -Directory -ErrorAction SilentlyContinue |
                   Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'JLink.exe') } |
                   Sort-Object Name -Descending | Select-Object -First 1
            if ($hit) { return (Join-Path $hit.FullName 'JLink.exe') }
        }
    }
    $cmd = Get-Command 'JLink.exe' -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    throw '未找到 JLink.exe。请安装 SEGGER J-Link 软件，或用 -JLinkPath 指定路径。'
}

function Find-Uv4Exe {
    $fixed = @(
        'E:\Keil_v5\UV4\UV4.exe',
        'C:\Keil_v5\UV4\UV4.exe',
        'D:\Keil_v5\UV4\UV4.exe',
        'C:\Program Files\Keil_v5\UV4\UV4.exe',
        'C:\Program Files (x86)\Keil_v5\UV4\UV4.exe'
    )
    foreach ($p in $fixed) {
        if (Test-Path -LiteralPath $p) { return $p }
    }
    throw '未找到 UV4.exe（Keil MDK）。请确认 Keil 安装路径，或直接用 -SkipBuild 烧已编译好的 hex。'
}

# UV4 返回码：0=0错0警 1=仅警告 >=2=有错误
function Invoke-KeilBuild {
    param([pscustomobject]$Info, [string]$Uv4)

    Write-Host ("[编译] {0} ..." -f $Info.Title) -ForegroundColor Cyan

    # 1) 同步到 ASCII 镜像目录（中文路径下 UV4 命令行会失败）
    $null = New-Item -ItemType Directory -Force -Path $Info.MirrorDir
    & robocopy $Info.SrcDir $Info.MirrorDir /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) {
        throw ("robocopy 失败（exit={0}）：{1}" -f $LASTEXITCODE, $Info.SrcDir)
    }

    # 2) 调用 Keil 命令行编译
    $proj = Join-Path $Info.MirrorDir $Info.ProjName
    $log  = Join-Path (Split-Path -Parent $proj) 'flash_build.log'
    $mode = '-b'
    if (-not $Fast) { $mode = '-r' }        # 默认全量重建，避免漏编

    $p = Start-Process -FilePath $Uv4 `
                       -ArgumentList @($mode, "`"$proj`"", '-j0', '-o', "`"$log`"") `
                       -WorkingDirectory $Info.MirrorDir -Wait -PassThru -NoNewWindow
    $code = $p.ExitCode
    if ($code -ge 2) {
        if (Test-Path -LiteralPath $log) {
            Write-Host '----- 编译日志末尾 -----' -ForegroundColor DarkYellow
            Get-Content -LiteralPath $log -Tail 20 | ForEach-Object { Write-Host $_ }
            Write-Host '------------------------' -ForegroundColor DarkYellow
        }
        throw ("{0} 编译失败（UV4 exit={1}，>=2 表示有错误）" -f $Info.Title, $code)
    }
    if ($code -eq 1) {
        Write-Host ("[编译] {0} 完成（有警告，exit=1）" -f $Info.Title) -ForegroundColor Yellow
    } else {
        Write-Host ("[编译] {0} 完成（0 错 0 警）" -f $Info.Title) -ForegroundColor Green
    }

    # 3) hex 同步回工程留档
    $srcHex = Join-Path $Info.MirrorDir $Info.HexRel
    $dstHex = Join-Path $Info.SrcDir $Info.HexRel
    if (-not (Test-Path -LiteralPath $srcHex)) {
        throw ("编译成功但未生成 hex：{0}（检查工程 Options->Output 是否勾选 Create HEX File）" -f $srcHex)
    }
    $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstHex)
    Copy-Item -LiteralPath $srcHex -Destination $dstHex -Force
    Write-Host ("[产物] {0} -> {1}" -f $srcHex, $dstHex) -ForegroundColor DarkGray
}

# 读 Intel HEX 的扩展线性地址记录（第 2 条 :02000004xxxx）
# 返回 0x0800 表示装载基址 0x08000000，0x0802 表示 0x08020000
function Get-HexBase {
    param([string]$Path)
    $head = Get-Content -LiteralPath $Path -TotalCount 5
    foreach ($line in $head) {
        if ($line -match '^:02000004([0-9A-Fa-f]{4})') {
            return [Convert]::ToInt32($Matches[1], 16)
        }
    }
    return -1
}

function Resolve-HexPath {
    param([pscustomobject]$Info)
    $archived = Join-Path $Info.SrcDir $Info.HexRel
    $mirrored = Join-Path $Info.MirrorDir $Info.HexRel
    if (Test-Path -LiteralPath $archived) { return $archived }
    if (Test-Path -LiteralPath $mirrored) { return $mirrored }
    throw ("未找到 {0} 的 hex。请去掉 -SkipBuild 重新编译，或先在 Keil 里编译一次。" -f $Info.Title)
}

# ============================ 主流程 ============================

Write-Host ''
Write-Host '==============================================' -ForegroundColor White
Write-Host '  车身控制器台架 - J-Link 双镜像烧录' -ForegroundColor White
Write-Host ('  目标: {0}' -f $Target) -ForegroundColor White
Write-Host '==============================================' -ForegroundColor White

$jlink = Find-JLinkExe
Write-Host ("J-Link : {0}" -f $jlink) -ForegroundColor DarkGray

# ---- 1) 编译 ----
if (-not $SkipBuild) {
    $uv4 = Find-Uv4Exe
    Write-Host ("UV4    : {0}" -f $uv4) -ForegroundColor DarkGray
    foreach ($k in $Order) { Invoke-KeilBuild -Info $Projects[$k] -Uv4 $uv4 }
} else {
    Write-Host '[编译] 已跳过（-SkipBuild），使用工程内留档 hex' -ForegroundColor Yellow
}

# ---- 2) hex 地址校验（防止把 App 烧到 0x08000000 这类致命错误） ----
Write-Host ''
Write-Host '[校验] 镜像装载地址' -ForegroundColor Cyan
$hexUsed = @{}
foreach ($k in $Order) {
    $info = $Projects[$k]
    $hex = Resolve-HexPath -Info $info
    $base = Get-HexBase -Path $hex
    if ($base -ne $info.ExpectBase) {
        throw ("{0} 装载地址校验失败：hex 基址 0x{1:X4}0000，期望 0x{2:X4}0000（文件 {3}）。" -f `
               $info.Title, $base, $info.ExpectBase, $hex)
    }
    $sizeKB = [math]::Round((Get-Item -LiteralPath $hex).Length / 1KB, 1)
    Write-Host ("  {0,-10} 0x{1:X4}0000  OK  ({2} KB, 修改 {3})" -f `
                $info.Title, $base, $sizeKB, (Get-Item -LiteralPath $hex).LastWriteTime.ToString('MM-dd HH:mm')) `
                -ForegroundColor Green
    $hexUsed[$k] = $hex
}

# ---- 3) 生成 J-Link 命令脚本 ----
# 注意：J-Link V6.x 对含中文的路径读取不可靠（其日志按 ANSI 记录，中文会乱码），
# 因此烧录前把 hex 统一暂存到 %TEMP% 的纯 ASCII 路径，loadfile 只引用该路径。
$jlinkScript = Join-Path $env:TEMP 'bcm_flash.jlink'
$cmdLines = New-Object System.Collections.Generic.List[string]
# 与项目此前实测可用的烧录脚本保持一致：si/speed/device/connect/h 显式声明
$cmdLines.Add('si SWD')
$cmdLines.Add('speed 4000')
$cmdLines.Add('device STM32F407ZG')
$cmdLines.Add('connect')
$cmdLines.Add('h')          # 连接后先 halt，避免运行中写 Flash
foreach ($k in $Order) {
    $info = $Projects[$k]
    $stageHex = Join-Path $env:TEMP ('bcm_flash_{0}.hex' -f $k)
    Copy-Item -LiteralPath $hexUsed[$k] -Destination $stageHex -Force
    $cmdLines.Add(('# {0} -> 0x{1:X8}（由 loadfile 自动擦除受影响扇区）' -f $info.Title, $info.EraseStart))
    $cmdLines.Add(('loadfile "{0}"' -f $stageHex))
}
if (-not $NoRun) {
    $cmdLines.Add('r')      # 复位
    $cmdLines.Add('g')      # 运行
}
$cmdLines.Add('qc')         # 退出并关闭 J-Link 会话
Set-Content -LiteralPath $jlinkScript -Value $cmdLines -Encoding ASCII

Write-Host ''
Write-Host '[脚本] J-Link 命令序列' -ForegroundColor Cyan
foreach ($l in $cmdLines) { Write-Host ("  {0}" -f $l) -ForegroundColor DarkGray }

if ($DryRun) {
    Write-Host ''
    Write-Host '[DryRun] 未连接板子，脚本已生成：' -ForegroundColor Yellow
    Write-Host ("         {0}" -f $jlinkScript) -ForegroundColor Yellow
    exit 0
}

# ---- 4) 执行烧录 ----
Write-Host ''
Write-Host '[烧录] 连接 J-Link ...' -ForegroundColor Cyan
# 不要加 -ExitOnError：本项目此前实测该参数会把"JLink 写自身日志失败"误报成烧录失败
$jlinkArgs = @('-CommandFile', "`"$jlinkScript`"")
$out = & $jlink @jlinkArgs 2>&1 | Out-String
$ex = $LASTEXITCODE
$outFile = Join-Path $env:TEMP 'bcm_flash_jlink.log'
Set-Content -LiteralPath $outFile -Value $out -Encoding UTF8

# 关键行回显（Sector/Programming/Verifying/ERROR 等）
($out -split "`r?`n") | Where-Object {
    $_ -match '(?i)(sector|programming|verifying|erase|error|fail|could not|script processing|reset|connected|O\.K\.)'
} | ForEach-Object { Write-Host ('  ' + $_) -ForegroundColor DarkGray }

$failed = $false
if ($ex -ne 0) { $failed = $true }
if ($out -match '(?im)^\s*ERROR') { $failed = $true }
if ($out -match '(?im)(could not connect|failed to|not connected|cannot connect)') { $failed = $true }

Write-Host ''
if ($failed) {
    Write-Host '[失败] 烧录未完成。排查顺序：' -ForegroundColor Red
    Write-Host '  1) 板子是否上电、J-Link 的 SWD 线（SWDIO/SWCLK/GND）是否接好' -ForegroundColor Red
    Write-Host '  2) 是否被读保护（Debug->Connect 会报错），需先解除保护' -ForegroundColor Red
    Write-Host ('  3) 完整日志：{0}' -f $outFile) -ForegroundColor Red
    exit 1
}

Write-Host '==============================================' -ForegroundColor Green
Write-Host '  烧录成功' -ForegroundColor Green
Write-Host '==============================================' -ForegroundColor Green
Write-Host ('  日志: {0}' -f $outFile) -ForegroundColor DarkGray
if (-not $NoRun) {
    Write-Host '  已复位运行：Bootloader 会校验元数据后跳转 App。' -ForegroundColor Gray
}
Write-Host '  上电后可用 RTT Viewer 观察 [BOOT]/[OTA]/[CAN] 打印。' -ForegroundColor Gray
Write-Host ''
