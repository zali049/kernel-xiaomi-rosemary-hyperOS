// SPDX-License-Identifier: GPL-2.0
/*
 * Provide the Android DMA-heap ABI for the existing MediaTek ION multimedia
 * heap. The 4.19 kernel has ION but does not include the upstream dma-heap
 * framework expected by userspace.
 */

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/dma-buf.h>
#include <linux/err.h>
#include <linux/fcntl.h>
#include <linux/fdtable.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/limits.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/syscalls.h>
#include <linux/uaccess.h>

#include "ion_drv.h"
#include "ion_drv_priv.h"
#include "mtk_ion.h"

#define MTK_DMA_HEAP_IOC_MAGIC 'H'

struct mtk_dma_heap_allocation_data {
	__u64 len;
	__u32 fd;
	__u32 fd_flags;
	__u64 heap_flags;
};

#define MTK_DMA_HEAP_IOCTL_ALLOC \
	_IOWR(MTK_DMA_HEAP_IOC_MAGIC, 0x0, \
	      struct mtk_dma_heap_allocation_data)

static struct ion_client *mtk_mm_client;
static struct class *mtk_dma_heap_class;
static struct device *mtk_mm_device;
static dev_t mtk_mm_devt;
static struct cdev mtk_mm_cdev;

static long mtk_mm_dma_heap_ioctl(struct file *file, unsigned int cmd,
				  unsigned long arg)
{
	struct mtk_dma_heap_allocation_data data;
	struct ion_handle *handle;
	struct dma_buf *dmabuf;
	int fd;

	if (cmd != MTK_DMA_HEAP_IOCTL_ALLOC)
		return -ENOTTY;

	if (copy_from_user(&data, (void __user *)arg, sizeof(data)))
		return -EFAULT;

	if (!data.len || data.len > SIZE_MAX || data.heap_flags ||
	    (data.fd_flags & ~(O_CLOEXEC | O_ACCMODE)))
		return -EINVAL;

	handle = ion_alloc(mtk_mm_client, (size_t)data.len, PAGE_SIZE,
			   ION_HEAP_MULTIMEDIA_MASK, ION_FLAG_CACHED);
	if (IS_ERR(handle))
		return PTR_ERR(handle);

	dmabuf = ion_share_dma_buf(mtk_mm_client, handle);
	ion_free(mtk_mm_client, handle);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);

	fd = dma_buf_fd(dmabuf, data.fd_flags);
	if (fd < 0) {
		dma_buf_put(dmabuf);
		return fd;
	}

	data.fd = fd;
	if (copy_to_user((void __user *)arg, &data, sizeof(data))) {
		ksys_close(fd);
		return -EFAULT;
	}

	return 0;
}

static const struct file_operations mtk_mm_dma_heap_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = mtk_mm_dma_heap_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = mtk_mm_dma_heap_ioctl,
#endif
	.llseek = no_llseek,
};

static char *mtk_dma_heap_devnode(struct device *dev, umode_t *mode)
{
	if (mode)
		*mode = 0666;

	return kasprintf(GFP_KERNEL, "dma_heap/%s", dev_name(dev));
}

int ion_dma_heap_compat_init(struct ion_device *ion_dev)
{
	struct ion_heap *heap;
	int ret;

	heap = ion_drv_get_heap(ion_dev, ION_HEAP_TYPE_MULTIMEDIA, 1);
	if (!heap)
		return -ENODEV;

	mtk_mm_client = ion_client_create(ion_dev, "mtk_mm_dma_heap");
	if (IS_ERR(mtk_mm_client)) {
		ret = PTR_ERR(mtk_mm_client);
		mtk_mm_client = NULL;
		return ret;
	}

	ret = alloc_chrdev_region(&mtk_mm_devt, 0, 1, "mtk_mm_dma_heap");
	if (ret)
		goto err_client;

	cdev_init(&mtk_mm_cdev, &mtk_mm_dma_heap_fops);
	mtk_mm_cdev.owner = THIS_MODULE;
	ret = cdev_add(&mtk_mm_cdev, mtk_mm_devt, 1);
	if (ret)
		goto err_chrdev;

	mtk_dma_heap_class = class_create(THIS_MODULE, "dma_heap");
	if (IS_ERR(mtk_dma_heap_class)) {
		ret = PTR_ERR(mtk_dma_heap_class);
		mtk_dma_heap_class = NULL;
		goto err_cdev;
	}
	mtk_dma_heap_class->devnode = mtk_dma_heap_devnode;

	mtk_mm_device = device_create(mtk_dma_heap_class, NULL, mtk_mm_devt,
				      NULL, "mtk_mm");
	if (IS_ERR(mtk_mm_device)) {
		ret = PTR_ERR(mtk_mm_device);
		mtk_mm_device = NULL;
		goto err_class;
	}

	return 0;

err_class:
	class_destroy(mtk_dma_heap_class);
	mtk_dma_heap_class = NULL;
err_cdev:
	cdev_del(&mtk_mm_cdev);
err_chrdev:
	unregister_chrdev_region(mtk_mm_devt, 1);
err_client:
	ion_client_destroy(mtk_mm_client);
	mtk_mm_client = NULL;
	mtk_mm_devt = 0;
	return ret;
}

void ion_dma_heap_compat_exit(void)
{
	if (mtk_mm_device)
		device_destroy(mtk_dma_heap_class, mtk_mm_devt);
	if (mtk_mm_devt)
		cdev_del(&mtk_mm_cdev);
	if (mtk_mm_devt)
		unregister_chrdev_region(mtk_mm_devt, 1);
	if (mtk_dma_heap_class)
		class_destroy(mtk_dma_heap_class);
	if (mtk_mm_client)
		ion_client_destroy(mtk_mm_client);

	mtk_mm_device = NULL;
	mtk_dma_heap_class = NULL;
	mtk_mm_client = NULL;
	mtk_mm_devt = 0;
}
