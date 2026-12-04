$devices = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
    Where-Object InstanceId -like 'USB\VID_303A&PID_1001*'

function Get-UsbParent($device) {
    $parent = Get-PnpDeviceProperty -InstanceId $device.InstanceId -KeyName 'DEVPKEY_Device_Parent' -ErrorAction SilentlyContinue
    $parent.Data
}

$debugParents = $devices |
    Where-Object { $_.Class -eq 'USBDevice' -and $_.InstanceId -like '*&MI_02\*' } |
    ForEach-Object { Get-UsbParent $_ }

foreach ($device in $devices) {
    if ($device.Class -ne 'Ports' -or $device.FriendlyName -notmatch '\((COM\d+)\)') {
        continue
    }
    $port = $Matches[1]
    if ($device.InstanceId -like 'USB\VID_303A&PID_1001\*' -or
        ($device.InstanceId -like '*&MI_00\*' -and (Get-UsbParent $device) -in $debugParents)) {
        $port
        break
    }
}
