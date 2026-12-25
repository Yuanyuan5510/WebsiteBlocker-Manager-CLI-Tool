param(
    # 待校验的 exe 列表
    [Parameter(Mandatory = $true)][string[]]$Path
)

$ErrorActionPreference = "Stop"

# 校验 exe 是否包含图标（RT_GROUP_ICON / RT_ICON）与版本信息（RT_VERSION）
$probeSource = '[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] public static extern IntPtr LoadLibraryExW(string file, IntPtr reserved, uint flags); [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] public static extern bool EnumResourceNamesW(IntPtr module, IntPtr type, EnumResNameProc callback, IntPtr param); [DllImport("kernel32.dll", SetLastError = true)] public static extern bool FreeLibrary(IntPtr module); public delegate bool EnumResNameProc(IntPtr module, IntPtr type, IntPtr name, IntPtr param); public static int CountResources(IntPtr module, int type) { int count = 0; EnumResourceNamesW(module, (IntPtr)type, delegate(IntPtr m, IntPtr t, IntPtr n, IntPtr p) { count++; return true; }, IntPtr.Zero); return count; }'
Add-Type -Namespace Wbm -Name ResourceProbe -MemberDefinition $probeSource

$RT_ICON = 3
$RT_GROUP_ICON = 14
$RT_VERSION = 16
$LOAD_LIBRARY_AS_DATAFILE = 0x00000002

$failed = 0

foreach ($item in $Path) {
    if (-not (Test-Path -LiteralPath $item)) {
        Write-Host ("[失败] 文件不存在: " + $item) -ForegroundColor Red
        $failed++
        continue
    }

    $full = (Resolve-Path -LiteralPath $item).Path
    $name = Split-Path -Leaf $full
    $problems = @()

    # 版本信息（VERSIONINFO）
    $info = (Get-Item -LiteralPath $full).VersionInfo
    $fields = [ordered]@{
        FileDescription  = $info.FileDescription
        FileVersion      = $info.FileVersion
        ProductName      = $info.ProductName
        OriginalFilename = $info.OriginalFilename
    }
    foreach ($key in $fields.Keys) {
        if ([string]::IsNullOrWhiteSpace($fields[$key])) { $problems += ("缺少版本信息字段 " + $key) }
    }

    # 资源节（图标）
    $module = [Wbm.ResourceProbe]::LoadLibraryExW($full, [IntPtr]::Zero, $LOAD_LIBRARY_AS_DATAFILE)
    if ($module -eq [IntPtr]::Zero) {
        $problems += "无法以资源方式加载文件"
        $iconCount = 0
    } else {
        try {
            $iconCount = [Wbm.ResourceProbe]::CountResources($module, $RT_ICON)
            $groupCount = [Wbm.ResourceProbe]::CountResources($module, $RT_GROUP_ICON)
            $versionCount = [Wbm.ResourceProbe]::CountResources($module, $RT_VERSION)
        } finally {
            [void][Wbm.ResourceProbe]::FreeLibrary($module)
        }
        if ($iconCount -lt 1) { $problems += "缺少图标资源（RT_ICON）" }
        if ($groupCount -lt 1) { $problems += "缺少图标组资源（RT_GROUP_ICON）" }
        if ($versionCount -lt 1) { $problems += "缺少版本信息资源（RT_VERSION）" }
    }

    if ($problems.Count -eq 0) {
        Write-Host ("[通过] " + $name + "  图标 " + $iconCount + " 个 / 版本 " + $fields["FileVersion"] + " / " + $fields["FileDescription"])
    } else {
        $failed++
        Write-Host ("[失败] " + $name) -ForegroundColor Red
        foreach ($problem in $problems) { Write-Host ("       - " + $problem) -ForegroundColor Red }
    }
}

if ($failed -gt 0) {
    throw ("资源校验失败：$failed 个文件不符合要求")
}
Write-Host "资源校验全部通过"
