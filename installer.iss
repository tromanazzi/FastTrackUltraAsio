; Inno Setup 6. Put the files listed below in .\dist before compiling.
[Setup]
AppName=FTU Open ASIO
AppVersion=0.1.0
DefaultDirName={autopf}\FTU Open ASIO
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputBaseFilename=ftu-open-asio-setup
LicenseFile=LICENSE

[Files]
Source: "dist\ftu_asio.dll"; DestDir: "{app}"; Flags: regserver
Source: "dist\libusbK.dll"; DestDir: "{app}"
Source: "dist\Windows.Devices.Midi2.dll"; DestDir: "{app}"
Source: "dist\wdi-simple.exe"; DestDir: "{app}"; Flags: skipifsourcedoesntexist

[Run]
Filename: "{app}\wdi-simple.exe"; Parameters: "--vid 0x0763 --pid 0x2080 --iid 0 --type 2 --name ""Fast Track Ultra"""; StatusMsg: "Installing the libusbK driver (connect and switch on the card)..."; Flags: waituntilterminated skipifdoesntexist
