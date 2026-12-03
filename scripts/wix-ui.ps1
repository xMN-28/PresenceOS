param(
    [Parameter(Mandatory)][string]$Stage,
    [Parameter(Mandatory)][string]$Output
)
$ErrorActionPreference = 'Stop'
$ns = 'http://schemas.microsoft.com/wix/2006/wi'
$hash = [Security.Cryptography.SHA256]::Create()
$ids = [Collections.Generic.List[string]]::new()
function New-Id([string]$prefix, [string]$relative) {
    $bytes = $hash.ComputeHash([Text.Encoding]::UTF8.GetBytes($relative))
    return $prefix + [BitConverter]::ToString($bytes, 0, 16).Replace('-', '')
}
$settings = [Xml.XmlWriterSettings]::new()
$settings.Indent = $true
$xml = [Xml.XmlWriter]::Create($Output, $settings)
function Write-Directory([string]$path, [string]$relative, [string]$directoryId) {
    $component = New-Id 'UiComponent' $relative
    $ids.Add($component)
    [byte[]]$guidBytes = $hash.ComputeHash([Text.Encoding]::UTF8.GetBytes("PresenceOS.UI/$relative"))[0..15]
    $xml.WriteStartElement('Component', $ns)
    $xml.WriteAttributeString('Id', $component)
    $xml.WriteAttributeString('Guid', [Guid]::new($guidBytes).ToString())
    $xml.WriteAttributeString('Win64', 'yes')
    $xml.WriteStartElement('RegistryValue', $ns)
    $xml.WriteAttributeString('Root', 'HKCU')
    $xml.WriteAttributeString('Key', 'Software\PresenceOS\Installer\Fluent')
    $xml.WriteAttributeString('Name', $component)
    $xml.WriteAttributeString('Type', 'integer')
    $xml.WriteAttributeString('Value', '1')
    $xml.WriteAttributeString('KeyPath', 'yes')
    $xml.WriteEndElement()
    foreach ($file in Get-ChildItem -LiteralPath $path -File | Sort-Object Name) {
        if ($file.Extension -eq '.pdb') { continue }
        $xml.WriteStartElement('File', $ns)
        $xml.WriteAttributeString('Id', (New-Id 'UiFile' "$relative/$($file.Name)"))
        $xml.WriteAttributeString('Source', $file.FullName)
        $version = [Diagnostics.FileVersionInfo]::GetVersionInfo($file.FullName)
        if ($version.FileVersion) {
            $xml.WriteAttributeString('DefaultVersion',
                "$($version.FileMajorPart).$($version.FileMinorPart).$($version.FileBuildPart).$($version.FilePrivatePart)")
            $xml.WriteAttributeString('DefaultLanguage', '0')
        }
        $xml.WriteEndElement()
    }
    $xml.WriteStartElement('RemoveFolder', $ns)
    $xml.WriteAttributeString('Id', "Remove$directoryId")
    $xml.WriteAttributeString('On', 'uninstall')
    $xml.WriteEndElement()
    $xml.WriteEndElement()
    foreach ($child in Get-ChildItem -LiteralPath $path -Directory | Sort-Object Name) {
        $relativeChild = "$relative/$($child.Name)"
        $id = New-Id 'UiDir' $relativeChild
        $xml.WriteStartElement('Directory', $ns)
        $xml.WriteAttributeString('Id', $id)
        $xml.WriteAttributeString('Name', $child.Name)
        Write-Directory $child.FullName $relativeChild $id
        $xml.WriteEndElement()
    }
}
try {
    $xml.WriteStartDocument()
    $xml.WriteStartElement('Wix', $ns)
    $xml.WriteStartElement('Fragment', $ns)
    $xml.WriteStartElement('DirectoryRef', $ns)
    $xml.WriteAttributeString('Id', 'FluentDir')
    Write-Directory (Resolve-Path -LiteralPath $Stage).Path 'fluent' 'FluentDir'
    $xml.WriteEndElement()
    $xml.WriteStartElement('ComponentGroup', $ns)
    $xml.WriteAttributeString('Id', 'FluentUi')
    foreach ($id in $ids) {
        $xml.WriteStartElement('ComponentRef', $ns)
        $xml.WriteAttributeString('Id', $id)
        $xml.WriteEndElement()
    }
    $xml.WriteEndElement()
    $xml.WriteEndElement()
    $xml.WriteEndElement()
    $xml.WriteEndDocument()
} finally {
    $xml.Dispose()
    $hash.Dispose()
}
