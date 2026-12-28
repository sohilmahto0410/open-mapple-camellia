/*
 * MT6833 (camellia) RAM-only USB block-streaming root device (usbroot0 / rusbroot0).
 *
 * Streams the iPadOS 18.7.10 (D321AP) HFS+ root image straight from this Mac's
 * tools/usbroot-server.py over the 480 Mbps High-Speed 1209:0002 Mapple USB link
 * (bsd/dev/usb_link.c). Writes go solely to an in-RAM Copy-on-Write overlay on
 * the Mac — zero bytes are ever written to any partition on the phone's flash!
 */
#if defined(ARM64_BOARD_CONFIG_MT6833)
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>
#include <kern/locks.h>
#include <kern/kalloc.h>
#include <pexpert/pexpert.h>

extern void usblink_probe(void);
extern int usblink_blk_size(uint64_t *size_out);
extern int usblink_blk_rw(uint8_t op, uint64_t off, void *buf, uint32_t len);

#define USBROOT_SECSIZE  512u
#define USBROOT_MAXIO    (64u * 1024u)

LCK_GRP_DECLARE(usbroot_grp, "mp_usbroot");
LCK_MTX_DECLARE(usbroot_mtx, &usbroot_grp);

static struct {
	bool     ready;
	bool     writable;
	uint64_t bytes;
	uint32_t secsize;
	int      bmajor;
	int      cmajor;
	dev_t    bdev;
	char    *bounce;
} ur;

static int
usbroot_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return ur.ready ? 0 : ENXIO;
}

static int
usbroot_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static void
usbroot_strategy(buf_t bp)
{
	int error = 0;
	bool is_read = (buf_flags(bp) & B_READ) != 0;
	uint64_t off = (uint64_t)buf_blkno(bp) * (uint64_t)ur.secsize;
	uint32_t count = buf_count(bp);
	uint32_t done = 0;
	caddr_t vaddr = NULL;

	if (!ur.ready) {
		error = ENXIO;
		goto out;
	}
	if (!is_read && !ur.writable) {
		error = EROFS;
		goto out;
	}
	if (off > ur.bytes || count > ur.bytes - off) {
		error = EINVAL;
		goto out;
	}
	if (count == 0) {
		buf_setresid(bp, 0);
		buf_biodone(bp);
		return;
	}
	if (buf_map(bp, &vaddr) != 0) {
		error = EIO;
		goto out;
	}
	lck_mtx_lock(&usbroot_mtx);
	while (done < count && error == 0) {
		uint32_t chunk = MIN(count - done, USBROOT_MAXIO);
		if (is_read) {
			error = usblink_blk_rw('R', off + done, ur.bounce, chunk);
			if (error == 0) {
				memcpy(vaddr + done, ur.bounce, chunk);
			}
		} else {
			memcpy(ur.bounce, vaddr + done, chunk);
			error = usblink_blk_rw('W', off + done, ur.bounce, chunk);
		}
		done += chunk;
	}
	lck_mtx_unlock(&usbroot_mtx);
	buf_unmap(bp);

out:
	buf_setresid(bp, count - done);
	if (error) {
		buf_seterror(bp, error);
	}
	buf_biodone(bp);
}

static int
usbroot_raw_rw(struct uio *uio, bool rd)
{
	if (!ur.ready) {
		return ENXIO;
	}
	if (!rd && !ur.writable) {
		return EROFS;
	}
	if (uio_offset(uio) < 0 || (uint64_t)uio_offset(uio) > ur.bytes ||
	    uio_offset(uio) % ur.secsize || uio_resid(uio) % ur.secsize) {
		return EINVAL;
	}
	char *k = (char *)kalloc_data(USBROOT_MAXIO, Z_WAITOK);
	if (!k) {
		return ENOMEM;
	}
	int error = 0;
	while (!error && uio_resid(uio) > 0 && (uint64_t)uio_offset(uio) < ur.bytes) {
		uint64_t pos = (uint64_t)uio_offset(uio);
		uint32_t want = (uint32_t)MIN((uint64_t)uio_resid(uio), (uint64_t)USBROOT_MAXIO);
		want = (uint32_t)MIN((uint64_t)want, ur.bytes - pos);
		if (rd) {
			lck_mtx_lock(&usbroot_mtx);
			error = usblink_blk_rw('R', pos, k, want);
			lck_mtx_unlock(&usbroot_mtx);
			if (!error) {
				error = uiomove(k, (int)want, uio);
			}
		} else {
			error = uiomove(k, (int)want, uio);
			if (!error) {
				lck_mtx_lock(&usbroot_mtx);
				error = usblink_blk_rw('W', pos, k, want);
				lck_mtx_unlock(&usbroot_mtx);
			}
		}
	}
	kfree_data(k, USBROOT_MAXIO);
	return error;
}

static int
usbroot_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	return usbroot_raw_rw(uio, true);
}

static int
usbroot_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	return usbroot_raw_rw(uio, false);
}

static int
usbroot_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flag,
    __unused struct proc *p, __unused int is_char)
{
	uint32_t *f = (uint32_t *)data;
	uint64_t *o = (uint64_t *)data;

	switch (cmd) {
	case DKIOCGETBLOCKSIZE:
		*f = ur.secsize;
		return 0;
	case DKIOCSETBLOCKSIZE:
		if (*f < DEV_BSIZE || *f > 4096u || (*f & (*f - 1))) {
			return EINVAL;
		}
		ur.secsize = *f;
		return 0;
	case DKIOCGETPHYSICALBLOCKSIZE:
		*f = 4096u;
		return 0;
	case DKIOCGETBLOCKCOUNT:
		*o = ur.bytes / ur.secsize;
		return 0;
	case DKIOCISWRITABLE:
		*f = ur.writable ? 1 : 0;
		return 0;
	case DKIOCSYNCHRONIZE:
	case DKIOCSYNCHRONIZECACHE:
		return 0;
	case DKIOCGETMAXBLOCKCOUNTREAD:
		*o = USBROOT_MAXIO / ur.secsize;
		return 0;
	case DKIOCGETMAXBLOCKCOUNTWRITE:
		*o = ur.writable ? (USBROOT_MAXIO / ur.secsize) : 0;
		return 0;
	case DKIOCGETMAXSEGMENTCOUNTREAD:
	case DKIOCGETMAXSEGMENTCOUNTWRITE:
		*o = 1;
		return 0;
	default:
		return ENOTTY;
	}
}

static int
usbroot_bioctl(dev_t dev, u_long cmd, caddr_t data, int flag, struct proc *p)
{
	return usbroot_ioctl(dev, cmd, data, flag, p, 0);
}

static int
usbroot_cioctl(dev_t dev, u_long cmd, caddr_t data, int flag, struct proc *p)
{
	return usbroot_ioctl(dev, cmd, data, flag, p, 1);
}

static int
usbroot_psize(__unused dev_t dev)
{
	return ur.ready ? (int)MIN(ur.bytes / ur.secsize, (uint64_t)INT_MAX) : -1;
}

static const struct bdevsw usbroot_bdevsw = {
	.d_open     = usbroot_open,
	.d_close    = usbroot_close,
	.d_strategy = usbroot_strategy,
	.d_ioctl    = usbroot_bioctl,
	.d_dump     = eno_dump,
	.d_psize    = usbroot_psize,
	.d_type     = D_DISK,
};

static const struct cdevsw usbroot_cdevsw = {
	.d_open       = usbroot_open,
	.d_close      = usbroot_close,
	.d_read       = usbroot_read,
	.d_write      = usbroot_write,
	.d_ioctl      = usbroot_cioctl,
	.d_stop       = eno_stop,
	.d_reset      = eno_reset,
	.d_ttys       = NULL,
	.d_select     = eno_select,
	.d_mmap       = eno_mmap,
	.d_strategy   = eno_strat,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type       = D_DISK,
};

int mapple_usbroot_rootdev(dev_t *dev);
uint64_t mapple_usbroot_bytes(void);

uint64_t
mapple_usbroot_bytes(void)
{
	return ur.bytes;
}

int
mapple_usbroot_rootdev(dev_t *dev)
{
	if (!ur.ready) {
		usblink_probe();
		ur.bounce = (char *)kalloc_data(USBROOT_MAXIO, Z_WAITOK);
		if (!ur.bounce) {
			return ENOMEM;
		}
		printf("USBROOT: waiting for Mac tools/usbroot-server.py (1209:0002)...\n");
		uint64_t sz = 0;
		while (usblink_blk_size(&sz) != 0 || sz == 0) {
			/* retry cleanly until host server connects */
		}
		ur.bytes = sz;
		ur.secsize = USBROOT_SECSIZE;
		uint32_t rw = 1;
		PE_parse_boot_argn("mp_rootrw", &rw, sizeof(rw));
		ur.writable = (rw != 0);
		ur.bmajor = bdevsw_add(-1, &usbroot_bdevsw);
		if (ur.bmajor < 0) {
			return ENXIO;
		}
		ur.cmajor = cdevsw_add_with_bdev(-1, &usbroot_cdevsw, ur.bmajor);
		if (ur.cmajor < 0) {
			return ENXIO;
		}
		ur.bdev = makedev(ur.bmajor, 0);
		devfs_make_node(ur.bdev, DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "usbroot0");
		devfs_make_node(makedev(ur.cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "rusbroot0");
		ur.ready = true;
		printf("USBROOT: ready! %llu MiB (RAM-only CoW on Mac, %s)\n",
		    ur.bytes >> 20, ur.writable ? "read-write" : "read-only");
	}
	*dev = ur.bdev;
	return 0;
}

#endif /* ARM64_BOARD_CONFIG_MT6833 */
