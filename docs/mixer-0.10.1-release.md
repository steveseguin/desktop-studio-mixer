# Desktop Studio 0.10.1 for Windows

Windows can now verify **Steve Seguin** as the publisher of both the Desktop Studio application and its installer. Both files are signed and timestamped through Microsoft Azure Artifact Signing. This update keeps the features and show format from [0.10.0](https://github.com/steveseguin/desktop-studio-mixer/releases/tag/v0.10.0).

## Upgrade

Close Studio, including any instance in the system tray. Run **desktop-studio-0.10.1-setup.exe** to upgrade. For a portable copy, extract **desktop-studio-0.10.1-windows-x64.zip** into a new folder and run **desktop-studio.exe**. Keep the other files alongside it.

## Check the publisher

In File Explorer, right-click the installer or the extracted application. Open **Properties → Digital Signatures**, select **Steve Seguin**, then choose **Details**. Windows should report that the signature is OK. A new download can still trigger a [SmartScreen reputation warning](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/smartscreen-reputation).

The shorter download names contain identical files. **SHA256SUMS.txt** lists checksums for all six downloads.
