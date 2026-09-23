/* Copyright (c) 2013-2015, The Linux Foundation. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 and
 * only version 2 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * UFS debugfs - add debugfs interface to the ufshcd.
 * This is currently used for statistics collection and exporting from the
 * UFS driver.
 * This infrastructure can be used for debugging or direct tweaking
 * of the driver from userspace.
 *
 */

#ifndef _UFS_DEBUGFS_H
#define _UFS_DEBUGFS_H

#include "ufshcd.h"
#include <linux/debugfs.h>

/*
 * 原实现用 CONFIG_HISI_DEBUG_FS 门控本头文件：该开关关闭时把下列函数全部
 * 替换为空桩，同时 drivers/scsi/ufs/Makefile 也不编译 ufs_debugfs.o，
 * 导致 UFS 的 debugfs 接口（含 dump_device_desc / dump_health_desc）完全不存在。
 *
 * 但 CONFIG_HISI_DEBUG_FS 是**平台级**开关，开启它还会连带改变内核行为：
 *   fs/f2fs/node.c:660、block/blk-core.c:3518 等处在开启时会把错误路径
 *   编译成 BUG()（内核 panic）。本机被当移动硬盘长期读写，不应为此引入
 *   panic 风险。
 *
 * 故此处解除与平台开关的耦合：始终使用真实实现，由 Makefile 中的
 * `obj-y += ufs_debugfs.o` 保证该目标始终被编译。
 * ufs_debugfs.c 内部仍保留自身的 CONFIG_HISI_DEBUG_FS 条件块
 * （仅 idle/timer 中断调试节点），关闭时那部分不编译，行为不变。
 */
void ufsdbg_add_debugfs(struct ufs_hba *hba);
void ufsdbg_remove_debugfs(struct ufs_hba *hba);
void ufshcd_update_tag_stats(struct ufs_hba *hba, int tag);
void ufshcd_update_tag_stats_completion(
	struct ufs_hba *hba, struct scsi_cmnd *cmd);
void ufshcd_update_error_stats(struct ufs_hba *hba, int type);
void update_req_stats(struct ufs_hba *hba, struct ufshcd_lrb *lrbp);

#endif /* End of Header */
