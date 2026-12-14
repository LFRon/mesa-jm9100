/*
* SPDX-License-Identifier: GPL
*
* Copyright (c) 2020 ChangSha JingJiaMicro Electronics Co., Ltd.
* All rights reserved.
*
* Author:
*      shanjinkui <shanjinkui@jingjiamicro.com>
*
* The software and information contained herein is proprietary and
* confidential to JingJiaMicro Electronics. This software can only be
* used by JingJiaMicro Electronics Corporation. Any use, reproduction,
* or disclosure without the written permission of JingJiaMicro
* Electronics Corporation is strictly prohibited.
*/
#include <linux/version.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/device.h>
#include <linux/pci.h>
#include <linux/fb.h>
#include <linux/delay.h>
#include <drm/drm_fb_helper.h>
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 14, 0))
#include <drm/clients/drm_client_setup.h>
#elif (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0))
#include <drm/drm_client_setup.h>
#endif
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 11, 0))
#include <drm/drm_fbdev_ttm.h>
#else
#include <drm/drm_fbdev_generic.h>
#endif
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0))
#include <linux/aperture.h>
#else
#include <drm/drm_aperture.h>
#endif
#include <drm/drm_gem_ttm_helper.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_print.h>
#include <drm/drm_gem.h>
#include <drm/drm_ioctl.h>
#include "mwv207_drm.h"
#include "mwv207_gem.h"
#include "mwv207_bo.h"
#include "dc/mwv207_kms.h"
#include "mwv207_ctx.h"
#include "mwv207_submit.h"
#include "mwv207_sched.h"
#include "mwv207_irq.h"
#include "mwv207_db.h"
#include "mwv207_vbios.h"

#define DRIVER_NAME	"mwv207"
#define DRIVER_DESC	"mwv207 gpu driver"
#define DRIVER_DATE	"20220407"
#define DRIVER_MAJOR	0
#define DRIVER_MINOR	1

#define WIN_SIZE  0x10000

#define IATU_BAR_LOW_OFFSET            0x108
#define IATU_BAR_HIGH_OFFSET           0x10c
#define IATU_BAR_LIMIT_LOW_OFFSET      0x110

#define IATU_REGION_MODE_ADDR    0

static int selftest;
module_param(selftest, int, 0644);
MODULE_PARM_DESC(selftest, "run selftest when startup");

/* 调试用的寄存器读取口：往 peek 写一个 32 位寄存器偏移，结果放在 peek_result。
 * 只读、且仅 root 可写，用于核对显示侧寄存器（例如 DE 的平铺位）。
 * FIX(jm9100-oss) */
static u32 peek_reg;
static u32 peek_result;
static struct mwv207_device *peek_dev;

static int mwv207_peek_set(const char *val, const struct kernel_param *kp)
{
	struct mwv207_device *jdev = peek_dev;
	unsigned int reg;
	int ret;

	if (!jdev)
		return -ENODEV;

	ret = kstrtouint(val, 0, &reg);
	if (ret)
		return ret;

	peek_reg = reg;
	peek_result = jdev_read(jdev, reg);
	pr_info("mwv207: peek 0x%08x = 0x%08x\n", reg, peek_result);
	return 0;
}

static const struct kernel_param_ops mwv207_peek_ops = {
	.set = mwv207_peek_set,
};

module_param_cb(peek, &mwv207_peek_ops, NULL, 0200);
MODULE_PARM_DESC(peek, "read a 32-bit register offset (root only)");
module_param(peek_result, uint, 0444);
MODULE_PARM_DESC(peek_result, "result of the last peek");


static int mwv207_driver_open(struct drm_device *dev, struct drm_file *file_priv)
{
	struct mwv207_fpriv *fpriv;

	fpriv = kzalloc(sizeof(struct mwv207_fpriv), GFP_KERNEL);
	if (fpriv == NULL)
		return -ENOMEM;

	mwv207_ctx_mgr_init(dev, &fpriv->ctx_mgr);

	file_priv->driver_priv = fpriv;

	return 0;
}

static void mwv207_driver_postclose(struct drm_device *dev,
				 struct drm_file *file_priv)
{
	struct mwv207_fpriv *fpriv = to_fpriv(file_priv);

	mwv207_ctx_mgr_fini(dev, &fpriv->ctx_mgr);
	kfree(fpriv);
}

DEFINE_DRM_GEM_FOPS(mwv207_drm_driver_fops);

static const struct drm_ioctl_desc mwv207_ioctls_drm[] = {
	DRM_IOCTL_DEF_DRV(MWV207_INFO, mwv207_db_ioctl, DRM_AUTH|DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MWV207_GEM_CREATE, mwv207_gem_create_ioctl, DRM_AUTH|DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MWV207_GEM_MMAP, mwv207_gem_mmap_ioctl, DRM_AUTH|DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MWV207_GEM_WAIT, mwv207_gem_wait_ioctl, DRM_AUTH|DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MWV207_CTX, mwv207_ctx_ioctl, DRM_AUTH|DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MWV207_SUBMIT, mwv207_submit_ioctl, DRM_AUTH|DRM_RENDER_ALLOW),
};

/* FIX(jm9100-oss): 暴露显存/GTT 用量给应用, 让 PureLive 这类客户端能在
 * 分配前看到余量(用户反馈文档里明确提到 sysfs 无 mem_info_* 无法预判)。
 * 沿用标准 DRM 驱动的 mem_info_vram_* / mem_info_gtt_* 命名。 */
static ssize_t
mem_info_vram_total_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mwv207_device *jdev = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%llu\n", jdev->vram_size);
}
static ssize_t
mem_info_vram_used_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mwv207_device *jdev = dev_get_drvdata(dev);
	struct ttm_resource_manager *man = ttm_manager_type(&jdev->bdev, TTM_PL_VRAM);
	u64 used = man ? ttm_resource_manager_usage(man) : 0;
	/* FIX(jm9100-oss): 6.6 内核 ttm_resource_manager_usage() 返回字节数,
	 * 不能再乘 PAGE_SIZE (旧版返回页数)。重启后核对 vram_used < total。 */
	return sysfs_emit(buf, "%llu\n", used);
}
static ssize_t
mem_info_gtt_total_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	/* GTT(TT) range manager 初始化上限 0x80000000 (2 GiB)。 */
	return sysfs_emit(buf, "%llu\n", 0x80000000ULL);
}
static ssize_t
mem_info_gtt_used_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mwv207_device *jdev = dev_get_drvdata(dev);
	struct ttm_resource_manager *man = ttm_manager_type(&jdev->bdev, TTM_PL_TT);
	u64 used = man ? ttm_resource_manager_usage(man) : 0;
	return sysfs_emit(buf, "%llu\n", used);
}
static DEVICE_ATTR_RO(mem_info_vram_total);
static DEVICE_ATTR_RO(mem_info_vram_used);
static DEVICE_ATTR_RO(mem_info_gtt_total);
static DEVICE_ATTR_RO(mem_info_gtt_used);

static struct attribute *mwv207_mem_info_attrs[] = {
	&dev_attr_mem_info_vram_total.attr,
	&dev_attr_mem_info_vram_used.attr,
	&dev_attr_mem_info_gtt_total.attr,
	&dev_attr_mem_info_gtt_used.attr,
	NULL,
};
static const struct attribute_group mwv207_mem_info_group = {
	.name = NULL,
	.attrs = mwv207_mem_info_attrs,
};

static struct drm_driver mwv207_drm_driver = {
	.driver_features	= DRIVER_MODESET | DRIVER_ATOMIC | DRIVER_GEM | DRIVER_RENDER,
	.fops                   = &mwv207_drm_driver_fops,
	.open                   = mwv207_driver_open,
	.postclose              = mwv207_driver_postclose,

	.dumb_create		= mwv207_gem_dumb_create,
	.dumb_map_offset        = drm_gem_ttm_dumb_map_offset,

	.gem_prime_import       = drm_gem_prime_import,

	.ioctls                 = mwv207_ioctls_drm,
	.num_ioctls             = ARRAY_SIZE(mwv207_ioctls_drm),

	.name			= DRIVER_NAME,
	.desc			= DRIVER_DESC,
#if (LINUX_VERSION_CODE <= KERNEL_VERSION(6, 13, 0))
	.date			= DRIVER_DATE,
#endif
	.major			= DRIVER_MAJOR,
	.minor			= DRIVER_MINOR,
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0))
	DRM_FBDEV_TTM_DRIVER_OPS,
#endif
};

static inline void iatu_write(struct mwv207_device *jdev, int index, u32 offset, u32 value)
{
	u32 region_base = 0x10000 + index * 0x200;
	writel(value, jdev->iatu + region_base + offset);
}

static inline u32 iatu_read(struct mwv207_device *jdev, int index, u32 offset)
{
	u32 region_base = 0x10000 + index * 0x200;
	return readl(jdev->iatu + region_base + offset);
}

static void mwv207_win_slide(struct mwv207_device *jdev, int region,
		u64 pci_win_base, u64 axi_win_base)
{
	iatu_write(jdev, region, IATU_BAR_LOW_OFFSET, pci_win_base & 0xffffffff);
	iatu_write(jdev, region, IATU_BAR_HIGH_OFFSET, pci_win_base >> 32);
	iatu_write(jdev, region, 0x114, axi_win_base & 0xffffffff);
	iatu_write(jdev, region, 0x118, axi_win_base >> 32);

	iatu_write(jdev, region, IATU_BAR_LIMIT_LOW_OFFSET,
			(pci_win_base + WIN_SIZE - 1) & 0xffffffff);
	iatu_write(jdev, region, 0x100, 0x00);
	iatu_write(jdev, region, 0x104, 1 << 31 | IATU_REGION_MODE_ADDR << 30 | 6 << 8);

	mb();
	if (iatu_read(jdev, region, 0x118) != (axi_win_base >> 32))
		pr_warn("mwv207: sliding window failed");
}

static int mwv207_iatu_map_bar(struct mwv207_device *jdev, int bar, u64 axi_addr)
{
	iatu_write(jdev, bar + 9, 0x114, axi_addr & 0xffffffff);
	iatu_write(jdev, bar + 9, 0x118, axi_addr >> 32);
	iatu_write(jdev, bar + 9, 0x100, 0x00);
	iatu_write(jdev, bar + 9, 0x104, 1 << 31 | 1 << 30 | bar << 8);

	mb();
	if (iatu_read(jdev, bar + 9, 0x114) != (axi_addr & 0xffffffff))
		return -ENODEV;

	return 0;
}

static int mwv207_iatu_init(struct mwv207_device *jdev)
{
	int ret;

	ret = mwv207_iatu_map_bar(jdev, 0,  0x10000000);
	if (ret)
		return ret;

	ret = mwv207_iatu_map_bar(jdev, 1,  0x00000000);
	if (ret)
		return ret;

	ret = mwv207_iatu_map_bar(jdev, 2,  0x10000000);
	if (ret)
		return ret;

	spin_lock_init(&jdev->win_lock);

	jdev->pci_win_base  = pci_bus_address(jdev->pdev, 2)
			+ pci_resource_len(jdev->pdev, 2) - WIN_SIZE;

	mwv207_win_slide(jdev, 0, jdev->pci_win_base, 0x10000000);

	jdev->vram_last_win = 0;

	return 0;
}

static void *mwv207_remap_region(struct mwv207_device *jdev, u64 vram_addr, u32 *len)
{
	u64 vram_win_base  = (vram_addr & (~(WIN_SIZE - 1)));
	u64 winlimit       = vram_win_base + WIN_SIZE;

	if (vram_win_base != jdev->vram_last_win) {
		mwv207_win_slide(jdev, 0, jdev->pci_win_base, vram_win_base + 0x10000000);
		jdev->vram_last_win = vram_win_base;
	}

	if (*len > winlimit - vram_addr)
		*len = winlimit - vram_addr;

	return jdev->win + vram_addr - vram_win_base;
}

void jdev_write_vram(struct mwv207_device *jdev, u64 vram_addr, void *buf, int size)
{
	int remain, len;
	void *va;

	for (remain = size; remain > 0; remain -= len, buf += len, vram_addr += len) {
		len = remain;
		spin_lock(&jdev->win_lock);
		va = mwv207_remap_region(jdev, vram_addr, &len);
		if (!va || len <= 0) {
			spin_unlock(&jdev->win_lock);
			pr_warn("mwv207: write vram faild");
			return;
		}
		memcpy_toio(va, buf, len);
		spin_unlock(&jdev->win_lock);
	}
}

static int mwv207_remove_conflicting_framebuffers(struct pci_dev *pdev)
{
	bool primary = false;
	resource_size_t base, size;

	base = pci_resource_start(pdev, 0);
	size = pci_resource_len(pdev, 0);

#ifdef CONFIG_X86
	primary = pdev->resource[PCI_ROM_RESOURCE].flags & IORESOURCE_ROM_SHADOW;
#endif

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0))
	return aperture_remove_conflicting_devices(base, size, DRIVER_NAME);
#else
	return drm_aperture_remove_conflicting_framebuffers(base, size, &mwv207_drm_driver);
#endif
}

static u64 mwv207_vram_size(struct mwv207_device *jdev)
{
	int nr = 0;
	u64 size;

	switch (jdev_read(jdev, 0x9b0190) & 0x7) {
	case 0:
		size = 2048;
		break;
	case 1:
		size = 1024;
		break;
	case 2:
		size = 4096;
		break;
	case 3:
		size = 8192;
		break;
	default:
		pr_warn("mwv207: ddr size default to 256MB");
		return 256UL * 1024 * 1024;
	}

	if (jdev->lite) {
		nr += jdev_read(jdev, 0xd101bc) & 0x1;
		nr += jdev_read(jdev, 0xd11cbc) & 0x1;
	} else {
		nr += (jdev_read(jdev, 0x9702f4) & 0x02000000) ? 1 : 0;
		nr += (jdev_read(jdev, 0x9802f4) & 0x02000000) ? 1 : 0;
	}
	if (!nr) {
		nr = 1;
		pr_warn("mwv207: ddr cnt default to 1");
	}

	return size * 1024 * 1024 * nr;
}

static int mwv207_pci_probe(struct pci_dev *pdev,
			    const struct pci_device_id *ent)
{
	struct mwv207_device *jdev;
	int ret;

	ret = mwv207_remove_conflicting_framebuffers(pdev);
	if (ret)
		return ret;

	pci_set_master(pdev);
	ret = pcim_enable_device(pdev);
	if (ret)
		return ret;

	jdev = devm_drm_dev_alloc(&pdev->dev, &mwv207_drm_driver,
			struct mwv207_device, base);
	if (IS_ERR(jdev))
		return PTR_ERR(jdev);

	jdev->dev = &pdev->dev;
	jdev->pdev = pdev;
	jdev->base.dev_private = jdev;

	jdev->mmio = devm_ioremap(jdev->dev,
			pci_resource_start(pdev, 1), pci_resource_len(pdev, 1));
	if (!jdev->mmio)
		return -ENOMEM;

	jdev->iatu = devm_ioremap(jdev->dev,
			pci_resource_start(pdev, 4), pci_resource_len(pdev, 4));
	if (!jdev->iatu)
		return -ENOMEM;

	jdev->win  = devm_ioremap(jdev->dev,
			pci_resource_end(pdev, 2) - WIN_SIZE + 1, WIN_SIZE);
	if (!jdev->win)
		return -ENOMEM;

	ret = mwv207_iatu_init(jdev);
	if (ret)
		return ret;

	jdev->lite = jdev_read(jdev, 0x12c0000) == 0x21 ? false : true;

	pci_set_drvdata(pdev, jdev);
	peek_dev = jdev;

	ret = mwv207_db_init(jdev);
	if (ret)
		return ret;

	mwv207_vbios_init(jdev);

	ret = mwv207_irq_init(jdev);
	if (ret)
		goto err_vbios;

	jdev->visible_vram_size = pci_resource_len(pdev, 2) - WIN_SIZE;
	jdev->vram_size         = mwv207_vram_size(jdev);
	jdev->vram_bar_base     = pci_resource_start(pdev, 2);
	/* FIX(jm9100-oss): 把硬件解出的显存大小交给 UMD (op=1/key=5 查询)。 */
	mwv207_db_add(jdev, DRM_MWV207_VRAM_SIZE_MB, (u32)(jdev->vram_size >> 20));

	ret = mwv207_ttm_init(jdev);
	if (ret)
		goto err_irq;

	ret = mwv207_sched_init(jdev);
	if (ret)
		goto err_ttm;

	ret = mwv207_kctx_init(jdev);
	if (ret)
		goto err_sched;

	ret = mwv207_kms_init(jdev);
	if (ret)
		goto err_kctx;

	if (selftest) {
		ret = mwv207_test(jdev);
		if (ret)
			goto err_kms;
	}

	mwv207_db_sort(jdev);
	ret = drm_dev_register(&jdev->base, 0);
	if (ret)
		goto err_kms;

	/* 显存用量 sysfs 属性(失败不致命, 仅记日志)。 */
	ret = sysfs_create_group(&jdev->dev->kobj, &mwv207_mem_info_group);
	if (ret)
		drm_warn(&jdev->base, "failed to create mem_info sysfs group (%d)\n", ret);
	/*
	 * FIX(jm9100-oss,fbdev-double-reg): 这里原本是两条互相独立的 #if。
	 *
	 * 第一条在 <6.13 上调 mwv207_fbdev_init()，它自己会
	 * drm_client_init()+drm_client_register() 注册一个 "fbdev" 客户端；
	 * 紧接着第二条又在 6.6 上落到 else 分支，再
	 * drm_fbdev_generic_setup() 注册第二个 "fbdev" 客户端。
	 *
	 * 后果：一个 "fbdev" 内核内部客户端各占一个模块引用，停掉 Xorg
	 * （/dev/dri 已无人持有时）refcnt 仍恒为 2，于是 modprobe -r mwv207
	 * 永远报 "Module mwv207 is in use"，KMD 无法热切换，只能重启。
	 * /sys/kernel/debug/dri/0/internal_clients 里出现两行 fbdev 即是证据。
	 *
	 * 改成互斥：<6.13 用本驱动自己的 fbdev 实现（它会真正注册 client），
	 * >=6.13 才交给内核的 drm_client_setup()。
	 */
#if (LINUX_VERSION_CODE < KERNEL_VERSION(6, 13, 0))
	ret = mwv207_fbdev_init(jdev);
	if (ret)
		goto err_drm;
#else
	drm_client_setup(&jdev->base, NULL);
#endif

	return 0;

#if (LINUX_VERSION_CODE < KERNEL_VERSION(6, 13, 0))
err_drm:
#endif
	sysfs_remove_group(&jdev->dev->kobj, &mwv207_mem_info_group);
	drm_dev_unregister(&jdev->base);
err_kms:
	mwv207_kms_fini(jdev);
err_kctx:
	mwv207_kctx_fini(jdev);
err_sched:
	mwv207_sched_fini(jdev);
err_ttm:
	mwv207_ttm_fini(jdev);
err_irq:
	peek_dev = NULL;
	mwv207_irq_fini(jdev);
err_vbios:
	mwv207_vbios_fini(jdev);
	mwv207_db_fini(jdev);
	return ret;
}

static void mwv207_pci_remove(struct pci_dev *pdev)
{
	struct mwv207_device *jdev = pci_get_drvdata(pdev);

#if (LINUX_VERSION_CODE < KERNEL_VERSION(6, 13, 0))
	mwv207_fbdev_fini(jdev);
#endif
	sysfs_remove_group(&jdev->dev->kobj, &mwv207_mem_info_group);
	drm_dev_unregister(&jdev->base);
	mwv207_kms_fini(jdev);
	mwv207_kctx_fini(jdev);
	mwv207_sched_fini(jdev);
	mwv207_ttm_fini(jdev);
	mwv207_irq_fini(jdev);
	mwv207_vbios_fini(jdev);
	mwv207_db_fini(jdev);
	/*
	 * FIX(jm9100-oss,K11): 按厂商源码（ref/vendor-1.8.0 解出的
	 * jmgpu_insert.c 的 remove 路径 j9_feasibility()）补齐
	 * pci_disable_device()：先清 bus master，再关 PCI 设备电源/命令位。
	 * 原来只做 clear_master，卸载后设备的显存 BAR 仍处于使能状态。
	 * 注意次序不能动：kms_fini() 必须早于 irq_fini()（显示侧 ISR 依赖 KMS
	 * 对象），而 clear_master/disable_device 必须在所有 DMA 使用者退出之后。
	 */
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev, NULL);
}

static int mwv207_pmops_suspend(struct device *dev)
{
	struct mwv207_device *jdev = dev_get_drvdata(dev);
	struct pci_dev *pdev = to_pci_dev(dev);
	int ret;
	struct ttm_resource_manager *man;

	ret = mwv207_kms_suspend(jdev);
	if (ret)
		return ret;

	man = ttm_manager_type(&jdev->bdev, TTM_PL_VRAM);
	ttm_resource_manager_evict_all(&jdev->bdev, man);

	ret = mwv207_sched_suspend(jdev);
	if (ret)
		goto fail;

	mwv207_irq_suspend(jdev);

	pci_save_state(pdev);
	pci_disable_device(pdev);
	pci_set_power_state(pdev, PCI_D3hot);
	udelay(200);
	return 0;
fail:
	mwv207_kms_resume(jdev);
	return ret;
}

static int mwv207_pmops_resume(struct device *dev)
{
	struct mwv207_device *jdev = dev_get_drvdata(dev);
	struct pci_dev *pdev = to_pci_dev(dev);
	int ret;

	msleep(100);

	pci_set_power_state(pdev, PCI_D0);
	pci_restore_state(pdev);
	ret = pci_enable_device(pdev);
	if (ret) {
		pr_err("mwv207: failed to enable pci device");
		return ret;
	}
	pci_set_master(pdev);

	ret = mwv207_iatu_init(jdev);
	if (ret)
		return ret;

	mwv207_irq_resume(jdev);

	ret = mwv207_sched_resume(jdev);
	if (ret)
		return ret;

	return mwv207_kms_resume(jdev);
}

static SIMPLE_DEV_PM_OPS(mwv207_pm_ops, mwv207_pmops_suspend, mwv207_pmops_resume);

#define MWV207_PCI_DEVICE_DATA(vend, dev, data) \
	.vendor = vend, .device = dev, .driver_data = (kernel_ulong_t)(data), \
	.subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID, \
	.class = 0, .class_mask = 0

static const struct pci_device_id pciidlist[] = {
	{MWV207_PCI_DEVICE_DATA(0x0731, 0x9100, NULL)},
	{0},
};

MODULE_DEVICE_TABLE(pci, pciidlist);
static struct pci_driver mwv207_pci_driver = {
	.name = DRIVER_NAME,
	.id_table = pciidlist,
	.probe = mwv207_pci_probe,
	.remove = mwv207_pci_remove,
	.driver.pm = &mwv207_pm_ops,
};

static int __init mwv207_init(void)
{
	return pci_register_driver(&mwv207_pci_driver);
}

static void __exit mwv207_exit(void)
{
	pci_unregister_driver(&mwv207_pci_driver);
}

module_init(mwv207_init);
module_exit(mwv207_exit);
MODULE_DESCRIPTION("MWV207 Graphics Driver");
MODULE_AUTHOR("shanjinkui");
/*
 * devfreq 在注册设备时会请求 performance governor；若 governor_performance.ko
 * 尚未加载，注册退回 simple_ondemand 并导致开机低频（见 PERFORMANCE-REPORT）。
 * 声明 softdep 让 modprobe 在加载本驱动前先拉起该模块。
 */
MODULE_SOFTDEP("pre: governor_performance");
MODULE_LICENSE("GPL");
