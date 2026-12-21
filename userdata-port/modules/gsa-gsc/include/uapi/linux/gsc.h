/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * Userspace ABI for Google Security Chip (Titan M2) character device (/dev/gsc0).
 *
 * Copyright (C) 2020 Google LLC
 */
#ifndef _UAPI_LINUX_GSC_H
#define _UAPI_LINUX_GSC_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define GSC_IOC_MAGIC		'c'

struct gsc_ioc_tpm_datagram {
	__u64 buf;
	__u32 len;
	__u32 command;
};

struct gsc_ioc_nos_call_req {
	__u8 app_id;
	__u8 reserved;
	__u16 params;
	__u32 arg_len;
	__u64 buf;
	__u32 reply_len;
	__u32 call_status;
};

#define GSC_IOC_TPM_DATAGRAM	_IOW(GSC_IOC_MAGIC, 1, struct gsc_ioc_tpm_datagram)
#define GSC_IOC_RESET		_IO(GSC_IOC_MAGIC, 2)
#define GSC_IOC_GSA_NOS_CALL	_IOW(GSC_IOC_MAGIC, 3, struct gsc_ioc_nos_call_req)

#endif /* _UAPI_LINUX_GSC_H */
