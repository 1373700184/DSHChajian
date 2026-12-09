# UIAutomation bridge for DeepSeek Harness

Build the native Win32 bridge, then copy the generated executable beside this plugin. It links only against Windows system libraries (`UIAutomationCore`, `Ole32`, and `OleAut32`); it does not bundle or require .NET:

```powershell
cmake -S ..\..\native-uia-bridge -B ..\..\native-uia-bridge\build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build ..\..\native-uia-bridge\build
Copy-Item ..\..\native-uia-bridge\build\UiaBridge.exe .\bin\UiaBridge.exe
```

Install Visual Studio Build Tools with **Desktop development with C++** (or MSVC Build Tools and the Windows 10/11 SDK) before running the build. Alternatively set `UIA_BRIDGE_PATH` to the absolute executable path. Start DeepSeek Harness with this directory's `cordis.yml` as a patch.

## Chromium / Electron pages

The `cdp_*` tools use the Chrome DevTools Protocol (CDP), not UI Automation. Start the target Chromium/Electron program with a local debugging port, for example:

```powershell
& 'C:\path\to\YourElectronApp.exe' --remote-debugging-port=9222
```

Then call `cdp_list_targets`, pass its `targetId` to `cdp_query`, `cdp_click`, or `cdp_set_text`, and use CSS selectors for page elements. The default is port 9222; set `CHROME_DEBUG_PORT` to use another port. CDP grants full access to the page, so bind debugging only to localhost and do not expose the port on a network.
