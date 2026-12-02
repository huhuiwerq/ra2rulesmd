# GrizzlyCrateBot 骨架说明

## 交付物
- `GrizzlyCrateBot.cpp`：骨架源码（424 行）
- `GrizzlyCrateBot.ini`：配置模板，与 DLL 同目录
- `build.bat`：一键编译脚本（自动找 YRpp、找 VS、编出 32 位 DLL）
- `GrizzlyCrateBot.dll.inj`：Syringe 插件描述文件（无有效行＝只加载不挂钩子）

## 相对上一版改了什么

| 上一版 | 问题 | 骨架里 |
|---|---|---|
| `CrateClass*` / `CrateVec` / `c->GetCell()` | YR 里不存在这个类，箱子是 MapClass 内嵌槽位 | 直读 `0x0087F7E8 + CratesOffset`，每槽 0x10、格子 +0x0C、空槽 0xFFFFFFFF |
| `FootArrayAddr = 0x008B3DC4` | 这是 `FootClass::Array`(0x008B3DC0) 的 **Items 字段**，差 4 字节 | 用 `*FootClass::Array`，地址 0x008B3DC0 |
| `get_ID() == "MTNK"` | `get_ID()` 返回 `const char*`，这句是指针比较，恒假（车型过滤静默失效） | `UnitTypeClass::Find("MTNK")` 取指针后比较 |
| `hook 0x7CD80F` | SEH 序言的普通函数，无 call 引用，不是每帧点 | 不用 hook，后台线程 + Sleep（与 v6 的加载方式一致） |
| `Mission == 6` 当 Attack | 6 是 Sticky，Attack 是 1；守卫是 5/11/15 | 数字直接写 5/11/13/15，并注明完整顺序 |
| `vt[0x378/4]` + `__asm` | vtable 索引未反查，参数类型靠猜，易崩 | 直接调公有虚函数 `FootClass::MoveTo(CoordStruct*)` |
| `DllMain` 里读 ini | 加载锁期间做文件 IO | ini 延迟到线程首次运行时读 |
| `GMap[f]` 只增不减 | 指针复用会串状态 | `PruneStates()` 每轮清理死单位 |
| 每 15 帧无条件重下命令 | 打断寻路、原地抽搐 | 同目标且已在路上就不重复下发；另加 `f->Target`/Mission 忙碌判断 |

## 编 译（一键）

本机须有 Visual Studio 2019/2022，且安装时勾选"使用 C++ 的桌面开发"（红警2 是 32 位进程，必须出 Win32 DLL）。

1. 把 `build.bat` 和 `GrizzlyCrateBot.cpp` 放同一目录，双击 `build.bat`
2. 脚本依次做：找 YRpp（本机没装则用 git 浅克隆）→ 用 `vswhere` 找 VS → `vcvars32` 初始化 x86 环境 → `cl` 编出 `GrizzlyCrateBot.dll`
3. 脚本所在目录若有 `gamemd.exe`，编译完文件就在原地；否则手动把 `GrizzlyCrateBot.dll`、`.ini`、`.dll.inj` 三个复制到游戏根目录

脚本内部等价于这条命令：

```
cl /nologo /LD /O2 /MT /std:c++17 /EHsc /D_CRT_SECURE_NO_WARNINGS /I YRpp GrizzlyCrateBot.cpp /Fe:GrizzlyCrateBot.dll /link /MACHINE:X86
```

这份骨架**不需要 Syringe SDK 与 syringedriver.lib**（不挂 hook，只导出 `SyringeHandshake`），比旧工程少一个依赖，只需要 YRpp 的头文件。

## 加载与测试

1. `GrizzlyCrateBot.dll`、`GrizzlyCrateBot.ini`、`GrizzlyCrateBot.dll.inj` 三个放同一目录（游戏根目录，与 `gamemd.exe`、`Ares.dll` 同级）
2. 用你 v6 包里的 `Syringe.exe` 启动 `gamemd.exe`，启动方式与 AresAutoCrate 相同；`.inj` 里不写有效行＝插件被加载但不改任何代码
3. 进一局遭遇战，看 DLL 同目录下的 `GrizzlyCrateBot.log`

## 首次运行怎么验

`Dispatch=0`（默认）时插件只扫描和写日志，不动任何车，日志在 DLL 同目录 `GrizzlyCrateBot.log`：

```
[init] target=MTNK off=0x15C radius=10 probe=5 dispatch=0
[autocalib] crates off=0x15C valid=3 dup=0 score=6
[autocalib] crates off=0x158 valid=0 dup=0 score=0
[autocalib] crates off=0x170 valid=0 dup=0 score=0
[dispatch] unit=0x0A1B2C3D cell=(35,42) mode=log-only
```

跑一局遭遇战，在地图上手动放几个箱子（或改 `CrateMinimum`），看：

1. `[autocalib]` 里哪个偏移的 `valid` 最大 —— 那就是这台机器上的真实 Crates 偏移，确认后再决定要不要把 ini 里的候选顺序调它到第一位
2. `[dispatch]` 里的格子坐标是否真的等于你看到的箱子位置 —— 对得上，说明箱子和坐标都读对了
3. 坐标对得上以后，再把 `Dispatch=1` 打开，观察车是否真的走过去

## 仍需你在本机核的 3 处

1. `f->Owner->IsCurrentPlayer()`：按 ra2diy/YRpp 写的（那个分支没有 `HouseClass::Player`，只有 `CurrentPlayer` 与 `IsHumanPlayer`）。若用 Ares-Developers/YRpp，改成 `f->Owner != HouseClass::Player` 即可
2. `FootClass::MoveTo(CoordStruct*)`：YRpp 里是公有虚函数，签名若变了改 `IssueMove()` 一处即可
3. `IsCellWalkable()`：目前恒真，撞墙/水域由引擎的 `MoveTo` 自行失败。要更聪明就接 `CellClass` 的通行判定

## 已知限制（骨架就是骨架）

- 没有寻路避障：`MoveTo` 走直线失败时不会绕行，探测段可能卡在障碍物前，靠 `ProbeFrames` 超时后反向
- 派发在扫描线程里执行（`Dispatch=1`），严格说应该挂在主线程钩子里；生产用法参考 v6 的 `AAC_Main` + `.inj` 队列方案
- 箱子格子可读，但"箱子类型/剩余时间"没有读——那是 overlay 的数据，不在 Crates 槽位里
- 骨架只验证了代码结构与地址一致性，**没有在 MSVC 里编译过，也没有在游戏里跑过**