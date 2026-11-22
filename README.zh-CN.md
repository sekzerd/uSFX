# uSFX

[English](README.md) · **[简体中文](README.zh-CN.md)** — 本文件是中文版，英文版见 `README.md`。

把任意的程序/文件目录打包成一个自解压可执行文件：运行 `setup.exe` 时先把内嵌的数据包
解到临时目录，再启动指定的入口程序，退出后自动清理。适合绿色软件分发、单文件安装器、
不想附带外部 zip 的独立小程序。

Windows only，Qt 5 + MSVC，静态链接 Qt，**生成的安装包不依赖任何 Qt DLL**。

## 组成

| 组件 | 作用 | 产物 |
| --- | --- | --- |
| `uPack` | 打包器（命令行）：目录 → zip → 逐字节取反 → 拼进 stub | `release/uPack.exe` |
| `uSFX` | 自解压 stub：扫描自身、解包、执行入口、清理 | `release/uSFX.exe` |
| `quazip/` | 随仓库附带的 QuaZip 压缩库（zip 读写） | 静态库（源码内联编译） |
| `common/ufsx_common.h` | 两边共享的容器常量、退出码、取反函数、路径校验 | 纯头文件 |

## 工作原理

安装包是一个普通的 PE 文件，数据以「附加数据」的形式拼在可执行文件末尾：

```
┌─────────────┬──────────────────┬───────────────────────────┐
│ stub.exe    │ 配置段 (INI 文本) │ 数据包 (zip，逐字节取反)  │
└─────────────┴──────────────────┴───────────────────────────┘
                ↑ 由两个 ASCII 标记框住
```

配置段形如：

```
#!%__uSFX_SPLIT_START_dd5de4df__%!#\r\n
[app]\r\n
entry="setup.exe"\r\n
#!%__uSFX_SPLIT_END_dd5de4df__%!#\r\n
```

- 两个标记同样出现在 stub 自身的 `.rdata` 里，所以 stub 只认「`START` 标记后紧跟
  `[app]` 段头」的位置，不会误命中自己的字符串常量。CRLF / LF 均可。
- 结束标记之后的全部字节就是数据包：一个标准 zip，其中每个字节被替换成 `0xFF - b`。
- **取反是混淆，不是加密**：任何人都能还原，目的只是让压缩工具/杀软扫描不会把内嵌的
  zip 当成独立文件误报或直接打开。不要往数据包里放密钥。
- 解包时 stub 按块（4 MiB）边读边解码边写盘，内存占用与数据包大小无关；配置段上限 64 KiB。

## 构建

需要 Qt 5.14.2 静态库 + MSVC（Qt 6 不行：随仓库附带的 QuaZip 0.9 依赖 `QTextCodec`，
该 API 在 Qt 6 中已移除）。

```bat
call "D:\SDK\VisualStudio\18C\VC\Auxiliary\Build\vcvars64.bat"
mkdir build-base && cd build-base
"D:\SDK\Qt\toolchain\qt_5.14.2_static_x64_MSVC2026\bin\qmake.exe" ..\uSFX.pro
nmake
```

- 根 `uSFX.pro` 是 `TEMPLATE = subdirs`，一次构建 uPack 与 uSFX 两个子工程。
- 构建产物固定在仓库根的 `release/`（`DESTDIR`），中间文件在 `build-base/`，均已加入
  `.gitignore`。仓库根出现 `release/`、`debug/` 目录属正常现象。
- 源码已全部改为 ASCII 英文，`.pro` 里仍保留 `QMAKE_CXXFLAGS += /utf-8`：以后添加任何
  非 ASCII 字面量都不会被 MSVC 按本地代码页（936）解析，避免 `C2001: 字符常量中的换行符`。
- `uPack` 还会 `SetConsoleOutputCP(CP_UTF8)`，输出里带非 ASCII 路径（例如中文目录名）时
  控制台不乱码。
- 静态 Qt 库要求运行库 `/MT`（否则 `LNK2038` 运行库不匹配），`qmake` 的默认配置已满足。

## 打包

### 命令行

```
uPack <output.zip> <input>
uPack --sfx <stub.exe> --entry <name> <output.exe> <input> [--keep-zip]
```

| 参数 | 说明 |
| --- | --- |
| `<input>` | 要打包的目录（递归，保留相对路径）或单个文件 |
| `<output>` | 输出文件，已存在则覆盖 |
| `--sfx <stub.exe>` | 把数据包拼进自解压头（即 `release/uSFX.exe`） |
| `--entry <name>` | 解包后启动的程序，相对于数据包根目录，如 `setup.exe`、`bin/app.exe` |
| `--keep-zip` | `--sfx` 模式下保留中间 zip，文件名是 `<output>.payload.tmp` |
| `-q, --quiet` | 只输出错误 |
| `-h, --help` / `-v, --version` | 帮助 / 版本 |

`--entry` 与 `--keep-zip` 只在 `--sfx` 模式下有效，单独使用会直接报错退出（返回 1），
避免「参数被静默忽略」。

示例：

```bat
release\uPack.exe -q --sfx release\uSFX.exe --entry setup.exe dist\MySetup.exe dist\payload
```

成功时输出类似：

```
Created self-extracting program: dist\MySetup.exe (payload 436 B, 0.02 s)
```

### pack.bat

根目录的 `pack.bat` 是上面那条命令的薄封装，自动在 `release\`、`build\release\` 或
`%UFSX_BIN%` 指定的目录里找 `uPack.exe` / `uSFX.exe`：

```bat
pack.bat <payload_dir> <output.exe> <entry>
pack.bat dist setup.exe setup.exe
```

### 旧格式兼容

早先的流程是手工拼接（`copy /b uSFX.exe + config.txt + 1.zip output.exe /y`），
这种不含任何 `uPack` 处理的包依然能被新版 stub 正确解析，无需重新打包。

## 配置段

| 键 | 含义 |
| --- | --- |
| `[app] entry` | 入口程序，必须是数据包内的相对路径（不允许 `..`、`C:\...`、`\...`） |

`entry` 以 `.bat` / `.cmd` 结尾时由 `cmd.exe /c` 解释执行，其他情况直接启动该程序。

配置段是明文 INI，打包后仍可手工编辑，因此 **stub 会独立再校验一次 `entry`**：不满足
相对路径约束的包直接拒绝运行（返回 1），这样即使有人改了 config 段，也无法让安装包
去执行 `%TEMP%` 之外的程序。

## 运行时行为

1. 扫描自身文件找到配置段（256 KiB 分块，块边界带重叠，避免标记被切断）；
2. 用 `QSettings` 解析配置段，取出 `entry`；
3. 把标记之后的字节流式解码写出 `payload.zip`；
4. 用 QuaZip 解到 `%TEMP%\uSFX_<uuid>`（每次运行独立目录，互不干扰）；
5. 以工作目录为 `CWD` 启动入口程序并等待其结束；
6. 删除工作目录，返回入口程序的退出码。

任何一步失败都会先弹窗（可用环境变量关闭）再清理工作目录。

| 环境变量 | 作用 |
| --- | --- |
| `UFSX_NO_UI=1` | 不弹任何消息框，适合 CI / 无人值守；配合退出码使用 |
| `UFSX_KEEP_WORKDIR=1` | 保留工作目录便于排查（默认总是删除） |

日志：`%TEMP%\uSFX.log`，超过 256 KiB 自动截断。release 版同样写盘——stub 是窗口程序，
失败时不写日志就没有任何线索。日志同时通过 `OutputDebugString` 输出，可用 DebugView 查看。

## 退出码

stub 与打包器共用同一组码（见 `common/ufsx_common.h`）：

| 码 | 名称 | 含义 |
| --- | --- | --- |
| 0 | `ExitOk` | 成功 |
| 1 | `ExitInvalidInput` | stub：找不到/损坏的配置段，或入口路径非法<br>uPack：命令行参数错误 |
| 2 | `ExitNoWorkDir` | 无法创建临时目录（权限或磁盘空间） |
| 3 | `ExitUnpackFailed` | stub：数据包无法写出或解码<br>uPack：压缩/取反/写文件失败 |
| 4 | `ExitExtractFailed` | 数据包无法解压（损坏、截断、空间不足） |
| 5 | `ExitEntryFailed` | 入口程序不存在、无法启动或崩溃 |

入口程序正常结束时，**它自己的退出码会被原样返回**，所以 `0`–`5` 之外的返回值（或与
上表重合的值）来自被启动的程序，不代表 stub 出错：例如入口返回 `7`，安装包也返回 `7`。

## 安全性说明

- 解压目标限定在 `%TEMP%\uSFX_<uuid>`；QuaZip 的 `extractDir` 会跳过路径穿越条目。
- 入口程序受 `isSafeRelativePath()` 双重校验（打包时 `uPack` 拒绝构建，运行时 stub 拒绝执行）。
- 数据包不是加密的，别把它当保密手段；需要保密请自行在外层做加密。

## 仓库结构

```
uSFX/
├── common/ufsx_common.h     共享常量与工具（容器格式、退出码、取反、路径校验）
├── uPack/main.cpp           打包器
├── uPack/uPack.pro
├── uSFX/main.cpp            stub：扫描/解码/解压/执行/清理
├── uSFX/utils.h
├── uSFX/utils.cpp           日志、消息框、临时目录
├── uSFX/uSFX.pro
├── uSFX/icon.ico
├── quazip/                  随仓库附带的 QuaZip
├── pack.bat                 打包封装脚本
├── config.txt               配置段示例
└── uSFX.pro                 subdirs 工程
```

## 已知限制

- 只支持单个入口程序，不支持多步安装流程或多语言选择界面。
- 安装包本身不签名、不校验完整性；分发时请自行签名（`signtool`）。
- 压缩参数不可调（QuaZip 默认 deflate），也暂不支持加密 zip 或密码。
- 静态链接 Qt，stub 约 3.4 MB；数据包大小 = 目录内容压缩后大小 + 配置段（约 100 B）。
- 入口程序运行期间工作目录必须存在，因此 stub 会一直等到它退出；入口若自行拉起后台
  进程并立即返回，清理会删掉这些进程正在使用的文件（此时请让入口自己负责守护）。
- 仅 Windows。