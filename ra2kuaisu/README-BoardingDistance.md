# BoardingDistance —— 让步兵隔几格也能上车的 Syringe 插件

## 它做什么

原版引擎要求乘员**走到载具所在的那一格**才会进车。本插件在引擎的进入流程里加一个距离判断：只要乘客与载具的横/纵距离小于配置值，就替他完成"上车"，不必再挪到同一格。

距离单位是 lepton，**256 lepton = 1 格**。默认 512，即 2 格以内直接上车。

## 用到的引擎地址（全部来自本机 gamemd.exe 反汇编）

| 环节 | 地址 | 说明 |
|---|---|---|
| `FootClass::Mission_Enter` | `0x004D9290` | 进入任务的每帧逻辑 |
| 插件唯一 hook 点 | `0x004D9427` | 该函数里的 `call 0x70D8F0`（5 字节） |
| `FootClass::UpdateEnter` | `0x0070D8F0` | 派发"移动到进入格" |
| 原版距离判断 | `0x0070D91F` / `0x0070D931` | `cmp ax/cx,[0xB0EA50]`，只比格子是否相同 |
| `TechnoClass::EnterTransport` | `0x00710670` | 真正把乘客装进载具（全 .text 唯一 call 点 `0x4DE639`） |

结论：**原版没有"上车距离"这个参数**，只有"格子相同"这一条判定。所以本插件不是改参数，而是补逻辑。

## 安装

三件套放进游戏根目录（与 `gamemd.exe`、`Ares.dll` 同级）：

```
BoardingDistance.dll
BoardingDistance.ini
BoardingDistance.dll.inj
```

必须用 Syringe 启动：

```
Syringe.exe "gamemd.exe"
```

`.inj` 里的那一行就是 hook 声明：

```
4D9427=BoardingDistance_OnMissionEnter,5
```

文件名三者必须一致；`.inj` 缺失则 DLL 不会加载。

## 配置（BoardingDistance.ini）

| 键 | 默认 | 说明 |
|---|---|---|
| `Enabled` | 1 | 0 = 完全按原版 |
| `MaxLeptons` | 512 | 允许上车的最大横/纵距离；256 = 1 格，0 = 关闭 |
| `Mode` | 1 | 1 = 搬坐标让引擎自己收尾；2 = 直接调 EnterTransport |
| `Verbose` | 1 | 1 = 写 `BoardingDistance.log` |

`Mode=1` 副作用最小（引擎该做的检查一个不少）；`Mode=2` 更快，但绕过了引擎的一部分流程，且只在目标 `Passengers > 0` 且未满员时才动手。

## 首测步骤

1. 先保持 `MaxLeptons=512`、`Mode=1`、`Verbose=1`。
2. 进游戏，让一个步兵隔着两格点载具。
3. 看 `BoardingDistance.log`：应有 `init:` 一行，上车时多出 `snap:` 一行。
4. 有效则按需要调 `MaxLeptons`；无效再改 `Mode=2` 重试。
5. 不想要了就把 `Enabled=0`，或直接删掉三件套。

## 已知限制

- **未在游戏内实测**：代码按 YRpp 与 Syringe.h 的接口写，只在反汇编层面确认过地址与语义。
- `Mode=1` 依赖引擎下一帧自己判定"同格"，若载具正在移动，可能要多等一帧。
- `0xB0EA50` 这个全局格子的确切语义（当前格还是缓存）尚未核实，不影响 hook 点。
- 只处理 `Mission_Enter` 这一条路径；玩家右键触发的"快速上车"（`0x73758A` / `0x51A21B`）不经过这里，若要一并放宽得再加 hook。
- 跨版本不可用：地址绑定 YR 1.001（`gamemd.exe` 4,813,072 B，MD5 `fe2301a1f48841aa084aade100b25335`）。

## 编译

- 本地：`build-boarding.bat`（自动找 VS、`vcvars32`、修 YRpp 的 `Memory.h`）。
- 云端：`.github/workflows/build-boarding.yml`，手动触发或 push 即出 artifact。

编译参数：

```
cl /nologo /LD /O2 /MT /std:c++20 /EHsc /utf-8 /bigobj /DNOMINMAX
   /D_CRT_SECURE_NO_WARNINGS /I YRpp BoardingDistance.cpp
   /Fe:BoardingDistance.dll /link /MACHINE:X86
```