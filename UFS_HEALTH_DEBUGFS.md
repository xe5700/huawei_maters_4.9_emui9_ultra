# UFS 健康信息（寿命 / 磨损）暴露方案

> 问题：华为内核上看不到 UFS 寿命。执行 `cat /sys/kernel/debug/*.ufshc/dump_health_desc`
> 报 `No such file or directory`。本机被当作移动硬盘长期读写，需要该信息判断闪存健康度。

---

## 1. 根因（两层，缺一不可）

### 第一层：整个 UFS debugfs 接口根本没被编译

```makefile
# drivers/scsi/ufs/Makefile:22（原始）
obj-$(CONFIG_HISI_DEBUG_FS) += ufs_debugfs.o
```

而 defconfig 中：

```
# CONFIG_HISI_DEBUG_FS is not set
```

且 `drivers/scsi/ufs/ufs_debugfs.h` 在该开关关闭时**把全部函数替换为空桩**。
因此 `/sys/kernel/debug/<host>.ufshc/` 目录**完全不存在** —— 不是缺某一个节点，是整套接口都没有。

### 第二层：即使开启，也没有 `dump_health_desc` 节点

华为版 `ufs_debugfs.c` 只提供了 `dump_device_desc`，**没有**健康描述符节点
（该节点是较新主线内核才有的）。所以需要自行实现。

> 好消息：读取能力**内核里已有** —— `ufshcd_read_device_health_desc()`
> （`drivers/scsi/ufs/ufshcd.c:3119`，读 `QUERY_DESC_IDN_HEALTH`），
> 只是从未暴露给用户态。

---

## 2. ⚠️ 为什么**不能**简单地开启 `CONFIG_HISI_DEBUG_FS`

直觉做法是把 `CONFIG_HISI_DEBUG_FS=y` 一开，`ufs_debugfs.o` 自然就编译了。
**但本适配没有这样做**，因为它会**改变内核行为**，而不只是增加调试节点：

```c
/* fs/f2fs/node.c:660 */
#ifdef CONFIG_HISI_DEBUG_FS
	BUG();
#endif

/* block/blk-core.c:3518 */
#if defined(CONFIG_HISI_DEBUG_FS) || defined(CONFIG_HISI_BLK_DEBUG)
	BUG();
#endif
```

这两处会在该开关打开时把**错误路径编译成 `BUG()`（内核 panic）**。
本机是当硬盘用的存储设备，**一次瞬时 I/O 错误就可能 panic 掉整个手机、导致盘掉线** ——
这是不可接受的可用性倒退。

此外该开关还会连带编译 `hisi_efuse_debugfs.o`、`hisi_hisee_autotest.o` 等单元，而
**华为发布的开源包中这两个 `.c` 文件根本不存在**（发布包漏文件），开启后直接构建失败：

```
make[4]: *** 没有规则可制作目标"drivers/hisi/efuse/hisi_efuse_debugfs.o"
```

并且它会在 98 个源文件里切换 `#ifdef`（涉及 block、f2fs、sched、sound、clk 等），影响面很大。

---

## 3. 实际采用的方案：把 `ufs_debugfs.o` 从平台开关解耦

保持 `CONFIG_HISI_DEBUG_FS` **关闭**（因而不会引入任何 `BUG()` 路径），只把 UFS debugfs
单独解耦出来编译：

| 文件 | 改动 |
|---|---|
| `drivers/scsi/ufs/Makefile` | `obj-$(CONFIG_HISI_DEBUG_FS) += ufs_debugfs.o` → **`obj-y += ufs_debugfs.o`** |
| `drivers/scsi/ufs/ufs_debugfs.h` | 移除 `#ifdef CONFIG_HISI_DEBUG_FS` / `#else` 空桩，**始终使用真实声明** |
| `drivers/scsi/ufs/ufs_debugfs.c` | 新增 `dump_health_desc` 节点（见 §4） |
| `drivers/scsi/ufs/ufshcd.h` | `struct debugfs_files` 增加 `dump_health_desc` 字段 |

`ufs_debugfs.c` **内部**仍保留自身的 `CONFIG_HISI_DEBUG_FS` 条件块
（仅 idle/timer 中断调试节点，第 1045 与 1378 行），关闭时那部分不编译 —— **行为不变**。

---

## 4. 新增的调试节点

在 `ufsdbg_add_debugfs()` 中注册，位置紧随 `dump_device_desc`：

```
dump_health_desc     (S_IRUSR)
```

读取 JEDEC JESD220 **Health Descriptor**（IDN 0x09），打印原始字节并解码：

```
Health Descriptor[Byte offset 0x0]: bLength = 0x9
Health Descriptor[Byte offset 0x1]: bDescriptorType = 0x9
Health Descriptor[Byte offset 0x2]: bPreEOLInfo = 0x1
Health Descriptor[Byte offset 0x3]: bDeviceLifeTimeEstA = 0x2
Health Descriptor[Byte offset 0x4]: bDeviceLifeTimeEstB = 0x2

PreEOLInfo (磨损告警等级) = 0x1 -> normal (正常, <80% 寿命已用)
DeviceLifeTimeEstA (SLC 区已使用寿命) = 0x2 -> 10%-20% used
DeviceLifeTimeEstB (MLC/TLC 区已使用寿命) = 0x2 -> 10%-20% used
```

### 字段含义（JEDEC 定义）

**`bPreEOLInfo`** —— 主控给出的"寿命耗尽前告警等级"：

| 值 | 含义 |
|---|---|
| `0x01` | normal —— 已用 < 80% |
| `0x02` | **warning —— 已用 ≥ 80%**，该准备换设备了 |
| `0x03` | **urgent —— 已用 ≥ 90%**，随时可能写失败 |
| `0x00` / 其它 | reserved |

**`bDeviceLifeTimeEstA` / `B`** —— 已使用寿命估算，**每 10% 一档**：

| 值 | 含义 |
|---|---|
| `0x01` | 0%–10% used |
| `0x02` | 10%–20% used |
| … | … |
| `0x0A` | 90%–100% used |
| `0x0B` | **已超过 100%**（超出设计寿命） |

- **A** 对应 SLC 区（通常为缓存/元数据），**B** 对应 MLC/TLC 区（容量主体）。
- 该值由主控根据**擦写次数与写入放大**估算，随使用单调增长，**不可逆**。
- 当手机当硬盘长期大量写入时，看 **B**（容量主体）更有意义。

---

## 5. 使用方式

刷入新内核后：

```bash
# 找到 UFS 主机目录（通常是 *.ufshc 或 ufshcd0）
su -c 'ls /sys/kernel/debug/ | grep -i ufs'

# 查看健康信息
su -c 'cat /sys/kernel/debug/*.ufshc/dump_health_desc'
```

同时也会多出原有的其它节点（`dump_device_desc`、`show_hba`、`host_regs`、`power_mode`、
`tag_stats`、`err_stats`、`req_stats`、`dme_local_read`、`dme_peer_read`）。

> `dump_device_desc` 可一并用于确认盘型、厂商、序列号、固件版本等。

---

## 6. 验证情况

| 项目 | 结果 |
|---|---|
| `ufs_debugfs.o` 在 `CONFIG_HISI_DEBUG_FS` **关闭**下编译 | ✅ 通过（301,568 B） |
| 完整构建 `./build.sh 12` | ✅ 通过，0 错误 |
| `CONFIG_HISI_DEBUG_FS` | 保持 `not set`（**未引入 f2fs/block 的 `BUG()` 路径**） |
| 真机节点出现 | ⏳ 待刷入验证 |

> 若真机上 `dump_health_desc` 读出 `Reading Health Descriptor failed. err = -22`，
> 说明该 UFS 主控不支持 Health Descriptor（部分老主控如此），此时无法通过该途径获取寿命，
> 可改用 `dmesg | grep -i "life\|health\|wear"` 观察主控自报的寿命信息。
