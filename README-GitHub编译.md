# 用 GitHub Actions 编出 GrizzlyCrateBot.dll

你手上没有 Windows 编译器时，这条链能在 GitHub 的 Windows 机器上把 DLL 编出来，并在 Actions 里给出下载地址。

## 一、需要什么

- 一个 GitHub 账号（免费）
- 不需要本地装 VS，也不需要本地装 git

## 二、四步操作

1. 在 GitHub 上新建一个仓库（可以是私有），名字随意，比如 `grizzly-crate-bot`
2. 把这个包里的全部内容上传到仓库根目录，注意 **`.github` 目录要一起上传**（网页上传时拖整个文件夹，或按下面的 git 命令）

   ```
   git init
   git add .
   git commit -m "init"
   git branch -M main
   git remote add origin https://github.com/你的用户名/grizzly-crate-bot.git
   git push -u origin main
   ```

3. 打开仓库的 `Actions` 标签页，左边选 `Build GrizzlyCrateBot DLL`，右边点 `Run workflow` → `Run workflow`
4. 等 2~5 分钟，点进这次运行，页面底部 `Artifacts` 里就是 `GrizzlyCrateBot-dll.zip`，里面有三个文件：

   - `GrizzlyCrateBot.dll`
   - `GrizzlyCrateBot.ini`
   - `GrizzlyCrateBot.dll.inj`

   这个 zip 的地址就是你要的下载地址，登录状态下可下载。

## 三、放哪、怎么测

把三个文件解压到游戏根目录（与 `gamemd.exe`、`Ares.dll` 同级），用 `Syringe.exe` 启动游戏，看同目录的 `GrizzlyCrateBot.log`。

第一次务必保持 `GrizzlyCrateBot.ini` 里 `Dispatch=0`：只扫描、只写日志、不动任何车。确认 `[autocalib]` 里 `valid` 最大的那个偏移和 `[dispatch]` 里的箱子坐标都对得上，再把 `Dispatch=1`。

## 四、CI 报错怎么看

- `找不到 YRPP.h` / `Syringe.h 缺失`：`git clone` 那步失败，多半是网络；重跑一次
- `cl 编译失败`：展开这一步，把最后 20 行日志发出来，一般是 YRpp 版本与代码里的成员名不一致
- 没有任何报错但 `没有产出 DLL`：说明 `cl` 把输出写到了别处，检查 `/Fe:` 参数是否被改动

## 五、说明

- 这个 workflow 我无法在当前环境里实际运行（这里没有 Windows、也不能连 GitHub Actions），语法按 GitHub 官方 action 版本写的（`actions/checkout@v4`、`ilammy/msvc-dev-cmd@v1`、`actions/upload-artifact@v4`）
- YRpp 由 CI 现场 clone，所以不需要把 `YRpp` 目录上传到仓库；`ra2diy/YRpp` 自带 `Syringe.h`，不用额外找
- 编译参数与本地 `build.bat` 一致：`/LD /O2 /MT /std:c++17 /EHsc /utf-8 /bigobj /MACHINE:X86`