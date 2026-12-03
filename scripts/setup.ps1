param([string]$SevenZip)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$deps = Join-Path $root '.deps'
$models = Join-Path $root 'models'
New-Item -ItemType Directory -Force $deps, $models | Out-Null

function Get-VerifiedFile([string]$Url, [string]$Destination, [string]$Sha256) {
    if ((Test-Path -LiteralPath $Destination) -and
        (Get-FileHash -LiteralPath $Destination).Hash -eq $Sha256) { return }
    $temporary = "$Destination.download"
    & curl.exe --fail --silent --show-error --location --retry 2 --output $temporary $Url
    if ($LASTEXITCODE -ne 0 -or (Get-FileHash -LiteralPath $temporary).Hash -ne $Sha256) {
        throw "Download or integrity check failed for $Url"
    }
    Move-Item -LiteralPath $temporary -Destination $Destination -Force
}

$opencv = Join-Path $deps 'opencv-4.13.0-windows.exe'
$opencvHash = 'F0E98C302464D6860777A7015065E11B9B271B5394E6BA92663F0CF1FC303F2C'
$opencvStamp = Join-Path $deps 'opencv-4.13.0.sha256'
if (!(Test-Path (Join-Path $deps 'opencv/build/OpenCVConfig.cmake')) -or
    !(Test-Path $opencvStamp) -or (Get-Content $opencvStamp -Raw).Trim() -ne $opencvHash) {
    if (!$SevenZip) {
        $available = Get-Command 7z.exe -ErrorAction SilentlyContinue
        $SevenZip = if ($available) { $available.Source } else { "$env:ProgramFiles/7-Zip/7z.exe" }
    }
    if (!(Test-Path -LiteralPath $SevenZip)) { throw 'Install 7-Zip or pass -SevenZip with the path to 7z.exe.' }
    Get-VerifiedFile 'https://github.com/opencv/opencv/releases/download/4.13.0/opencv-4.13.0-windows.exe' $opencv $opencvHash
    & $SevenZip x $opencv "-o$deps" '-y' '-bso0' '-bsp0'
    if ($LASTEXITCODE -ne 0) { throw 'OpenCV extraction failed.' }
    Set-Content -LiteralPath $opencvStamp -Value $opencvHash
}

$wix = Join-Path $deps 'wix314-binaries.zip'
$wixHash = '6AC824E1642D6F7277D0ED7EA09411A508F6116BA6FAE0AA5F2C7DAA2FF43D31'
Get-VerifiedFile 'https://github.com/wixtoolset/wix3/releases/download/wix3141rtm/wix314-binaries.zip' $wix $wixHash
$wixStamp = Join-Path $deps 'wix-3.14.1.sha256'
if (!(Test-Path (Join-Path $deps 'wix/light.exe')) -or !(Test-Path $wixStamp) -or
    (Get-Content $wixStamp -Raw).Trim() -ne $wixHash) {
    Expand-Archive -LiteralPath $wix -DestinationPath (Join-Path $deps 'wix') -Force
    Set-Content -LiteralPath $wixStamp -Value $wixHash
}

$revision = '48b10fa505aeb51fbd127fc60a5c660040e823b7'
$assets = @(
    @{
        Folder = 'face_detection_yunet'; File = 'face_detection_yunet_2023mar.onnx'
        Model = '8F2383E4DD3CFBB4553EA8718107FC0423210DC964F9F4280604804ED2552FA4'
        License = 'C83B8120C50CCBD4C4F96EDF53141BDD566EBB8F8E9227E415326AA1B1ABA958'
    },
    @{
        Folder = 'face_recognition_sface'; File = 'face_recognition_sface_2021dec_int8.onnx'
        Model = '2B0E941E6F16CC048C20AEE0C8E31F569118F65D702914540F7BFDC14048D78A'
        License = 'CFC7749B96F63BD31C3C42B5C471BF756814053E847C10F3EB003417BC523D30'
    },
    @{
        Folder = 'object_detection_nanodet'; File = 'object_detection_nanodet_2022nov_int8bq.onnx'
        Model = '8A2C877CC6F09E7DFAC7A9066E33EE5AE68DE530B3B994F6EE9125CFF6E34D3F'
        License = 'CFC7749B96F63BD31C3C42B5C471BF756814053E847C10F3EB003417BC523D30'
    }
)
foreach ($asset in $assets) {
    $subpath = "$revision/models/$($asset.Folder)"
    $destination = Join-Path $models $asset.File
    Get-VerifiedFile "https://media.githubusercontent.com/media/opencv/opencv_zoo/$subpath/$($asset.File)" $destination $asset.Model
    Get-VerifiedFile "https://raw.githubusercontent.com/opencv/opencv_zoo/$subpath/LICENSE" "$destination.LICENSE.txt" $asset.License
}

$pad = 'https://storage.openvinotoolkit.org/repositories/open_model_zoo/public/2022.1/anti-spoof-mn3/anti-spoof-mn3.onnx'
Get-VerifiedFile $pad (Join-Path $models 'anti-spoof-mn3.onnx') 'C4C99AF04603B62D7E44F6F4DAEB33E0DAECCC696008C0B1D62F6F5CEBBB3262'
$padLicense = 'https://raw.githubusercontent.com/kprokofi/light-weight-face-anti-spoofing/82a2c26bacff5462c6f9320c34ae0363ccbed497/LICENSE'
Get-VerifiedFile $padLicense (Join-Path $models 'anti-spoof-mn3.onnx.LICENSE.txt') '36BBBE52E0602C3CE36F4ECFD6F8CD7D1AE334217E436ED4692A8DE27E3DE6A8'

$dotnet = Join-Path $deps 'dotnet/dotnet.exe'
if (!(Test-Path -LiteralPath $dotnet) -or !(& $dotnet --list-sdks | Where-Object { $_ -like '8.0.428 *' })) {
    if (!$SevenZip) {
        $available = Get-Command 7z.exe -ErrorAction SilentlyContinue
        $SevenZip = if ($available) { $available.Source } else { "$env:ProgramFiles/7-Zip/7z.exe" }
    }
    if (!(Test-Path -LiteralPath $SevenZip)) { throw '7-Zip is required to extract the pinned .NET SDK.' }
    $archive = Join-Path $deps 'dotnet-sdk.zip'
    $hash = 'CCE1DC5CFB2C5B73DDD9D3658F6009DEB85BE3A58DBEC44A6DFE3910BB32B044AD2FC6BB28C77ADED70C73270A204D207FE790DCB82FFCA6C7B42C1335B51C21'
    if (!(Test-Path -LiteralPath $archive) -or (Get-FileHash -LiteralPath $archive -Algorithm SHA512).Hash -ne $hash) {
        $temporary = "$archive.download"
        & curl.exe --fail --silent --show-error --location --retry 2 --output $temporary 'https://builds.dotnet.microsoft.com/dotnet/Sdk/8.0.428/dotnet-sdk-8.0.428-win-x64.zip'
        if ($LASTEXITCODE -or (Get-FileHash -LiteralPath $temporary -Algorithm SHA512).Hash -ne $hash) {
            throw '.NET SDK download or SHA-512 integrity check failed.'
        }
        Move-Item -LiteralPath $temporary -Destination $archive -Force
    }
    & $SevenZip x $archive "-o$(Join-Path $deps 'dotnet')" '-y' '-bso0' '-bsp0'
    if ($LASTEXITCODE) { throw '.NET SDK extraction failed.' }
}
