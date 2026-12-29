<a name="zh"></a>

**简体中文** · [English](#english)

<p align="center">
  <a href="https://github.com/az20060827/insaniquarium-mod-loader/releases/latest"><img src="https://img.shields.io/badge/release-alpha1-blue" alt="Latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="License: MIT"></a>
  <img src="https://img.shields.io/badge/platform-Windows%2011%20x86-0078D6" alt="Platform: Windows 11 x86">
</p>

# Insaniquarium MOD Loader · 模组加载器

> **Status: α1 测试版，测试平台 Windows 11，支持中文版与英文版。** 请在备份存档后使用。

> **AI 制作：** 本项目的代码由 AI 助手编写，功能构想与测试由 az20060827 完成。使用前请自行评估。

**为《怪怪水族箱 / Insaniquarium》做的通用 MOD 加载器：** 把它改名成 `wsock32.dll` 放进游戏根目录，游戏启动时就会自动加载 `mods\` 下所有含 `mod.dll` 的子文件夹。不需要启动器、不需要手动注入、不改游戏自己的文件；卸载就是删掉放进去的东西。

非官方同人项目。本项目与 PopCap Games、EA 及其授权方无关，也未获其认可。*Insaniquarium* 及其美术、名称和商标归其所有者所有。本项目**不包含任何游戏文件：你需要自己持有正版游戏。**

<p align="center">
  <a href="https://github.com/az20060827/insaniquarium-mod-loader/releases/latest">下载</a> · <a href="#状态">状态</a> · <a href="#获取方式">获取</a> · <a href="#功能列表">功能</a> · <a href="#构建方法">构建</a> · <a href="#工作原理">原理</a> · <a href="#仓库结构">仓库结构</a>
</p>

## 状态

游戏只有中文版（《怪怪水族箱》，`怪怪水族箱.exe`）与英文版（*Insaniquarium*，`Insaniquarium.exe`）两种。测试平台：Windows 11。

| | |
|---|---|
| 中文版《怪怪水族箱》 | 待测 |
| 英文版 *Insaniquarium* | 待测 |
| 自动发现并加载 `mods\*\mod.dll` | 待测 |
| 全屏（F11 / Alt+Enter） | 待测 |
| MOD 列表浮窗 | 待测 |

已知限制：

- α1 测试版：远控软件下 DirectDraw 独占全屏可能黑屏，建议窗口模式。
- 只支持中文版与英文版这两种游戏版本；若直接装其他来源的 `wsock32.dll` 会发生冲突，本加载器需独占该位置。
- 英文版首次启动**不会**自动切全屏（英文版的分页条是弹出层，需保持窗口），中文版首次启动会自动切一次全屏。

## 获取方式

已发布：**[下载最新的 wsock32.dll](https://github.com/az20060827/insaniquarium-mod-loader/releases/latest)**（release 标签 `alpha1`）。也可以[自己构建](#构建方法)。

你需要自己持有的正版 **《怪怪水族箱》中文版或 *Insaniquarium* 英文版**，已安装并至少运行过一次，系统为 Windows 11。

1. 把 `wsock32.dll` 复制到游戏根目录（与 `怪怪水族箱.exe` / `Insaniquarium.exe` 同级）。
2. 把每个 mod 解压到 `mods\<ModFolder>\`，确保里面有 `mod.dll`（和该 mod 自己的 `mod.txt`、`mod.ini` 等）。
3. 从游戏正常启动。加载情况写入 `logs\loader_*.txt`。

```
<游戏目录>\
├─ wsock32.dll          <- 本加载器，必须放在根目录
└─ mods\
   ├─ ModA\mod.dll
   ├─ ModB\mod.dll
   └─ <其他 mod>\mod.dll
```

卸载：删除 `wsock32.dll`（以及不再需要的 `mods\` 文件夹）。

## 运行要求

- 《怪怪水族箱》中文版或 *Insaniquarium* 英文版（游戏只有这两种版本），已安装并运行过。
- Windows 11，x86（32 位）游戏进程。
- 把 `wsock32.dll` 放在游戏根目录（和 exe 同目录）；不需要另外安装其他运行库。

## 联网说明

加载器本身没有任何联网行为：不检查更新、不上报统计、不读取远端配置。它只读写本机的：

- 日志文件（见下节）；
- `fs_config.txt` / `mods\BetterVirtualTank\config.txt`（仅读取其中是否写了 `fullscreen=off`）；
- 各 mod 的 `mod.txt`（读取名字、说明和 GitHub 链接，用于 MOD 列表浮窗）；
- 首次全屏成功后创建的隐藏标记文件 `fs_auto_done`。

唯一会触发外部动作的是：MOD 列表浮窗里点击某一条，会用默认浏览器打开该 mod 的 GitHub 页面（`mod.txt` 里的第一个 http 链接，或加载器自己的发布页）。这由你点击触发，加载器不会主动访问网络。

你的存档、成就和记录不会离开你的电脑。

## 数据存放位置

- 日志：`<游戏目录>\logs\loader_YYYYMMDD_HHMMSS.txt`，每次启动写一个新文件，记录加载了哪些 mod、挂钩状态和全屏事件。 
- 全屏设置：`<游戏目录>\fs_config.txt` 写 `fullscreen=off` 可关闭自动全屏（旧安装也可写在 `mods\BetterVirtualTank\config.txt`）。
- 自动全屏标记：`<游戏目录>\fs_auto_done`（隐藏文件）。
- 不考虑加载器时：各 mod 自己的配置文件在 `mods\<ModFolder>\` 下。

加载器是运行在游戏进程里的程序：只使用你信任的加载器和 mod。

## 功能列表

- **自动发现 MOD**：`mods\<模块>\mod.dll` 每个子文件夹一个 mod，放进去即加载；兼容旧版 `mods\tankmod.dll` 和根目录 `tankmod.dll`。
- **MOD 列表浮窗**：置顶小窗显示 `MOD xN` 徽标，点击展开，条目链接到各 mod 的 GitHub 页面（读自各 mod 的 `mod.txt`）；不 subclass 游戏窗口、不挂钩，避免 wndproc 冲突崩溃。
- **全屏接管**：首次启动按桌面分辨率自动选合法显示模式，修复原版请求不存在的 `640×490` 导致的问题；`F11` / `Alt+Enter` 切换窗口/全屏，退出还原桌面分辨率，全屏时每秒重新校正窗口样式。**不装任何 mod 也能用全屏**，与 mod 组合无关。
- **窗口尺寸约束**：窗口模式下限制窗口范围，避免翻页条等悬浮元素错位。
- **Winsock 代理**：所有 `wsock32` 导出通过 naked jmp 转发到系统的 `ws2_32` / `mswsock`，游戏的网络调用行为原样不变。
- **日志**：每次启动写 `logs\loader_*.txt`。
- **mod 接口**：导出的 `IQModGetFullscreen`、`IQModToggleFullscreen`、`IQModClampWindow`，供其他 mod 查询/切换全屏与窗口约束。

## 构建方法

用 Visual Studio 2022 Build Tools 的 x86 MSVC，在 `src/` 下运行：

```
build_proxy.bat
```

`build_proxy.bat` 生成 `wsock32.dll`。它固定使用以下工具链，路径写死在脚本顶部：

- MSVC `14.29.30133`（x86）
- Windows SDK `10.0.26100.0`
- 选项：`/LD /MT /O2 /EHsc /utf-8`，链接 `kernel32.lib user32.lib gdi32.lib shell32.lib advapi32.lib`

编译把 `wsock32_proxy.cpp` 和 `fs_takeover.cpp` 一起链接，并由 `wsock32.def` 导出 wsock32 的全部转发表。`fwd_stubs.inc`（naked jmp 转发桩）随 `src/` 一起提供，直接运行即可。换机器改脚本顶部的 `VCT`、`SDK`、`VER` 三行即可。

## 工作原理

Windows 先从 exe 所在目录解析导入，`wsock32` 又不在 KnownDLLs 列表中，所以这个假 `wsock32.dll` 会被游戏自动加载。

- **代理**：`wsock32.def` 列出全部导出（序号 1 起：`accept`、`bind`、`closesocket`…），每个导出是 naked jmp 桩（`fwd_stubs.inc`，编译时生成），跳到系统 `ws2_32` / `mswsock` 的同名函数；游戏原本的 Winsock 调用行为不变。
- **加载 mod**：`DllMain` 里启动加载流程，扫描 `mods\` 的每个子文件夹，对含 `mod.dll` 的调 `LoadLibraryA`；同时认旧路径 `mods\tankmod.dll` 与根目录 `tankmod.dll`。
- **MOD 列表**：读每个 mod 的 `mod.txt`（按严格 UTF-8 试解码，失败则按 GBK），取中英文名字和第一个 http 链接；浮窗用独立顶层窗口绘制，条目点击走 `ShellExecuteW` 打开链接。
- **全屏**：`fs_takeover.cpp` 独立模块，由加载器在任何 mod 之前安装，所以无论 `mods\` 装了什么都能用 F11 / Alt+Enter。首次启动自动切换一次全屏（中文版；英文版保持窗口），成功后写隐藏标记 `fs_auto_done`；`fs_config.txt` 中 `fullscreen=off` 可关闭。
- **对 mod 的接口**：导出 `IQModGetFullscreen`（当前是否全屏）、`IQModToggleFullscreen`（异步请求切换）、`IQModClampWindow`（窗口几何约束，供 tankmod 的子类化钩子使用）。

## 路线图

已完成：α1 基础加载、Winsock 代理、MOD 列表浮窗、全屏接管与窗口约束、日志。接下来：已完成。

## 官方渠道

本仓库的 [releases](https://github.com/az20060827/insaniquarium-mod-loader/releases) 和 [issues](https://github.com/az20060827/insaniquarium-mod-loader/issues) 是项目发布消息和下载的地方。 下载请认准来源。

## 贡献方式

Bug 反馈：请提交到本仓库的 [Issues](https://github.com/az20060827/insaniquarium-mod-loader/issues)，附上出了什么事、你的系统、游戏是中文版还是英文版、以及 `<游戏目录>\logs\loader_*.txt`，**不要附游戏文件**。

## 仓库结构

```
wsock32.dll          已编译的 α1 加载器（安装时放到游戏根目录）
src/
  wsock32_proxy.cpp    代理与加载主体：wsock32 转发、扫描 mods\ 加载 mod.dll、MOD 浮窗、日志
  fs_takeover.cpp      全屏接管：显示模式选择、F11 / Alt+Enter、窗口约束、插件接口
  wsock32.def          wsock32 导出表
  fwd_stubs.inc        wsock32 各导出的 naked jmp 转发桩
  build_proxy.bat      编译脚本
README.md             本文件（中文 / English，顶部链接切换）
LICENSE               MIT
```

## 许可证与致谢

MIT（[LICENSE](LICENSE)），只覆盖本项目的源码、工具和文档；游戏及其内容、截图和商标归其所有者，仍需自备正版游戏。

- 全屏接管部分原属 BetterVirtualTank，后拆出到加载器（2026-11-21）。

---

<a name="english"></a>

[简体中文](#zh) · **English**

# Insaniquarium MOD Loader

> **Status: α1 test build, tested on Windows 11, supports both the Chinese and English editions.** Back up your saves first.

> **Made with AI:** the code of this project was written by an AI assistant; the feature ideas and testing are by az20060827. Evaluate before use.

**A universal MOD loader for 《怪怪水族箱》 / *Insaniquarium*:** rename it to `wsock32.dll` and drop it in the game root; at startup the game will automatically load every subfolder of `mods\` that contains a `mod.dll`. No launcher, no manual injection, no edits to the game's own files; to uninstall, just delete what you added.

Unofficial fan project. Not affiliated with or endorsed by PopCap Games, EA, or their licensors. *Insaniquarium* and its art, names, and trademarks belong to their owners. This project **contains no game files: you need your own legitimate copy of the game.**

<p align="center">
  <a href="https://github.com/az20060827/insaniquarium-mod-loader/releases/latest">Download</a> · <a href="#status">Status</a> · <a href="#getting-it">Getting it</a> · <a href="#features">Features</a> · <a href="#building">Building</a> · <a href="#how-it-works">How it works</a> · <a href="#repository-layout">Repository layout</a>
</p>

## Status

The game comes in just two editions: Chinese (《怪怪水族箱》, `怪怪水族箱.exe`) and English (*Insaniquarium*, `Insaniquarium.exe`). Tested on: Windows 11.

| | |
|---|---|
| Chinese edition 《怪怪水族箱》 | Untested |
| English edition *Insaniquarium* | Untested |
| Auto-discover and load `mods\*\mod.dll` | Untested |
| Fullscreen (F11 / Alt+Enter) | Untested |
| MOD list overlay | Untested |

Known limitations:

- α1 test build: under remote-desktop software, DirectDraw exclusive fullscreen may go black — prefer windowed mode.
- Only the Chinese and English editions are supported; installing another `wsock32.dll` from elsewhere conflicts, so this loader must own that slot exclusively.
- The English edition does **not** auto-switch to fullscreen on first launch (its page bar is a popup layer and needs a window); the Chinese edition does auto-switch once on first launch.

## Getting it

Released: **[download the latest wsock32.dll](https://github.com/az20060827/insaniquarium-mod-loader/releases/latest)** (release tag `alpha1`). Or [build it yourself](#building).

You need your own legitimate copy of **《怪怪水族箱》 (Chinese) or *Insaniquarium* (English)**, installed and run at least once, on Windows 11.

1. Copy `wsock32.dll` into the game root (next to `怪怪水族箱.exe` / `Insaniquarium.exe`).
2. Extract each mod into `mods\<ModFolder>\` so that it contains `mod.dll` (plus the mod's own `mod.txt`, `mod.ini`, etc.).
3. Launch the game normally. Loading details go to `logs\loader_*.txt`.

```
<game folder>\
├─ wsock32.dll          <- this loader, must sit in the game root
└─ mods\
   ├─ ModA\mod.dll
   ├─ ModB\mod.dll
   └─ <other mod>\mod.dll
```

Uninstall: delete `wsock32.dll` (and the `mods\` folder if you no longer need it).

## Requirements

- 《怪怪水族箱》 (Chinese) or *Insaniquarium* (English) — these are the only two editions — installed and run at least once.
- Windows 11, x86 (32-bit) game process.
- `wsock32.dll` in the game root (next to the exe); no extra runtimes needed.

## Network behaviour

The loader itself makes no network calls: no update checks, no telemetry, no remote config. It only reads and writes locally:

- log files (next section);
- `fs_config.txt` / `mods\BetterVirtualTank\config.txt` (only checks for `fullscreen=off`);
- each mod's `mod.txt` (name, description, and GitHub link, for the MOD list overlay);
- the hidden marker `fs_auto_done`, created after the first successful fullscreen switch.

The only external action is deliberate: clicking an entry in the MOD list overlay opens that mod's GitHub page in your default browser (the first http link in its `mod.txt`, or the loader's own release page). The loader never reaches out on its own.

Your saves, achievements, and records never leave your computer.

## Where data lives

- Logs: `<game folder>\logs\loader_YYYYMMDD_HHMMSS.txt`, a new file per launch, recording which mods loaded, hook status, and fullscreen events.
- Fullscreen setting: `<game folder>\fs_config.txt` with `fullscreen=off` disables auto-fullscreen (older installs may also use `mods\BetterVirtualTank\config.txt`).
- Auto-fullscreen marker: `<game folder>\fs_auto_done` (hidden file).
- Apart from the loader: each mod's own config lives under `mods\<ModFolder>\`.

The loader runs inside the game process: only use loaders and mods you trust.

## Features

- **Auto-discovery** — one folder per mod at `mods\<Name>\mod.dll`, loaded as soon as it's there; legacy `mods\tankmod.dll` and root-level `tankmod.dll` still work.
- **MOD list overlay** — a topmost `MOD xN` badge that expands on click; entries link to each mod's GitHub page (read from its `mod.txt`). Doesn't subclass or hook the game window, avoiding wndproc crash conflicts.
- **Fullscreen takeover** — first launch picks a valid display mode for the desktop resolution, fixing the original's request for the nonexistent `640×490`; `F11` / `Alt+Enter` toggles windowed/fullscreen, the desktop resolution is restored on exit, and the window style is re-asserted every second while fullscreen. **Fullscreen works with zero mods installed**, independent of the mod mix.
- **Window clamp** — limits the window in windowed mode so overlays such as the page bar stay aligned.
- **Winsock proxy** — every `wsock32` export is forwarded to the system `ws2_32` / `mswsock` via naked jmp, leaving the game's network calls unchanged.
- **Logging** — writes `logs\loader_*.txt` on every launch.
- **Mod interface** — exports `IQModGetFullscreen`, `IQModToggleFullscreen`, and `IQModClampWindow` so other mods can query/toggle fullscreen and window clamping.

## Building

Use the x86 MSVC from Visual Studio 2022 Build Tools and run, from `src/`:

```
build_proxy.bat
```

`build_proxy.bat` produces `wsock32.dll`. It pins the toolchain, with paths hard-coded at the top of the script:

- MSVC `14.29.30133` (x86)
- Windows SDK `10.0.26100.0`
- Flags: `/LD /MT /O2 /EHsc /utf-8`, linking `kernel32.lib user32.lib gdi32.lib shell32.lib advapi32.lib`

The build links `wsock32_proxy.cpp` and `fs_takeover.cpp` together, and `wsock32.def` exports the full wsock32 forward table. `fwd_stubs.inc` (the naked jmp forward stubs) ships in `src/`, so it runs as-is. On another machine, just edit the `VCT`, `SDK`, and `VER` lines at the top of the script.

## How it works

Windows resolves imports from the exe folder first, and `wsock32` is not in the KnownDLLs list, so this fake `wsock32.dll` gets loaded automatically by the game.

- **Proxy**: `wsock32.def` lists every export (ordinals from 1: `accept`, `bind`, `closesocket`…), each a naked jmp stub (`fwd_stubs.inc`, generated at build time) jumping to the same-named function in the system `ws2_32` / `mswsock`; the game's original Winsock behaviour is unchanged.
- **Loading mods**: the loading routine starts in `DllMain`, scans each subfolder of `mods\`, and calls `LoadLibraryA` on those with a `mod.dll`; the legacy `mods\tankmod.dll` and root `tankmod.dll` paths are also recognised.
- **MOD list**: reads each mod's `mod.txt` (strict UTF-8 first, GBK on failure), taking the Chinese/English name and the first http link; the overlay is drawn as its own top-level window and clicks open links through `ShellExecuteW`.
- **Fullscreen**: `fs_takeover.cpp` is a standalone module installed by the loader before any mod, so `F11` / `Alt+Enter` work no matter what's in `mods\`. It switches to fullscreen once on first launch (Chinese edition; the English edition stays windowed) and then writes the hidden marker `fs_auto_done`; `fullscreen=off` in `fs_config.txt` disables it.
- **Mod interface**: exports `IQModGetFullscreen` (currently fullscreen?), `IQModToggleFullscreen` (async request to toggle), `IQModClampWindow` (window geometry clamp, for tankmod's subclassing hook).

## Roadmap

Done: α1 basic loading, Winsock proxy, MOD list overlay, fullscreen takeover and window clamp, logging. Next: Done.

## Official channels

This repository's [releases](https://github.com/az20060827/insaniquarium-mod-loader/releases) and [issues](https://github.com/az20060827/insaniquarium-mod-loader/issues) are where release news and downloads live. Download only from trusted sources.

## Contributing

Bug reports: file them at this repository's [Issues](https://github.com/az20060827/insaniquarium-mod-loader/issues) with what happened, your system, whether the game is the Chinese or English edition, and `<game folder>\logs\loader_*.txt` — **do not attach game files**. 

## Repository layout

```
wsock32.dll          compiled α1 loader (install into the game root)
src/
  wsock32_proxy.cpp    proxy & loader core: wsock32 forwarding, mods\ scanning, MOD overlay, logging
  fs_takeover.cpp      fullscreen takeover: display mode choice, F11 / Alt+Enter, window clamp, plugin interface
  wsock32.def          wsock32 export table
  fwd_stubs.inc        naked jmp forward stubs for every wsock32 export
  build_proxy.bat      build script
README.md             this file (Chinese / English, switch via the top links)
LICENSE               MIT
```

## License and credits

MIT ([LICENSE](LICENSE)), covering only this project's source, tools, and docs; the game and its content, screenshots, and trademarks belong to their owners — you still need your own legitimate copy.

- The fullscreen takeover originally lived in BetterVirtualTank and was split out into the loader (2026-11-21).
