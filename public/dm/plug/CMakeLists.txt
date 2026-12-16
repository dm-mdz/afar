# ============================================================================
# plug —— 插件侧交付件。
#
#   dm_plug 插件库(dm_plug 共享 + 静态;零依赖纯协议引擎,只链 libc,
#           宿主经 pfSend 注入发送能力 —— 插件进程不必背 libuv)
#   cmddm   调试命令行主机(可选,由 DM_BUILD_CMDDM 门控;自带命令行冷/热注册 + RPC 主机)。
#           它是**独立进程**:自己 dm_link_init 起本进程的 link 单例,与 dm_main 主进程无耦合。
#
# 顶层已按 DM_BUILD_PLUG 决定是否进入本子目录;此处再把 cmddm 按 DM_BUILD_CMDDM 作第二次门控。
# ============================================================================

add_subdirectory(dm_plug)

if(DM_BUILD_CMDDM)
  add_subdirectory(cmddm)
endif()
