// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/irqflags.h>
#include <linux/bits.h>

#define QCA956X_PLL_BASE	0x18050000UL
#define QCA956X_PLL_SIZE	0x100

#define REG_CPU_PLL_CONFIG	0x00
#define REG_CPU_PLL_CONFIG1	0x04
#define REG_DDR_PLL_CONFIG	0x08
#define REG_DDR_PLL_CONFIG1	0x0c
#define REG_CPU_DDR_CLK_CTRL	0x10
#define REG_CPU_PLL_DITHER1	0x40
#define REG_CPU_PLL_DITHER2	0x44

#define PLL_CONFIG_PLLPWD	BIT(30)
#define PLL_CONFIG_UPDATING	BIT(27)

#define CLK_CTRL_CPU_BYPASS	BIT(2)
#define CLK_CTRL_DDR_BYPASS	BIT(3)
#define CLK_CTRL_AHB_BYPASS	BIT(4)
#define CLK_CTRL_AHB_FROM_DDR	BIT(24)

#define REF_KHZ			25000U

MODULE_LICENSE("GPL");
MODULE_AUTHOR("occ7");
MODULE_DESCRIPTION("Runtime QCA9563 CPU PLL frequency setter");

static int mhz;
module_param(mhz, int, 0444);
MODULE_PARM_DESC(mhz, "Target CPU frequency in MHz (0=read-only status, 750..1050 step 25)");

static void log_clocks(const char *tag, u32 cpu_cfg, u32 cpu_cfg1,
		       u32 ddr_cfg, u32 ddr_cfg1, u32 ctrl,
		       u32 dither1, u32 dither2)
{
	u32 cpu_nint = (cpu_cfg1 >> 18) & 0x1ff;
	u32 cpu_refdiv = (cpu_cfg >> 12) & 0xf;
	u32 cpu_outdiv = (cpu_cfg >> 19) & 0x7;
	u32 cpu_post = ((ctrl >> 5) & 0x1f) + 1;

	u32 ddr_nint = (ddr_cfg1 >> 18) & 0x1ff;
	u32 ddr_refdiv = (ddr_cfg >> 16) & 0x1f;
	u32 ddr_outdiv = (ddr_cfg >> 23) & 0x7;
	u32 ddr_post = ((ctrl >> 10) & 0x1f) + 1;

	u32 ahb_post = ((ctrl >> 15) & 0x1f) + 1;
	bool ahb_from_ddr = !!(ctrl & CLK_CTRL_AHB_FROM_DDR);

	u32 cpu_pll_khz = (REF_KHZ * cpu_nint) / ((cpu_refdiv ? cpu_refdiv : 1) * (1U << cpu_outdiv));
	u32 cpu_khz = cpu_pll_khz / cpu_post;

	u32 ddr_pll_khz = (REF_KHZ * ddr_nint) / ((ddr_refdiv ? ddr_refdiv : 1) * (1U << ddr_outdiv));
	u32 ddr_khz = ddr_pll_khz / ddr_post;

	u32 ahb_khz = (ahb_from_ddr ? ddr_pll_khz : cpu_pll_khz) / ahb_post;

	pr_info("qca9563_oc: [%s] CPU_PLL=%08x/%08x DDR_PLL=%08x/%08x CTRL=%08x DITHER=%08x/%08x\n",
		tag, cpu_cfg, cpu_cfg1, ddr_cfg, ddr_cfg1, ctrl, dither1, dither2);
	pr_info("qca9563_oc: [%s] CPU=%u.%03u MHz, DDR=%u.%03u MHz, AHB=%u.%03u MHz (ahb_from_ddr=%d, ahb_div=%u)\n",
		tag,
		cpu_khz / 1000, cpu_khz % 1000,
		ddr_khz / 1000, ddr_khz % 1000,
		ahb_khz / 1000, ahb_khz % 1000,
		ahb_from_ddr ? 1 : 0, ahb_post);
}

static int __init qca9563_oc_init(void)
{
	void __iomem *base;
	u32 cpu_cfg, cpu_cfg1, ddr_cfg, ddr_cfg1, ctrl, dither1, dither2;
	u32 cpu_refdiv, cpu_outdiv, cpu_post, new_cfg1, bypass_mask;
	unsigned long flags;
	u32 t1 = 0, t2 = 0, i;

	base = ioremap(QCA956X_PLL_BASE, QCA956X_PLL_SIZE);
	if (!base) {
		pr_err("qca9563_oc: ioremap failed\n");
		return -ENOMEM;
	}

	cpu_cfg  = ioread32(base + REG_CPU_PLL_CONFIG);
	cpu_cfg1 = ioread32(base + REG_CPU_PLL_CONFIG1);
	ddr_cfg  = ioread32(base + REG_DDR_PLL_CONFIG);
	ddr_cfg1 = ioread32(base + REG_DDR_PLL_CONFIG1);
	ctrl     = ioread32(base + REG_CPU_DDR_CLK_CTRL);
	dither1  = ioread32(base + REG_CPU_PLL_DITHER1);
	dither2  = ioread32(base + REG_CPU_PLL_DITHER2);

	log_clocks("before", cpu_cfg, cpu_cfg1, ddr_cfg, ddr_cfg1, ctrl, dither1, dither2);

	if (mhz == 0) {
		iounmap(base);
		return 0;
	}

	if (mhz < 750 || mhz > 1050 || (mhz % 25) != 0) {
		pr_err("qca9563_oc: invalid mhz=%d (allowed: 0 or 750..1050 step 25)\n", mhz);
		iounmap(base);
		return -EINVAL;
	}

	cpu_refdiv = (cpu_cfg >> 12) & 0xf;
	cpu_outdiv = (cpu_cfg >> 19) & 0x7;
	cpu_post   = ((ctrl >> 5) & 0x1f) + 1;

	if (cpu_refdiv != 1 || cpu_outdiv != 0 || cpu_post != 1 ||
	    (cpu_cfg & PLL_CONFIG_PLLPWD) ||
	    (ctrl & (CLK_CTRL_CPU_BYPASS | CLK_CTRL_DDR_BYPASS))) {
		pr_err("qca9563_oc: unexpected PLL/clock state, refusing to modify\n");
		iounmap(base);
		return -EINVAL;
	}

	new_cfg1 = ((u32)(mhz / 25) << 18);
	if (new_cfg1 == cpu_cfg1 && dither1 == 0) {
		pr_info("qca9563_oc: already at %d MHz\n", mhz);
		iounmap(base);
		return 0;
	}

	local_irq_save(flags);

	bypass_mask = CLK_CTRL_CPU_BYPASS |
		      ((ctrl & CLK_CTRL_AHB_FROM_DDR) ? 0 : CLK_CTRL_AHB_BYPASS);

	/* 1. Put CPU (and AHB if fed by CPU PLL) on 25 MHz bypass */
	iowrite32(ctrl | bypass_mask, base + REG_CPU_DDR_CLK_CTRL);
	for (i = 0; i < 65; i++)
		(void)ioread32(base + REG_CPU_DDR_CLK_CTRL);

	/* 2. Power down CPU PLL */
	iowrite32(cpu_cfg | PLL_CONFIG_PLLPWD, base + REG_CPU_PLL_CONFIG);
	(void)ioread32(base + REG_CPU_PLL_CONFIG);

	/* 3. Program new CPU NINT and clear dither */
	iowrite32(new_cfg1, base + REG_CPU_PLL_CONFIG1);
	iowrite32(0, base + REG_CPU_PLL_DITHER1);
	iowrite32(0, base + REG_CPU_PLL_DITHER2);
	(void)ioread32(base + REG_CPU_PLL_CONFIG1);

	/* 4. Power up CPU PLL and wait for lock/update completion */
	iowrite32(cpu_cfg & ~PLL_CONFIG_PLLPWD, base + REG_CPU_PLL_CONFIG);
	(void)ioread32(base + REG_CPU_PLL_CONFIG);

	while ((ioread32(base + REG_CPU_PLL_CONFIG) & PLL_CONFIG_UPDATING) && t1 < 100000)
		t1++;
	for (i = 0; i < 2000; i++)
		(void)ioread32(base + REG_CPU_PLL_CONFIG);

	/* 5. Switch CPU (and AHB) back from bypass to CPU PLL */
	iowrite32(ctrl & ~bypass_mask, base + REG_CPU_DDR_CLK_CTRL);
	(void)ioread32(base + REG_CPU_DDR_CLK_CTRL);

	while ((ioread32(base + REG_CPU_PLL_CONFIG) & PLL_CONFIG_UPDATING) && t2 < 100000)
		t2++;

	local_irq_restore(flags);

	cpu_cfg  = ioread32(base + REG_CPU_PLL_CONFIG);
	cpu_cfg1 = ioread32(base + REG_CPU_PLL_CONFIG1);
	ctrl     = ioread32(base + REG_CPU_DDR_CLK_CTRL);
	dither1  = ioread32(base + REG_CPU_PLL_DITHER1);
	dither2  = ioread32(base + REG_CPU_PLL_DITHER2);

	pr_info("qca9563_oc: switched to %d MHz (wait t1=%u, t2=%u)\n", mhz, t1, t2);
	log_clocks("after", cpu_cfg, cpu_cfg1, ddr_cfg, ddr_cfg1, ctrl, dither1, dither2);

	iounmap(base);
	return 0;
}

static void __exit qca9563_oc_exit(void)
{
	pr_info("qca9563_oc: unloaded (CPU clock remains at current PLL setting until reboot)\n");
}

module_init(qca9563_oc_init);
module_exit(qca9563_oc_exit);
