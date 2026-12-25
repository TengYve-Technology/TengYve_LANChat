netsh advfirewall firewall delete rule name="LanChat UDP 11454"
netsh advfirewall firewall delete rule name="LanChat TCP 45679"
netsh advfirewall firewall add rule name="LanChat UDP 11454" dir=in action=allow protocol=UDP localport=11454 profile=any
netsh advfirewall firewall add rule name="LanChat TCP 45679" dir=in action=allow protocol=TCP localport=45679 profile=any

pause

del /q "*.dat"

rmdir /s /q "webview_data"
rmdir /s /q "webview_toasts"
pause