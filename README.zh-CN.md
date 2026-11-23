# uSFX

[English](README.md) · [简体中文](README.zh-CN.md) — 本文件是中文版，英文版见 `README.md`。

把一个程序或一整棵文件目录打包成单个自解压可执行文件：生成的 `setup.exe` 运行时先把内嵌的
payload 解到临时目录，再启动配置好的入口程序，等它结束后清理掉一切。适合绿色软件分发、
单文件安装包，以及不想在旁边再放一个 zip 的小工具。

仅支持 Windows，**不依赖 Qt、也不依赖任何第三方运行时**：能用 C++17 标准库就用标准库，
标准库没有的用 Win32 API；zlib 1.3.1 源码内置，直接编进两个可执行文件，所以工具本身和它
生成的安装包都不需要额外 DLL。

## 组件

| 组件 | 作用 | 产物 |
| --- | --- | --- |
| `uPack` | 打包器（命令行）：目录 → zip → 逐字节取反 → 拼到 stub 末尾 | `release/uPack.exe` |
| `uSFX` | 自解压 stub：扫描自身、解包、运行入口程序、清理 | `release/uSFX.exe` |
| `third_party/zlib/` | 内置 zlib 1.3.1 核心源码（deflate / inflate / crc32），public domain | 静态库 |
| `third_party/minizip/` | zlib `contrib/minizip` 上游的 `zip.c`、`unzip.c`、`ioapi.c` | 静态库 |
| `common/ufsx_common.h` | 容器常量、退出码、取反、路径校验 | 仅头文件 |
| `common/ufsx_archive.{h,cpp}` | minizip 的薄 C++ 包装：UTF-16 文件路径、UTF-8 条目名 | 两个工具都链接 |
| `common/ufsx_text.h` | UTF-8 ↔ UTF-16 转换、Win32 错误文本 | 仅头文件 |
| `common/ufsx_win.h` | 唯一包含 `windows.h` 的地方（带精简宏） | 仅头文件 |

zip 容器层就是 minizip 的 C 代码（`zip.c` / `unzip.c`，正是当年 QuaZip 包住的那两个文件），
经 `common/ufsx_archive.cpp` 调用。QuaZip 已完全移除：没有 `QFile`、没有 `QTextCodec`、
没有 `QSettings`。

## 工作原理

安装包就是一个普通 PE 文件，数据作为 overlay 追加在可执行文件末尾：

```
┌────────────┬────────────────────────┬──────────────────────────────────┐
│ stub.exe   │ config block (INI)     │ payload (zip, 逐字节取反)         │
└────────────┴────────────────────────┴──────────────────────────────────┘
              ↑ 由两个 ASCII 标记界定
```

配置块形如：

```
#!%__uSFX_SPLIT_START_dd5de4df__%!#\r\n
[app]\r\n
entry="setup.exe"\r\n
#!%__uSFX_SPLIT_END_dd5de4df__%!#\r\n
```

- 这两个标记在 stub 自己的 `.rdata` 里也存在，因此 stub 只接受 `START` 标记后面紧跟
  `[app]` 小节头的位置，永远不会匹配到自己内部的字符串常量。CRLF 与 LF 都可以，
  结束标记之后的 CR/LF 会被跳过。
- 结束标记之后全部是 payload：一个标准 zip，每个字节都被替换成 `0xFF - b`。
- **取反只是混淆，不是加密。** 谁都能还原；唯一目的是让压缩工具和杀毒软件不把内嵌的 zip
  当成独立文件去识别或打开。不要把机密数据放在 payload 里。
- 解包时 stub 按 4 MiB 分块读、解码、写盘，内存占用与 payload 大小无关；配置块上限 64 KiB。

## 构建

需要 MSVC 和 [xmake](https://xmake.io)，仅此而已。不需要 Qt、vcpkg 或任何外部压缩库。

```bat
cd /d E:\Code\Cpp\uSFX
xmake f -p windows -a x64 --toolchain=msvc
xmake build
```

- `xmake` 把 zlib 和 minizip 编成静态库，再把 `uPack`、`uSFX` 链上去；每次构建后两个二进制
  都会拷到 `release\`，`pack.bat` 才找得到。
- 配置时必须显式给出平台和工具链：在 `PATH` 里有 MinGW/MSYS 工具链的机器上，xmake 会自己
  猜成 `msys`，然后以 `toolchain not found!` 失败。
- 目标都是纯 C++17（`set_languages("c++17")`）；`third_party` 里的 C 源按 C17 编译。
  `set_encodings("utf-8")` 让 MSVC 不按本地代码页读源码。
- `uPack` 和 `uSFX` 还会调用 `SetConsoleOutputCP(CP_UTF8)`，控制台输出里的非 ASCII 文本
  （比如中文目录名）不会乱码。
- `set_runtimes("MT")` 把 MSVC 运行时静态链进全部三个目标（zlib、minizip 和两个工具）。
  否则安装包在目标机上会需要 `VCRUNTIME140.dll`，与“单文件可执行”的初衷相矛盾；
  对产物跑 `dumpbin /dependents` 只会看到 `SHELL32.dll` 和 `KERNEL32.dll`。

## 打包

### 命令行

```
uPack <output.zip> <input>
uPack --sfx <stub.exe> --entry <name> <output.exe> <input> [--keep-zip]
```

| 选项 | 说明 |
| --- | --- |
| `<input>` | 要打包的目录（递归，保留相对路径）或单个文件 |
| `<output>` | 输出文件，已存在则覆盖 |
| `--sfx <stub.exe>` | 把 payload 拼到自解压 stub 末尾（即 `release\uSFX.exe`） |
| `--entry <name>` | 解包后要启动的程序，相对 payload 根目录，如 `setup.exe` 或 `bin/app.exe`；它必须存在于 payload 内 |
| `--keep-zip` | `--sfx` 模式下保留中间 zip；文件名为 `<output>.payload.tmp` |
| `-q, --quiet` | 只打印错误 |
| `-h, --help` / `-v, --version` | 帮助 / 版本 |

`--entry` 和 `--keep-zip` 只对 `--sfx` 模式有效；单独使用会直接失败（退出码 1），
不会被静默忽略。

示例：

```bat
release\uPack.exe -q --sfx release\uSFX.exe --entry setup.exe dist\MySetup.exe dist\payload
```

成功时的输出：

```
Created self-extracting program: dist\MySetup.exe (payload 551 B, 0.01 s)
  entry program: setup.exe
  file size: 396.1 KiB
```

### pack.bat

仓库根目录的 `pack.bat` 是该命令的薄封装；它依次在 `%UFSX_BIN%`、`release\`、
`build\release\` 里找 `uPack.exe` / `uSFX.exe`：

```bat
pack.bat <payload_dir> <output.exe> <entry>
pack.bat dist dist\MySetup.exe setup.exe
```

### 旧格式

最初的工作流是手工拼接
（`copy /b uSFX.exe + config.txt + 1.zip output.exe /y`）。这样拼出来的包里没有任何
`uPack` 产生的东西，当前 stub 仍能正确解析，不必重新打包。

## 配置块

| 键 | 含义 |
| --- | --- |
| `[app] entry` | 入口程序，必须是 payload 内部的路径（不能含 `..`、不能是 `C:\...` 或 `\...`） |

`entry` 以 `.bat` / `.cmd` 结尾时通过 `cmd.exe /c` 运行，其它情况直接启动。解析器是
`common/ufsx_common.h` 里手写的小 INI 读取器——小节名大小写不敏感，值可带引号也可裸写。

配置块是纯文本 INI，打包后仍然可编辑，所以 **stub 会自己再校验一次 `entry`**：破坏相对
路径规则的包会被拒绝（退出码 1），也就是说改配置块没法让包去运行 `%TEMP%` 之外的程序。

## 运行时行为

```
setup.exe [-q] [--keep]
```

1. 扫描自身文件，找到配置块（256 KiB 分块，块间重叠，标记不会被切断；配置文本上限 64 KiB）；
2. 解析配置块，读出 `entry`；
3. 把标记之后的字节流式解码成工作目录里的 `payload.zip`（4 MiB 分块）；
4. 校验解码后的开头确实是取反的 zip 本地头签名（`PK\x03\x04`）；
5. 用 minizip 解包到 `%TEMP%\uSFX-<random>`（每次运行都是新目录，互不冲突），并对每个
   条目名再走一遍 `isSafeRelativePath()`；
6. 以该目录为工作目录启动入口程序并等待其结束；
7. 删除工作目录（除非 `--keep`），返回 stub 自己的退出码。

| stub 选项 | 作用 |
| --- | --- |
| `-q, --quiet, --silent` | 只打印错误；给 CI / 无人值守用，配合退出码判断 |
| `--keep` | 成功运行后也保留解包目录（调试用） |

stub 是控制台程序：启动入口程序前会打印版本、入口程序和解包目录，之后打印
`finished in <seconds>`。入口程序无法启动或返回非零时，工作目录**总是**会被保留
（与是否给 `--keep` 无关）并打印其路径，便于检查失败的安装；用完自行删除
`%TEMP%\uSFX-*`。

## 退出码

stub 与打包器共用一套码（见 `common/ufsx_common.h`）：

| 码 | 名称 | 含义 |
| --- | --- | --- |
| 0 | `ExitOk` | 成功 |
| 1 | `ExitInvalidInput` | stub：配置块缺失或损坏，或入口路径非法<br>uPack：命令行参数错误 |
| 2 | `ExitNoWorkDir` | 无法创建工作目录（权限或磁盘空间） |
| 3 | `ExitUnpackFailed` | stub：payload 读不出、解码失败或写盘失败<br>uPack：压缩 / 取反 / 写入失败 |
| 4 | `ExitExtractFailed` | payload 解不出来（损坏、截断、空间不足） |
| 5 | `ExitEntryFailed` | 入口程序缺失、无法启动或崩溃 |

安装包的成功与否就是入口程序的成功与否：退出码 0 为成功，`3010`（需要重启）和 `1641`
（已发起重启）也算成功，因为这是安装程序安排重启后的返回值。其它退出码会让 stub 打印
`<entry> exited with code <n>` 并返回 `5`（`ExitEntryFailed`），调用方只需知道安装有没有
成功。入口程序自己的退出码不会混进安装包的返回值；需要具体数字时看打印出来的消息。

## 安全说明

- 解包严格限制在 `%TEMP%\uSFX-<random>`；除 stub 自己的 `entry` 校验外，`ZipReader` 还会
  拒绝绝对路径、含 `..` 或以盘符根开头的条目。
- 入口程序被 `isSafeRelativePath()` 检查两次（`uPack` 拒绝打包，stub 拒绝运行）。
- payload 没有加密；不要指望它保守秘密。需要保密就自己加密外层。

## 仓库结构

```
uSFX/
├── common/ufsx_common.h         共享常量与辅助函数（容器、退出码、取反、路径）
├── common/ufsx_archive.h/.cpp   minizip 包装：写 zip 与解包
├── common/ufsx_text.h           UTF-8 / UTF-16 转换、Win32 错误文本
├── common/ufsx_win.h            windows.h 包含点
├── uPack/main.cpp               打包器
├── uSFX/main.cpp                stub：扫描 / 解码 / 解包 / 运行 / 清理
├── uSFX/utils.h/.cpp            工作目录、进程启动、路径辅助
├── uSFX/icon.ico
├── third_party/zlib/            内置 zlib 1.3.1 核心
├── third_party/minizip/         来自 zlib contrib 的 zip.c / unzip.c / ioapi.c
├── xmake.lua                    构建脚本
├── pack.bat                     打包封装脚本
└── config.txt                   示例配置块
```

## 已知限制

- 只有一个入口程序；没有多步安装流程，也没有语言选择界面。
- 安装包既不签名也不做完整性校验；分发时自己用 `signtool` 签。
- 压缩参数不可调（minizip 默认级别的 deflate），不支持加密 zip 或密码。
- stub 约 395 KiB（MSVC 默认构建为 404,992 字节）；payload 大小 = 压缩后内容 + 配置块
  （约 100 B）。
- 入口程序运行期间工作目录必须存在，所以 stub 会等它退出。若入口程序拉起后台进程后立刻
  返回，清理会删掉那些进程仍在用的文件（这种情况要入口程序自己保住它们）。
- 仅 Windows。
