# 原来是：add_library(CrateScanner SHARED CrateScanner.cpp version.rc)
add_library(ATank SHARED
    CrateScanner.cpp  # 你的源码文件名可以不改，只改 add_library 里的名字
    version.rc
)

# 强制输出文件名为 ATank.dll（去掉默认的 lib 前缀等）
set_target_properties(ATank PROPERTIES 
    OUTPUT_NAME "ATank"
    PREFIX ""
)
