// SPDX-License-Identifier: GPL-2.0
/*
 * File       : sgpu_uio.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-12-20
 *
 * UIO device "sgpu" with list memory from the DMA API (CMA). sgpuGL (gl_backend_sw.c) finds the same two maps as with
 * generic-uio and a reserved-memory node on the Zybo:
 *
 *   map 0   registers (device memory)
 *   map 1   list memory, physically contiguous, below 4 GiB, not cached (write-combined)
 *
 * This driver has two advantages on arm64:
 *   - A device tree overlay is sufficient, because the memory does not need a node at the boot.
 *   - The memory is RAM of the kernel. Thus also /dev/mem maps it as normal memory. A no-map region becomes device
 *     memory there, and an access that is not aligned stops the program with SIGBUS.
 *
 * Interrupt as uio_pdrv_genirq: the handler disables the interrupt, a write of 1 to /dev/uioN enables it.
 *
 * Device tree:
 *   compatible = "konstantin,sgpu-uio";
 *   reg = <registers>; interrupts = <...>;
 *   konstantin,list-bytes = <0x0a000000>;      (optional, default 160 MiB; cma= must have this size)
 */
#include <linux/dma-mapping.h>
#include <linux/highmem.h>
#include <linux/interrupt.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/uio_driver.h>

#define SGPU_LIST_BYTES	(160u << 20)

/*
 * A 32-bit kernel with CMA in the high memory (RK7100, 1 GiB) has no room for a kernel mapping of the list memory. The
 * driver does not use this mapping, thus it goes without it there. The "cpu" address is then a struct page.
 */
#define SGPU_DMA_ATTRS	(IS_ENABLED(CONFIG_64BIT) ? 0 : DMA_ATTR_NO_KERNEL_MAPPING)

struct sgpu_uio {
	struct uio_info info;
	struct device *dev;
	void *cpu;
	dma_addr_t bus;
	size_t bytes;
	spinlock_t lock;	/* irq_off and the state of the interrupt line */
	bool irq_off;
};

static irqreturn_t sgpu_irq(int irq, struct uio_info *info)
{
	struct sgpu_uio *s = info->priv;

	spin_lock(&s->lock);
	if (!s->irq_off) {
		s->irq_off = true;
		disable_irq_nosync(irq);
	}
	spin_unlock(&s->lock);
	return IRQ_HANDLED;
}

static int sgpu_irqcontrol(struct uio_info *info, s32 on)
{
	struct sgpu_uio *s = info->priv;
	unsigned long flags;

	spin_lock_irqsave(&s->lock, flags);
	if (on && s->irq_off) {
		s->irq_off = false;
		enable_irq(info->irq);
	} else if (!on && !s->irq_off) {
		s->irq_off = true;
		disable_irq_nosync(info->irq);
	}
	spin_unlock_irqrestore(&s->lock, flags);
	return 0;
}

/* The UIO core has checked that the map exists and that the length fits. The page offset is the number of the map. */
static int sgpu_mmap(struct uio_info *info, struct vm_area_struct *vma)
{
	struct sgpu_uio *s = info->priv;
	unsigned long map = vma->vm_pgoff;

	vma->vm_pgoff = 0;
	if (map == 1)
		return dma_mmap_attrs(s->dev, vma, s->cpu, s->bus, s->bytes, SGPU_DMA_ATTRS);
	vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
	return vm_iomap_memory(vma, info->mem[0].addr, info->mem[0].size);
}

/*
 * Without a kernel mapping, the DMA API of arm does not clear the pages, and data of an earlier user can be in the
 * caches. A later write back would then change the lists. Clear each page, write it back and invalidate it.
 */
static int sgpu_clean(struct sgpu_uio *s)
{
	struct page *page = s->cpu;
	size_t i;

	for (i = 0; i < s->bytes >> PAGE_SHIFT; i++, page++) {
		dma_addr_t a;

		clear_highpage(page);
		a = dma_map_page(s->dev, page, 0, PAGE_SIZE, DMA_BIDIRECTIONAL);
		if (dma_mapping_error(s->dev, a))
			return -EIO;
		dma_unmap_page(s->dev, a, PAGE_SIZE, DMA_BIDIRECTIONAL);
		cond_resched();
	}
	return 0;
}

static int sgpu_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res;
	struct sgpu_uio *s;
	u32 bytes = SGPU_LIST_BYTES;
	int ret;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->dev = dev;
	spin_lock_init(&s->lock);

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return dev_err_probe(dev, -EINVAL, "no registers\n");
	if (!devm_request_mem_region(dev, res->start, resource_size(res), "sgpu"))
		return dev_err_probe(dev, -EBUSY, "registers %pR in use\n", res);

	of_property_read_u32(dev->of_node, "konstantin,list-bytes", &bytes);
	s->bytes = PAGE_ALIGN(bytes);
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return dev_err_probe(dev, ret, "no 32-bit DMA\n");
	s->cpu = dmam_alloc_attrs(dev, s->bytes, &s->bus, GFP_KERNEL, SGPU_DMA_ATTRS);
	if (!s->cpu)
		return dev_err_probe(dev, -ENOMEM, "no %zu bytes of list memory (cma=)\n", s->bytes);
	if (SGPU_DMA_ATTRS & DMA_ATTR_NO_KERNEL_MAPPING) {
		ret = sgpu_clean(s);
		if (ret)
			return dev_err_probe(dev, ret, "list memory\n");
	}

	s->info.name = "sgpu";
	s->info.version = "1";
	s->info.priv = s;
	s->info.mem[0].name = "registers";
	s->info.mem[0].addr = res->start;
	s->info.mem[0].size = resource_size(res);
	s->info.mem[0].memtype = UIO_MEM_PHYS;
	s->info.mem[1].name = "lists";
	s->info.mem[1].addr = s->bus;	/* the PL has no IOMMU: bus address = physical address */
	s->info.mem[1].size = s->bytes;
	s->info.mem[1].memtype = UIO_MEM_PHYS;
	s->info.mmap = sgpu_mmap;
	s->info.irqcontrol = sgpu_irqcontrol;
	s->info.handler = sgpu_irq;
	ret = platform_get_irq(pdev, 0);
	if (ret < 0)
		return ret;
	s->info.irq = ret;

	ret = devm_uio_register_device(dev, &s->info);
	if (ret)
		return dev_err_probe(dev, ret, "uio_register_device\n");
	dev_info(dev, "registers %pR, list memory %zu MiB at %pad\n", res, s->bytes >> 20, &s->bus);
	return 0;
}

static const struct of_device_id sgpu_of_match[] = {
	{ .compatible = "konstantin,sgpu-uio" },
	{ }
};
MODULE_DEVICE_TABLE(of, sgpu_of_match);

static struct platform_driver sgpu_driver = {
	.probe = sgpu_probe,
	.driver = {
		.name = "sgpu_uio",
		.of_match_table = sgpu_of_match,
	},
};
module_platform_driver(sgpu_driver);

MODULE_AUTHOR("Konstantin Schmidt");
MODULE_DESCRIPTION("UIO device of the Simple GPU with list memory from the DMA API");
MODULE_LICENSE("GPL");
