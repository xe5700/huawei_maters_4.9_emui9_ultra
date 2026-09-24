# Droidspaces 内核适配说明（MateRS / NEO · EMUI 9.1.0 · Linux 4.9.148）

> 分支：`droidspaces`（基于已验证的 `cve-backport`）
> 上游项目：[ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS)
> 依据文档：`Documentation/Kernel-Configuration.md` → **Non-GKI 内核（3.18 / 4.4 / 4.9 / 4.14 / 4.19）** 一节

---

## 1. 改动总览

| 类别 | 内容 |
|---|---|
| defconfig | 开启 12 项，其中 10 项由 `not set` 翻转、2 项追加到文件末尾 |
| 内核补丁 | 应用 non-GKI 补丁 2 个（其中 1 个需修正路径） |
| **有意未做** | 1 项 —— 见 §4（安全考量） |
| 不适用 | 3 项 4.9 不存在的选项 —— 见 §5 |

---

## 2. defconfig 改动

### 2.1 由 `# CONFIG_X is not set` 改为 `CONFIG_X=y`（10 项）

```makefile
CONFIG_SYSVIPC=y            # 容器内 IPC（System V）
CONFIG_POSIX_MQUEUE=y       # POSIX 消息队列
CONFIG_NAMESPACES=y         # 命名空间总开关
CONFIG_CGROUP_DEVICE=y      # ★ 缺失则容器无法启动
CONFIG_CGROUP_PIDS=y
CONFIG_MEMCG=y              # 内存 cgroup
CONFIG_CGROUP_NET_PRIO=y
CONFIG_VETH=y               # NAT 模式必需
CONFIG_BRIDGE=y             # NAT 模式必需
CONFIG_NETFILTER_XT_MATCH_ADDRTYPE=y
```

### 2.2 追加到文件末尾（2 项）

```makefile
CONFIG_USER_NS=y            # 容器内跑 Docker 所需（见 §6 安全提示）
CONFIG_BRIDGE_NETFILTER=y
```

> `CONFIG_PID_NS` / `CONFIG_UTS_NS` / `CONFIG_IPC_NS` / `CONFIG_NET_NS` 无需显式写：
> 它们在 `CONFIG_NAMESPACES=y` 下由 Kconfig 自动置为默认值，已在最终 `.config` 中确认生效。

---

## 3. 内核补丁

| 补丁 | 目标文件 | 作用 | 适配 |
|---|---|---|---|
| `01.fix_kernel_panic_in_xt_qtaguid.patch` | `net/netfilter/xt_qtaguid.c` | 去掉对已停用网卡调用 `dev_get_stats()` 的不安全用法，避免内核 panic | 原样干净应用 |
| `02.fix_restore cgroup file prefix handling .patch` | `kernel/cgroup/cgroup.c` | 恢复 cgroup 文件前缀处理，兼容 Droidspaces/LXC | **需修正路径**：本树为 cgroup v1，文件在 `kernel/cgroup.c`（无 `kernel/cgroup/` 目录），故将补丁中 `kernel/cgroup/cgroup.c` 改为 `kernel/cgroup.c` 后应用 |

补丁 02 依赖的符号在本树均已存在，无需额外回移：`cft->ss`（`cgroup-defs.h:389`）、`CFTYPE_NO_PREFIX`（`:76`）、`kernfs_create_link`（`kernfs.h:305`）、`CGROUP_FILE_NAME_MAX`（`cgroup.c:82`）、`CGRP_ROOT_NOPREFIX`（`cgroup.c` 多处）。

---

## 3.1 ⚠️ `CONFIG_CGROUP_PIDS` 的处理（与文档不同，必须如此）

上游文档要求 `CONFIG_CGROUP_PIDS=y`。**本树不能开**，原因是华为在 4.9 分支里自带了 pids 控制器：

| 项目 | 情况 |
|---|---|
| 华为实现 | `CONFIG_HW_CGROUP_PIDS=y`（**原生已开**）→ 编译 `kernel/cgroup_huawei/cgroup_pids.c` |
| 上游标准版 | `CONFIG_CGROUP_PIDS` → 编译 `kernel/cgroup_pids.o` |
| 注册点 | 两者都在 `include/linux/cgroup_subsys.h` 注册 `SUBSYS(pids)`（第 16 行 / 第 64 行） |

同时开启会导致 **重复注册，构建直接失败**：

```
include/linux/cgroup_subsys.h:64:8: error: redeclaration of enumerator 'pids_cgrp_id'
include/linux/cgroup_subsys.h:16:8: note: previous definition of 'pids_cgrp_id' was here
```

已核实华为的实现是**功能等价的标准 pids 控制器**：提供 `pids_cgrp_subsys`（`cgroup_pids.c:887`）、
`pids.max` / `pids.current` 接口（`group_pids_max_show` 等），完全满足容器对 pids 限流的需求。

**决策**：保持 `# CONFIG_CGROUP_PIDS is not set`，由华为的 `CONFIG_HW_CGROUP_PIDS` 提供该功能。
Droidspaces 的自检是**运行时**检查 cgroup 控制器的可用性，与 Kconfig 名称无关，因此不影响通过。

---

## 3.2 ⚠️ cgroup v2 兼容性核查与修复（本适配最重要的一处）

Droidspaces 的资源限制（`--pids-limit` / `--memory` / `--cpus`）走的是 **cgroup v2 接口**：
它读 `cgroup.controllers` 判断控制器是否可用（`src/cgroup.c:588 ctrl_supported_v2()`），
然后写 `pids.max` / `memory.max` / `cpu.max`。若读不到，则打印
`Resource limits ... require cgroup v2 and will not be applied on this host.` 并**静默跳过限制**。

### 问题：本树多数控制器未注册进 cgroup v2

子系统要在 v2 层级可见，必须提供 `.dfl_cftypes`。否则 `cgroup_apply_control_enable()`
会因 `!ss->dfl_cftypes` 把它加入 `cgrp_dfl_inhibit_ss_mask`（`kernel/cgroup.c:5812`），
而 `cgroup_control()` 在默认层级会将该掩码从可见集合中剔除（`kernel/cgroup.c:387`），
于是该控制器**不会出现在 `cgroup.controllers`**。

核查结果：

| 控制器 | 定义位置 | `.dfl_cftypes` | v2 下可用 |
|---|---|---|---|
| **pids** | `kernel/cgroup_huawei/cgroup_pids.c` | ❌ 原缺（仅 `legacy_cftypes`） | ❌ → **已修复** |
| **cpu** | `kernel/sched/core.c` | ❌ 无，且 `cpu_files[]` 全是 v1 文件名（`shares`/`cfs_quota_us`/…），本树**根本没有 v2 文件集** | ❌ 未修（见下） |
| freezer | `kernel/cgroup_freezer.c` | ❌ 无 | ❌ |
| memory | `mm/memcontrol.c` | ✅ 有 | ✅ |
| io | `block/blk-cgroup.c` | ✅ 有 | ✅ |

### 修复 1（已完成）：为华为 pids 子系统补 `.dfl_cftypes`

`kernel/cgroup_huawei/cgroup_pids.c`：

```c
	.legacy_cftypes = files,
	.dfl_cftypes    = files,   /* 新增 */
```

当两者指向同一数组时，内核走 `cgroup_add_cftypes()` 同时注册 v1/v2 两个层级
（`kernel/cgroup.c:5815`），**与上游标准 `kernel/cgroup_pids.c` 的做法完全一致**。

**为什么不用「换成标准版 `kernel/cgroup_pids.c`」**：经真机核查，EMUI 用户态**确实依赖**华为的扩展文件名 ——
`/system/etc/init/init.huawei.os.a15.rc` 中有

```
chown root system /sys/fs/cgroup/pids/unconfirm_app/pids.group_limit
chown root system /sys/fs/cgroup/pids/daemon_proc/pids.group_limit
```

即 EMUI 对 `pids.group_limit`（华为扩展，非标准名）设权限。换成标准版会移除该文件，破坏 EMUI 的 init 配置。
故采用「保留华为扩展 + 补 dfl_cftypes」的最小侵入方案：**v1 行为完全不变，只是让它在 v2 也可见**。

### 未修复 2：cpu 控制器无 v2 支持（`--cpus` 仍会失效）

本树 `cpu_files[]`（`kernel/sched/core.c:9503`）声明的全是 **cgroup v1** 文件名
（`shares` / `cfs_quota_us` / `cfs_period_us` / `rt_runtime_us`），且被当作 `.legacy_cftypes` 使用，
**没有 `cpu.max` / `cpu.weight` 这套 v2 文件**。要让 `--cpus` 生效需要完整回移 cpu 控制器的 v2 文件集，
工作量远大于本次适配范围，故**未做**。

> 影响：Droidspaces 的 `--memory` 与 `--pids-limit` 可用；`--cpus` 不生效（会打印告警并跳过）。
> 若你需要 cpu 限额，请告知，可另开一轮做 v2 cpu 文件集回移。

---

## 4. ⚠️ 有意偏离文档的一处：保留 `CONFIG_ANDROID_PARANOID_NETWORK=y`

上游文档要求 `CONFIG_ANDROID_PARANOID_NETWORK=n`（"Disable this on older kernels to make internet work"）。
**本适配未照做**，理由如下：

`net/ipv4/af_inet.c:131` 的实际检查是：

```c
static inline int current_has_network(void)
{
	return in_egroup_p(AID_INET) || capable(CAP_NET_RAW);
}
```

即 **持有 `CAP_NET_RAW` 的进程直接豁免**。Droidspaces 容器经 KernelSU 以 root（完整 capability）运行，
本就不会被此项拦截；而该选项是 **Android INTERNET 权限的内核层保障**（阻止无权限进程创建 socket），
关闭它等于白白削弱一层沙箱。

**决策**：保留 `=y`，不削弱安全性。
**若将来出现容器无网络的情况**（例如刻意以非特权、无 `CAP_NET_RAW` 方式运行容器），再改为 `=n` 不迟。

---

## 5. 不适用项（本内核不存在，已从 defconfig 移除）

| 文档要求 | 原因 |
|---|---|
| `CONFIG_FW_LOADER_COMPRESS` | 4.9 内核未包含该选项（较晚版本引入） |
| `CONFIG_NETFILTER_XT_TARGET_MASQUERADE` | 4.9 用的是 `CONFIG_IP_NF_TARGET_MASQUERADE`（**已为 y**，功能等价） |
| `CONFIG_NF_CONNTRACK_NETLINK` | 4.9 内核未包含该选项 |

> 这三项若留在 defconfig 里不会报错，但会在构建时被静默丢弃，属噪音，故移除。

---

## 6. 安全提示：`CONFIG_USER_NS=y`

`USER_NS`（用户命名空间）是 **Android 默认关闭**的选项，因为它是历史上大量本地提权漏洞的攻击面
（如各类 "unprivileged user namespace" 类 CVE）。上游文档要求开启，原因是容器内运行
Docker/Podman 需要它（关闭会出现 "docker unsafe procfs error"）。

**权衡**：本适配按文档开启，以满足 Droidspaces 的完整功能。若你只打算跑发行版容器、
**不需要**在容器里再嵌套 Docker/Podman，可以将此项改回 `# CONFIG_USER_NS is not set` 以收回攻击面。

---

## 7. 验证

### 7.1 构建

```bash
./build.sh 12
```

### 7.2 真机验证

刷入后运行上游自带的自检：

```bash
su -c droidspaces check
```

或使用 Droidspaces App → **Settings（齿轮）→ Requirements → Check Requirements**。

自检项与对应开关：

| 自检项 | 对应选项 | 缺失后果 |
|---|---|---|
| PID / MNT / UTS / IPC 命名空间 | `PID_NS` / `NAMESPACES` / `UTS_NS` / `IPC_NS` | **致命**，容器无法启动 |
| Cgroup device | `CGROUP_DEVICE` | **致命** |
| devtmpfs | `DEVTMPFS` | **致命**，无法建立 `/dev` |
| OverlayFS | `OVERLAY_FS` | volatile 模式不可用 |
| 网络命名空间 | `NET_NS` | NAT / None 模式不可用 |
| VETH / Bridge | `VETH` / `BRIDGE` | NAT 模式不可用 |
| Seccomp | `SECCOMP` | seccomp 防护关闭（安全风险） |

---

## 8. 还原方式（分支用途）

本分支独立于 `cve-backport`，可随时丢弃或回退：

```bash
# 丢弃全部 Droidspaces 改动，回到已验证的 CVE 修复状态
git checkout cve-backport

# 或仅回退 defconfig
git checkout cve-backport -- arch/arm64/configs/merge_kirin970_defconfig
```

| 分支 | 内容 |
|---|---|
| `main` | EMUI 9.1.0 基线 + RKSU |
| `cve-backport` | main + 129 个 CVE 修复（真机验证通过） |
| `droidspaces` | cve-backport + Droidspaces 内核适配（本分支） |
| `full-backport-512` | 早期全量回移存档（383 提交，未筛选） |

---

## 9. ⚠️ 事故记录：开 MEMCG 导致真机无法启动（2026-09-24）

### 现象

按 §2 配置构建并刷入（镜像构建号 `#9`，00:55:47）后**手机无法启动**，
且既不在 ADB 也不在 fastboot 中枚举。回退到仅含 CVE 修复的 `#6`（00:21:16）可恢复。

### 根因：`CONFIG_MEMCG` 与华为私有特性互斥

对比两版**内嵌配置**（`scripts/extract-ikconfig` 从内核中提取）发现关键差异 ——
不只是新增项，还有**一项被静默关闭**：

```
< CONFIG_TASK_PROTECT_LRU=y      # #6 有
> (缺失)                          # #9 没了
```

而 `fs/proc/Kconfig:46`：

```c
config TASK_PROTECT_LRU
	bool "protect lru of a process"
	depends on !TRANSPARENT_HUGEPAGE && !HUGETLB_PAGE && !MEMCG && (ARM64 || X86_64)
```

**`TASK_PROTECT_LRU` 明确要求 `!MEMCG`**。而 Droidspaces 的必配清单要求 `CONFIG_MEMCG=y`，
两者**设计上互斥**，开启 MEMCG 就必然静默关掉华为这个特性。

该特性影响面很大（82 处引用），且**改动内核数据结构布局**：

- `include/linux/page-flags-layout.h:83` —— 占用页标志位 **2 个 bit**（`PROTECT_LRU_WIDTH 2`）
- `include/linux/mm_types.h:542` —— 给 `struct page` 增加 `int protect` 字段
- `kernel/fork.c`、`kernel/sysctl.c`、`kernel/cgroup_workingset.c`、`include/linux/list_lru.h` 等

即：这不是「少一个可选功能」，而是**改变了页标志位与 `struct page` 的布局**，
且华为的内存管理代码路径依赖它。

### 结论与后续做法

1. **`CONFIG_MEMCG` 在本机不可开**。Droidspaces 的 `--memory` 限制因此无法提供
   （与 §3.2 的 `--cpus` 同属"资源限制不可用"）。
2. 若仍要尝试 Droidspaces，必须**增量推进**：每次只加一组配置、刷机验证能启动，再继续。
   绝不可一次性套用上游文档的完整必配清单。
3. **UFS 健康信息功能与 Droidspaces 无关**，已拆到独立分支 `safe-ufs`
   （配置与 `#6` 逐行相同，仅增加 UFS 节点），可单独使用。
