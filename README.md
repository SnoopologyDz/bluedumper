# BlueDumper (Snoopology)

![Snoopology screenshot](shot_flat.png)

BlueDumper (Snoopology) is a native Windows desktop toolkit for Android apps. It connects to BlueStacks or any ADB device, lists installed apps, runs an il2cpp dump, lets you browse types, methods and code, and updates offsets after a game update. The UI uses a frosted-glass look with a D3D11 renderer.

## Features

- Connect to BlueStacks or any ADB device and list installed apps.
- One-click il2cpp dump with a built-in code viewer.
- Offset updater with fingerprint-based matching and a generated report.
- Save, load and manage mappings and fingerprints.
- Glassmorphism UI with blurred desktop backdrop, spring animations and a dark theme.

## Requirements

- Windows 10 or 11, x64.
- BlueStacks (ADB) or another ADB device.
- Runtime tools that are **not** in this repo: place `Il2CppDumper` in `bin\x64\Release\tools\Il2CppDumper\` and a compatible `frida-server` in the tools folder if you need them.
- To build: Visual Studio with the "Desktop development with C++" workload (toolset v143, Windows 10/11 SDK).

## Build

Run `build.bat` in the repo root. It finds MSBuild with `vswhere` and builds Release x64.

Output: `bin\x64\Release\Snoopology.exe`.

You can also open `BlueDumpCpp.sln` in Visual Studio and build the Release x64 configuration.

## Repo layout

```
src/        application source (core, glass UI, graphics, UI views)
vendor/     third-party libraries (ImGui, stb, miniz, nlohmann/json, icons)
data/       fonts and font headers
assets/     icon, logo and HLSL shaders
build.bat   portable build script (Visual Studio / MSBuild)
BlueDumpCpp.sln / BlueDumpCpp.vcxproj   Visual Studio project
ANNOUNCEMENT.md   release announcement text
```

Game dumps, extracted game files, `tools/` binaries and build outputs are not included in this repo.

## Notes

- Use this only for educational purposes and on apps you own or have permission to analyze.
- Do not redistribute game files or dumps made with this tool.
- The tool is provided as is, without warranty.

## Credits

- Dear ImGui — MIT License
- stb — public domain / MIT
- miniz — MIT License
- nlohmann/json — MIT License
- Lucide icons, Font Awesome, Uicons, Sacramento font — see their licenses in `data/`
- Created by poncipp (@pondot) — `github.com/poncippg-spec`

## License

MIT License. See [LICENSE](LICENSE).
