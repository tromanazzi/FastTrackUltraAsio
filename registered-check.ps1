reg query "HKLM\SOFTWARE\ASIO\FTU Open ASIO"
Get-PnpDevice -PresentOnly | Where-Object InstanceId -match 'VID_0763'