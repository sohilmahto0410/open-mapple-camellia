/*
 * MT6833 (camellia): read the local Novatek NT36672C firmware binary from the
 * mounted root filesystem for NVTTS Phase-2 host-download over bit-banged SPI4.
 */
#if defined(ARM64_BOARD_CONFIG_MT6833)
#include <stdbool.h>
#include <stdint.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_internal.h>

extern vnode_t rootvnode;

int mt6833_nvt_read_fw(const char *path, uint8_t *buf, uint32_t max_len, uint32_t *out_len);

int
mt6833_nvt_read_fw(const char *path, uint8_t *buf, uint32_t max_len, uint32_t *out_len)
{
	if (!path || !buf || !out_len || max_len == 0) {
		return EINVAL;
	}
	*out_len = 0;
	if (rootvnode == NULLVP) {
		return ENOENT;
	}
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t vp = NULLVP;
	int err = vnode_open(path, FREAD, 0, 0, &vp, ctx);
	if (err != 0) {
		return err;
	}
	struct vnode_attr va;
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	if (vnode_vtype(vp) != VREG || vnode_getattr(vp, &va, ctx) != 0) {
		vnode_close(vp, FREAD, ctx);
		return EINVAL;
	}
	if (va.va_data_size == 0 || va.va_data_size > max_len) {
		vnode_close(vp, FREAD, ctx);
		return EFBIG;
	}
	uint32_t total = (uint32_t)va.va_data_size;
	uint32_t off = 0;
	while (off < total) {
		int chunk = (int)(total - off);
		int resid = 0;
		err = vn_rdwr(UIO_READ, vp, (caddr_t)(buf + off), chunk, (off_t)off,
		    UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
		if (err != 0) {
			vnode_close(vp, FREAD, ctx);
			return err;
		}
		uint32_t got = (uint32_t)(chunk - resid);
		if (got == 0) {
			break;
		}
		off += got;
	}
	vnode_close(vp, FREAD, ctx);
	if (off != total) {
		return EIO;
	}
	*out_len = total;
	return 0;
}
#endif /* ARM64_BOARD_CONFIG_MT6833 */
