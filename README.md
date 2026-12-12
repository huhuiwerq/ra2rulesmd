# BoxReader_v1.0.0 —— 红色警戒2 尤里的复仇 1.001 箱子坐标读取插件

**Version: 1.0.0** ｜ 产物：`BoxReader_v1.0.0.dll` + `BoxReader_v1.0.0.dll.inj`

通过 **Syringe** 注入 `gamemd.exe`，只读轮询 `0x0087F940` 的箱子表，把每个箱子的格子坐标 `(X, Y)` 写入游戏目录下的 `BoxReader.log`，供调试 / MOD 开发 / 外部工具使用。

- 面向版本：**3DM 版尤里的复仇 1.001（gamemd.exe，映像基址 0x400000，无 ASLR）**
- 编译方式：**GitHub Actions 自动生成 32 位 DLL**（Windows / MSVC），无需本机装 VS
- 不写内存、不打补丁：DLL 里没有任何 `WriteProcessMemory` / 跳转挂钩，箱子表只读取，不会破坏存档或对象链表

### 文件清单（文件名与版本号一致）

| 文件 | 说明 |
| --- | --- |
| `src/BoxReader_v1.0.0.cpp` | 源码，顶部注释含 `Version : 1.0.0` |
| `BoxReader_v1.0.0.dll.inj` | Syringe 钩子清单，必须与 DLL 同名配套 |
| `CMakeLists.txt` | 版本号统一维护处（`set(BOXREADER_VERSION "1.0.0")`） |
| `.github/workflows/build.yml` | Actions 工作流，自动读版本号命名产物 |

---

## 一、内存结构（已验证的部分）

| 项目 | 值 |
| --- | --- |
| 箱子表基址 | `0x0087F940`（绝对虚拟地址，`gamemd.exe` 1.001） |
| 表项长度 | 16 字节 |
| X 坐标 | 第 13 字节（偏移 `+0x0C`） |
| Y 坐标 | 第 15 字节（偏移 `+0x0E`） |
| 表结束标记 | 表项开头 DWORD 为 `0xFFFFFFFF`，从此项起没有箱子 |
| 未进入对局 | 整表为 0（DLL 判定为“未开局”，不写日志噪音） |
| 重开/失败返回 | 会保留上一局最后的坐标，直到新对局刷新 |

样例数据（用户实测）：

```
0087F940  17 F5 06 00 00 20 AC 40  E0 0A 00 00 16 00 09 00   -> X=0x16(22) Y=0x09(9)
0087F950  17 EF 06 00 00 20 AC 40  04 00 00 00 1A 00 0D 00   -> X=0x1A(26) Y=0x0D(13)
0087F960  8F F7 06 00 00 20 AC 40  BD 08 00 00 0D 00 15 00   -> X=0x0D(13) Y=0x15(21)
```

前 12 字节是对象头（堆指针 / vtable / 对象 ID），**不要解析也不要改写**。

---

## 二、在 GitHub 上生成 DLL（3 步）

仓库里已经带好 `.github/workflows/build.yml`，推到 GitHub 就会自动编译。

### 1. 建仓库并上传

网页方式（最省事）：

1. 打开 https://github.com/new ，仓库名如 `BoxReader`，选 Private 或 Public 都行，**不要**勾选自动添加 README。
2. 把本目录里**所有文件**（`src/`、`.github/`、`CMakeLists.txt`、`BoxReader_v1.0.0.dll.inj`、`README.md`、`.gitignore`）上传：Add file → Upload files → 拖入这些文件和文件夹 → Commit。
   - 注意 `.github/workflows/build.yml` 必须落在仓库根目录的 `.github/workflows/` 下，否则 Actions 不会触发。

命令行方式：

```bash
git init
git add .
git commit -m "BoxReader v1.0.0: read RA2/YR crate coordinates"
git branch -M main
git remote add origin https://github.com/<你的用户名>/BoxReader.git
git push -u origin main
```

### 2. 等 Actions 跑完

仓库 → Actions → `build-dll` → 最近一次运行，约 1 分钟。工作流做的事：

1. 用 `vswhere.exe` 找到 runner 上装了 **C++ x86 工具链**的那套 Visual Studio（不假定版本号）；
2. `call "...\VC\Auxiliary\Build\vcvarsall.bat" x86` 注入 32 位编译环境；
3. 从 `CMakeLists.txt` 里解析出版本号（`BOXREADER_VERSION`），后面所有命名都用它；
4. `cmake -G Ninja -DCMAKE_BUILD_TYPE=Release` 配置 + 编译（不依赖 "Visual Studio 17 2022" 生成器）；
5. 找出构建出的 `BoxReader*.dll`（新旧产物名都兼容），读 PE 头确认 `machine = 0x014C`（**必须是 32 位**）；
6. 把 DLL、同名 `.inj`（有就带上）、`README.md`（有就带上）收进 staging，`Compress-Archive` 打成**一个** `BoxReader_v1.0.0.zip`；
7. 只上传这一个 zip 作为 artifact（不再给散装文件）；缺 README / `.inj` 只记 warning，不阻断构建。

### 3. 下载压缩包

在运行页面底部 **Artifacts** 里点 `BoxReader_v1.0.0` 下载，得到 `BoxReader_v1.0.0.zip`，解压后把 DLL 与 `.inj` 拷进游戏目录即可。打 tag（如 `git tag v1.0.0 && git push --tags`）时 Release 也只附这一个 zip。

> 本机编译（装了 VS 但不一定有 2022 这个生成器时）：
> ```bat
> call "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
> rem 上面输出的路径下执行：
> call "<上面输出的路径>\VC\Auxiliary\Build\vcvarsall.bat" x86
> cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
> cmake --build build
> ```
> 也可以在 VS 里直接“打开本地文件夹”（CMake 工程），把配置切到 `x86-Release` 后生成。

---

## 三、游戏内使用

1. 把 `BoxReader_v1.0.0.dll`（和可选的 `BoxReader_v1.0.0.dll.inj`）拷到游戏根目录，与 `gamemd.exe`、`Syringe.exe` 同级。
2. 用 Syringe 启动游戏：

```bat
Syringe.exe -i=BoxReader_v1.0.0.dll "gamemd.exe" -win
```

   已经装了 Ares / Phobos 的整合包，可以一起加载：

```bat
Syringe.exe -i=Ares.dll -i=BoxReader_v1.0.0.dll "gamemd.exe" -win
```

   也可以直接双击 mod 自带的启动器（它内部调用的就是 Syringe），此时无需 `-i`，DLL 会被自动识别加载。

3. 进入对局后看游戏目录：
   - `BoxReader.log`：带时间戳的完整日志，首行打印版本号，每次箱子表变化都打印一行，含 16 字节原始数据；
   - `BoxReader_boxes.txt`：最新快照，格式 `count=N` 加每行 `序号 X Y`，便于其他程序解析。
   - 两个日志文件名**不带版本号**，保持稳定，方便别的工具固定路径读取。

日志片段示例：

```
[21:04:11.238] BoxReader v1.0.0 已注入，目标进程 PID=4520，箱子表地址 0x0087F940
[21:04:31.512] ---- 箱子表刷新：共 3 个 ----
[21:04:31.512] [ 0] X=22  Y=9    raw: 17 F5 06 00 00 20 AC 40 E0 0A 00 00 16 00 09 00
[21:04:31.512] [ 1] X=26  Y=13   raw: 17 EF 06 00 00 20 AC 40 04 00 00 00 1A 00 0D 00
[21:04:31.512] [ 2] X=13  Y=21   raw: 8F F7 06 00 00 20 AC 40 BD 08 00 00 0D 00 15 00
```

> **只保留一个版本**：Syringe 会自动加载目录里的 DLL，若 `BoxReader_v1.0.0.dll` 与旧版 `BoxReader_v0.9.dll` 同时存在，会被重复注入（日志重复、线程翻倍）。换版本时先删旧文件，或用 `-i=` 只显式指定一个。

---

## 四、DLL 逻辑要点

- **注入时机**：Syringe 是“调试器式”加载器——它把 `gamemd.exe` 停在入口点，用 `SetThreadContext` 把 EIP 改到一段调用 `LoadLibraryA` 的桩代码上再放行。所以 `DllMain` 跑在游戏**主线程**里，本 DLL 只在 `DllMain` 里起线程，绝不做耗时操作。
- **地址换算**：`基址 + (0x0087F940 - 0x00400000)`，`基址` 取 `GetModuleHandleW(NULL)`。1.001 不启用 ASLR 时结果恒为 `0x0087F940`；万一被重定位也不会读错。
- **读前校验**：每个 16 字节表项先用 `VirtualQuery` 确认所在页 `MEM_COMMIT` 且没有 `PAGE_NOACCESS/PAGE_GUARD`，避免扫描越界把游戏读崩。
- **截止与空表**：表项开头 DWORD 为 `0xFFFFFFFF` 立即停止；整个表项 16 字节全 0 视为“未进入对局”，直接停止扫描（不把 0,0 当成坐标）。
- **变化才打印**：轮询周期 250 ms，快照与上次完全一致时不刷日志，避免日志被刷爆。
- **对外接口**（供启动器 / 其他程序调用，省得再写一套内存读取）：

```cpp
extern "C" __declspec(dllexport) int __stdcall BoxReader_Scan(int* outXY, int maxBoxes);
// 返回箱子数量，outXY 按 [x0,y0,x1,y1,...] 填充

extern "C" __declspec(dllexport) unsigned __stdcall BoxReader_BoxListAddress();
// 返回本进程里箱子表的实际地址
```

---

## 五、关于 `BoxReader_v1.0.0.dll.inj`

Ares / Phobos 目录里那种 `XXX.dll.inj`，是 Syringe 的**钩子清单**：一行一条 `0x00XXXXXX = 函数名 , 指令字节数`，用来给 DLL 在 `.syhks00` 段里声明的钩子起名字（Syringe 日志里的 `Done (%d hooks added)` 就是它统计的条数；解析模板为 `%p = %[^ ] , %x`）。

本 DLL **不向 `gamemd.exe` 打任何跳转补丁**，所以清单为空——`BoxReader_v1.0.0.dll.inj` 里只有说明文字，没有有效条目。它的作用只是让目录结构和 Ares 那套保持一致；**`.inj` 不是注入的必需品**：

- 若 Syringe 日志出现 `ParseHooksSection: Bytes read failed`，或加载表现异常，直接删掉该 `.inj`；
- 用命令行 `-i=BoxReader_v1.0.0.dll` 显式注入同样有效（Syringe 用法字符串：`Syringe.exe [-i=<injectedfile.dll> ...] "<exe name>" <arguments>`）。

---

## 六、版本升级怎么改

1. `CMakeLists.txt` 里改 `set(BOXREADER_VERSION "1.0.1")` —— 产物名、`.inj` 名、Actions 产物名会全部跟着变；
2. 源码文件改名 `src/BoxReader_v1.0.1.cpp`，并更新文件顶部 `Version :` 与 `变更：` 两行；
3. `.inj` 改名 `BoxReader_v1.0.1.dll.inj`，同步顶部版本与命令示例；
4. 提交并打 tag `v1.0.1`，Release 自动带新版本 DLL。

---

## 七、常见问题排查

| 现象 | 原因与处理 |
| --- | --- |
| 日志里地址不是 `0x0087F940` | exe 带重定位（改版 / 加了 ASLR 外壳）。用 CE 按“箱子坐标变化”重新定位基址，改 `kBoxListVa` 与 `kImageBase` 后重编 |
| 进了对局日志还是“未进入对局” | 该版本箱子表不在 `0x0087F940`（如原版 1.006、重制版）；或本局该地图不刷箱子 |
| 坐标明显不对（全是 0 或乱跳） | 表项偏移不同。用日志里的 `raw:` 十六进制对照：X 应是第 13 字节、Y 是第 15 字节，落在 `1..209` 之间才合理 |
| DLL 没加载 | 检查是否 32 位（`machine=0x014C`）；`Syringe.exe` 是否与 `gamemd.exe` 同目录；杀软是否拦截 |
| 游戏启动即崩 | 先删 `.inj` 再试；仍崩就用 `-i=` 单独注入本 DLL，确认不是与 Ares/Phobos 版本冲突 |
| 日志出现重复条目 / 线程翻倍 | 目录里有多个版本的 DLL，删掉旧版 |

---

## 八、许可与范围

仅供单机 / 自建房间的调试与 MOD 开发使用。联机使用内存读取类插件会引发不同步，并被判定作弊，责任自负。