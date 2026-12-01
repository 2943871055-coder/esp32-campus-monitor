# Manual APK build (no Gradle needed)
# Requires portable JDK17 + Android SDK platform-36 + build-tools 36.0.0
# Usage: powershell -ExecutionPolicy Bypass -File build_apk.ps1
$ErrorActionPreference = "Stop"

$jdk  = "C:\tools\android_toolchain\jdk\jdk-17.0.20.1+1"
$sdk  = "C:\tools\android_toolchain\sdk"
$bt   = Join-Path $sdk "build-tools\36.0.0"
$plat = Join-Path $sdk "platforms\android-36\android.jar"

$proj = $PSScriptRoot
$src  = Join-Path $proj "src"
$res  = Join-Path $proj "res"
$assets = Join-Path $proj "assets"
$out  = Join-Path $proj "build"

$env:JAVA_HOME = $jdk
$env:PATH = (Join-Path $jdk "bin") + ";" + $env:PATH

if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force -Path "$out\gen","$out\classes","$out\dex" | Out-Null

Write-Host "[1/7] aapt2 compile resources"
& "$bt\aapt2.exe" compile --dir $res -o "$out\res.zip"
if ($LASTEXITCODE -ne 0) { throw "aapt2 compile failed" }

# 液态玻璃库（QWEA0/Liquid-Glass-Android AAR）的资源：styleable 属性要合编进资源表
$lgRes = Join-Path $proj "vendor\lg\res"
$hasLg = Test-Path $lgRes
$lgResZip = "$out\lgres.zip"
if ($hasLg) {
    & "$bt\aapt2.exe" compile --dir $lgRes -o $lgResZip
    if ($LASTEXITCODE -ne 0) { throw "aapt2 compile liquidglass res failed" }
}

Write-Host "[2/7] aapt2 link (R.java + resources apk)"
$linkArgs = @("-o", "$out\base.apk", "-I", $plat,
    "--manifest", "$proj\AndroidManifest.xml",
    "-R", "$out\res.zip", "--java", "$out\gen", "-A", $assets, "--auto-add-overlay")
if ($hasLg) { $linkArgs += @("-R", $lgResZip) }
& "$bt\aapt2.exe" link @linkArgs
if ($LASTEXITCODE -ne 0) { throw "aapt2 link failed" }

# 库字节码里引用的是它自己的 R 类（com.example.liquidglass.R），手工构建没有 AGP 做包名
# 重写：用同样的输入再 link 一次，把 R.java 生成到库的包名下，一起编译进 APK。
# 两次输入一致 => 资源 ID 一致 => 库在运行期读到的 attr/styleable ID 与最终资源表完全对应。
if ($hasLg) {
    $genLg = "$out\gen_lg"
    New-Item -ItemType Directory -Force -Path $genLg | Out-Null
    & "$bt\aapt2.exe" link -o "$out\lg_dummy.apk" -I $plat `
        --manifest "$proj\AndroidManifest.xml" `
        -R "$out\res.zip" -R $lgResZip --auto-add-overlay `
        --java $genLg --custom-package com.example.liquidglass
    if ($LASTEXITCODE -ne 0) { throw "aapt2 link (library R) failed" }
    Remove-Item "$out\lg_dummy.apk" -Force
    New-Item -ItemType Directory -Force -Path "$out\gen\com\example\liquidglass" | Out-Null
    Copy-Item "$genLg\com\example\liquidglass\R.java" "$out\gen\com\example\liquidglass\R.java" -Force
}

Write-Host "[3/7] javac"
$files = @()
$files += Get-ChildItem -Path $src -Recurse -Filter *.java | ForEach-Object { $_.FullName }
$files += Get-ChildItem -Path "$out\gen" -Recurse -Filter *.java | ForEach-Object { $_.FullName }
$argFile = "$out\javac.args"
$files | ForEach-Object { '"' + ($_ -replace '\\','/') + '"' } | Set-Content -Path $argFile -Encoding ASCII

# 第三方 jar（Paho MQTT）放在 libs\
$libDir = Join-Path $proj "libs"
$jars = @()
if (Test-Path $libDir) {
    $jars = Get-ChildItem -Path $libDir -Filter *.jar | ForEach-Object { $_.FullName }
}
$cp = $plat
if ($jars.Count -gt 0) { $cp = $plat + ";" + ($jars -join ";") }

& "$jdk\bin\javac.exe" -encoding UTF-8 -source 8 -target 8 `
    -bootclasspath $plat -classpath $cp -d "$out\classes" "@$argFile"
if ($LASTEXITCODE -ne 0) { throw "javac failed" }

Write-Host "[4/7] d8 -> classes.dex"
& "$jdk\bin\jar.exe" cf "$out\classes.jar" -C "$out\classes" .
# 第三方 jar 直接解包并进 classes.jar，避免 d8 多输入的转义问题
if ($jars.Count -gt 0) {
    $libClasses = "$out\libclasses"
    New-Item -ItemType Directory -Force -Path $libClasses | Out-Null
    foreach ($j in $jars) {
        Push-Location $libClasses
        & "$jdk\bin\jar.exe" xf $j
        Pop-Location
    }
    Remove-Item "$libClasses\META-INF" -Recurse -Force -ErrorAction SilentlyContinue
    & "$jdk\bin\jar.exe" uf "$out\classes.jar" -C $libClasses .
}
& "$bt\d8.bat" --release --lib $plat --min-api 33 --output "$out\dex" "$out\classes.jar"
if ($LASTEXITCODE -ne 0) { throw "d8 failed" }

Write-Host "[5/7] pack classes.dex (+ native lib) into apk"
Copy-Item "$out\base.apk" "$out\unsigned.apk" -Force
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::Open("$out\unsigned.apk", 'Update')
[System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
    $zip, "$out\dex\classes.dex", "classes.dex",
    [System.IO.Compression.CompressionLevel]::NoCompression) | Out-Null
# 液态玻璃库的 NEON 模糊 native 库（arm64）。extractNativeLibs 默认 true，
# .so 压缩存放、安装时解出，兼容所有页面大小设置
$so = Join-Path $proj "vendor\lg\jni\arm64-v8a\libnativegauss.so"
if (Test-Path $so) {
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $zip, $so, "lib/arm64-v8a/libnativegauss.so",
        [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
}
$zip.Dispose()

Write-Host "[6/7] zipalign"
& "$bt\zipalign.exe" -p -f 4 "$out\unsigned.apk" "$out\aligned.apk"
if ($LASTEXITCODE -ne 0) { throw "zipalign failed" }

Write-Host "[7/7] sign"
$ks = Join-Path $proj "keystore\esp32ctl.keystore"
New-Item -ItemType Directory -Force -Path (Split-Path $ks) | Out-Null
if (-not (Test-Path $ks)) {
    & "$jdk\bin\keytool.exe" -genkeypair -keystore $ks -alias esp32 `
        -keyalg RSA -keysize 2048 -validity 10000 `
        -storepass esp32ctl -keypass esp32ctl `
        -dname "CN=ESP32 Control, OU=DIY, O=CAMPUS, L=City, C=CN" -noprompt
    if ($LASTEXITCODE -ne 0) { throw "keytool failed" }
}
& "$bt\apksigner.bat" sign --ks $ks --ks-key-alias esp32 `
    --ks-pass pass:esp32ctl --key-pass pass:esp32ctl `
    --out "$proj\ESP32Control.apk" "$out\aligned.apk"
if ($LASTEXITCODE -ne 0) { throw "apksigner sign failed" }

& "$bt\apksigner.bat" verify --print-certs "$proj\ESP32Control.apk"
if ($LASTEXITCODE -ne 0) { throw "apksigner verify failed" }

$apk = Get-Item "$proj\ESP32Control.apk"
$kb = [math]::Round($apk.Length / 1024)
Write-Host "OK: $($apk.FullName)  $kb KB"
