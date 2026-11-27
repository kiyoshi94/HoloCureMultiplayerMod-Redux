# Building v1.4.12-team-preview.3

Unzip `source.zip`. You'll need Visual Studio 2022 Build Tools with the v143 x64 C++ tools and a Windows SDK. The headers and import library are already in the project.

Open PowerShell in the folder containing `tools` and run

```powershell
./tools/build-preview.ps1 -OutputName release-build
```

Look in `local/release-build/bin` for `HolocureMultiplayerMod.dll`. The build writes its checksums to `local/release-build/build-identity.json`. The file of the same name in the release ZIP describes the downloaded DLL.

To package your build with the player guide and source, run

```powershell
python tools/package-preview.py --build release-build --name HoloCureCoop-Custom-Build --release-docs
```

The ZIPs appear in `dist`. Give each package a new name. Packaging checks the source against the build record and requires the normal player build.

For the local two-player tests, the build script accepts `-TestBridge`. Those tests need separate game copies and throwaway profiles. Dependency versions, download links and checksums are in `dependencies.lock.json`.
