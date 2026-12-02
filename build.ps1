$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Set-Location -LiteralPath $PSScriptRoot

function Write-Step([string]$Message) { Write-Host "[AutoGD] $Message" -ForegroundColor Cyan }
function Write-Ok([string]$Message) { Write-Host "[AutoGD] $Message" -ForegroundColor Green }
function Write-Warn([string]$Message) { Write-Host "[AutoGD] $Message" -ForegroundColor Yellow }

function Refresh-Environment {
    $machinePath = [Environment]::GetEnvironmentVariable('Path', 'Machine')
    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    $env:Path = (($machinePath, $userPath | Where-Object { -not [string]::IsNullOrWhiteSpace($_) }) -join ';')

    $userSdk = [Environment]::GetEnvironmentVariable('GEODE_SDK', 'User')
    $machineSdk = [Environment]::GetEnvironmentVariable('GEODE_SDK', 'Machine')
    if (-not [string]::IsNullOrWhiteSpace($userSdk)) { $env:GEODE_SDK = $userSdk }
    elseif (-not [string]::IsNullOrWhiteSpace($machineSdk)) { $env:GEODE_SDK = $machineSdk }
}

function Find-Exe([string]$Name, [string[]]$ExtraPaths = @()) {
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }
    foreach ($candidate in $ExtraPaths) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) { return $candidate }
    }
    return $null
}

function Invoke-WingetInstall([string]$PackageId, [string]$DisplayName, [string]$ExtraArgs = '') {
    $winget = Find-Exe 'winget.exe'
    if (-not $winget) { $winget = Find-Exe 'winget' }
    if (-not $winget) {
        throw "Не найден WinGet. Установи 'App Installer' из Microsoft Store, затем запусти build.bat снова."
    }

    Write-Step "Устанавливаю $DisplayName через официальный WinGet ($PackageId)..."
    # Keep native WinGet output visible, but do not let it become the function's
    # return value. Otherwise callers that assign Ensure-GeodeCli/Ensure-Command
    # receive the whole installation transcript instead of the executable path.
    $wingetArgs = @('install', '--exact', '--id', $PackageId, '--accept-package-agreements', '--accept-source-agreements')
    if ($ExtraArgs) { $wingetArgs += @('--override', $ExtraArgs) }
    $wingetOutput = & $winget @wingetArgs 2>&1
    $wingetExitCode = $LASTEXITCODE
    foreach ($line in $wingetOutput) { Write-Host $line }
    if ($wingetExitCode -ne 0) { throw "WinGet не смог установить $DisplayName (код $wingetExitCode)." }
    Refresh-Environment
}

function Ensure-Command([string]$CommandName, [string]$PackageId, [string]$DisplayName, [string[]]$ExtraPaths = @()) {
    $exe = Find-Exe $CommandName $ExtraPaths
    if ($exe) { return $exe }
    Invoke-WingetInstall $PackageId $DisplayName
    $exe = Find-Exe $CommandName $ExtraPaths
    if (-not $exe) {
        throw "$DisplayName установлен, но команда '$CommandName' пока не видна. Закрой это окно, открой его заново и снова запусти build.bat."
    }
    return $exe
}

function Ensure-GeodeCli {
    $extra = @(
        (Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Links\geode.exe'),
        (Join-Path $env:USERPROFILE 'scoop\shims\geode.exe'),
        (Join-Path $env:LOCALAPPDATA 'Programs\GeodeCLI\geode.exe')
    )
    $exe = Find-Exe 'geode.exe' $extra
    if (-not $exe) { $exe = Find-Exe 'geode' $extra }

    if (-not $exe) {
        Invoke-WingetInstall 'GeodeSDK.GeodeCLI' 'Geode CLI'
        $exe = Find-Exe 'geode.exe' $extra
        if (-not $exe) { $exe = Find-Exe 'geode' $extra }
    }

    if (-not $exe) {
        $packages = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages'
        if (Test-Path -LiteralPath $packages) {
            $found = Get-ChildItem -LiteralPath $packages -Filter 'geode.exe' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($found) { $exe = $found.FullName }
        }
    }
    if (-not $exe) { throw 'Geode CLI всё ещё не найден после установки. Перезапусти Windows Terminal и повтори запуск.' }
    return $exe
}

function Ensure-VSBuildTools {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) {
        Invoke-WingetInstall 'Microsoft.VisualStudio.2022.BuildTools' 'Visual Studio 2022 Build Tools (C++ toolchain)' '--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'
    }

    if (Test-Path -LiteralPath $vswhere) {
        $vc = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($vc) { return }
        $anyVs = & $vswhere -latest -products '*' -property installationPath 2>$null
        $setup = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\setup.exe'
        if ($anyVs -and (Test-Path -LiteralPath $setup)) {
            Write-Step 'Добавляю C++ workload в существующую Visual Studio...'
            & $setup modify --installPath "$($anyVs | Select-Object -First 1)" --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --passive --norestart
            if ($LASTEXITCODE -ne 0) { throw 'Не удалось добавить C++ workload. Открой Visual Studio Installer и установи Desktop development with C++.' }
        }
    }

    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Не найден Visual Studio Build Tools. Установи Visual Studio 2022 Build Tools с workload Desktop development with C++, затем снова запусти build.bat.' }
    $vc = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
    if (-not $vc) { throw 'Для сборки нужен C++ workload. Открой Visual Studio Installer → Modify → Desktop development with C++ и установи MSVC x64/x86 + Windows SDK.' }
}

try {
    Write-Step 'AutoGD — сборка собственного мода для Geometry Dash 2.2091 / Geode 6'

    $geode = Ensure-GeodeCli
    Write-Ok "Geode CLI найден: $geode"
    & $geode --version
    if ($LASTEXITCODE -ne 0) { throw 'Geode CLI найден, но не запускается.' }

    # CMake 3.29+ is required by the current Geode SDK toolchain documentation.
    $cmake = Ensure-Command 'cmake.exe' 'Kitware.CMake' 'CMake'
    $git = Ensure-Command 'git.exe' 'Git.Git' 'Git'
    $ninja = Ensure-Command 'ninja.exe' 'Ninja-build.Ninja' 'Ninja'
    $llvmBin = Join-Path $env:ProgramFiles 'LLVM\bin'
    if (Test-Path -LiteralPath $llvmBin) { $env:Path = "$llvmBin;$env:Path" }
    $clang = Ensure-Command 'clang.exe' 'LLVM.LLVM' 'LLVM/Clang' @((Join-Path $env:ProgramFiles 'LLVM\bin\clang.exe'))
    $clangxx = Find-Exe 'clang++.exe' @((Join-Path $env:ProgramFiles 'LLVM\bin\clang++.exe'))
    if (-not $clangxx) { throw 'Не найден clang++.exe после установки LLVM. Перезапусти терминал и повтори сборку.' }

    $cmakeVersionText = (& $cmake --version | Select-Object -First 1)
    if ($cmakeVersionText -notmatch '([0-9]+\.[0-9]+\.[0-9]+)') { throw 'Не удалось определить версию CMake.' }
    $cmakeVersion = [version]$Matches[1]
    if ($cmakeVersion -lt [version]'3.29.0') {
        Write-Warn "Обнаружен CMake $cmakeVersion; нужен 3.29+. Обновляю..."
        $winget = Find-Exe 'winget.exe'
        if (-not $winget) { $winget = Find-Exe 'winget' }
        & $winget upgrade --exact --id Kitware.CMake --accept-package-agreements --accept-source-agreements
        if ($LASTEXITCODE -ne 0) { throw 'Не удалось обновить CMake до 3.29+. Обнови Kitware.CMake через WinGet.' }
        Refresh-Environment
        $cmake = Ensure-Command 'cmake.exe' 'Kitware.CMake' 'CMake'
    }

    Ensure-VSBuildTools

    Refresh-Environment
    $sdk = $env:GEODE_SDK
    if ([string]::IsNullOrWhiteSpace($sdk) -or -not (Test-Path -LiteralPath $sdk -PathType Container)) {
        Write-Step 'Geode SDK не найден. Запускаю официальную установку SDK...'
        & $geode sdk install
        if ($LASTEXITCODE -ne 0) { throw 'Команда geode sdk install завершилась с ошибкой.' }
        Refresh-Environment
        $sdk = $env:GEODE_SDK
    }
    if ([string]::IsNullOrWhiteSpace($sdk) -or -not (Test-Path -LiteralPath $sdk -PathType Container)) {
        throw 'CLI установил SDK, но GEODE_SDK не обнаружен в переменных среды. Закрой терминал и запусти build.bat ещё раз.'
    }
    $env:GEODE_SDK = $sdk
    Write-Ok "Geode SDK: $sdk"

    Write-Step 'Проверяю предварительно собранные библиотеки Geode...'
    & $geode sdk install-binaries
    if ($LASTEXITCODE -ne 0) { throw 'Не удалось установить prebuilt Geode SDK binaries.' }

    Write-Step 'Запускаю сборку AutoGD...'
    & $geode build
    if ($LASTEXITCODE -ne 0) { throw "Сборка AutoGD завершилась с кодом $LASTEXITCODE. Выше находится вывод компилятора." }

    Write-Ok 'Команда сборки завершилась успешно.'
    Write-Host 'Пакет .geode должен находиться в папке build проекта. Проверь вывод Geode CLI выше.' -ForegroundColor Green
    Write-Host 'Мод AutoGD не загружает и не устанавливает чужие .geode-файлы.' -ForegroundColor Green
}
catch {
    Write-Host ''
    Write-Host "[AutoGD] ОШИБКА: $($_.Exception.Message)" -ForegroundColor Red
    Write-Host 'Исходники проекта не удалялись и не заменялись.' -ForegroundColor Yellow
    Write-Host 'Проверь вывод сборки или запусти ручную сборку через GitHub Actions.' -ForegroundColor Yellow
    $global:LASTEXITCODE = 1
}

Write-Host ''
Read-Host 'Нажми Enter, чтобы закрыть окно' | Out-Null
if ($global:LASTEXITCODE -eq 1) { exit 1 }
exit 0
